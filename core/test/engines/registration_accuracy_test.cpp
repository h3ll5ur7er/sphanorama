// How wrong the rotations are. `tools/synth_dataset.py` renders frames and the truth of where each
// looked (ADR 0050), `support/synthetic_dataset` reads them (ADR 0053) and
// `support/rotation_scoring` says how wrong a set of rotations is with the arbitrary world frame
// removed (ADR 0049).
#include <gtest/gtest.h>

#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <vector>

#include "engines/registration_engine/feature_registration_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/match_noise.h"
#include "support/rendered_dataset.h"
#include "support/rotation_scoring.h"
#include "support/solved_ring.h"
#include "support/synthetic_dataset.h"
#include "support/turned_frame.h"
#include "support/wrong_priors.h"
#include "utilities/camera_model.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

namespace fs = std::filesystem;
using test::Rendered;
using test::World;

// Forgets a frame and says so if the store refuses, which is the only sign a leaked pin gives.
void Release(IFrameStoreAccess& store, const FrameRef& frame) {
  const Status status = store.Forget(frame);
  EXPECT_TRUE(status.ok())
      << "the store would not forget a frame: " << status.detail
      << " — a surviving pin is the usual cause, and a handle it never allocated is the other";
}

// Everything the measurement allocated, given back on every path out. It then asks the store
// whether it is empty, which catches a frame nobody asked it to let go of.
class Owned {
 public:
  // True of the outermost holder only.
  enum class Then { kExpectEmpty, kJustGiveBack };

  explicit Owned(MemoryFrameStoreAccess& store, Then then = Then::kExpectEmpty)
      : store_(store), then_(then) {}
  ~Owned() {
    for (const FeatureSet& set : sets) {
      if (set.count == 0) continue;
      Release(store_, set.descriptors);
      Release(store_, set.keypoints);
    }
    for (const FrameRef& frame : frames) Release(store_, frame);
    if (then_ == Then::kJustGiveBack) return;
    const Result<FrameStoreBudget> budget = store_.Budget();
    EXPECT_TRUE(budget.ok()) << budget.status.detail;
    if (budget.ok()) {
      EXPECT_EQ(budget.value.heapUsedBytes, 0)
          << "the measurement ended with " << budget.value.heapUsedBytes
          << " bytes still in the store, so something it allocated was never forgotten";
    }
  }
  Owned(const Owned&) = delete;
  Owned& operator=(const Owned&) = delete;

  std::vector<FrameRef> frames;
  std::vector<FeatureSet> sets;

 private:
  MemoryFrameStoreAccess& store_;
  Then then_;
};

// The absolute rotation from the relative one the engine answers with. `truth.json` is device to
// world, so a direction in frame `a`'s camera reaches `b`'s by `R_ab = conjugate(q_b) * q_a`, and
// so `q_b = q_a * conjugate(R_ab)`. Derived and not tried both ways: keeping whichever scores
// better would certify the convention that this has to check.
Quat Chain(const Quat& previousAbsolute, const Quat& relative) {
  return Normalize(Multiply(previousAbsolute, Conjugate(relative)));
}

class Accuracy : public ::testing::TestWithParam<FeatureDetector> {};

