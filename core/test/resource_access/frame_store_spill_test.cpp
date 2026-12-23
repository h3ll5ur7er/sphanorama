// What a spill does with the bytes: they leave and come back, what the store does when the sink
// refuses, and what a store with no sink answers. What every store has to agree on is in
// `frame_store_access_contract_test.cpp`.
#include <gtest/gtest.h>

#include <string>

#include <algorithm>
#include <initializer_list>
#include <vector>

#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "resource_access/frame_store_access/stored_photo.h"
#include "support/fake_spill_sink.h"
#if defined(PLATFORM_PORTS)
#include PLATFORM_PORTS
#endif

namespace sphanorama {
namespace {

constexpr int32_t kWidth = 8;
constexpr int32_t kHeight = 8;
constexpr int64_t kFrameBytes = kWidth * kHeight * 4;
// The brightness of each pixel and the colour of every four (ADR 0103).
constexpr int64_t kStoredBytes = kFrameBytes * 3 / 8;

using Bytes = std::vector<uint8_t>;

// A build for one platform runs these over that platform's sink (`bridge/test/browser_ports.h`).
#if defined(PLATFORM_PORTS)
using Sink = platform::SpillSink;
#else
using Sink = FakeSpillSink;
#endif

template <typename AnySink>
class Spilling : public ::testing::Test {
 protected:
  AnySink sink;
  MemoryFrameStoreAccess store{1 << 20, &sink};

  FrameRef Allocate() {
    auto allocated = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
    EXPECT_TRUE(allocated.ok()) << allocated.status.detail;
    return allocated.value;
  }

  static void Write(MemoryFrameStoreAccess& into, const FrameRef& frame, const Bytes& pixels) {
    auto pinned = into.Pin(frame);
    ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
    ASSERT_EQ(pinned.value.size(), pixels.size());
    std::copy(pixels.begin(), pixels.end(), pinned.value.begin());
    ASSERT_TRUE(into.Release(frame).ok());
  }

  static Bytes Read(MemoryFrameStoreAccess& from, const FrameRef& frame) {
    auto pinned = from.Pin(frame);
    EXPECT_TRUE(pinned.ok()) << pinned.status.detail;
    if (!pinned.ok()) return {};
    Bytes pixels(pinned.value.begin(), pinned.value.end());
    EXPECT_TRUE(from.Release(frame).ok());
    return pixels;
  }

  // A plain grey photo, which the disk keeps bit for bit.
  void Fill(const FrameRef& frame, uint8_t value) {
    Bytes grey(static_cast<size_t>(kFrameBytes), value);
    for (size_t alpha = 3; alpha < grey.size(); alpha += 4) grey[alpha] = 255;
    Write(store, frame, grey);
  }

  // Every pixel another colour, up to the brightest and the most colourful, which come back
  // changed.
  static Bytes Colourful() {
    Bytes pixels(static_cast<size_t>(kFrameBytes), 255);
    for (size_t at = 0; at < pixels.size(); at += 4) {
      pixels[at] = static_cast<uint8_t>(at);
      pixels[at + 1] = static_cast<uint8_t>(255 - at * 7);
      pixels[at + 2] = at % 8 == 0 ? 255 : 0;
    }
    return pixels;
  }

  int64_t HeapUsed() {
    auto budget = store.Budget();
    EXPECT_TRUE(budget.ok());
    return budget.value.heapUsedBytes;
  }

  int64_t Spilled() {
    auto budget = store.Budget();
    EXPECT_TRUE(budget.ok());
    return budget.value.spilledBytes;
  }
};

class FrameStoreSpill : public Spilling<Sink> {};

// The worst that `ISpillSink` allows a refused rewrite, which is to lose the frame's earlier copy.
class FrameStoreSpillOverASinkThatLosesCopies : public Spilling<FakeSpillSink> {
 protected:
  void SetUp() override { sink.LoseCopyOnFailedWrite(true); }
};

TEST_F(FrameStoreSpill, SpillingHandsTheBytesToTheSinkRatherThanRelabellingThem) {
  // The bytes arriving somewhere else are the evidence. A spill that only moved a counter would
  // free budget and no memory, and the phone would kill the tab.
  const FrameRef frame = Allocate();
  Fill(frame, 0xA7);

  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  EXPECT_EQ(sink.Writes(), 1);
  ASSERT_TRUE(sink.Holds(frame.id.value));
  EXPECT_EQ(sink.Held(frame.id.value).size(), static_cast<size_t>(kStoredBytes));
  EXPECT_EQ(sink.Held(frame.id.value).front(), 0xA7);
  EXPECT_EQ(HeapUsed(), 0);
}

TEST_F(FrameStoreSpill, FaultingInBringsThePictureBack) {
  // Zeroes here would be a stitch fault nobody could trace back to the store.
  const FrameRef frame = Allocate();
  Fill(frame, 0x3C);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());

