// Nobody can write down the right value of a resampled pixel, so these are invariants: a flat frame
// stays flat and the same colour, the shape is kept, what was on the left is still on the left, and
// red comes back red. The one number asserted is the size, which is what the reduction is for.
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "engines/frame_preview_engine/box_frame_preview_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"

namespace sphanorama {
namespace {

class FramePreviewEngine : public ::testing::Test {
 protected:
  MemoryFrameStoreAccess store{1 << 24};
  BoxFramePreviewEngine engine{store};

  /** A frame whose pixel at (x, y) is whatever `paint` says, as {r, g, b}. */
  template <typename Paint>
  FrameRef Frame(int32_t width, int32_t height, PixelFormat format, Paint paint) {
    auto allocated = store.Allocate(width, height, format);
    EXPECT_TRUE(allocated.ok()) << allocated.status.detail;
    auto pinned = store.Pin(allocated.value);
    EXPECT_TRUE(pinned.ok()) << pinned.status.detail;
    const int32_t channels = format == PixelFormat::Gray8 ? 1 : 4;
    for (int32_t y = 0; y < height; ++y) {
      for (int32_t x = 0; x < width; ++x) {
        const auto rgb = paint(x, y);
        const size_t at = (static_cast<size_t>(y) * static_cast<size_t>(width) +
                           static_cast<size_t>(x)) * static_cast<size_t>(channels);
        if (format == PixelFormat::Gray8) {
          pinned.value[at] = rgb[0];
        } else if (format == PixelFormat::BGRA8) {
          pinned.value[at] = rgb[2];
          pinned.value[at + 1] = rgb[1];
          pinned.value[at + 2] = rgb[0];
          pinned.value[at + 3] = 255;
        } else {
          pinned.value[at] = rgb[0];
          pinned.value[at + 1] = rgb[1];
          pinned.value[at + 2] = rgb[2];
          pinned.value[at + 3] = 255;
        }
      }
    }
    EXPECT_TRUE(store.Release(allocated.value).ok());
    return allocated.value;
  }

  using Rgb = std::array<uint8_t, 3>;

  FrameRef Flat(int32_t width, int32_t height, Rgb colour,
                PixelFormat format = PixelFormat::RGBA8) {
    return Frame(width, height, format, [colour](int32_t, int32_t) { return colour; });
  }

  /** Dark on the left half, bright on the right. Structure a reduction has to keep. */
  FrameRef SplitLeftRight(int32_t width, int32_t height) {
    return Frame(width, height, PixelFormat::RGBA8, [width](int32_t x, int32_t) -> Rgb {
      const uint8_t value = x < width / 2 ? 0 : 255;
      return {value, value, value};
    });
  }

