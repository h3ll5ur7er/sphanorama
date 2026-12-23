// What `PinnedFrame` does for one caller. That every reader of a frame goes through it is
// `engines/frame_readers_test.cpp`.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <utility>

#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "resource_access/frame_store_access/pinned_frame.h"
#include "support/fake_spill_sink.h"
#include "support/recording_frame_store_access.h"

namespace sphanorama {
namespace {

class PinnedFrameTest : public ::testing::Test {
 protected:
  FrameRef Seven() {
    const FrameRef frame = store.Allocate(7, 1, PixelFormat::Gray8).value;
    const Result<std::span<uint8_t>> bytes = store.Pin(frame);
    for (size_t at = 0; at < bytes.value.size(); ++at) bytes.value[at] = static_cast<uint8_t>(at);
    EXPECT_TRUE(store.Release(frame).ok());
    return frame;
  }
  Residency Where(const FrameRef& frame) { return store.ResidencyOf(frame).value; }

  FakeSpillSink sink;
  MemoryFrameStoreAccess store{1 << 16, &sink};
};

// Seven bytes, held as two rows of three with one of padding between them and none after the last.
TEST_F(PinnedFrameTest, RowsAreAStrideApartAndTheLastOwesNoPadding) {
  FrameRef padded = Seven();
  padded.width = 3;
  padded.height = 2;
  padded.stride = 4;
  {
    const Result<PinnedFrame> pixels = PinnedFrame::Open(store, padded);
    ASSERT_TRUE(pixels.ok()) << pixels.status.detail;
    EXPECT_EQ(pixels.value.Row(0)[2], 2);
    EXPECT_EQ(pixels.value.Row(1)[0], 4);
    EXPECT_EQ(pixels.value.Row(1)[2], 6);
  }
  padded.stride = 5;
  EXPECT_EQ(PinnedFrame::Open(store, padded).status.code, StatusCode::InvalidArgument);
}

TEST_F(PinnedFrameTest, HoldsOnePinHoweverOftenItIsMovedAndLetsItGoOnce) {
  const FrameRef frame = Seven();
  ASSERT_TRUE(store.Pin(frame).ok());   // Another holder's, which must be left alone.
  {
    Result<PinnedFrame> opened = PinnedFrame::Open(store, frame);
    ASSERT_TRUE(opened.ok());
    PinnedFrame moved(std::move(opened.value));
    EXPECT_EQ(moved.Row(0)[6], 6);
    EXPECT_TRUE(moved.Release().ok());
    EXPECT_TRUE(moved.Release().ok()) << "nothing is held, so there is nothing to refuse";
  }
  EXPECT_EQ(Where(frame), Residency::HeapPinned) << "somebody else's pin went with it";
  EXPECT_TRUE(store.Release(frame).ok());
  EXPECT_EQ(Where(frame), Residency::HeapUnpinned);
}

TEST_F(PinnedFrameTest, ARefusedReleaseIsReportedAndNotAskedForAgain) {
  const FrameRef frame = Seven();
  RecordingFrameStoreAccess reluctant(store);
  {
    Result<PinnedFrame> pixels = PinnedFrame::Open(reluctant, frame);
    ASSERT_TRUE(pixels.ok());
    reluctant.RefuseReleases(true);
    EXPECT_EQ(pixels.value.Release().code, StatusCode::Internal);
    reluctant.RefuseReleases(false);
  }
  // The caller was told of the pin, so it is the caller's.
  EXPECT_EQ(Where(frame), Residency::HeapPinned);
}

// Faulting a frame in costs a read of a file and room in the heap, and leaves it there.
TEST_F(PinnedFrameTest, WhatAHandleSaysOfItselfIsAskedBeforeItsFrameIsRead) {
  const FrameRef frame = Seven();
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  for (void (*tell)(FrameRef&) : {+[](FrameRef& f) { f.format = PixelFormat::EncodedJpeg; },
                                  +[](FrameRef& f) { f.format = PixelFormat::Unknown; },
                                  +[](FrameRef& f) { f.width = 0; },
                                  +[](FrameRef& f) { f.stride = 6; },
                                  +[](FrameRef& f) {
                                    f.format = PixelFormat::I420;
                                    f.stride = 8;
                                  }}) {
    FrameRef lying = frame;
    tell(lying);
    EXPECT_FALSE(PinnedFrame::Open(store, lying).ok());
    EXPECT_EQ(Where(frame), Residency::Spilled);
  }
}

}  // namespace
}  // namespace sphanorama