TEST_P(Accuracy, ConsecutiveFramesOfARingRegisterToWithinTheStatedBound) {
  constexpr int kFrames = 12;
  Rendered rendered(kFrames, 640, 480, World::Photograph);
  if (!test::CanMeasure(rendered)) return;

  MemoryFrameStoreAccess store{1 << 28};
  // Before anything is allocated, so it outlives every `ASSERT_*` below and unwinds last.
  Owned owned{store};
  const Result<SyntheticDataset> dataset = LoadSyntheticDataset(store, rendered.path());
  ASSERT_TRUE(dataset.ok()) << dataset.status.detail;
  for (const SyntheticFrame& frame : dataset.value.frames) owned.frames.push_back(frame.frame);
  ASSERT_EQ(dataset.value.frames.size(), static_cast<size_t>(kFrames));

  FeatureRegistrationEngine engine{store, GetParam()};

  std::vector<FeatureSet>& sets = owned.sets;
  for (const SyntheticFrame& frame : dataset.value.frames) {
    const Result<FeatureSet> features = engine.ExtractFeatures(frame.frame);
    ASSERT_TRUE(features.ok()) << features.status.detail;
    sets.push_back(features.value);
  }

  std::vector<Quat> estimated{dataset.value.frames.front().trueRotation};
  std::vector<Quat> truth{dataset.value.frames.front().trueRotation};
  int unregistered = 0;
  for (size_t at = 1; at < sets.size(); ++at) {
    // Three degrees out, about as far as a phone's is. The search is seeded with the prior, so at
    // the truth it would be handed the answer.
    const Quat prior = test::PairPriorThreeDegreesOut(dataset.value.frames[at - 1].trueRotation,
                                                      dataset.value.frames[at].trueRotation);
    const Result<PairwiseResult> pair =
        engine.EstimatePairwise(sets[at - 1], sets[at], prior, Quat{}, dataset.value.lens);
    if (!pair.ok() || !pair.value.accepted) {
      ++unregistered;
      // The truth carried forward flatters the score, so how many steps this was is asserted below.
      estimated.push_back(dataset.value.frames[at].trueRotation);
      truth.push_back(dataset.value.frames[at].trueRotation);
      continue;
    }
    // The matches carried are the inliers counted, each within the engine's 0.35 degrees of where
    // the rotation puts it, so `Refine` refits this pair and not some other set (ADR 0066). The
    // ten-thousandth is for the matches being floats.
    EXPECT_EQ(pair.value.inlierMatches.size(), static_cast<size_t>(pair.value.inliers)) << at;
    for (const PixelMatch& match : pair.value.inlierMatches) {
      const UnprojectedDirection from = Unproject(dataset.value.lens, Pixel{match.ax, match.ay});
      const UnprojectedDirection to = Unproject(dataset.value.lens, Pixel{match.bx, match.by});
      ASSERT_TRUE(from.valid && to.valid) << at;
      const Vec3 landed = Rotate(pair.value.relativeRotation, from.direction);
      const double apart = std::hypot(landed.x - to.direction.x, landed.y - to.direction.y,
                                      landed.z - to.direction.z);
      EXPECT_LE(apart * 180.0 / std::numbers::pi, 0.3501) << at;
    }
    estimated.push_back(Chain(estimated.back(), pair.value.relativeRotation));
    truth.push_back(dataset.value.frames[at].trueRotation);
  }

  const test::RotationScore score = test::ScoreRotations(estimated, truth);
  ASSERT_TRUE(score.valid) << "the scorer could not align the two sets";
  // Otherwise the figures below are one of several answers.
  ASSERT_TRUE(score.alignmentIsUnique)
      << "the gauge alignment is degenerate, so the residual below is one of several answers";

  const int steps = kFrames - 1;
  std::fprintf(
      stderr,
      "[accuracy] detector=%d frames=%d registered=%d/%d median=%.4f deg mean=%.4f max=%.4f\n",
      static_cast<int>(GetParam()), kFrames, steps - unregistered, steps, score.medianDeg,
      score.meanDeg, score.maxDeg);

  // An engine that answered with its prior would fail here: three degrees out, it agrees with no
  // match.
  EXPECT_EQ(steps - unregistered, steps) << "only " << (steps - unregistered) << " of " << steps
                                         << " consecutive pairs produced an accepted rotation";

  // Bounds on this engine, about one and a half times ORB's figures, and not what a panorama needs,
  // which is half a degree.
  //
  // **Where else the table is written:** `docs/06-roadmap.md` publishes it and nothing fails when
  // the two disagree, so a change that moves these figures corrects that table too.
  //
  // Median, mean and worst: ORB 0.0981/0.0946/0.1465, AKAZE 0.0328/0.0418/0.0895, SIFT
  // 0.0228/0.0237/0.0396. One detector moving alone is a change in this engine. All three moving a
  // little is a new OpenCV.
  EXPECT_LT(score.medianDeg, 0.15)
      << "median " << score.medianDeg << " degrees over " << kFrames << " chained frames";

  EXPECT_LT(score.maxDeg, 0.25) << "one frame is " << score.maxDeg
                                << " degrees out, which a median cannot see";
}