  static Rgb PixelAt(const FramePreview& preview, int32_t x, int32_t y) {
    const size_t at = (static_cast<size_t>(y) * static_cast<size_t>(preview.width) +
                       static_cast<size_t>(x)) * 4;
    return {preview.pixels[at], preview.pixels[at + 1], preview.pixels[at + 2]};
  }
};

TEST_F(FramePreviewEngine, ReducesToTheLongEdgeAskedFor) {
  // A tenth each way: 48 KB against the frame's 4.9 MB.
  const FrameRef frame = Flat(1280, 960, {10, 20, 30});

  auto reduced = engine.Reduce(frame, 128);
  ASSERT_TRUE(reduced.ok()) << reduced.status.detail;
  EXPECT_EQ(reduced.value.width, 128);
  EXPECT_EQ(reduced.value.height, 96);
  EXPECT_EQ(reduced.value.format, PixelFormat::RGBA8);
  EXPECT_EQ(reduced.value.frame.value, frame.id.value);
  // Tightly packed RGBA, which is what an `ImageData` takes.
  EXPECT_EQ(reduced.value.pixels.size(), static_cast<size_t>(128 * 96 * 4));
}

TEST_F(FramePreviewEngine, KeepsTheShapeItWasGiven) {
  const FrameRef portrait = Flat(480, 640, {128, 128, 128});

  auto reduced = engine.Reduce(portrait, 64);
  ASSERT_TRUE(reduced.ok()) << reduced.status.detail;
  EXPECT_LE(std::max(reduced.value.width, reduced.value.height), 64);
  const double source = 480.0 / 640.0;
  const double result = static_cast<double>(reduced.value.width) /
                        static_cast<double>(reduced.value.height);
  EXPECT_NEAR(result, source, 0.02);
}

TEST_F(FramePreviewEngine, AFrameAlreadyInsideTheBoundComesBackAtItsOwnSize) {
  // Enlarging would claim detail the capture never had.
  const FrameRef small = Flat(32, 24, {200, 100, 50});

  auto reduced = engine.Reduce(small, 128);
  ASSERT_TRUE(reduced.ok()) << reduced.status.detail;
  EXPECT_EQ(reduced.value.width, 32);
  EXPECT_EQ(reduced.value.height, 24);
  const Rgb pixel = PixelAt(reduced.value, 5, 5);
  EXPECT_EQ(pixel[0], 200);
  EXPECT_EQ(pixel[1], 100);
  EXPECT_EQ(pixel[2], 50);
}

TEST_F(FramePreviewEngine, AFlatFrameReducesToTheSameFlatColour) {
  // The mean of a constant is that constant. A reduction that returned zeros, swapped a channel or
  // read past a row fails here.
  const FrameRef flat = Flat(640, 480, {30, 90, 210});

  auto reduced = engine.Reduce(flat, 64);
  ASSERT_TRUE(reduced.ok()) << reduced.status.detail;
  for (int32_t y = 0; y < reduced.value.height; ++y) {
    for (int32_t x = 0; x < reduced.value.width; ++x) {
      const Rgb pixel = PixelAt(reduced.value, x, y);
      ASSERT_EQ(pixel[0], 30) << "at " << x << "," << y;
      ASSERT_EQ(pixel[1], 90) << "at " << x << "," << y;
      ASSERT_EQ(pixel[2], 210) << "at " << x << "," << y;
    }
  }
  // A preview with no alpha is invisible, and every other assertion here would still pass.
  EXPECT_EQ(reduced.value.pixels[3], 255);
}

TEST_F(FramePreviewEngine, StructureSurvivesTheReduction) {
  // A reduction that sampled the wrong rows or transposed the image would move it.
  const FrameRef split = SplitLeftRight(640, 480);

  auto reduced = engine.Reduce(split, 64);
  ASSERT_TRUE(reduced.ok()) << reduced.status.detail;
  const int32_t middle = reduced.value.height / 2;
  EXPECT_LT(PixelAt(reduced.value, 2, middle)[0], 32);
  EXPECT_GT(PixelAt(reduced.value, reduced.value.width - 3, middle)[0], 223);
}

TEST_F(FramePreviewEngine, ABgraFrameComesBackWithItsChannelsInOrder) {
  // A swap of red and blue does not show in a grey frame.
  const FrameRef bgra = Flat(64, 64, {240, 10, 5}, PixelFormat::BGRA8);

  auto reduced = engine.Reduce(bgra, 32);
  ASSERT_TRUE(reduced.ok()) << reduced.status.detail;
  const Rgb pixel = PixelAt(reduced.value, 4, 4);
  EXPECT_EQ(pixel[0], 240);
  EXPECT_EQ(pixel[1], 10);
  EXPECT_EQ(pixel[2], 5);
}

TEST_F(FramePreviewEngine, AGreyFrameComesBackGrey) {
  // Read as the red channel alone, a grey frame would come back crimson.
  const FrameRef grey = Flat(64, 64, {180, 180, 180}, PixelFormat::Gray8);

  auto reduced = engine.Reduce(grey, 32);
  ASSERT_TRUE(reduced.ok()) << reduced.status.detail;
  const Rgb pixel = PixelAt(reduced.value, 4, 4);
  EXPECT_EQ(pixel[0], 180);
  EXPECT_EQ(pixel[1], 180);
  EXPECT_EQ(pixel[2], 180);
}

TEST_F(FramePreviewEngine, ALongEdgeOverTheCapIsRefused) {
  // The cap is the budget (ADR 0038). A preview smaller than asked for would pass for the frame.
  const FrameRef frame = Flat(1280, 960, {128, 128, 128});

  auto reduced = engine.Reduce(frame, kFramePreviewMaxEdge + 1);
  EXPECT_EQ(reduced.status.code, StatusCode::InvalidArgument);
}

TEST_F(FramePreviewEngine, ALongEdgeOfNothingIsRefused) {
  const FrameRef frame = Flat(1280, 960, {128, 128, 128});

  EXPECT_EQ(engine.Reduce(frame, 0).status.code, StatusCode::InvalidArgument);
  EXPECT_EQ(engine.Reduce(frame, -8).status.code, StatusCode::InvalidArgument);
}

TEST_F(FramePreviewEngine, AFormatWithNoReadablePixelsSaysSoRatherThanGuessing) {
  // This engine has no decoder. The bytes of a JPEG read as pixels would be a preview of nothing.
  FrameRef encoded = Flat(64, 64, {128, 128, 128});
  encoded.format = PixelFormat::EncodedJpeg;

  EXPECT_EQ(engine.Reduce(encoded, 32).status.code, StatusCode::Unsupported);
}

TEST_F(FramePreviewEngine, AFrameThinnerThanOneBlockIsNotReadPastItsEdge) {
  // The block is sized from the longest edge, so a wide, short frame gets a block taller than
  // itself. A flat frame reduces to its own colour, so anything read from beyond the last row
  // shows, and the sanitizer build fails outright.
  const Rgb colour{200, 100, 50};
  for (const auto& shape : {std::pair<int32_t, int32_t>{64, 1}, {1, 64}, {96, 3}, {3, 96}}) {
    const FrameRef frame = Flat(shape.first, shape.second, colour);
    auto preview = engine.Reduce(frame, 8);
    ASSERT_TRUE(preview.ok()) << shape.first << "x" << shape.second << ": "
                              << preview.status.detail;
    ASSERT_FALSE(preview.value.pixels.empty());
    for (size_t at = 0; at + 3 < preview.value.pixels.size(); at += 4) {
      EXPECT_EQ(preview.value.pixels[at], colour[0]) << shape.first << "x" << shape.second;
      EXPECT_EQ(preview.value.pixels[at + 1], colour[1]) << shape.first << "x" << shape.second;
      EXPECT_EQ(preview.value.pixels[at + 2], colour[2]) << shape.first << "x" << shape.second;
    }
  }
}

}  // namespace
}  // namespace sphanorama
