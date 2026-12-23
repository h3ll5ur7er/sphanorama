/**
 * **How wrong are the rotations?** This is the measurement Phase 2 exits on.
 *
 * The three pieces it joins were built separately and on purpose: `tools/synth_dataset.py` renders
 * frames and the truth of where the camera looked (ADR 0050), `support/synthetic_dataset` reads
 * them into a frame store (ADR 0053), and `support/rotation_scoring` says how wrong a set of
 * estimated rotations is once the arbitrary world frame is removed (ADR 0049). What was missing was
 * something that put a registration between them.
 *
 * **The dataset is generated here rather than committed**, which is the third option ADR 0053's
 * Rejected section did not weigh. The committed `synthetic-ring-4` is a *format* fixture — four
 * 48x36 frames, enough to pin the file format and far too small to measure a detector on. A
 * measurement dataset is a different thing and ADR 0053 says it must not be committed, so this
 * renders one into a temporary directory and skips when the generator is not available. A skipped
 * check is worse than a passing one and much better than a broken build on a machine without `uv`.
 */
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>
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

/**
 * Forgets a frame and says so if the store refuses, which is the only signal a leaked pin gives.
 *
 * `Forget` fails while a frame is still pinned, so a discarded status is a leak nothing reports: a
 * sabotaged `~BorrowedFrame` leaking four pins a pair left this suite green with every number
 * identical to the digit, while the engine's own suite went red in twenty-one places. The pattern is
 * `ForgetOutputs`' in `registration_engine_test.cpp`; this file was the one that had not adopted
 * it.
 */
void Release(IFrameStoreAccess& store, const FrameRef& frame) {
  const Status status = store.Forget(frame);
  // The store's own sentence, not a guess at which refusal this was. The first version named a
  // surviving pin, which is the refusal this exists to catch and not the only one it can get: a
  // zero-count `FeatureSet` carries default `FrameRef`s that were never allocated, and forgetting
  // one answers `NotFound` — a message blaming a pin sends the reader looking for the wrong bug.
  EXPECT_TRUE(status.ok())
      << "the store would not forget a frame: " << status.detail
      << " — a surviving pin is the usual cause, and a handle it never allocated is the other";
}

/**
 * Everything the measurement allocated, given back on every path out — a failed assertion included.
 *
 * It then asks the store whether it is empty, which `Release` cannot: that catches a frame that
 * will not go, and not one nobody asked it to let go of.
 */
class Owned {
 public:
  /** Whether this one also asserts the store ended empty — true for the outermost holder only. */
  enum class Then { kExpectEmpty, kJustGiveBack };

