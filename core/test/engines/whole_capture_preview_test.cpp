// What a preview of a drawn room shows that the room does not have.
//
// The rooms are photographed as a phone does it: each photo exposed and tinted by itself, darker in its
// corners, from the end of an arm, and placed a degree beside where it was taken. The bounds are what the
// engine does with a little slack.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <ostream>
#include <span>
#include <vector>

#include "engines/composition_engine/nearest_centre_composition_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/photographed_room.h"
#include "support/scene.h"
#include "support/whole_preview.h"
#include "utilities/camera_model.h"

namespace sphanorama {
namespace {

// A phone's frame has about three pixels for each of a preview's along each axis, so a preview that
// reads one of them draws a pattern the room does not have, and keeps all of the sensor's noise.
TEST(WholeCapturePreview, StripesFinerThanItsPixelsAreAveraged) {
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
  // Averaging leaves about 31, which is in the frame itself: its own pixels are 2.75 to a stripe.
  // One sample instead of the average leaves 75.
  EXPECT_LT(contrast, 35.0);

  EXPECT_TRUE(store.Release(preview.value).ok());
}

struct InARoom {
  const char* what;
  test::Scene (*room)();
  test::Handheld how;
  // The most that `Flaws` may say.
  double step, worstStep, uneven, detail;
  double strange = 1;
};
void PrintTo(const InARoom& room, std::ostream* out) {
  *out << room.what;
}

test::Scene OfficeByDay() {
  return test::Daylit(test::SparseOffice());
}
test::Scene RoomByDay() {
  return test::Daylit(test::FurnishedRoom());
}
test::Scene OfficeWithPosts() {
  return test::WithPosts(test::SparseOffice());
}
test::Scene OfficeWithPostsByDay() {
  return test::Daylit(OfficeWithPosts());
}

class WholeCaptureBorders : public ::testing::TestWithParam<InARoom> {};

TEST_P(WholeCaptureBorders, AreNotSeen) {
  // Three eighths of a phone's photo and of the preview that the app draws.
  constexpr int32_t kLongEdge = 480;
  constexpr int32_t kPreviewWidth = 768;
  MemoryFrameStoreAccess store{1 << 28};
  NearestCentreCompositionEngine engine{store};
  const InARoom& in = GetParam();
  const test::Scene scene = in.room();
  const test::PhotographedRoom room = test::PhotographSphere(store, scene, kLongEdge, in.how);
  const Result<FrameRef> preview =
      WholePreview(engine, store, room.solution, room.frames, kPreviewWidth);
  ASSERT_TRUE(preview.ok()) << preview.status.detail;
  const test::Flaws flaws =
      test::Judge(store, preview.value, room, test::TrueLight(scene, kPreviewWidth));
  std::printf(
      "[borders] %s: step %.3f, worst %.3f, uneven %.1f, detail %.2f, strange %.2f%%, "
      "lost %.2f%%\n",
      in.what, flaws.step, flaws.worstStep, flaws.uneven, flaws.detail, 100 * flaws.strange,
      100 * flaws.lost);
  EXPECT_EQ(flaws.seen, 1.0) << "the sphere is closed";
  EXPECT_LT(flaws.step, in.step);
  EXPECT_LT(flaws.worstStep, in.worstStep);
  EXPECT_LT(flaws.uneven, in.uneven);
  // Of plain walls it is the noise that is counted, which a photo of its own contrast has more of.
  EXPECT_GT(flaws.detail, 0.9) << "blurred";
  EXPECT_LT(flaws.detail, in.detail) << "drawn twice";
  EXPECT_LT(flaws.strange, in.strange);
  // The window of a room by day is about one part in a hundred of the picture.
  EXPECT_LT(flaws.lost, 0.001) << "the view out of the window";
}

// A plain wall shows a border best. In a room full of things each pixel at a border is something else, so
// there the figures do not get lower than the fourth line's even for photos that agree.
//
// Each photo as the camera exposed it, up to a hard border, gives steps of 0.10, 0.22, 0.13, 0.46, 0.34,
// 0.28, 0.11 and 0.44 from the second line on.
INSTANTIATE_TEST_SUITE_P(
    Rooms, WholeCaptureBorders,
    ::testing::Values(
        InARoom{"photos that agree", test::SparseOffice, {}, 0.015, 0.055, 0.6, 1.25, 0.0004},
        InARoom{"one photo five times darker",
                test::SparseOffice,
                {.darkPhoto = 14},
                0.016,
                0.06,
                1.0,
                1.25},
        InARoom{"an office, exposed by the phone",
                test::SparseOffice,
                {.automatic = true},
                0.02,
                0.1,
                18,
                1.8},
        InARoom{"a room, exposed by the phone",
                test::FurnishedRoom,
                {.automatic = true},
                0.09,
                0.36,
                4.5,
                1.3},
        InARoom{"an office by day, at arm's length",
                OfficeByDay,
                {.armMetres = 0.2, .automatic = true},
                0.04,
                0.18,
                28,
                1.7},
        InARoom{"an office by day, its shadows lifted here and there",
                OfficeByDay,
                {.armMetres = 0.2, .automatic = true, .shadowsAtWill = true},
                0.055,
                0.3,
                42,
                1.7},
        InARoom{"a room by day, placed a degree out",
                RoomByDay,
                {.misplacedDeg = 1, .automatic = true},
                0.095,
                0.47,
                18,
                1.3},
        InARoom{"near things, at arm's length",
                OfficeWithPosts,
                {.armMetres = 0.2},
                0.1,
                0.42,
                6,
                1.4,
                0.0145},
        InARoom{"near things by day, exposed by the phone",
                OfficeWithPostsByDay,
                {.armMetres = 0.2, .automatic = true},
                0.085,
                0.46,
                29,
                1.6}));

}  // namespace
}  // namespace sphanorama