// The same ring with its closing pair, solved by `Refine` against priors that are wrong each in its
// own way.
TEST_P(Accuracy, TheRingSolvedWithItsClosingPairIsWithinTheStatedBound) {
  constexpr int kFrames = test::kSolvedRingFrames;
  Rendered rendered(kFrames, test::kSolvedRingWidth, test::kSolvedRingHeight, World::Photograph);
  if (!test::CanMeasure(rendered)) return;

  MemoryFrameStoreAccess store{1 << 28};
  Owned owned{store};
  const Result<SyntheticDataset> dataset = LoadSyntheticDataset(store, rendered.path());
  ASSERT_TRUE(dataset.ok()) << dataset.status.detail;
  for (const SyntheticFrame& frame : dataset.value.frames) owned.frames.push_back(frame.frame);
  ASSERT_EQ(dataset.value.frames.size(), static_cast<size_t>(kFrames));

  FeatureRegistrationEngine engine{store, GetParam()};
  std::vector<FeatureSet>& sets = owned.sets;
  std::vector<Quat> truth;
  for (const SyntheticFrame& frame : dataset.value.frames) {
    const Result<FeatureSet> features = engine.ExtractFeatures(frame.frame);
    ASSERT_TRUE(features.ok()) << features.status.detail;
    sets.push_back(features.value);
    truth.push_back(frame.trueRotation);
  }

  const Result<GlobalSolution> solved =
      test::SolveRingThreeDegreesOut(engine, sets, dataset.value.frames, dataset.value.lens);
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  ASSERT_EQ(solved.value.rotations.size(), truth.size());
  EXPECT_TRUE(solved.value.converged);
  // Fitted although it was handed the true lens: the figures below are the solve of the refitted
  // pairs.
  EXPECT_NE(solved.value.focalScale, 1.0);
  EXPECT_EQ(solved.value.edgesUsed, kFrames) << "not every pair was accepted";

  const test::RotationScore score = test::ScoreRotations(solved.value.rotations, truth);
  ASSERT_TRUE(score.valid && score.alignmentIsUnique);
  std::fprintf(stderr, "[solved] detector=%d edges=%d median=%.4f deg mean=%.4f max=%.4f\n",
               static_cast<int>(GetParam()), solved.value.edgesUsed, score.medianDeg, score.meanDeg,
               score.maxDeg);

  // Facing where the priors agree, which is what they are there to decide.
  EXPECT_LT(test::FacingAwayFromThePriorsDeg(dataset.value.frames, score),
            test::kSolvedRingFacingBoundDeg);

  // Median, mean and worst: ORB 0.0418/0.0627/0.1678, AKAZE 0.0327/0.0344/0.0681, SIFT
  // 0.0109/0.0120/0.0300. ORB's worst frame depends on the view: over this ring and six more at
  // other headings in the hall it runs from 0.084 to 0.168. The median's bound fails a solve that
  // has lost the closing pair, since ORB's is 0.098 without it.
  EXPECT_LT(score.medianDeg, test::kSolvedRingMedianBoundDeg);
  EXPECT_LT(score.maxDeg, test::kSolvedRingMaxBoundDeg);
}

struct TurnedBound {
  double median, max;
};