  auto pinned = store.Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  EXPECT_EQ(pinned.value.size(), static_cast<size_t>(kFrameBytes));
  for (size_t at = 0; at < pinned.value.size(); ++at) {
    ASSERT_EQ(pinned.value[at], at % 4 == 3 ? 255 : 0x3C) << "byte " << at;
  }
  EXPECT_TRUE(store.Release(frame).ok());
  EXPECT_EQ(HeapUsed(), kFrameBytes);
}

TEST_F(FrameStoreSpill, ASinkThatRefusesTheWriteLeavesTheFrameWhereItWas) {
  // A full disk is ordinary on a phone. A demotion that reported failure and dropped the bytes
  // would lose a captured cell.
  const FrameRef frame = Allocate();
  Fill(frame, 0x5E);
  sink.FailWrites(true);

  EXPECT_EQ(store.Demote(frame, Residency::Spilled).code, StatusCode::StorageQuotaExceeded);
  auto residency = store.ResidencyOf(frame);
  ASSERT_TRUE(residency.ok());
  EXPECT_EQ(residency.value, Residency::HeapUnpinned) << "the frame was demoted anyway";
  EXPECT_EQ(HeapUsed(), kFrameBytes) << "the budget moved for a spill that never happened";

  auto pinned = store.Pin(frame);
  ASSERT_TRUE(pinned.ok());
  ASSERT_EQ(pinned.value.size(), static_cast<size_t>(kFrameBytes))
      << "the bytes were freed before the sink accepted them";
  EXPECT_EQ(pinned.value.front(), 0x5E);
  EXPECT_TRUE(store.Release(frame).ok());
}

// A photo changes once, when it is stored. After that every reader gets the same one, or a build
// would differ from the build before it. Stored a second time it would change again where a colour
// ran into the end of its range, so what was only read is never written.
TEST_F(FrameStoreSpill, AStoredPhotoIsTheSameAtEveryReadFromThenOn) {
  const FrameRef frame = Allocate();
  Write(store, frame, Colourful());
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  const Bytes stored = sink.Held(frame.id.value);
  const Bytes first = Read(store, frame);
  EXPECT_NE(first, Colourful()) << "the premise: storing it cost something";
  Bytes again(stored.size());
  ASSERT_TRUE(PackPhoto(first, kWidth, kHeight, again));
  EXPECT_NE(again, stored) << "the premise: storing it twice would cost something more";

  for (int round = 0; round < 3; ++round) {
    ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
    EXPECT_EQ(Read(store, frame), first) << "put back " << round + 1 << " times";
  }
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  MemoryFrameStoreAccess reloaded{1 << 20, &sink};
  ASSERT_TRUE(reloaded.Adopt(frame).ok());
  EXPECT_EQ(Read(reloaded, frame), first) << "and in the next page";
  EXPECT_EQ(sink.Held(frame.id.value), stored);
  EXPECT_EQ(sink.Writes(), 1);
}

// Refused, it is still what the camera gave, so a later try saves all of it.
TEST_F(FrameStoreSpill, APhotoTheSinkRefusedIsStoredFromWhatTheCameraGave) {
  const FrameRef frame = Allocate();
  Write(store, frame, Colourful());
  sink.FailWrites(true);
  ASSERT_FALSE(store.Demote(frame, Residency::Spilled).ok());
  EXPECT_EQ(Read(store, frame), Colourful());
  sink.FailWrites(false);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  Bytes once(static_cast<size_t>(kStoredBytes));
  ASSERT_TRUE(PackPhoto(Colourful(), kWidth, kHeight, once));
  EXPECT_EQ(sink.Held(frame.id.value), once);
}

// A capture stored before photos were packed is raw and has no hash. It is read, put back and
// deleted as it is, and photos taken after its resume are packed beside it.
TEST_F(FrameStoreSpill, APhotoFromBeforeTheyWerePackedIsReadAsItIs) {
  const Bytes raw = Colourful();
  FrameRef old;
  old.id = FrameId{40};
  old.buffer = BufferId{40};
  old.format = PixelFormat::RGBA8;
  old.width = kWidth;
  old.height = kHeight;
  old.stride = kWidth * 4;
  ASSERT_TRUE(sink.Write(old.id.value, raw, 0).ok());
  const int written = sink.Writes();

  ASSERT_TRUE(store.Adopt(old).ok());
  EXPECT_TRUE(store.Has(old).value);
  EXPECT_EQ(Read(store, old), raw);
  ASSERT_TRUE(store.Demote(old, Residency::Spilled).ok());
  EXPECT_EQ(sink.Writes(), written) << "so it stays bit for bit what it was";
  EXPECT_EQ(sink.Held(old.id.value), raw);

  const FrameRef taken = Allocate();
  Write(store, taken, raw);
  ASSERT_TRUE(store.Demote(taken, Residency::Spilled).ok());
  EXPECT_EQ(sink.Held(taken.id.value).size(), static_cast<size_t>(kStoredBytes));
  EXPECT_EQ(Read(store, old), raw) << "still";
  EXPECT_TRUE(store.Has(taken).value);

  ASSERT_TRUE(store.Forget(old).ok());
  EXPECT_FALSE(sink.Holds(old.id.value));
}

// No camera gives one, and packing would lose what is not a photo: an alpha, or a table of features.
TEST_F(FrameStoreSpill, AFrameThatIsNoOpaquePictureIsStoredBitForBit) {
  const FrameRef clear = Allocate();
  Bytes pixels = Colourful();
  pixels[7] = 254;
  Write(store, clear, pixels);
  ASSERT_TRUE(store.Demote(clear, Residency::Spilled).ok());
  EXPECT_EQ(sink.Held(clear.id.value), pixels);
  EXPECT_EQ(Read(store, clear), pixels);

  const FrameRef table = store.Allocate(32, 5, PixelFormat::Gray8).value;
  const Bytes rows(32 * 5, 255);
  Write(store, table, rows);
  ASSERT_TRUE(store.Demote(table, Residency::Spilled).ok());
  EXPECT_EQ(sink.Held(table.id.value), rows);
  EXPECT_EQ(Read(store, table), rows);
}

// The handle comes out of a document. The store reads its shape and not its row length, because its
// own rows are packed.
TEST_F(FrameStoreSpill, AnAdoptedHandlesRowLengthChangesNothing) {
  const FrameRef frame = store.Allocate(3, 5, PixelFormat::RGBA8).value;
  Bytes red(3 * 5 * 4);
  for (size_t at = 0; at < red.size(); ++at) red[at] = at % 4 == 0 || at % 4 == 3 ? 255 : 0;
  Write(store, frame, red);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  const Bytes read = Read(store, frame);

  FrameRef wide = frame;
  wide.stride = 64;
  MemoryFrameStoreAccess reloaded{1 << 20, &sink};
  ASSERT_TRUE(reloaded.Adopt(wide).ok());
  EXPECT_EQ(Read(reloaded, wide), read);
}

// The sink already holds these bytes. On a sink that gives up the old copy for a rewrite and then
// refuses it, a caller that only read could lose a captured cell to a full disk.
TEST_F(FrameStoreSpill, AFrameReadAndPutBackUnchangedIsNotWrittenAgain) {
  const FrameRef frame = Allocate();
  Fill(frame, 0x3C);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  ASSERT_EQ(sink.Writes(), 1);

  ASSERT_TRUE(store.Pin(frame).ok());
  ASSERT_TRUE(store.Release(frame).ok());
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  EXPECT_EQ(sink.Writes(), 1) << "the sink already held these bytes";
  EXPECT_EQ(HeapUsed(), 0) << "and the budget is given back all the same";
  EXPECT_EQ(store.ResidencyOf(frame).value, Residency::Spilled);

  auto pinned = store.Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  EXPECT_EQ(pinned.value.front(), 0x3C) << "the copy it kept is the one that comes back";
  EXPECT_TRUE(store.Release(frame).ok());
}

// The read that faulted it in vouches for the sink's copy, because the handle it was adopted by has
// no hash. Written again, every frame of a resumed sphere would risk a refusal that loses it.
TEST_F(FrameStoreSpillOverASinkThatLosesCopies, AnAdoptedFrameReadAndPutBackIsNotWrittenAgain) {
  FrameRef frame;
  {
    MemoryFrameStoreAccess earlier{1 << 20, &sink};
    Result<FrameRef> allocated = earlier.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
    ASSERT_TRUE(allocated.ok());
    frame = allocated.value;
    auto pinned = earlier.Pin(frame);
    ASSERT_TRUE(pinned.ok());
    std::fill(pinned.value.begin(), pinned.value.end(), uint8_t{0x21});
    ASSERT_TRUE(earlier.Release(frame).ok());
    ASSERT_TRUE(earlier.Demote(frame, Residency::Spilled).ok());
  }
  sink.FailWrites(true);  // any write now would lose the only copy
  const int written = sink.Writes();
  MemoryFrameStoreAccess resumed{1 << 20, &sink};
  ASSERT_TRUE(resumed.Adopt(frame).ok());
  ASSERT_TRUE(resumed.Pin(frame).ok());
  ASSERT_TRUE(resumed.Release(frame).ok());
  EXPECT_TRUE(resumed.Demote(frame, Residency::Spilled).ok()) << "put back without a write";
  EXPECT_EQ(sink.Writes(), written);
  ASSERT_TRUE(sink.Holds(frame.id.value)) << "and the copy is still there for the next reload";

  MemoryFrameStoreAccess reloaded{1 << 20, &sink};
  ASSERT_TRUE(reloaded.Adopt(frame).ok());
  auto pinned = reloaded.Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  EXPECT_EQ(pinned.value.front(), 0x21);
  EXPECT_TRUE(reloaded.Release(frame).ok());
}

// Bytes that changed on the disk would be a stitch fault nobody could trace, so they are never
// handed over. The photo counts as lost, or every resume would offer it and every build fail on it.
TEST_F(FrameStoreSpill, APhotoWhoseBytesChangedOnTheDiskIsLost) {
  const FrameRef frame = Allocate();
  Fill(frame, 0x3C);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  sink.Damage(frame.id.value);
  EXPECT_TRUE(store.Has(frame).value) << "the premise: only reading it can tell";

  EXPECT_EQ(store.Pin(frame).status.code, StatusCode::Internal);
  EXPECT_FALSE(store.Has(frame).value);
  EXPECT_EQ(HeapUsed(), 0) << "and nothing of it is charged to the heap";

  MemoryFrameStoreAccess reloaded{1 << 20, &sink};
  ASSERT_TRUE(reloaded.Adopt(frame).ok());
  EXPECT_FALSE(reloaded.Has(frame).value) << "so the next resume opens its cell again";
}

// A photo stored before hashes were has none to be compared with, and is as good as it ever was.
TEST_F(FrameStoreSpill, APhotoWithNoStoredHashIsRead) {
  const FrameRef frame = Allocate();
  Fill(frame, 0x3C);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  sink.ForgetHash(frame.id.value);
  EXPECT_TRUE(store.Pin(frame).ok());
  EXPECT_TRUE(store.Release(frame).ok());
}

// The browser's sink keeps the hash as a JavaScript number. One it rounded would call a whole photo damaged.
TEST_F(FrameStoreSpill, TheHashOfAPhotoIsExactAsADouble) {
  const FrameRef frame = Allocate();
  for (int value = 1; value <= 8; ++value) {
    Fill(frame, static_cast<uint8_t>(value));
    ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
    Bytes stored = sink.Held(frame.id.value);
    const uint64_t hash = sink.Read(frame.id.value, stored).value;
    EXPECT_NE(hash, 0u) << "which stands for a photo with none";
    EXPECT_EQ(static_cast<uint64_t>(static_cast<double>(hash)), hash) << "filled with " << value;
  }
}

// A frame written to while it was resident goes back as it is now.
TEST_F(FrameStoreSpill, AFrameChangedWhileResidentIsWrittenAgain) {
  const FrameRef frame = Allocate();
  Fill(frame, 0x3C);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  Fill(frame, 0x4D);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  EXPECT_EQ(sink.Writes(), 2);
  EXPECT_EQ(sink.Held(frame.id.value).front(), 0x4D);
}

// A hash decides whether a write can be skipped, so a change it missed would never reach the sink.
// Five pixels, so that the last bytes are not a whole word of eight.
TEST_F(FrameStoreSpill, AChangeToAnyByteIsWrittenAgain) {
  const FrameRef frame = store.Allocate(5, 1, PixelFormat::RGBA8).value;
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  const auto writtenAfterFlipping = [&](std::initializer_list<size_t> bytes) {
    auto pinned = store.Pin(frame);
    EXPECT_TRUE(pinned.ok());
    for (const size_t byte : bytes) pinned.value[byte] ^= 0x80;
    const std::vector<uint8_t> now(pinned.value.begin(), pinned.value.end());
    EXPECT_TRUE(store.Release(frame).ok());
    EXPECT_TRUE(store.Demote(frame, Residency::Spilled).ok());
    return sink.Held(frame.id.value) == now;
  };
  for (size_t byte = 0; byte < 20; ++byte) EXPECT_TRUE(writtenAfterFlipping({byte})) << byte;
  // The top bits of two words, which a multiply alone never carries anywhere else.
  EXPECT_TRUE(writtenAfterFlipping({7, 15})) << "two changes that cancel out";
}

// Compared with what the sink holds now, and not with the first thing it ever held.
TEST_F(FrameStoreSpill, AFrameChangedAndChangedBackIsWrittenEachTime) {
  const FrameRef frame = Allocate();
  Fill(frame, 0x3C);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  Fill(frame, 0x4D);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  Fill(frame, 0x3C);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  EXPECT_EQ(sink.Writes(), 3);
  EXPECT_EQ(sink.Held(frame.id.value).front(), 0x3C);
}

// A sink that refused a rewrite and kept the old copy still holds something under the frame's name.
TEST_F(FrameStoreSpill, AFrameWhoseRewriteWasRefusedIsStillDroppedWhenForgotten) {
  const FrameRef frame = Allocate();
  Fill(frame, 0x3C);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  Fill(frame, 0x4D);
  sink.FailWrites(true);
  ASSERT_FALSE(store.Demote(frame, Residency::Spilled).ok());
  ASSERT_TRUE(sink.Holds(frame.id.value)) << "the premise: this sink kept the old copy";
  ASSERT_TRUE(store.Forget(frame).ok());
  EXPECT_FALSE(sink.Holds(frame.id.value));
}

// Deleting is how somebody makes room, so it must not need any, even where the sink has written
// nothing but the one photo.
TEST_F(FrameStoreSpill, AFullDiskCanStillBeEmptied) {
  ASSERT_TRUE(store.Open(ProjectId{7}).ok());
  const FrameRef first = Allocate();
  ASSERT_TRUE(store.Demote(first, Residency::Spilled).ok());
  sink.FailWrites(true);
  EXPECT_TRUE(store.Forget(first).ok());
  EXPECT_FALSE(sink.Holds(first.id.value));

  sink.FailWrites(false);
  ASSERT_TRUE(store.Open(ProjectId{8}).ok());
  ASSERT_TRUE(store.Demote(Allocate(), Residency::Spilled).ok());
  sink.FailWrites(true);
  EXPECT_TRUE(store.Remove(ProjectId{8}).ok());
  EXPECT_FALSE(store.HasPhotosOf(ProjectId{8}).value);
}

// A refused rewrite may have taken the old copy with it, so the next put-back writes even where the
// bytes match that copy.
TEST_F(FrameStoreSpillOverASinkThatLosesCopies, AFailedRewriteIsNotTakenForACopyStillThere) {
  const FrameRef frame = Allocate();
  Fill(frame, 0x3C);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  Fill(frame, 0x4D);
  sink.FailWrites(true);
  ASSERT_FALSE(store.Demote(frame, Residency::Spilled).ok());
  ASSERT_FALSE(sink.Holds(frame.id.value)) << "the premise: the failed rewrite lost the copy";
  Fill(frame, 0x3C);  // the bytes the lost copy held, so only the lost copy can tell them apart
  sink.FailWrites(false);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  EXPECT_EQ(sink.Writes(), 2) << "written again, since the copy it would have kept is gone";
  ASSERT_TRUE(sink.Holds(frame.id.value));
  auto pinned = store.Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  EXPECT_EQ(pinned.value.front(), 0x3C);
  EXPECT_TRUE(store.Release(frame).ok());
}

TEST_F(FrameStoreSpill, ASinkThatRefusesTheReadLeavesTheFrameSpilledRatherThanEmpty) {
  // The frame stays spilled, so that the next attempt can succeed.
  const FrameRef frame = Allocate();
  Fill(frame, 0x11);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  sink.FailReads(true);

  EXPECT_FALSE(store.Pin(frame).ok());
  auto residency = store.ResidencyOf(frame);
  ASSERT_TRUE(residency.ok());
  EXPECT_EQ(residency.value, Residency::Spilled);
  EXPECT_EQ(HeapUsed(), 0) << "a failed fault-in charged the heap for bytes it does not hold";

  // The next read succeeds and the frame is intact.
  sink.FailReads(false);
  auto pinned = store.Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  EXPECT_EQ(pinned.value.front(), 0x11);
  EXPECT_TRUE(store.Release(frame).ok());
}

TEST_F(FrameStoreSpill, ForgettingASpilledFrameDropsItFromTheSink) {
  // Only the store knows that this frame is in the sink. Abandoned bursts left there would fill the
  // device's quota.
  const FrameRef frame = Allocate();
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());

