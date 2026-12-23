/**
 * What a preview makes of detail finer than its own pixels. A phone's frame has about three pixels
 * for each of a preview's along each axis, so a preview that reads one of them draws a pattern the
 * room does not have, and keeps all of the sensor's noise.
 */
#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <span>
#include <vector>

#include "engines/composition_engine/nearest_centre_composition_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/scene.h"
#include "support/whole_preview.h"
#include "utilities/camera_model.h"

namespace sphanorama {
namespace {

TEST(WholeCapturePreview, StripesFinerThanItsPixels) {
  constexpr int32_t kPreviewWidth = 2048;
  MemoryFrameStoreAccess store{1 << 28};
  NearestCentreCompositionEngine engine{store};
  test::Shot shot;
  shot.noise = 0;
  GlobalSolution solution;
  solution.intrinsics = LensFromFieldOfView(51.9455, 66.0, 960, 1280);
  const Result<FrameRef> frame =
      test::Photograph(store, test::FineStripes(), solution.intrinsics, shot);
  ASSERT_TRUE(frame.ok()) << frame.status.detail;
  solution.frames = {frame.value.id};
  solution.rotations = {shot.orientation};

  const std::vector<FrameRef> frames{frame.value};
  const Result<FrameRef> preview = WholePreview(engine, store, solution, frames, kPreviewWidth);
  ASSERT_TRUE(preview.ok()) << preview.status.detail;
  const Result<std::span<uint8_t>> pixels = store.Pin(preview.value);
  ASSERT_TRUE(pixels.ok()) << pixels.status.detail;

  double sum = 0;
  double squares = 0;
  int seen = 0;
  for (int32_t y = 0; y < preview.value.height; ++y) {
    const uint8_t* row = pixels.value.data() + static_cast<size_t>(y) * preview.value.stride;
    for (int32_t x = 0; x < preview.value.width; ++x) {
      if (row[4 * x + 3] == 0) continue;
      const double out = row[4 * x] - test::kFineStripesMean;
      sum += out;
      squares += out * out;
      ++seen;
    }
  }
  ASSERT_GT(seen, 0);
  const double contrast = std::sqrt(squares / seen);
  std::printf("[preview] stripes finer than its pixels: %.1f levels off their average grey\n",
              contrast);
  EXPECT_NEAR(sum / seen, 0.0, 3.0);
  // Averaging the frame's pixels under each of the preview's leaves about 31, which is in the frame
  // itself: its own pixels are 2.75 to a stripe. One sample instead of the average leaves 75.
  EXPECT_LT(contrast, 35.0);

  EXPECT_TRUE(store.Release(preview.value).ok());
}

}  // namespace
}  // namespace sphanorama