// The photograph ring with every `step`th frame from `first` taken with the phone turned a quarter,
// which hands those frames back the other way round, each with its truth turned with it (ADR 0082).
// `bounds` has one entry per detector.
void SolveTurnedRing(FeatureDetector detector, size_t first, size_t step, const char* label,
                     const TurnedBound (&bounds)[static_cast<size_t>(FeatureDetector::Count)]) {
  constexpr int kFrames = test::kSolvedRingFrames;
  Rendered rendered(kFrames, test::kSolvedRingWidth, test::kSolvedRingHeight, World::Photograph);
  if (!test::CanMeasure(rendered)) return;

  MemoryFrameStoreAccess store{1 << 28};
  Owned owned{store};
  const Result<SyntheticDataset> dataset = LoadSyntheticDataset(store, rendered.path());
  ASSERT_TRUE(dataset.ok()) << dataset.status.detail;
  for (const SyntheticFrame& frame : dataset.value.frames) owned.frames.push_back(frame.frame);
  ASSERT_EQ(dataset.value.frames.size(), static_cast<size_t>(kFrames));

  std::vector<SyntheticFrame> held = dataset.value.frames;
  for (size_t i = first; i < held.size(); i += step) {
    const Result<FrameRef> turned = test::TurnedClockwise(store, held[i].frame);
    ASSERT_TRUE(turned.ok()) << turned.status.detail;
    owned.frames.push_back(turned.value);
    held[i].frame = turned.value;
    held[i].trueRotation = test::RolledClockwise(held[i].trueRotation);
  }
  ASSERT_EQ(held[first].frame.width, test::kSolvedRingHeight) << "the premise: a frame was turned";

  FeatureRegistrationEngine engine{store, detector};
  std::vector<FeatureSet>& sets = owned.sets;
  std::vector<Quat> truth;
  for (const SyntheticFrame& frame : held) {
    const Result<FeatureSet> features = engine.ExtractFeatures(frame.frame);
    ASSERT_TRUE(features.ok()) << features.status.detail;
    sets.push_back(features.value);
    truth.push_back(frame.trueRotation);
  }

  const Result<GlobalSolution> solved =
      test::SolveRingThreeDegreesOut(engine, sets, held, dataset.value.lens);
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_TRUE(solved.value.converged);
  EXPECT_NE(solved.value.focalScale, 1.0) << "no focal scale was fitted";
  EXPECT_EQ(solved.value.edgesUsed, kFrames) << "not every pair was accepted";

  const test::RotationScore score = test::ScoreRotations(solved.value.rotations, truth);
  ASSERT_TRUE(score.valid && score.alignmentIsUnique);
  std::fprintf(stderr, "[%s] detector=%d edges=%d median=%.4f deg mean=%.4f max=%.4f fx=%+.4f%%\n",
               label, static_cast<int>(detector), solved.value.edgesUsed, score.medianDeg,
               score.meanDeg, score.maxDeg,
               100.0 * (solved.value.intrinsics.fx / dataset.value.lens.fx - 1.0));
  EXPECT_LT(test::FacingAwayFromThePriorsDeg(held, score), test::kSolvedRingFacingBoundDeg);
  const TurnedBound& bound = bounds[static_cast<size_t>(detector)];
  EXPECT_LT(score.medianDeg, bound.median);
  EXPECT_LT(score.maxDeg, bound.max);
}

// Every pair is between frames a quarter turn apart, sharing 28 degrees of the world where the
// unturned ring's share 36. The half pixel between OpenCV's keypoints and the camera model costs
// these pairs most (ADR 0061). Median and worst: ORB 0.1039/0.1749, AKAZE 0.0696/0.0874, SIFT
// 0.0296/0.0512. Bounds at about one and a half times each.
TEST_P(Accuracy, ARingTakenWithThePhoneTurnedEveryOtherFrameSolvesWithinItsBound) {
  constexpr TurnedBound kBounds[] = {{0.16, 0.27}, {0.10, 0.13}, {0.045, 0.08}};
  SolveTurnedRing(GetParam(), 1, 2, "turned", kBounds);
}

// No pair is across a quarter turn, and neighbours share 20 degrees. Median and worst: ORB
// 0.0654/0.1397, AKAZE 0.0562/0.0719, SIFT 0.0372/0.0458. Bounds at about one and a half times
// each, except AKAZE's: they are below its figures in the ring above, which has pairs across a
// quarter turn and is worse for it.
TEST_P(Accuracy, ARingTakenWithThePhoneTurnedThroughoutSolvesWithinItsBound) {
  constexpr TurnedBound kBounds[] = {{0.10, 0.21}, {0.06, 0.08}, {0.055, 0.071}};
  SolveTurnedRing(GetParam(), 0, 1, "turned-all", kBounds);
}