  ASSERT_TRUE(store.Forget(frame).ok());
  EXPECT_EQ(sink.Drops(), 1);
  EXPECT_FALSE(sink.Holds(frame.id.value));
}

TEST_F(FrameStoreSpill, AFrameThatCameBackFromTheSinkIsStillDroppedWhenItIsForgotten) {
  // The sink's copy outlives a fault-in, so the store has to remember it. Otherwise every candidate
  // that was spilled, looked at and discarded would stay in the file.
  const FrameRef frame = Allocate();
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  ASSERT_TRUE(store.Pin(frame).ok());
  ASSERT_TRUE(store.Release(frame).ok());
  ASSERT_TRUE(sink.Holds(frame.id.value)) << "the fault-in was not meant to take the copy away";

  ASSERT_TRUE(store.Forget(frame).ok());
  EXPECT_EQ(sink.Drops(), 1);
  EXPECT_FALSE(sink.Holds(frame.id.value));
}

TEST_F(FrameStoreSpill, TheSinkIsNotAskedAboutAFrameThatNeverLeftTheHeap) {
  // A `Drop` for each forgotten frame would turn every discarded burst into a round trip to the
  // file system for bytes that were never written.
  const FrameRef frame = Allocate();
  ASSERT_TRUE(store.Forget(frame).ok());
  EXPECT_EQ(sink.Drops(), 0);
}