  explicit Owned(MemoryFrameStoreAccess& store, Then then = Then::kExpectEmpty)
      : store_(store), then_(then) {}
  ~Owned() {
    for (const FeatureSet& set : sets) {
      // **A count of zero allocated nothing**, which `IRegistrationEngine::ExtractFeatures` states
      // and `ForgetOutputs` in `registration_engine_test.cpp` already guards. Such a set carries default
      // `FrameRef`s, and `MemoryFrameStoreAccess` numbers frames from 1, so forgetting one answers
      // `NotFound` — two spurious failures about a store that is correctly empty. Not reachable
      // from these two tests today; reachable in this repository, which is enough.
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

/**
 * The relative rotation this engine answers with, turned into the absolute one the scorer wants.
 *
 * `truth.json` records device -> world per frame, so a direction in the world reaches frame `i`'s
 * camera space as `conjugate(q_i) * w`. Two frames therefore relate by
 * `bearing_b = conjugate(q_b) * q_a * bearing_a`, which is what `EstimatePairwise` measures — so
 * `R_ab = conjugate(q_b) * q_a` and `q_b = q_a * conjugate(R_ab)`.
 *
 * Derived rather than discovered by trying both: an inverted convention scores as a large error on
 * every frame, and "try the other one and keep whichever scores better" is how a harness ends up
 * certifying the convention it was supposed to check.
 *
 * The prior below is built with the same convention, so inverting both puts it 60 degrees from the
 * truth at twelve frames, past the engine's prior bound, and every step refuses. Inverting one of the
 * two leaves 60 degrees of error a step.
 */
Quat Chain(const Quat& previousAbsolute, const Quat& relative) {
  return Normalize(Multiply(previousAbsolute, Conjugate(relative)));
}

class Accuracy : public ::testing::TestWithParam<FeatureDetector> {};

TEST_P(Accuracy, ConsecutiveFramesOfARingRegisterToWithinTheStatedBound) {
  constexpr int kFrames = 12;
  Rendered rendered(kFrames, 640, 480, World::Photograph);
  if (!test::CanMeasure(rendered)) return;

  MemoryFrameStoreAccess store{1 << 28};
  // Declared before anything is allocated, so it outlives every `ASSERT_*` below and unwinds last.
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

  // Anchored at the first frame's truth, so the chain measures the *rotations between* frames and
  // not the arbitrary choice of where to start. The gauge removal in `ScoreRotations` would absorb a
  // different anchor anyway; starting from truth keeps the two independent.
  std::vector<Quat> estimated{dataset.value.frames.front().trueRotation};
  std::vector<Quat> truth{dataset.value.frames.front().trueRotation};
  int unregistered = 0;
  for (size_t at = 1; at < sets.size(); ++at) {
    // **The prior is perturbed, and that is the difference between a measurement and a mirror.**
    // The first version passed the exact truth of the step — and `FitRotation` seeds its search with
    // the prior, so the answer was already correct before a single pixel was read. A reviewer gutted
    // the estimator to `return the prior` and all three detectors passed with `median = 0.0000`,
    // scoring *better* than the real implementation; in 31 of 33 steps RANSAC never beat the prior's
    // inlier count. The numbers that came out of that arrangement were published in the roadmap and
    // were an artefact.
    //
    // Three degrees, about an axis that is not the one the ring turns about, so the perturbation
    // cannot be absorbed by the very rotation being estimated. That is the order a fused phone
    // orientation is out by when it is working, so a registration that cannot beat it is not worth
    // having — and one that can is being measured on the pixels, which is the point.
    const Quat prior = test::PairPriorThreeDegreesOut(dataset.value.frames[at - 1].trueRotation,
                                                      dataset.value.frames[at].trueRotation);
    const Result<PairwiseResult> pair =
        engine.EstimatePairwise(sets[at - 1], sets[at], prior, dataset.value.lens);
    if (!pair.ok() || !pair.value.accepted) {
      ++unregistered;
      // **A step with no accepted answer carries truth forward, and that flatters the score** — a
      // detector that declined every step would chain pure truth and read as perfect. Which is why
      // the count below is a conjunct of this test and not a line in its output: the accuracy number
      // means nothing without the share of the ring it was computed over.
      estimated.push_back(dataset.value.frames[at].trueRotation);
      truth.push_back(dataset.value.frames[at].trueRotation);
      continue;
    }
    // The matches carried are the inliers counted, each within the engine's inlier gate of where the
    // returned rotation puts it — so a `Refine` refitting from them refits this pair and not some
    // other set (ADR 0066). The ten-thousandth covers the matches being floats.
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
  // **A precondition, not a check on the estimator — and it cannot fail on this dataset.** `maxDeg`
  // and `medianDeg` are residuals measured after a common rotation is divided out, so if that
  // rotation were not unique they would describe an arbitrary choice among several. On a twelve
  // frame ring the eigen-gap is nowhere near degenerate and this is always true; a reviewer
  // measured the relative gap at 1e-12 from the threshold and was right to say the assertion is
  // decoration today.
  //
  // Kept anyway, and labelled, for the same reason as `ASSERT_TRUE(score.valid)` above it: the
  // degenerate case is reachable in life — `rotation_scoring.h` names two frames exactly a half
  // turn apart — so someone changing `kFrames` or the ring geometry into that shape should get a
  // failure here rather than numbers below that have quietly stopped meaning anything. An assertion
  // that guards a precondition is allowed not to fire; what it must not do is read as evidence
  // about the thing under test, which is why this comment says which it is.
  ASSERT_TRUE(score.alignmentIsUnique)
      << "the gauge alignment is degenerate, so the residual below is one of several answers";

  const int steps = kFrames - 1;
  std::fprintf(
      stderr,
      "[accuracy] detector=%d frames=%d registered=%d/%d median=%.4f deg mean=%.4f max=%.4f\n",
      static_cast<int>(GetParam()), kFrames, steps - unregistered, steps, score.medianDeg,
      score.meanDeg, score.maxDeg);

  // **The anti-echo floor is gone, and the reason is worth keeping.** A `medianDeg < 3.0` assertion
  // stood here, defended on the grounds that it is tied to the three-degree perturbation while the
  // accuracy bound is tied to the detectors. That was arguable at a 0.5 bound and is not at 0.2: it
  // is strictly subsumed, so it can never be the assertion that fails, and a test that credits it
  // with catching the prior echo is miscrediting it. What actually catches an echo is the
  // perturbation itself — a returned prior wins no inliers at three degrees, so the chain refuses
  // and the registered-pairs conjunct below fails. Verified by sabotage rather than argued.

  // **Every pair, not most of them — which is what makes `World::Photograph` load-bearing.** This
  // asked for more than half until a reviewer set the world to `Checkerboard` and watched all three
  // detectors stay green on the pre-branch numbers: the bounds below were calibrated in the harder
  // world, so the easier one cannot fail them and the world the measurement is taken in was a
  // comment. The checkerboard leaves ORB at 8 of 11 and the hangar gives 11 of 11 to all three, so
  // an equality here fails loudly if `--panorama` ever stops arriving.
  //
  // **It rests on ORB, and on one thing outside this file.** Every other assertion here passes in
  // both worlds for all three detectors, so this conjunct on this one parameter is the whole of the
  // discrimination — and the checkerboard is a world this suite never renders, so a better matcher
  // that registered all eleven there would take it away silently. What holds the rest of the chain
  // is that `CanMeasure` fails rather than skips when the panorama is not in the tree.
  EXPECT_EQ(steps - unregistered, steps)
      << "only " << (steps - unregistered) << " of " << steps
      << " consecutive pairs produced an accepted rotation";

  // **0.5 degrees, and it is a bound rather than a target.** An earlier version of this comment
  // published per-detector medians here and in the roadmap; those came from the arrangement that
  // handed the estimator the exact truth as its prior, so they measured the prior. Under a
  // perturbed prior the medians are in the same neighbourhood but they are now a measurement, and
  // the bound is deliberately several times looser than any of them — per the skill's advice that a
  // bound which exists beats a precise one that does not. It is still far tighter than the
  // 175-to-179-degree aliases this dataset produced before the prior was bounded.
  // **A regression bound, not the phase threshold** — and the distinction is what a reviewer had to
  // point out. `docs/06-roadmap.md` states 0.5 degrees as what Phase 2 exits on: a claim about what
  // a panorama needs. This test's job is different and narrower — to notice when the estimator gets
  // worse — and a bound set generously enough to be a product statement is far too loose for that.
  //
  // Measured in the hangar: the medians run 0.024 to 0.101 and the worst single frame is 0.1551,
  // ORB's. Four places, because this sentence is a claim about a bound: rounding a measurement is
  // fine, and rounding it inside a claim that something does not exceed it is how a sentence here
  // came to be false by a ten thousandth.
  // Deleting the entire inlier refit — the step that makes the answer better than the three points
  // that found it — takes ORB to median 0.2108 and max 0.6477 and fails both bounds, while AKAZE
  // lands at 0.1826/0.2989 and SIFT at 0.0535/0.1147 and both pass. So the bounds are roughly twice
  // the measurement rather than five times it: tight enough that losing a whole stage of the fit is
  // caught, loose enough not to fail on the next OpenCV bump, which is the only thing that should
  // move these numbers at all (the dataset, the seed and the detectors are pinned).
  //
  // **Where else the table is written.** `docs/06-roadmap.md` publishes it, and nothing fails when
  // the two disagree, so a change that moves these figures corrects that table in the same commit.
  // `Bearing`'s comment in `feature_registration_engine.cpp` has the medians too, beside what they
  // would be with the half pixel corrected (ADR 0061).
  //
  // Today's run, for comparison: ORB 0.1009/0.1091/0.1551, AKAZE 0.0612/0.0673/0.1330, SIFT
  // 0.0239/0.0250/0.0435, eleven of eleven each.
  //
  // **Caught by one instantiation of three, and which one depends on the world** — it was AKAZE in
  // the checkerboard and it is ORB here. That is the argument for keeping all three: any single
  // parameter is a weaker test than a green run makes it look. The thinnest margin that survives the
  // sabotage is AKAZE's median, 0.2 - 0.1826 = 0.0174.
  EXPECT_LT(score.medianDeg, 0.2)
      << "median " << score.medianDeg << " degrees over " << kFrames << " chained frames";

  // **The worst frame, which a median cannot see.** A chain wrong by a degree on every answered
  // step scores a passing median once the gauge is removed and the refused steps re-anchor it to
  // truth; this is what catches that. Four tenths is 2.58 times the worst single frame any detector
  // produces here (0.1551, ORB's) — the same four-place figure the bound above claims, because two
  // spellings of one quantity is what made a sentence here false by a ten thousandth.
  //
  // **What it no longer catches, said out loud because the change that did this is ADR 0059's.**
  // This bound was written when deleting `withinBound` — the half-turn defence — left AKAZE at
  // `max 178.8014` with only the median asserted. In the hangar, deleting `withinBound` at both its
  // sites changes nothing at all: all three detectors return the same numbers to the digit and the
  // suite is green, because the alias it excludes was the checkerboard's half-turn symmetry and a
  // room has none. The defence is still tested — `ThePriorBoundsTheSearchAndTheAnswerStaysInsideIt`
  // fails on all three detectors with the bound gone, and is the only test that does — but it is
  // tested there and not here, which is the better arrangement and is not where a reader of this
  // bound would look.
  //
  // The maintainer was asked whether to loosen these bounds and said to keep the tight margin. What
  // that costs, stated so nobody rediscovers it: when an OpenCV bump moves them, the failure will
  // look like a regression in the estimator and will not be one. Read the printed
  // `median/mean/max` line for all three detectors first — two of three moving by a similar small
  // amount is the library, one moving alone is a real change. A future detector whose honest
  // maximum is above 0.3 does not fit under this bound at all, and the answer then is a per-detector
  // bound rather than one loose enough for the worst of them.
  EXPECT_LT(score.maxDeg, 0.4)
      << "one frame is " << score.maxDeg << " degrees out, which a median cannot see";

}

/**
 * The same ring solved through `Refine`, closing pair included, against priors that are wrong.
 *
 * The test above chains eleven pairs and throws the twelfth away; this one hands all twelve to
 * `Refine` with a prior for every frame, each three degrees out about an axis of its own — the
 * order a working phone is out by, and independent per frame, so the priors cannot agree on a
 * wrong shape. The pairs are estimated exactly as above.
 *
 * **What the closing pair is worth here is the number**, because unlike the solver's own fixture
 * the per-pair errors are independent rather than one drift a closure removes exactly.
 */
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
  // Fitted even handed the rendered lens: the figures below are the refitted pairs' solve.
  EXPECT_NE(solved.value.focalScale, 1.0);
  EXPECT_EQ(solved.value.edgesUsed, kFrames) << "not every pair was accepted";

  const test::RotationScore score = test::ScoreRotations(solved.value.rotations, truth);
  ASSERT_TRUE(score.valid && score.alignmentIsUnique);
  // `[solved]` rather than `[accuracy]`: the gate counts `[accuracy]` lines against the chained
  // test's instantiations to prove the measurement ran.
  std::fprintf(stderr, "[solved] detector=%d edges=%d median=%.4f deg mean=%.4f max=%.4f\n",
               static_cast<int>(GetParam()), solved.value.edgesUsed, score.medianDeg,
               score.meanDeg, score.maxDeg);

  // **Facing where the priors agree**, since that is the one thing they are there to decide. The
  // priors' own agreed gauge is 0.26 degrees from the truth; the solve lands within 0.0002 of it.
  EXPECT_LT(test::FacingAwayFromThePriorsDeg(dataset.value.frames, score),
            test::kSolvedRingFacingBoundDeg);

  // Today's run: ORB 0.0464/0.0510/0.1408, AKAZE 0.0293/0.0332/0.0660, SIFT 0.0142/0.0144/0.0331
  // (median, mean, max), against the chain's 0.1009, 0.0612 and 0.0239 medians, with the focal
  // length fitted to -0.058%, +0.002% and +0.012% of the rendered one. Before the fit (ADR 0065)
  // these read 0.0552, 0.0348 and 0.0264, and SIFT's was a little worse than its chain for no known
  // reason. The reason was the pairs, not the solve: `FitRotation` returns the rotation fitted on its
  // inlier set *before* the re-gate and reports the set after it, and `Refine` now refits every pair
  // on its reported inliers — which alone, at the rendered focal length with no search, gives
  // 0.0375, 0.0291 and 0.0147 (ADR 0066). Written also in `docs/06-roadmap.md`.
  //
  // The median's bound is what fails a solve that has lost the closing pair: handed eleven, ORB
  // reads 0.1005, AKAZE 0.0601 and SIFT 0.0229, and only ORB's is past 0.08 — which is why the
  // bound is tighter than twice the measurement, and why `edgesUsed` is asserted above as well.
  EXPECT_LT(score.medianDeg, test::kSolvedRingMedianBoundDeg);
  EXPECT_LT(score.maxDeg, test::kSolvedRingMaxBoundDeg);
}

struct TurnedBound {
  double median, max;
};

/**
 * The photograph ring with every `step`th frame from `first` taken with the phone turned a quarter,
 * which hands those frames back the other way round (ADR 0082), each with its truth turned with it.
 * Each is read through the lens turned with it, so the ring registers, the loop sees the focal
 * length, and the ring solves within `bounds`, one per detector.
 */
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
  std::fprintf(stderr,
               "[%s] detector=%d edges=%d median=%.4f deg mean=%.4f max=%.4f fx=%+.4f%%\n", label,
               static_cast<int>(detector), solved.value.edgesUsed, score.medianDeg, score.meanDeg,
               score.maxDeg, 100.0 * (solved.value.intrinsics.fx / dataset.value.lens.fx - 1.0));
  EXPECT_LT(test::FacingAwayFromThePriorsDeg(held, score), test::kSolvedRingFacingBoundDeg);
  const TurnedBound& bound = bounds[static_cast<size_t>(detector)];
  EXPECT_LT(score.medianDeg, bound.median);
  EXPECT_LT(score.maxDeg, bound.max);
}

// Every pair between frames held a quarter turn apart, sharing 28 degrees of the world where the
// unturned ring's share 36. Entry 11 of the catalogue above: the half-pixel convention costs these
// pairs more than any other (ADR 0061, ADR 0082). Today's run: ORB 0.1071/0.2175, AKAZE
// 0.0677/0.0872, SIFT 0.0304/0.0555 (median, max), the focal length within -0.077%, +0.008% and
// +0.019%; read through one unturned lens, as before ADR 0082, the medians were 7.0, 6.6 and 7.3
// degrees. Bounds at about one and a half times each.
TEST_P(Accuracy, ARingTakenWithThePhoneTurnedEveryOtherFrameSolvesAsTheUnturnedOneDoes) {
  constexpr TurnedBound kBounds[] = {{0.16, 0.33}, {0.10, 0.13}, {0.05, 0.085}};
  SolveTurnedRing(GetParam(), 1, 2, "turned", kBounds);
}

// No pair across a quarter turn, and neighbours sharing 20 degrees, less than the ring above.
// Today's run: ORB 0.0598/0.1529, AKAZE 0.0529/0.0662, SIFT 0.0351/0.0473. Better than the ring
// above for ORB and AKAZE on less of the world, which is the measurement ADR 0082 reads as
// registering across a quarter turn costing those two; not SIFT. Bounds at about one and a half
// times each, except AKAZE's, which sit below the ring above's figures so that the claim is held:
// at one and a half times they would have passed that ring too.
TEST_P(Accuracy, ARingTakenWithThePhoneTurnedThroughoutSolvesAsTheUnturnedOneDoes) {
  constexpr TurnedBound kBounds[] = {{0.09, 0.23}, {0.06, 0.08}, {0.053, 0.071}};
  SolveTurnedRing(GetParam(), 0, 1, "turned-all", kBounds);
}

/**
 * A focal length out by the margin a phone's reported field of view can be is fitted from the ring,
 * and the ring then solves as though it had been right (ADR 0066).
 *
 * The same guess goes to `EstimatePairwise` and to `Refine`, as it would on a phone: nothing else
 * knows the lens. Measured first, bounded after, as the rest of this file is.
 */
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
          sets[a], sets[b], test::PairPriorThreeDegreesOut(truth[a], truth[b]), guess);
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
    // Today's run, across the four scales: the focal length within -0.063 to -0.051% (ORB), -0.004
    // to +0.002% (AKAZE) and +0.010 to +0.012% (SIFT); medians 0.047 to 0.052, 0.029 to 0.034 and
    // 0.010 to 0.019; worst frames at most 0.146, 0.070 and 0.038; edge medians at most 0.018,
    // 0.007 and 0.005 (ADR 0066). Unfitted, the median at 2% out was already 0.50 (ORB).
    //
    // **Per detector**, because one bound for all three was ORB's, and a fit biased 0.15% high or a
    // search stopped at a hundredth passed for the two that fit far better. About one and a half to
    // two times each measurement, in the manner of the rest of this file.
    struct Bound {
      double focal, median, max, edge;
    };
    constexpr Bound kBounds[] = {{0.0010, 0.12, 0.30, 0.055},    // ORB
                                 {0.0002, 0.05, 0.12, 0.012},    // AKAZE
                                 {0.0002, 0.03, 0.06, 0.008}};   // SIFT
    static_assert(std::size(kBounds) == static_cast<size_t>(FeatureDetector::Count));
    const Bound& bound = kBounds[static_cast<size_t>(GetParam())];
    EXPECT_LT(std::abs(fxOut), bound.focal) << scale;
    EXPECT_LT(score.medianDeg, bound.median) << scale;
    EXPECT_LT(score.maxDeg, bound.max) << scale;
    EXPECT_LT(solved.value.medianEdgeErrorDeg, bound.edge) << scale;

    // **And with the pairs noisier than the render**, 1.5 px added to every match, which is a sharp
    // frame by a phone's standard. A rule that judged a fit by how little the loops failed to close
    // at it refused four seeds of ten for ORB here — six in a reviewer's own draws — sending back
    // the lens 5% long and a median past a degree, with the least itself within 0.25% (round 4).
    // Measured on these seeds: every one fitted, the focal length within 0.21% (ORB), 0.06% (AKAZE)
    // and 0.05% (SIFT), on a precision of 0.12 to 0.14%, 0.05% and 0.02%.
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

INSTANTIATE_TEST_SUITE_P(EveryDetector, Accuracy,
                         // From the engine's own list, as the extraction suite already does, rather
                         // than the three restated here — a detector added to `FeatureDetector`
                         // would otherwise reach `Make()` and never be measured. That matters more
                         // for this suite than for any other: CI now gates on the name
                         // `EveryDetector/Accuracy.*`, so "every detector" has to be true of it.
                         ::testing::ValuesIn(kAllFeatureDetectors));

}  // namespace
}  // namespace sphanorama
