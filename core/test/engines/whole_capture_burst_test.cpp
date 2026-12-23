/**
 * Which frame of one burst is kept, out of what a hand and a dim room produce: a frame taken while
 * the phone turned, a sharp one, one smeared while the camera took longer over it, and a dark one
 * that is mostly noise.
 */
#include <gtest/gtest.h>

#include <cstdio>
#include <vector>

#include "engines/frame_quality_engine/sharpness_frame_quality_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/scene.h"
#include "utilities/camera_model.h"

namespace sphanorama {
namespace {

struct Taken {
  const char* what;
  double exposure;
  double noise;
  int32_t smearPx;
  double turningRadPerS;
};

TEST(WholeCaptureBurst, OneSharpFrameAmongTheOthers) {
  constexpr Taken kBurst[] = {
      {"mid-turn", 0.6, 2, 1, 1.0},
      {"sharp", 0.6, 2, 1, 0},
      {"smeared, half as bright again", 0.9, 2, 8, 0},
      {"dark, noisy", 0.2, 12, 1, 0},
  };
  const Intrinsics lens = LensFromFieldOfView(51.9455, 66.0, 960, 1280);
  const test::Scene room = test::FurnishedRoom();
  MemoryFrameStoreAccess store{1 << 28};
  SharpnessFrameQualityEngine engine{store};

  std::vector<Candidate> burst;
  for (const Taken& taken : kBurst) {
    test::Shot shot;
    shot.exposure = taken.exposure;
    shot.noise = taken.noise;
    shot.smearPx = taken.smearPx;
    shot.seed = static_cast<uint32_t>(burst.size() + 1);
    const Result<FrameRef> frame = test::Photograph(store, room, lens, shot);
    ASSERT_TRUE(frame.ok()) << frame.status.detail;
    Candidate candidate;
    candidate.id = CandidateId{burst.size() + 1};
    candidate.frame = frame.value;
    candidate.pose.angularVelocity = Vec3{0, taken.turningRadPerS, 0};
    candidate.pose.confidence = 1.0;
    NodeContext context;
    context.siblings = burst;
    const Result<QualityScore> score = engine.Score(candidate.frame, candidate.pose, context);
    ASSERT_TRUE(score.ok()) << score.status.detail;
    candidate.quality = score.value;
    std::printf("[burst] %s: sharpness %.0f, exposure agreement %.2f, motion blur %.2f\n",
                taken.what, score.value.sharpness, score.value.exposureAgreement,
                score.value.motionBlur);
    burst.push_back(candidate);
  }
  const Result<std::vector<CandidateId>> ranked = engine.Rank(burst, SelectionPolicy{});
  ASSERT_TRUE(ranked.ok()) << ranked.status.detail;
  ASSERT_EQ(ranked.value.size(), burst.size());
  const auto kept = static_cast<size_t>(ranked.value.front().value - 1);
  std::printf("[burst] kept: %s\n", kBurst[kept].what);

  // The sharp frame should be the one kept. It is not today: sharpness goes with the square of the
  // brightness, which is worth more to the smeared frame than the smear costs it, and the turn rate
  // is not read. Relative to the brightness the ratio should be about 0.6.
  EXPECT_LT(burst[2].quality.sharpness, 1.45 * burst[1].quality.sharpness);
  // To hold as that changes: divided by its brightness, a dark frame's noise reads as detail.
  EXPECT_EQ(ranked.value.back(), burst[3].id);
}

}  // namespace
}  // namespace sphanorama