TEST_F(FrameStoreSpill, DemotingASpilledFrameBackToTheHeapBringsItsBytesWithIt) {
  // `Demote` takes any tier it can produce, a heap one too. Relabelled without reading the bytes
  // back, the frame would pin to an empty span.
  const FrameRef frame = Allocate();
  Fill(frame, 0x9B);
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());

  ASSERT_TRUE(store.Demote(frame, Residency::HeapUnpinned).ok());
  EXPECT_EQ(HeapUsed(), kFrameBytes);
  auto pinned = store.Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  ASSERT_EQ(pinned.value.size(), static_cast<size_t>(kFrameBytes));
  EXPECT_EQ(pinned.value.front(), 0x9B);
  EXPECT_TRUE(store.Release(frame).ok());
}

TEST_F(FrameStoreSpill, FaultingInStillRespectsTheCeiling) {
  // The sink changes where the bytes are, and not whether there is room for them.
  MemoryFrameStoreAccess tight(kFrameBytes * 2, &sink);
  auto spilled = tight.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(spilled.ok());
  ASSERT_TRUE(tight.Demote(spilled.value, Residency::Spilled).ok());

  std::vector<FrameRef> hogs;
  while (true) {
    auto more = tight.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
    if (!more.ok()) break;
    hogs.push_back(more.value);
  }

  EXPECT_EQ(tight.Pin(spilled.value).status.code, StatusCode::FrameStoreExhausted);
  auto residency = tight.ResidencyOf(spilled.value);
  ASSERT_TRUE(residency.ok());
  EXPECT_EQ(residency.value, Residency::Spilled);
}

