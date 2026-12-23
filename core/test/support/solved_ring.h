#pragma once
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include "sphanorama/engines/registration_engine.h"
#include "support/rotation_scoring.h"
#include "support/synthetic_dataset.h"
#include "support/wrong_priors.h"
#include "utilities/quaternion.h"

namespace sphanorama::test {

// The photograph ring solved with its closing pair, against priors three degrees out.
// `registration_accuracy_test.cpp` runs it natively and `registration_accuracy_wasm.cpp` in the
// browser's build (ADR 0069), so a difference between them is the platform's.

// The bounds below hold at this size only: sixteen frames pass them more easily and nine fail ORB.
// The WebAssembly runner answers `--ring` with it and refuses a dataset of any other shape.
inline constexpr int kSolvedRingFrames = 12;
inline constexpr int kSolvedRingWidth = 640;
inline constexpr int kSolvedRingHeight = 480;

// Why these, and what they are measured against: `TheRingSolvedWithItsClosingPair...`.
inline constexpr double kSolvedRingMedianBoundDeg = 0.08;
inline constexpr double kSolvedRingMaxBoundDeg = 0.25;
// Which way the solve faces, which the score cannot see: `ScoreRotations` removes the gauge.
inline constexpr double kSolvedRingFacingBoundDeg = 0.001;

// Every consecutive pair of `sets`, the last with the first, estimated from a prior three degrees
// out, then refined against frame priors three degrees out. `sets[i]` is `frames[i]`'s. If the
// engine refuses a pair, so does this, naming its frames.
inline Result<GlobalSolution> SolveRingThreeDegreesOut(IRegistrationEngine& engine,
                                                       const std::vector<FeatureSet>& sets,
                                                       const std::vector<SyntheticFrame>& frames,
                                                       const Intrinsics& lens) {
  if (sets.size() != frames.size() || sets.empty()) {
    return Err<GlobalSolution>(StatusCode::InvalidArgument, "solved_ring",
                               "one feature set a frame, and at least one frame");
  }
  std::vector<Quat> truth;
  std::vector<FrameRef> handles;
  for (const SyntheticFrame& frame : frames) {
    truth.push_back(frame.trueRotation);
    handles.push_back(frame.frame);
  }
  std::vector<PairwiseResult> pairs;
  for (size_t a = 0; a < sets.size(); ++a) {
    const size_t b = (a + 1) % sets.size();
    const Result<PairwiseResult> pair = engine.EstimatePairwise(
        sets[a], sets[b], PairPriorThreeDegreesOut(truth[a], truth[b]), lens);
    if (!pair.ok()) {
      return Err<GlobalSolution>(pair.status.code, "solved_ring",
                                 "pair " + std::to_string(a) + "-" + std::to_string(b) + ": " +
                                     pair.status.detail);
    }
    pairs.push_back(pair.value);
  }
  return engine.Refine(pairs, FramePriorsThreeDegreesOut(handles, truth), lens);
}

// Degrees between the gauge the solve landed in (`score.alignment`) and the one the frames' priors
// agree on. Infinite if the priors cannot be aligned.
inline double FacingAwayFromThePriorsDeg(const std::vector<SyntheticFrame>& frames,
                                         const RotationScore& score) {
  std::vector<Quat> truth;
  std::vector<FrameRef> handles;
  for (const SyntheticFrame& frame : frames) {
    truth.push_back(frame.trueRotation);
    handles.push_back(frame.frame);
  }
  std::vector<Quat> orientations;
  for (const FramePrior& prior : FramePriorsThreeDegreesOut(handles, truth)) {
    orientations.push_back(prior.pose.orientation);
  }
  const GaugeAlignment agreed = BestGaugeAlignment(orientations, truth);
  if (!agreed.valid) return std::numeric_limits<double>::infinity();
  return AngleBetween(agreed.rotation, score.alignment) * 180.0 / std::numbers::pi;
}

}  // namespace sphanorama::test