// A focal length out by as much as a phone's guessed field of view can be is fitted from the ring
// (ADR 0066). The same guess goes to `EstimatePairwise` and to `Refine`, as on a phone.
TEST_P(Accuracy, AFocalLengthOutIsFittedFromTheRing) {
  constexpr int kFrames = 12;
  Rendered rendered(kFrames, 640, 480, World::Photograph);
  if (!test::CanMeasure(rendered)) return;

  MemoryFrameStoreAccess store{1 << 28};
  Owned owned{store};
  const Result<SyntheticDataset> dataset = LoadSyntheticDataset(store, rendered.path());
  ASSERT_TRUE(dataset.ok()) << dataset.status.detail;
  for (const SyntheticFrame& frame : dataset.value.frames) owned.frames.push_back(frame.frame);

  FeatureRegistrationEngine engine{store, GetParam()};
  std::vector<FeatureSet>& sets = owned.sets;
  std::vector<Quat> truth;
  for (const SyntheticFrame& frame : dataset.value.frames) {
    const Result<FeatureSet> features = engine.ExtractFeatures(frame.frame);
    ASSERT_TRUE(features.ok()) << features.status.detail;
    sets.push_back(features.value);
    truth.push_back(frame.trueRotation);
  }
  std::vector<FrameRef> handles;
  for (const SyntheticFrame& frame : dataset.value.frames) handles.push_back(frame.frame);
  const std::vector<FramePrior> priors = test::FramePriorsThreeDegreesOut(handles, truth);

  for (const double scale : {0.90, 0.95, 1.05, 1.10}) {
    Intrinsics guess = dataset.value.lens;
    guess.fx *= scale;
    guess.fy *= scale;
    std::vector<PairwiseResult> pairs;
    for (int at = 0; at < kFrames; ++at) {
      const size_t a = static_cast<size_t>(at);
      const size_t b = static_cast<size_t>((at + 1) % kFrames);
      const Result<PairwiseResult> pair = engine.EstimatePairwise(
          sets[a], sets[b], test::PairPriorThreeDegreesOut(truth[a], truth[b]), Quat{}, guess);
      ASSERT_TRUE(pair.ok()) << scale << " pair " << a << "-" << b << ": " << pair.status.detail;
      pairs.push_back(pair.value);
    }
    const Result<GlobalSolution> solved = engine.Refine(pairs, priors, guess);
    ASSERT_TRUE(solved.ok()) << scale << ": " << solved.status.detail;
    const test::RotationScore score = test::ScoreRotations(solved.value.rotations, truth);
    ASSERT_TRUE(score.valid);
    const double fxOut = solved.value.intrinsics.fx / dataset.value.lens.fx - 1.0;
    std::fprintf(stderr,
                 "[focal] detector=%d scale=%.2f fx=%+.4f%% median=%.4f max=%.4f edge=%.4f\n",
                 static_cast<int>(GetParam()), scale, 100.0 * fxOut, score.medianDeg, score.maxDeg,
                 solved.value.medianEdgeErrorDeg);
    EXPECT_NE(solved.value.focalScale, 1.0) << scale;
    // The furthest of the four scales: the focal length out by 0.055% (ORB) and 0.012% (AKAZE and
    // SIFT), medians 0.068, 0.034 and 0.016, worst frames 0.216, 0.069 and 0.033, edge medians
    // 0.043, 0.007 and 0.004. Per detector, because a bound that lets ORB by would let by a wrong
    // fit of the other two.
    struct Bound {
      double focal, median, max, edge;
    };
    constexpr Bound kBounds[] = {{0.0010, 0.12, 0.30, 0.055},   // ORB
                                 {0.0002, 0.05, 0.12, 0.012},   // AKAZE
                                 {0.0002, 0.03, 0.06, 0.008}};  // SIFT
    static_assert(std::size(kBounds) == static_cast<size_t>(FeatureDetector::Count));
    const Bound& bound = kBounds[static_cast<size_t>(GetParam())];
    EXPECT_LT(std::abs(fxOut), bound.focal) << scale;
    EXPECT_LT(score.medianDeg, bound.median) << scale;
    EXPECT_LT(score.maxDeg, bound.max) << scale;
    EXPECT_LT(solved.value.medianEdgeErrorDeg, bound.edge) << scale;

    // With 1.5 px of noise on every match, which is a sharp frame by a phone's standard, the loops
    // close much less well at the least and it is still fitted.
    if (scale != 1.05) continue;
    constexpr double kNoisyFocal[] = {0.004, 0.001, 0.001};
    static_assert(std::size(kNoisyFocal) == static_cast<size_t>(FeatureDetector::Count));
    for (uint32_t seed = 1; seed <= 10; ++seed) {
      const Result<GlobalSolution> noisy =
          engine.Refine(test::WithNoise(pairs, 1.5, seed, dataset.value.lens), priors, guess);
      ASSERT_TRUE(noisy.ok()) << "seed " << seed << ": " << noisy.status.detail;
      EXPECT_NE(noisy.value.focalScale, 1.0) << "seed " << seed;
      EXPECT_LT(std::abs(noisy.value.intrinsics.fx / dataset.value.lens.fx - 1.0),
                kNoisyFocal[static_cast<size_t>(GetParam())])
          << "seed " << seed;
    }
  }
}

INSTANTIATE_TEST_SUITE_P(EveryDetector, Accuracy, ::testing::ValuesIn(kAllFeatureDetectors));

}  // namespace
}  // namespace sphanorama