TEST_F(FrameStoreSpill, AForgetTheSinkRefusesLeavesTheFrameAccountedFor) {
  // Only the store knows that this frame is in the file. Erasing the entry after a failed `Drop`
  // would strand the bytes, and free budget for room the device does not have.
  const FrameRef frame = Allocate();
  ASSERT_TRUE(store.Demote(frame, Residency::Spilled).ok());
  const int64_t spilledBefore = Spilled();

  sink.FailDrops(true);
  EXPECT_FALSE(store.Forget(frame).ok());

  EXPECT_EQ(Spilled(), spilledBefore) << "the budget stopped accounting for bytes still in the file";
  auto residency = store.ResidencyOf(frame);
  ASSERT_TRUE(residency.ok()) << "the entry was erased despite the refusal";
  EXPECT_EQ(residency.value, Residency::Spilled);

  // It can be forgotten once the sink recovers.
  sink.FailDrops(false);
  EXPECT_TRUE(store.Forget(frame).ok());
  EXPECT_FALSE(sink.Holds(frame.id.value));
}

TEST(FrameStoreWithoutASink, RefusesToSpillRatherThanRelabelling) {
  // A store with nowhere to put a frame refuses. One that moved the frame from the heap total to
  // the spilled total would free budget without freeing a byte, and the phone would kill the tab.
  MemoryFrameStoreAccess store{kFrameBytes * 2};
  auto frame = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(frame.ok());

  const auto before = store.Budget();
  ASSERT_TRUE(before.ok());
  EXPECT_EQ(store.Demote(frame.value, Residency::Spilled).code, StatusCode::Unsupported);

  const auto after = store.Budget();
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value.heapUsedBytes, before.value.heapUsedBytes)
      << "the refusal still moved the budget, which is the bug it exists to prevent";
  EXPECT_EQ(after.value.spilledBytes, 0);

  auto residency = store.ResidencyOf(frame.value);
  ASSERT_TRUE(residency.ok());
  EXPECT_NE(residency.value, Residency::Spilled);
}

TEST(FrameStoreWithoutASink, KeepsACaptureForAsLongAsTheTabLives) {
  // A browser that gives a page no files: a capture is taken, ended and built, and the next page has
  // none of it.
  MemoryFrameStoreAccess store{kFrameBytes * 2};
  ASSERT_TRUE(store.Open(ProjectId{7}).ok());
  auto frame = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(frame.ok());
  EXPECT_TRUE(store.HasPhotosOf(ProjectId{7}).value);
  ASSERT_TRUE(store.Open(ProjectId{7}).ok());
  EXPECT_TRUE(store.Adopt(frame.value).ok());
  EXPECT_TRUE(store.Has(frame.value).value);

  MemoryFrameStoreAccess reloaded{kFrameBytes * 2};
  ASSERT_TRUE(reloaded.Open(ProjectId{7}).ok());
  EXPECT_FALSE(reloaded.HasPhotosOf(ProjectId{7}).value);
  EXPECT_EQ(reloaded.Adopt(frame.value).code, StatusCode::Unsupported);

  ASSERT_TRUE(store.Remove(ProjectId{7}).ok());
  EXPECT_FALSE(store.HasPhotosOf(ProjectId{7}).value);
}

TEST(FrameStoreIdentities, StartWhereTheCompositionRootSays) {
  MemoryFrameStoreAccess store{kFrameBytes * 2, nullptr, 1000};
  EXPECT_EQ(store.Allocate(kWidth, kHeight, PixelFormat::RGBA8).value.id.value, 1000u);
  EXPECT_EQ(store.Allocate(kWidth, kHeight, PixelFormat::RGBA8).value.id.value, 1001u);
}

// ------------------------------------------------------- saying why the store ran out
//
// A full disk and a sphere the phone cannot hold both end in an allocation that does not fit, and
// the remedies are opposite. So the refusal says which it was.

TEST(FrameStoreRefusal, ARefusalSaysWhenTheSinkIsWhyThereIsNoRoom) {
  FakeSpillSink sink;
  MemoryFrameStoreAccess store{kFrameBytes * 2, &sink};
  auto first = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(first.ok());

  sink.FailWrites(true);
  ASSERT_FALSE(store.Demote(first.value, Residency::Spilled).ok());

  auto second = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(second.ok());
  auto third = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_EQ(third.status.code, StatusCode::FrameStoreExhausted);
  // The sink's own words, because they tell a full disk from a device out of room.
  EXPECT_NE(third.status.detail.find("no room to spill this frame"), std::string::npos)
      << "the refusal was: " << third.status.detail;
}

TEST(FrameStoreRefusal, ARefusalThatSaidNothingIsStillARefusal) {
  // `Fail`'s detail is empty by default, so a sink can refuse a write and say nothing. That is
  // still a refusal.
  FakeSpillSink sink;
  MemoryFrameStoreAccess store{kFrameBytes * 2, &sink};
  auto first = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(first.ok());

  sink.FailWrites(true, "");
  ASSERT_FALSE(store.Demote(first.value, Residency::Spilled).ok());

  ASSERT_TRUE(store.Allocate(kWidth, kHeight, PixelFormat::RGBA8).ok());
  auto refused = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_EQ(refused.status.code, StatusCode::FrameStoreExhausted);
  EXPECT_NE(refused.status.detail.find("spill"), std::string::npos)
      << "the refusal was: " << refused.status.detail;
}

TEST(FrameStoreRefusal, ARefusalWithNoRefusedSpillBehindItDoesNotInventOne) {
  // A store that named the sink every time it ran out would say nothing.
  FakeSpillSink sink;
  MemoryFrameStoreAccess store{kFrameBytes, &sink};
  ASSERT_TRUE(store.Allocate(kWidth, kHeight, PixelFormat::RGBA8).ok());

  auto refused = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_EQ(refused.status.code, StatusCode::FrameStoreExhausted);
  EXPECT_EQ(refused.status.detail.find("spill"), std::string::npos)
      << "the refusal was: " << refused.status.detail;
}

// A put-back that wrote nothing says nothing about the sink, so the next refusal still names the
// full disk.
TEST(FrameStoreRefusal, APutBackThatWroteNothingDoesNotClearTheBlame) {
  FakeSpillSink sink;
  MemoryFrameStoreAccess store{kFrameBytes * 2, &sink};
  auto first = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(store.Demote(first.value, Residency::Spilled).ok());
  ASSERT_TRUE(store.Pin(first.value).ok());
  ASSERT_TRUE(store.Release(first.value).ok());
  auto second = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(second.ok());
  sink.FailWrites(true);
  ASSERT_FALSE(store.Demote(second.value, Residency::Spilled).ok());
  ASSERT_TRUE(store.Demote(first.value, Residency::Spilled).ok()) << "unchanged, so no write";

  ASSERT_TRUE(store.Allocate(kWidth, kHeight, PixelFormat::RGBA8).ok());
  auto refused = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_EQ(refused.status.code, StatusCode::FrameStoreExhausted);
  EXPECT_NE(refused.status.detail.find("no room to spill this frame"), std::string::npos)
      << "the refusal was: " << refused.status.detail;
}

TEST(FrameStoreRefusal, ASinkThatStartsWorkingAgainStopsBeingBlamed) {
  // A phone whose quota was freed, or a write error that passed.
  FakeSpillSink sink;
  MemoryFrameStoreAccess store{kFrameBytes * 2, &sink};
  auto first = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(first.ok());
  sink.FailWrites(true);
  ASSERT_FALSE(store.Demote(first.value, Residency::Spilled).ok());

  sink.FailWrites(false);
  ASSERT_TRUE(store.Demote(first.value, Residency::Spilled).ok());

  // That frame really left this time, so there is room to fill again.
  ASSERT_TRUE(store.Allocate(kWidth, kHeight, PixelFormat::RGBA8).ok());
  ASSERT_TRUE(store.Allocate(kWidth, kHeight, PixelFormat::RGBA8).ok());
  auto refused = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_EQ(refused.status.code, StatusCode::FrameStoreExhausted);
  EXPECT_EQ(refused.status.detail.find("spill"), std::string::npos)
      << "the refusal was: " << refused.status.detail;
}

}  // namespace
}  // namespace sphanorama
