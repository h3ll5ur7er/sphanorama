// `IRegistrationEngine::Refine` over pairs and priors built by hand, so every answer is known.
//
// Apart from the engine's other tests because it needs no pixels: the pairs are the rotations an
// exact `EstimatePairwise` would have answered with, and the registered frames' own accuracy is
// `registration_accuracy_test.cpp`'s job.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <tuple>
#include <vector>

#include "engines/registration_engine/feature_registration_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/match_noise.h"
#include "support/rotation_scoring.h"
#include "support/same_rotation.h"
#include "utilities/camera_model.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

using test::kSameRotationDeg;

constexpr double kDegPerRad = 180.0 / std::numbers::pi;
constexpr int kFrames = 12;

Quat AboutY(double degrees) { return FromAxisAngle(Vec3{0, 1, 0}, degrees / kDegPerRad); }
Quat AboutX(double degrees) { return FromAxisAngle(Vec3{1, 0, 0}, degrees / kDegPerRad); }

// Whether `Refine` found a focal scale. The least a search finds is never one exactly.
bool Fitted(const GlobalSolution& solution) { return solution.focalScale != 1.0; }

double SeparationDeg(const Quat& a, const Quat& b) { return AngleBetween(a, b) * kDegPerRad; }

FrameId Frame(int i) { return FrameId{static_cast<uint64_t>(100 + i)}; }

// A ring turning about `y`, frame `i` at `30 i` degrees, the size the accuracy dataset renders.
std::vector<Quat> Ring(int frames = kFrames) {
  std::vector<Quat> truth;
  for (int i = 0; i < frames; ++i) truth.push_back(AboutY(360.0 * i / frames));
  return truth;
}

// A usable lens with every field set to something no default would produce, so "passed through"
// is checked on all of them.
Intrinsics Lens() {
  Intrinsics lens;
  lens.fx = 512;
  lens.fy = 510;
  lens.cx = 320;
  lens.cy = 240;
  lens.k1 = -0.1;
  lens.k2 = 0.02;
  lens.k3 = -0.003;
  lens.p1 = 0.0004;
  lens.p2 = -0.0005;
  lens.width = 640;
  lens.height = 480;
  lens.rollingShutterLineTimeNs = 15000;
  return lens;
}

// What `EstimatePairwise(a, b)` answers for an exact pair: `conjugate(q[b]) * q[a]`, spelled here
// rather than borrowed from the solver so a convention inverted in both would still be caught.
// The correspondences are not a multiple of the inliers, so weighing by one cannot pass for the
// other.
PairwiseResult Pair(int a, int b, const std::vector<Quat>& truth, int32_t inliers = 100,
                    int32_t correspondences = 180) {
  PairwiseResult pair;
  pair.a = Frame(a);
  pair.b = Frame(b);
  pair.relativeRotation = Normalize(Multiply(Conjugate(truth[static_cast<size_t>(b)]),
                                             truth[static_cast<size_t>(a)]));
  pair.inliers = inliers;
  pair.correspondences = correspondences;
  pair.accepted = true;
  return pair;
}

// Every consecutive pair and the one that closes the ring.
std::vector<PairwiseResult> RingPairs(const std::vector<Quat>& truth) {
  std::vector<PairwiseResult> pairs;
  const int n = static_cast<int>(truth.size());
  for (int i = 0; i < n; ++i) pairs.push_back(Pair(i, (i + 1) % n, truth));
  return pairs;
}

// A prior a working capture would hold: an anchored reading, which is what `ArmBurst` requires
// before it fires (ADR 0044), for a frame of the shape every lens here starts from.
FramePrior Prior(int i, const Quat& orientation) {
  FramePrior prior;
  prior.frame = Frame(i);
  prior.pose.orientation = orientation;
  prior.pose.confidence = 1.0;
  prior.width = 640;
  prior.height = 480;
  return prior;
}

// No prior, spelled the one way the contract spells it: a pose nobody set, whose confidence is zero.
FramePrior NoPrior(int i) {
  FramePrior prior;
  prior.frame = Frame(i);
  prior.width = 640;
  prior.height = 480;
  return prior;
}

// The same priors for frames `lens`'s shape, for a test whose lens is not the one they start from.
std::vector<FramePrior> ShapedFor(std::vector<FramePrior> priors, const Intrinsics& lens) {
  for (FramePrior& prior : priors) {
    prior.width = lens.width;
    prior.height = lens.height;
  }
  return priors;
}

// Priors each three degrees out about an axis of their own, which is how far a fused phone
// orientation is out when it is working.
std::vector<FramePrior> PriorsOut(const std::vector<Quat>& truth, double degrees = 3.0) {
  std::vector<FramePrior> priors;
  for (size_t i = 0; i < truth.size(); ++i) {
    const double at = static_cast<double>(i);
    const Vec3 axis{std::sin(at), std::cos(at), std::sin(2.0 * at)};
    priors.push_back(Prior(static_cast<int>(i),
                           Normalize(Multiply(truth[i], FromAxisAngle(axis, degrees / kDegPerRad)))));
  }
  return priors;
}

std::vector<Quat> Orientations(const std::vector<FramePrior>& priors) {
  std::vector<Quat> out;
  for (const FramePrior& prior : priors) out.push_back(prior.pose.orientation);
  return out;
}

class Refine : public ::testing::Test {
 protected:
  MemoryFrameStoreAccess store_{1 << 20};
  FeatureRegistrationEngine engine_{store_, FeatureDetector::Orb};
};

/**
 * Exact pairs and priors degrees out give back the truth, facing where the priors agree.
 *
 * The shape is the pairs' and the gauge is the priors': compared gauge-free the answer is the
 * truth, and the gauge that was removed is the one the priors agree on best. Both halves, because
 * the first alone is satisfied by a solve that ignores the priors and the second by one that
 * ignores the pairs.
 *
 * The priors are given in reverse, so the order the answer comes back in is theirs and not the
 * frames' own.
 */
TEST_F(Refine, ExactPairsGiveTheTruthFacingWhereThePriorsAgree) {
  const std::vector<Quat> truth = Ring();
  std::vector<FramePrior> priors = PriorsOut(truth);
  std::reverse(priors.begin(), priors.end());
  const Intrinsics lens = Lens();

  const Result<GlobalSolution> solved = engine_.Refine(RingPairs(truth), priors, lens);
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  const GlobalSolution& solution = solved.value;

  ASSERT_EQ(solution.frames.size(), truth.size());
  ASSERT_EQ(solution.rotations.size(), truth.size());
  std::vector<Quat> truthInOrder;
  for (size_t i = 0; i < priors.size(); ++i) {
    EXPECT_EQ(solution.frames[i], priors[i].frame) << "not in the priors' order";
    truthInOrder.push_back(truth[priors[i].frame.value - 100]);
  }
  EXPECT_TRUE(solution.converged);
  EXPECT_EQ(solution.edgesUsed, kFrames);
  EXPECT_EQ(solution.priorsUsed, kFrames);
  EXPECT_TRUE(solution.droppedFrames.empty());
  EXPECT_TRUE(solution.priorOnlyFrames.empty());
  EXPECT_TRUE(solution.ambiguousFrames.empty());

  const test::RotationScore shape = test::ScoreRotations(solution.rotations, truthInOrder);
  ASSERT_TRUE(shape.valid);
  EXPECT_LT(shape.maxDeg, 0.01) << "the pairs are exact, so only the priors' light pull remains";
  EXPECT_LT(solution.maxEdgeErrorDeg, 0.01);

  const test::GaugeAlignment agreed = test::BestGaugeAlignment(Orientations(priors), truthInOrder);
  ASSERT_TRUE(agreed.valid);
  EXPECT_NEAR(SeparationDeg(shape.alignment, agreed.rotation), 0.0, 1e-3);

  // Passed through, every field of it: these pairs carry no matches, so nothing can fit the focal
  // length (ADR 0066).
  EXPECT_EQ(solution.intrinsics.fx, lens.fx);
  EXPECT_EQ(solution.intrinsics.fy, lens.fy);
  EXPECT_EQ(solution.intrinsics.cx, lens.cx);
  EXPECT_EQ(solution.intrinsics.cy, lens.cy);
  EXPECT_EQ(solution.intrinsics.k1, lens.k1);
  EXPECT_EQ(solution.intrinsics.k2, lens.k2);
  EXPECT_EQ(solution.intrinsics.k3, lens.k3);
  EXPECT_EQ(solution.intrinsics.p1, lens.p1);
  EXPECT_EQ(solution.intrinsics.p2, lens.p2);
  EXPECT_EQ(solution.intrinsics.width, lens.width);
  EXPECT_EQ(solution.intrinsics.height, lens.height);
  EXPECT_EQ(solution.intrinsics.rollingShutterLineTimeNs, lens.rollingShutterLineTimeNs);
}

/**
 * The closing pair is used: a drift every consecutive pair shares comes out.
 *
 * Every pair claims 0.2 degrees too much turn, so a chain arrives 2.4 degrees from where it began.
 * A ring cannot close on those, and the answer that disagrees with each equally is the truth — the
 * uniform drift the solver's own test also uses, here to show the engine hands the closing pair on.
 */
TEST_F(Refine, TheClosingPairTakesOutACommonDrift) {
  const std::vector<Quat> truth = Ring();
  std::vector<PairwiseResult> pairs = RingPairs(truth);
  for (PairwiseResult& pair : pairs) {
    pair.relativeRotation = Normalize(Multiply(pair.relativeRotation, AboutY(0.2)));
  }

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  const test::RotationScore score = test::ScoreRotations(solved.value.rotations, truth);
  ASSERT_TRUE(score.valid);
  EXPECT_LT(score.maxDeg, 0.01);
  EXPECT_NEAR(solved.value.medianEdgeErrorDeg, 0.2, 0.01) << "each pair is left its own 0.2 out";
  EXPECT_NEAR(solved.value.maxEdgeErrorDeg, 0.2, 0.01);

  // Without the closing pair the drift has nowhere to go.
  pairs.pop_back();
  const Result<GlobalSolution> open = engine_.Refine(pairs, PriorsOut(truth), Lens());
  ASSERT_TRUE(open.ok());
  const test::RotationScore drifted = test::ScoreRotations(open.value.rotations, truth);
  ASSERT_TRUE(drifted.valid);
  EXPECT_GT(drifted.maxDeg, 0.5);
}

// How many matches back a pair, laid out in rows over a share of the frame.
struct Claim {
  int count;
  double share;
};
PairwiseResult Backed(PairwiseResult pair, const Claim& claim) {
  pair.inliers = claim.count;
  pair.correspondences = 2000;
  const int across = static_cast<int>(std::ceil(std::sqrt(claim.count)));
  for (int i = 0; i < claim.count; ++i) {
    const float x = static_cast<float>(640 * claim.share * (i % across + 0.5) / across);
    const float y = static_cast<float>(480 * claim.share * (i / across + 0.5) / across);
    pair.inlierMatches.push_back(PixelMatch{x, y, x, y});
  }
  return pair;
}

// All of them so light that the solver places their frames before it settles them.
std::vector<PairwiseResult> AllLight(std::vector<PairwiseResult> pairs) {
  for (PairwiseResult& pair : pairs) pair = Backed(pair, {20, 0.04});
  return pairs;
}

// The turn between two frames that one pair says are 30 degrees apart and another 38.
double TurnBetween(FeatureRegistrationEngine& engine, const Claim& says30, const Claim& says38) {
  const auto pair = [](double degrees, const Claim& claim) {
    return Backed(Pair(0, 1, {AboutY(0), AboutY(degrees)}), claim);
  };
  // Frame 1 has no prior, so it is placed through the pairs alone.
  const std::vector<FramePrior> priors{Prior(0, AboutY(0)), NoPrior(1)};
  const Result<GlobalSolution> solved =
      engine.Refine(std::vector{pair(30, says30), pair(38, says38)}, priors, Lens());
  EXPECT_TRUE(solved.ok()) << solved.status.detail;
  const double between = SeparationDeg(solved.value.rotations.at(0), solved.value.rotations.at(1));
  // The two are left what they disagree by between them, and the figures say so.
  EXPECT_NEAR(solved.value.maxEdgeErrorDeg, std::max(between - 30, 38 - between), 0.01);
  EXPECT_NEAR(solved.value.medianEdgeErrorDeg, 4, 0.01);
  return between;
}

/**
 * A pair counts for how well its matches fix its rotation. Of two that disagree, a few matches over the
 * whole frame outweigh many in one corner of it, which say little of a turn about that corner. So they
 * do where both are in a corner. More matches as well spread count for more, but not in proportion:
 * what a lens a little wrong puts them out by, it puts them all out by.
 */
TEST_F(Refine, APairCountsForWhatItsMatchesFix) {
  EXPECT_NEAR(TurnBetween(engine_, {49, 1}, {49, 1}), 34, 0.01);
  EXPECT_LT(TurnBetween(engine_, {25, 1}, {225, 0.05}), 31);
  EXPECT_LT(TurnBetween(engine_, {20, 0.04}, {20, 0.01}), 31);
  const double more = TurnBetween(engine_, {225, 1}, {9, 1});
  EXPECT_LT(more, 33);
  EXPECT_GT(more, 31);
}

/**
 * Matches all in one place say nothing of a turn about it, so their pair counts for next to nothing
 * beside one that fixes the whole turn, and refuses no solve. In several places, because it is
 * rounding that decides what a sum over such matches looks like.
 */
TEST_F(Refine, APairWhoseMatchesAreAllInOnePlaceHardlyCounts) {
  Intrinsics folded = Lens();
  folded.k1 = -0.6;
  const Pixel past{640, 480};
  ASSERT_FALSE(Unproject(folded, past).valid) << "the premise: the lens folds before the corner";
  std::vector<std::pair<Intrinsics, Pixel>> places{{folded, past}};
  for (double x = 7.3; x < 640; x += 90.1) {
    for (double y = 5.9; y < 480; y += 90.1) places.push_back({Lens(), Pixel{x, y}});
  }
  // Frame 1 has no prior, so it is placed through the pairs alone.
  const std::vector<FramePrior> priors{Prior(0, AboutY(0)), NoPrior(1)};
  for (const auto& [lens, place] : places) {
    for (const int32_t count : {1, 10, 40}) {
      PairwiseResult crowded = Pair(0, 1, {AboutY(0), AboutY(38)}, count);
      const PixelMatch match{static_cast<float>(place.x), static_cast<float>(place.y),
                             static_cast<float>(place.x), static_cast<float>(place.y)};
      crowded.inlierMatches.assign(static_cast<size_t>(count), match);
      const Result<GlobalSolution> solved = engine_.Refine(
          std::vector{Pair(0, 1, {AboutY(0), AboutY(30)}), crowded}, priors, lens);
      ASSERT_TRUE(solved.ok()) << solved.status.detail << " at " << place.x << ", " << place.y;
      EXPECT_NEAR(SeparationDeg(solved.value.rotations.at(0), solved.value.rotations.at(1)), 30, 0.01)
          << count << " at " << place.x << ", " << place.y;
    }
  }
}

// Rings of `kFrames`, as many as `truth` holds, whose frames are each paired with the next and the one
// after. So every pair is crossed by others, and what one of them says can be checked against the rest.
std::vector<PairwiseResult> CrossedRingPairs(const std::vector<Quat>& truth) {
  std::vector<PairwiseResult> pairs;
  const int frames = static_cast<int>(truth.size());
  for (const int step : {1, 2}) {
    for (int i = 0; i < frames; ++i) {
      const int ring = i / kFrames * kFrames;
      pairs.push_back(Pair(i, ring + (i + step) % kFrames, truth));
    }
  }
  return pairs;
}

// A second ring, looking `degrees` up from the first.
std::vector<Quat> TwoRings(double degrees) {
  std::vector<Quat> truth = Ring();
  for (int i = 0; i < kFrames; ++i) {
    truth.push_back(Normalize(Multiply(truth[static_cast<size_t>(i)], AboutX(degrees))));
  }
  return truth;
}

PairwiseResult Turned(PairwiseResult pair, double degrees) {
  pair.relativeRotation = Normalize(Multiply(AboutX(degrees), pair.relativeRotation));
  return pair;
}

/**
 * One wrong pair among many is found and left out, whichever it is and however heavy.
 *
 * Three times as heavy as the rest here, so the solve bends its neighbours further than itself and
 * the pair left worst is one of the right ones.
 */
TEST_F(Refine, AWrongPairTheOthersContradictIsLeftOut) {
  const std::vector<Quat> truth = Ring();
  const std::vector<PairwiseResult> right = CrossedRingPairs(truth);
  for (size_t wrong = 0; wrong < right.size(); ++wrong) {
    std::vector<PairwiseResult> pairs = right;
    pairs[wrong] = Turned(pairs[wrong], 12);
    pairs[wrong].inliers = 300;
    pairs[wrong].correspondences = 400;
    const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    EXPECT_EQ(solved.value.pairsLeftOut, 1) << wrong;
    EXPECT_EQ(solved.value.edgesUsed, static_cast<int32_t>(right.size()) - 1) << wrong;
    EXPECT_EQ(solved.value.pieces, 1) << wrong;
    EXPECT_LT(test::ScoreRotations(solved.value.rotations, truth).maxDeg, 0.01) << wrong;
  }
}

/** Two pairs that are wrong by the same turn are both left out: being as bad excuses neither. */
TEST_F(Refine, TwoPairsAsWrongAsEachOtherAreBothLeftOut) {
  const std::vector<Quat> truth = Ring();
  const std::vector<PairwiseResult> right = CrossedRingPairs(truth);
  // Three pairs span the step from one frame to the next, so two of them that are wrong by the same turn
  // outvote the third.
  const auto spans = [](size_t pair, size_t step) {
    const size_t from = pair % kFrames;
    return step == from || (pair >= kFrames && step == (from + 1) % kFrames);
  };
  const auto spanOneStep = [&](size_t one, size_t other) {
    for (size_t step = 0; step < kFrames; ++step) {
      if (spans(one, step) && spans(other, step)) return true;
    }
    return false;
  };
  for (size_t one = 0; one < right.size(); ++one) {
    for (size_t other = one + 1; other < right.size(); ++other) {
      if (spanOneStep(one, other)) continue;
      std::vector<PairwiseResult> pairs = right;
      pairs[one] = Turned(pairs[one], 12);
      pairs[other] = Turned(pairs[other], 12);
      const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
      ASSERT_TRUE(solved.ok()) << solved.status.detail;
      EXPECT_EQ(solved.value.pairsLeftOut, 2) << one << " and " << other;
      EXPECT_LT(test::ScoreRotations(solved.value.rotations, truth).maxDeg, 0.01)
          << one << " and " << other;
    }
  }
}

/** With nothing to contradict it a pair stays, however far from the sensor: without it is a seam. */
TEST_F(Refine, AWrongPairNothingChecksIsKept) {
  const std::vector<Quat> truth = Ring();
  // The crossed ring, and three frames in a line off it.
  std::vector<Quat> longer = truth;
  for (int i = 1; i <= 3; ++i) longer.push_back(AboutX(25.0 * i));
  std::vector<PairwiseResult> pairs = CrossedRingPairs(truth);
  pairs.push_back(Pair(0, kFrames, longer));
  pairs.push_back(Turned(Pair(kFrames, kFrames + 1, longer), 12));
  pairs.push_back(Pair(kFrames + 1, kFrames + 2, longer));

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(longer), Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_EQ(solved.value.pairsLeftOut, 0);
  EXPECT_EQ(solved.value.edgesUsed, static_cast<int32_t>(pairs.size()));
  EXPECT_EQ(solved.value.pieces, 1);
}

/**
 * Pairs that are all that joins two parts say how the parts lie, however little they count for, and are
 * never left out for it. The two headings are ten degrees apart, as a drifting compass leaves them, so
 * only the sensor contradicts them.
 */
TEST_F(Refine, LightPairsThatAloneJoinTwoPartsAreBelieved) {
  const std::vector<Quat> truth = TwoRings(40);
  std::vector<FramePrior> priors = PriorsOut(truth);
  for (size_t i = kFrames; i < truth.size(); ++i) {
    Quat& prior = priors[i].pose.orientation;
    prior = Normalize(Multiply(AboutY(10), prior));
  }
  for (const Claim& claim : {Claim{20, 0.1}, Claim{8, 0.02}, Claim{20, 0.01}, Claim{60, 0.001}}) {
    for (const int joins : {1, 2}) {
      std::vector<PairwiseResult> pairs = CrossedRingPairs(truth);
      for (int i = 0; i < joins; ++i) {
        pairs.push_back(Backed(Pair(5 * i, kFrames + 5 * i, truth), claim));
      }
      const Result<GlobalSolution> solved = engine_.Refine(pairs, priors, Lens());
      ASSERT_TRUE(solved.ok()) << solved.status.detail;
      const std::string which = std::to_string(joins) + " of " + std::to_string(claim.count);
      EXPECT_EQ(solved.value.pairsLeftOut, 0) << which;
      EXPECT_EQ(solved.value.pieces, 1) << which;
      EXPECT_TRUE(solved.value.converged) << which;
      EXPECT_LT(test::ScoreRotations(solved.value.rotations, truth).maxDeg, 0.05) << which;
    }
  }
}

/** Two such pairs that disagree both stay, and the one that counts for more has its way, right or wrong. */
TEST_F(Refine, OfTwoLightPairsAcrossOneJoinTheHeavierDecides) {
  const std::vector<Quat> truth = TwoRings(40);
  for (const double heavierOff : {0.0, 8.0}) {
    std::vector<PairwiseResult> pairs = CrossedRingPairs(truth);
    const PairwiseResult heavier = Turned(Pair(0, kFrames, truth), heavierOff);
    pairs.push_back(Backed(heavier, {20, 0.04}));
    pairs.push_back(Backed(Turned(Pair(5, kFrames + 5, truth), 8 - heavierOff), {20, 0.01}));
    const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    EXPECT_EQ(solved.value.pairsLeftOut, 0) << heavierOff;
    const Quat across = Normalize(Multiply(Conjugate(solved.value.rotations.at(kFrames)),
                                           solved.value.rotations.at(0)));
    EXPECT_LT(SeparationDeg(across, heavier.relativeRotation), 1) << heavierOff;
  }
}

/** Two such pairs that disagree say little of the frame they hang, and nothing of how the others lie. */
TEST_F(Refine, LightPairsThatDisagreeDoNotBendTheOthers) {
  const std::vector<Quat> ring = Ring();
  std::vector<Quat> truth = ring;
  truth.push_back(AboutX(40));
  std::vector<PairwiseResult> pairs = CrossedRingPairs(ring);
  pairs.push_back(Backed(Turned(Pair(0, kFrames, truth), 10), {20, 0.04}));
  pairs.push_back(Backed(Pair(5, kFrames, truth), {20, 0.04}));

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  std::vector<Quat> others = solved.value.rotations;
  others.pop_back();
  EXPECT_LT(test::ScoreRotations(others, ring).maxDeg, 0.01);
}

/**
 * Frames the solve cannot place hide no wrong pair. It has no rotation for them, so against what it has
 * their pairs look as wrong as can be.
 */
TEST_F(Refine, AnIslandTheSolveCannotPlaceHidesNoWrongPair) {
  const std::vector<Quat> truth = TwoRings(40);
  std::vector<PairwiseResult> pairs = CrossedRingPairs(truth);
  pairs[3] = Turned(pairs[3], 12);
  std::vector<FramePrior> priors = PriorsOut(truth);
  for (int i = kFrames; i < 2 * kFrames; ++i) priors[static_cast<size_t>(i)] = NoPrior(i);

  const Result<GlobalSolution> solved = engine_.Refine(pairs, priors, Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_EQ(solved.value.droppedFrames.size(), static_cast<size_t>(kFrames));
  EXPECT_EQ(solved.value.pairsLeftOut, 1);
  EXPECT_LT(test::ScoreRotations(solved.value.rotations, Ring()).maxDeg, 0.01);
}

/**
 * A loop that does not close says one of its pairs is wrong and not which, so all of them stay.
 *
 * Leaving out a right one would hang the loop's frames off the wrong one with every error figure at
 * zero; kept, the twelve degrees are shared by the three and show.
 */
TEST_F(Refine, ALoopNothingCrossesKeepsAllItsPairs) {
  std::vector<Quat> truth = Ring();
  std::vector<PairwiseResult> pairs = CrossedRingPairs(truth);
  truth.push_back(AboutX(25));
  truth.push_back(Normalize(Multiply(AboutY(20), AboutX(25))));
  pairs.push_back(Pair(0, kFrames, truth));
  pairs.push_back(Turned(Pair(kFrames, kFrames + 1, truth), 12));
  pairs.push_back(Pair(kFrames + 1, 0, truth));

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_EQ(solved.value.pairsLeftOut, 0);
  EXPECT_NEAR(solved.value.maxEdgeErrorDeg, 4.0, 0.1);

  // And it hides nothing. A pair elsewhere that is half as wrong is left out, and this loop still is not
  // touched.
  for (size_t wrong = 0; wrong < 2 * kFrames; ++wrong) {
    std::vector<PairwiseResult> another = pairs;
    another[wrong] = Turned(another[wrong], 6);
    const Result<GlobalSolution> found = engine_.Refine(another, PriorsOut(truth), Lens());
    ASSERT_TRUE(found.ok()) << found.status.detail;
    EXPECT_EQ(found.value.pairsLeftOut, 1) << wrong;
    EXPECT_EQ(found.value.pieces, 1) << wrong;
    EXPECT_NEAR(found.value.maxEdgeErrorDeg, 4.0, 0.1) << wrong;
    EXPECT_NEAR(found.value.medianEdgeErrorDeg, 0.0, 0.01) << wrong;
  }
}

/** Pairs that are all as far out as each other are how this capture is, and none is left out. */
TEST_F(Refine, PairsThatAreAllRoughAreAllKept) {
  const std::vector<Quat> truth = Ring();
  std::vector<PairwiseResult> pairs = CrossedRingPairs(truth);
  for (size_t i = 0; i < pairs.size(); ++i) {
    const double at = static_cast<double>(i);
    pairs[i].relativeRotation = Normalize(Multiply(
        FromAxisAngle(Vec3{std::sin(3 * at), std::cos(5 * at), std::sin(7 * at)}, 4.0 / kDegPerRad),
        pairs[i].relativeRotation));
  }
  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_GT(solved.value.maxEdgeErrorDeg, 2.0) << "nothing here is out of line enough to ask about";
  EXPECT_EQ(solved.value.pairsLeftOut, 0);
}

/**
 * Of two pairs that alone hang a frame and disagree, a third says which is wrong if it counts for enough.
 * One that hardly counts leaves it open, and then all of them stay.
 */
TEST_F(Refine, AThirdPairSaysWhichOfTwoIsWrongIfItCountsForEnough) {
  const std::vector<Quat> ring = Ring();
  std::vector<Quat> truth = ring;
  truth.push_back(AboutX(40));
  const auto leftOutWith = [&](const Claim& third) {
    std::vector<PairwiseResult> pairs = CrossedRingPairs(ring);
    pairs.push_back(Turned(Pair(0, kFrames, truth), 12));
    pairs.push_back(Pair(5, kFrames, truth));
    pairs.push_back(Backed(Pair(8, kFrames, truth), third));
    const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
    EXPECT_TRUE(solved.ok()) << solved.status.detail;
    return solved.value.pairsLeftOut;
  };
  // About a twentieth and a ninetieth of what each of the two counts for.
  EXPECT_EQ(leftOutWith({20, 0.2}), 1);
  EXPECT_EQ(leftOutWith({20, 0.1}), 0);
}

/** One pair in ten is the most that is left out: four of these forty-eight, though five are wrong. */
TEST_F(Refine, NoMoreThanOnePairInTenIsLeftOut) {
  const std::vector<Quat> truth = Ring();
  std::vector<PairwiseResult> right = CrossedRingPairs(truth);
  for (int i = 0; i < kFrames; ++i) {
    right.push_back(Pair(i, (i + 3) % kFrames, truth));
    right.push_back(Pair(i, (i + 4) % kFrames, truth));
  }
  const auto leftOutOf = [&](int wrong) {
    std::vector<PairwiseResult> pairs = right;
    for (int i = 0; i < wrong; ++i) {
      const size_t at = static_cast<size_t>(i) * 7;
      pairs[at] = Turned(pairs[at], 12);
    }
    const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
    EXPECT_TRUE(solved.ok()) << solved.status.detail;
    return solved.value.pairsLeftOut;
  };
  EXPECT_EQ(leftOutOf(4), 4);
  EXPECT_EQ(leftOutOf(5), 4);
}

/** A pair that stays, because its loop does not say which of its pairs is wrong, is none of those. */
TEST_F(Refine, APairThatStaysIsNotOneOfThoseLeftOut) {
  const std::vector<Quat> ring = Ring();
  std::vector<Quat> truth = ring;
  truth.push_back(AboutX(25));
  truth.push_back(AboutX(50));
  std::vector<PairwiseResult> pairs = CrossedRingPairs(ring);
  for (const size_t wrong : {2, 6}) pairs[wrong] = Turned(pairs[wrong], 12);
  // The furthest out of all, in a triangle off the ring.
  pairs.push_back(Turned(Pair(0, kFrames, truth), 18));
  pairs.push_back(Pair(kFrames, kFrames + 1, truth));
  pairs.push_back(Pair(kFrames + 1, 0, truth));
  ASSERT_EQ(pairs.size() / 10, 2u) << "room for the two and no more";

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_EQ(solved.value.pairsLeftOut, 2);
  EXPECT_EQ(solved.value.pieces, 1);
}

/**
 * What an unaccepted pair carries neither moves the answer nor refuses it.
 *
 * `accepted` false is a minority of the correspondences agreeing (ADR 0056); the solve leaves it
 * out. Here one says the two frames are a half turn apart, and one carries no rotation at all —
 * which the solver would refuse the whole input over if it were handed it, at any weight.
 */
TEST_F(Refine, AnUnacceptedPairIsLeftOut) {
  const std::vector<Quat> truth = Ring();
  std::vector<PairwiseResult> pairs = RingPairs(truth);

  PairwiseResult wrong = Pair(0, 6, truth);
  wrong.relativeRotation = Quat{};
  wrong.accepted = false;
  pairs.push_back(wrong);
  PairwiseResult empty = Pair(3, 9, truth);
  empty.relativeRotation = Quat{0, 0, 0, 0};
  empty.inliers = 0;
  empty.correspondences = 0;
  empty.accepted = false;
  pairs.push_back(empty);

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_EQ(solved.value.edgesUsed, kFrames);
  const test::RotationScore score = test::ScoreRotations(solved.value.rotations, truth);
  ASSERT_TRUE(score.valid);
  EXPECT_LT(score.maxDeg, 0.01);
}

/**
 * A prior nothing anchored is not a prior.
 *
 * `confidence` zero means no reading has ever fixed the orientation (ADR 0041): it is a direction
 * relative to wherever the sensor started. Averaged with anchored priors it would turn the whole
 * reconstruction toward that accident. Here one such prior is forty-five degrees out and the
 * answer faces where the other eleven agree, placing its frame through the pairs.
 */
TEST_F(Refine, APriorNothingAnchoredIsNotAPrior) {
  const std::vector<Quat> truth = Ring();
  std::vector<FramePrior> priors = PriorsOut(truth);
  priors[4].pose.orientation =
      Normalize(Multiply(FromAxisAngle(Vec3{0, 0, 1}, 45.0 / kDegPerRad), truth[4]));
  priors[4].pose.confidence = 0.0;
  // Dead reckoning from an absolute reading is worth half and still counts, and so does the least
  // confidence above zero: only zero is no prior, so no threshold between them can pass for it.
  priors[7].pose.confidence = 0.5;
  priors[8].pose.confidence = std::numeric_limits<double>::denorm_min();

  const Result<GlobalSolution> solved = engine_.Refine(RingPairs(truth), priors, Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_EQ(solved.value.priorsUsed, kFrames - 1);
  EXPECT_EQ(solved.value.frames.size(), truth.size()) << "its frame is placed through the pairs";

  std::vector<FramePrior> anchored = priors;
  anchored.erase(anchored.begin() + 4);
  std::vector<Quat> anchoredTruth = truth;
  anchoredTruth.erase(anchoredTruth.begin() + 4);
  const test::GaugeAlignment agreed = test::BestGaugeAlignment(Orientations(anchored), anchoredTruth);
  const test::RotationScore score = test::ScoreRotations(solved.value.rotations, truth);
  ASSERT_TRUE(agreed.valid && score.valid);
  EXPECT_NEAR(SeparationDeg(score.alignment, agreed.rotation), 0.0, 1e-3);
}

/**
 * What the solve could not place, and what rests on no pixel, are named by frame.
 *
 * Frames 0 to 2 are joined by accepted pairs. Frame 3 has a prior and no pair: placed, on its prior
 * alone. Frames 4 and 5 have no prior, and the accepted pair between them joins them to
 * nothing that has one: both dropped, and absent from both parallel vectors so neither holds a
 * rotation nobody solved for. Their pair is not counted as used — nothing was placed by it.
 *
 * The priors are given as 4, 0, 5, 1, 2, 3, so the dropped frames are first and in the middle
 * rather than only at the end, which is the one place a walk that stops skipping after its first
 * dropped frame would get right.
 */
TEST_F(Refine, DroppedAndPriorOnlyFramesAreNamed) {
  const std::vector<Quat> truth{AboutY(0.0),  AboutY(30.0),  AboutY(60.0),
                                AboutY(90.0), AboutY(120.0), AboutY(150.0)};
  const std::vector<PairwiseResult> pairs{Pair(0, 1, truth), Pair(1, 2, truth), Pair(4, 5, truth)};
  std::vector<FramePrior> priors;
  for (const int i : {4, 0, 5, 1, 2, 3}) priors.push_back(Prior(i, truth[static_cast<size_t>(i)]));
  priors[0] = NoPrior(4);
  priors[2] = NoPrior(5);
  // And one that is placed through its pairs, which is not a prior used.
  priors[4] = NoPrior(2);

  for (const std::vector<PairwiseResult>& weighed : {pairs, AllLight(pairs)}) {
    const Result<GlobalSolution> solved = engine_.Refine(weighed, priors, Lens());
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    const GlobalSolution& solution = solved.value;
    ASSERT_EQ(solution.frames.size(), 4u);
    ASSERT_EQ(solution.rotations.size(), 4u);
    for (int i = 0; i < 4; ++i) {
      EXPECT_EQ(solution.frames[static_cast<size_t>(i)], Frame(i));
      EXPECT_NEAR(
          SeparationDeg(solution.rotations[static_cast<size_t>(i)], truth[static_cast<size_t>(i)]), 0.0,
          kSameRotationDeg);
    }
    ASSERT_EQ(solution.droppedFrames.size(), 2u);
    EXPECT_EQ(solution.droppedFrames[0], Frame(4));
    EXPECT_EQ(solution.droppedFrames[1], Frame(5));
    ASSERT_EQ(solution.priorOnlyFrames.size(), 1u);
    EXPECT_EQ(solution.priorOnlyFrames[0], Frame(3));
    EXPECT_EQ(solution.edgesUsed, 2) << "the pair between two dropped frames placed nothing";
    // Frames 0 to 2, and frame 3 on its prior alone — the seam no pixel stands behind is the one
    // this count exists to show. The dropped frames are no piece at all.
    EXPECT_EQ(solution.pieces, 2);
    EXPECT_EQ(solution.priorsUsed, 3);
  }
}

/**
 * A solve that runs out of sweeps says so.
 *
 * Two hundred frames on exact pairs, with the priors weighed far below them: the slowest bend of a
 * ring that long outlasts the budget (the table beside `kMaxSweeps`). Every other fixture here
 * converges, so without this one `converged` could be a constant.
 */
TEST_F(Refine, ASolveThatRunsOutOfSweepsSaysSo) {
  const std::vector<Quat> truth = Ring(200);
  for (const std::vector<PairwiseResult>& pairs : {RingPairs(truth), AllLight(RingPairs(truth))}) {
    const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    EXPECT_FALSE(solved.value.converged);
  }
}

/**
 * A ring the accepted pairs cut in two is two pieces, and the answer says so.
 *
 * Nothing but the priors relates one piece to the other, so where they meet is placed to the
 * priors' accuracy rather than the pixels': with two declined pairs, the two seams of this ring
 * come out near two degrees while every accepted pair is exact. No other field shows it — no frame
 * is dropped, none rests on its prior alone, the edge errors are tiny — so the count of pieces is
 * how a caller knows which kind of reconstruction it holds.
 */
TEST_F(Refine, APairlessSeamIsReportedAsASecondPiece) {
  const std::vector<Quat> truth = Ring();
  std::vector<PairwiseResult> pairs = RingPairs(truth);
  pairs[5].accepted = false;
  pairs[11].accepted = false;

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Lens());
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_EQ(solved.value.pieces, 2);
  EXPECT_TRUE(solved.value.droppedFrames.empty());
  EXPECT_TRUE(solved.value.priorOnlyFrames.empty());

  const Result<GlobalSolution> whole = engine_.Refine(RingPairs(truth), PriorsOut(truth), Lens());
  ASSERT_TRUE(whole.ok());
  EXPECT_EQ(whole.value.pieces, 1);
}

/**
 * Priors a half turn apart about where a piece sits name its frames as ambiguous, by frame.
 */
TEST_F(Refine, AmbiguousFramesAreNamed) {
  const std::vector<Quat> truth{AboutY(0.0), AboutY(30.0)};
  const std::vector<FramePrior> priors{
      Prior(0, truth[0]),
      Prior(1, Normalize(Multiply(FromAxisAngle(Vec3{1, 0, 0}, std::numbers::pi), truth[1])))};

  const std::vector<PairwiseResult> pair{Pair(0, 1, truth)};
  for (const std::vector<PairwiseResult>& weighed : {pair, AllLight(pair)}) {
    const Result<GlobalSolution> solved = engine_.Refine(weighed, priors, Lens());
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    ASSERT_EQ(solved.value.ambiguousFrames.size(), 2u);
    EXPECT_EQ(solved.value.ambiguousFrames[0], Frame(0));
    EXPECT_EQ(solved.value.ambiguousFrames[1], Frame(1));
  }
}

/**
 * Every input that is not a problem is refused, with the code that says which kind.
 *
 * Each case is a valid input with one thing wrong, and the detail is checked as well as the code,
 * because several refusals share `InvalidArgument` and a case another check refuses first would
 * otherwise pass for this one.
 */
TEST_F(Refine, InputThatIsNotAProblemIsRefused) {
  const std::vector<Quat> truth = Ring();
  const std::vector<PairwiseResult> pairs = RingPairs(truth);
  const std::vector<FramePrior> priors = PriorsOut(truth);
  ASSERT_TRUE(engine_.Refine(pairs, priors, Lens()).ok()) << "the base case must be valid";

  const auto refused = [&](const std::vector<PairwiseResult>& p, const std::vector<FramePrior>& q,
                           const Intrinsics& lens, StatusCode code, const std::string& because) {
    const Result<GlobalSolution> answer = engine_.Refine(p, q, lens);
    EXPECT_FALSE(answer.ok()) << because;
    EXPECT_EQ(answer.status.code, code) << because;
    EXPECT_NE(answer.status.detail.find(because), std::string::npos)
        << "refused for \"" << answer.status.detail << "\", not \"" << because << "\"";
  };
  // Pairs that name only frames 0 to 3, so a change to the priors of the others is what is tested.
  const std::vector<PairwiseResult> firstFour{Pair(0, 1, truth), Pair(1, 2, truth),
                                              Pair(2, 3, truth)};

  refused({}, {}, Lens(), StatusCode::InvalidArgument, "no priors");

  std::vector<FramePrior> repeated = priors;
  repeated[5].frame = repeated[4].frame;
  refused(firstFour, repeated, Lens(), StatusCode::InvalidArgument, "has two priors");

  std::vector<FramePrior> unnamed = priors;
  unnamed[6].frame = FrameId{};
  refused(firstFour, unnamed, Lens(), StatusCode::InvalidArgument, "a prior names no frame");

  refused(pairs, priors, Intrinsics{}, StatusCode::InvalidArgument, "not a usable lens");
  // Wrong in one field only, so a check that reads only some of them is not enough.
  Intrinsics oneFieldOut = Lens();
  oneFieldOut.cy = oneFieldOut.height + 1.0;
  refused(pairs, priors, oneFieldOut, StatusCode::InvalidArgument, "not a usable lens");

  std::vector<PairwiseResult> stranger = pairs;
  stranger[3].b = Frame(99);
  refused(stranger, priors, Lens(), StatusCode::InvalidArgument, "names a frame with no prior");

  // Unaccepted too: a frame nobody gave a prior is the caller and the capture disagreeing about
  // which frames exist, not a measurement to disbelieve.
  stranger[3].accepted = false;
  refused(stranger, priors, Lens(), StatusCode::InvalidArgument, "names a frame with no prior");
  // And at the other end, which is looked up separately.
  std::vector<PairwiseResult> strangerFirst = pairs;
  strangerFirst[3].a = Frame(99);
  refused(strangerFirst, priors, Lens(), StatusCode::InvalidArgument, "names a frame with no prior");

  std::vector<PairwiseResult> self = pairs;
  self[3].b = self[3].a;
  refused(self, priors, Lens(), StatusCode::InvalidArgument, "to itself");
  self[3].accepted = false;
  refused(self, priors, Lens(), StatusCode::InvalidArgument, "to itself");

  std::vector<PairwiseResult> notRotation = pairs;
  notRotation[3].relativeRotation = Quat{0, 0, 0, 0};
  refused(notRotation, priors, Lens(), StatusCode::InvalidArgument, "carries no rotation");
  // Its counts written and its rotation not. Were the default the identity, an accepted pair nobody
  // finished would claim at full weight that its frames share an orientation, and on an open chain
  // every figure of the answer would read clean over a reconstruction thirty degrees out.
  PairwiseResult unfinished;
  unfinished.a = pairs[3].a;
  unfinished.b = pairs[3].b;
  unfinished.inliers = 100;
  unfinished.correspondences = 180;
  unfinished.accepted = true;
  std::vector<PairwiseResult> unwritten = pairs;
  unwritten[3] = unfinished;
  refused(unwritten, priors, Lens(), StatusCode::InvalidArgument, "carries no rotation");

  // Counts no engine fills in. Accepted means a share of the correspondences agree (ADR 0056), so
  // an accepted pair with no inliers contradicts itself — and weighed at zero it would be quietly
  // left out, its frames named prior-only or dropped although an accepted pair touches them. Zero
  // correspondences is what `PairwiseResult` calls a result no engine filled in.
  std::vector<PairwiseResult> counts = pairs;
  counts[3].inliers = -1;
  refused(counts, priors, Lens(), StatusCode::InvalidArgument, "counts no engine fills in");
  counts[3].inliers = 0;
  refused(counts, priors, Lens(), StatusCode::InvalidArgument, "counts no engine fills in");
  counts[3].inliers = 100;
  counts[3].correspondences = 0;
  refused(counts, priors, Lens(), StatusCode::InvalidArgument, "counts no engine fills in");
  counts[3].correspondences = 99;
  refused(counts, priors, Lens(), StatusCode::InvalidArgument, "counts no engine fills in");
  // And the boundary is not refused: every correspondence agreeing is what a frame registered
  // against itself answers with, and it is the best pair there is.
  counts[3].correspondences = 100;
  EXPECT_TRUE(engine_.Refine(counts, priors, Lens()).ok()) << "a pair all of whose matches agree";
  counts[3].correspondences = 0;

  // No prior is spelled with `confidence` zero and no other way. A confidence outside [0, 1], or
  // an orientation that is not a rotation where one is claimed, is a defect upstream; read as no
  // prior it would leave `priorsUsed` one short and name no frame.
  for (const double confidence : {-1.0, 1.5, std::nan("")}) {
    std::vector<FramePrior> outOfRange = priors;
    outOfRange[5].pose.confidence = confidence;
    refused(pairs, outOfRange, Lens(), StatusCode::InvalidArgument, "confidence outside");
  }
  for (const Quat& orientation : {Quat{0, 0, 0, 0}, Quat{std::nan(""), 0, 0, 0}}) {
    std::vector<FramePrior> broken = priors;
    broken[5].pose.orientation = orientation;
    refused(pairs, broken, Lens(), StatusCode::InvalidArgument, "an orientation that is not a rotation");
  }
  // At zero confidence the orientation is not read, so one that is not a rotation is no defect.
  std::vector<FramePrior> unread = priors;
  unread[5] = NoPrior(5);
  unread[5].pose.orientation = Quat{0, 0, 0, 0};
  EXPECT_TRUE(engine_.Refine(pairs, unread, Lens()).ok()) << "an unset pose is no prior";

  // Nothing measured which way the camera pointed: the same condition `ArmBurst` refuses, and with
  // the same code, since the remedy is the sensor and not the pixels.
  std::vector<FramePrior> unanchored = priors;
  for (FramePrior& prior : unanchored) prior.pose.confidence = 0.0;
  refused(pairs, unanchored, Lens(), StatusCode::FailedPrecondition, "no prior is");
  // But a broken prior among them is the caller's arithmetic, not the sensor.
  std::vector<FramePrior> brokenAmongUnanchored = unanchored;
  brokenAmongUnanchored[5].pose.confidence = std::nan("");
  refused(pairs, brokenAmongUnanchored, Lens(), StatusCode::InvalidArgument, "confidence outside");

  // A malformed pair is the caller's defect whatever the priors say: with none of them anchored it
  // is still refused as what it is, not as the capture condition.
  refused(stranger, unanchored, Lens(), StatusCode::InvalidArgument, "names a frame with no prior");
  refused(counts, unanchored, Lens(), StatusCode::InvalidArgument, "counts no engine fills in");
}

// A lens with nothing to correct but its focal length, which is the only field `Refine` fits.
Intrinsics TrueLens() {
  Intrinsics lens;
  lens.fx = 500;
  lens.fy = 500;
  lens.cx = 320;
  lens.cy = 240;
  lens.width = 640;
  lens.height = 480;
  return lens;
}

Intrinsics Scaled(Intrinsics lens, double scale) {
  lens.fx *= scale;
  lens.fy *= scale;
  return lens;
}

// The matches an exact `EstimatePairwise` would carry: a grid of pixels in `a`, through the true
// lens to a direction, into `b`'s camera by the true relative rotation, and back out through the
// same lens. Only the ones that land inside `b` are kept, as a real overlap would.
//
// The pair's own rotation is left half a degree out, as one fitted under another lens would be,
// so an answer that kept it rather than refitting from the matches cannot pass for one that did.
// Frame `a` seen through `lensA` and `b` through `lensB`, for frames held different ways round.
PairwiseResult Matched(int a, int b, const std::vector<Quat>& truth, const Intrinsics& lensA,
                       const Intrinsics& lensB) {
  PairwiseResult pair = Pair(a, b, truth);
  const Quat exact = pair.relativeRotation;
  for (int row = 1; row < 12; ++row) {
    for (int column = 1; column < 16; ++column) {
      const Pixel from{lensA.width * column / 16.0, lensA.height * row / 12.0};
      const UnprojectedDirection direction = Unproject(lensA, from);
      if (!direction.valid) continue;
      const ProjectedPixel to = Project(lensB, Rotate(exact, direction.direction));
      if (!to.valid || to.pixel.x < 0 || to.pixel.y < 0 || to.pixel.x >= lensB.width ||
          to.pixel.y >= lensB.height) {
        continue;
      }
      pair.inlierMatches.push_back(
          PixelMatch{static_cast<float>(from.x), static_cast<float>(from.y),
                     static_cast<float>(to.pixel.x), static_cast<float>(to.pixel.y)});
    }
  }
  pair.inliers = static_cast<int32_t>(pair.inlierMatches.size());
  pair.correspondences = pair.inliers + 20;
  pair.relativeRotation = Normalize(Multiply(exact, FromAxisAngle(Vec3{1, 0, 0}, 0.5 / kDegPerRad)));
  return pair;
}

PairwiseResult Matched(int a, int b, const std::vector<Quat>& truth, const Intrinsics& lens) {
  return Matched(a, b, truth, lens, lens);
}

// The same pair from matches that keep to one spot, `share` as far apart as they were.
PairwiseResult Crowded(PairwiseResult pair, const std::vector<Quat>& truth, const Intrinsics& lens,
                       double share) {
  const Quat exact = Normalize(Multiply(Conjugate(truth[pair.b.value - Frame(0).value]),
                                        truth[pair.a.value - Frame(0).value]));
  const PixelMatch spot = pair.inlierMatches[pair.inlierMatches.size() / 2];
  for (PixelMatch& match : pair.inlierMatches) {
    const Pixel from{spot.ax + share * (match.ax - spot.ax), spot.ay + share * (match.ay - spot.ay)};
    const Pixel to = Project(lens, Rotate(exact, Unproject(lens, from).direction)).pixel;
    match = PixelMatch{static_cast<float>(from.x), static_cast<float>(from.y),
                       static_cast<float>(to.x), static_cast<float>(to.y)};
  }
  return pair;
}

// The same pair with the turn its matches make under a lens that is not the one they were taken with. Each
// step turns `a`'s directions by what `b`'s are still off by, and at the best turn that is nothing.
PairwiseResult MeasuredUnder(PairwiseResult pair, const Intrinsics& lens) {
  for (int step = 0; step < 300; ++step) {
    Vec3 off{0, 0, 0};
    for (const PixelMatch& match : pair.inlierMatches) {
      const Vec3 a =
          Rotate(pair.relativeRotation, Unproject(lens, Pixel{match.ax, match.ay}).direction);
      const Vec3 b = Unproject(lens, Pixel{match.bx, match.by}).direction;
      off.x += a.y * b.z - a.z * b.y;
      off.y += a.z * b.x - a.x * b.z;
      off.z += a.x * b.y - a.y * b.x;
    }
    const double by = std::hypot(off.x, off.y, off.z) / static_cast<double>(pair.inlierMatches.size());
    if (by < 1e-12) break;
    pair.relativeRotation = Normalize(Multiply(FromAxisAngle(off, by), pair.relativeRotation));
  }
  return pair;
}

std::vector<PairwiseResult> MatchedRing(const std::vector<Quat>& truth, const Intrinsics& lens) {
  std::vector<PairwiseResult> pairs;
  const int n = static_cast<int>(truth.size());
  for (int i = 0; i < n; ++i) pairs.push_back(Matched(i, (i + 1) % n, truth, lens));
  return pairs;
}

/**
 * A focal length eight percent out is fitted from a ring of exact matches, and only the focal
 * length moves (ADR 0066).
 *
 * Eight percent both ways, because a search that only ever looks one way from its start passes one
 * of them. And a ring turning about the horizontal axis as well as one turning about the vertical:
 * a turn about the vertical moves the image sideways and sees only `fx`, so a search that scaled
 * `fx` alone passed on that ring by itself. The matches are exact, so what is left is the search's own tolerance; the rotations
 * come back to the truth because they are refitted under the fitted lens, which a solve that fitted
 * the lens and kept the pairs' own rotations would not do.
 *
 * **And a loop need not wrap.** Three frames turning about one axis were expected to close under any
 * focal length, since scaling three angles that sum to zero leaves them summing to zero — and this
 * test first asserted the triangle was passed through. It came back fitted, to 499.9967 of 500:
 * under a pinhole a turn moves a pixel by the tangent of its angle, not by the angle, so refitted
 * under the wrong focal length a thirty-degree pair and a sixty-degree one are not scaled alike
 * — 2 x 32.324 against 64.220 in a reviewer's rebuild — and the triangle stops closing. Not by
 * tilting: the refitted axes stay exactly vertical. A lone triangle sees the focal length only that
 * faintly, though, and read through a lens model good to a thousandth of the focal length it is not
 * precise enough to take (`ALoopTooRoughToFitDoesNotOverrideTheLensHandedIn`); a grid of such loops, none wrapping,
 * is.
 */
TEST_F(Refine, AFocalLengthOutIsFittedFromTheRing) {
  const std::vector<Quat> truth = Ring();
  const Intrinsics lens = TrueLens();
  const std::vector<PairwiseResult> ring = MatchedRing(truth, lens);
  for (const PairwiseResult& pair : ring) ASSERT_GE(pair.inlierMatches.size(), 20u);
  // Two rows of four, thirty degrees apart each way: four loops, and none of them wraps.
  std::vector<Quat> grid;
  for (int row = 0; row < 2; ++row) {
    for (int column = 0; column < 4; ++column) {
      grid.push_back(Normalize(Multiply(AboutY(30.0 * column), AboutX(-30.0 * row))));
    }
  }
  std::vector<PairwiseResult> gridPairs;
  for (int row = 0; row < 2; ++row) {
    for (int column = 0; column < 3; ++column) {
      gridPairs.push_back(Matched(row * 4 + column, row * 4 + column + 1, grid, lens));
    }
  }
  for (int column = 0; column < 4; ++column) {
    gridPairs.push_back(Matched(column, 4 + column, grid, lens));
  }

  std::vector<Quat> tumbling;
  for (int i = 0; i < kFrames; ++i) tumbling.push_back(AboutX(360.0 * i / kFrames));
  // A lens whose two focal lengths differ, so fitting one of them and copying it is not enough.
  Intrinsics tall = lens;
  tall.fy = 540;
  const std::vector<PairwiseResult> pitched = MatchedRing(tumbling, tall);
  for (const PairwiseResult& pair : pitched) ASSERT_GE(pair.inlierMatches.size(), 20u);
  // And a lens that distorts in every term, so a trial that dropped the distortion, or a fit that
  // returned the lens without any one of them, is wrong by more than the tolerance.
  Intrinsics barrel = lens;
  barrel.k1 = -0.1;
  barrel.k2 = 0.02;
  barrel.k3 = -0.003;
  barrel.p1 = 4e-4;
  barrel.p2 = -3e-4;
  const std::vector<PairwiseResult> distorted = MatchedRing(truth, barrel);
  for (const PairwiseResult& pair : distorted) ASSERT_GE(pair.inlierMatches.size(), 20u);
  // And a pair with exactly three matches, the fewest a fit is taken on, spread across the overlap.
  std::vector<PairwiseResult> three = ring;
  const std::vector<PixelMatch> all = three[4].inlierMatches;
  three[4].inlierMatches = {all.front(), all[all.size() / 2], all.back()};
  three[4].inliers = 3;

  const struct {
    std::vector<PairwiseResult> pairs;
    std::vector<Quat> truth;
    Intrinsics lens;
    int placed;
  } shapes[] = {{ring, truth, lens, kFrames},
                {gridPairs, grid, lens, 8},
                {pitched, tumbling, tall, kFrames},
                {distorted, truth, barrel, kFrames},
                {three, truth, lens, kFrames}};
  for (const auto& [pairs, truth, lens, placed] : shapes)
  for (const double scale : {0.92, 1.08}) {
    Intrinsics initial = Scaled(lens, scale);
    initial.rollingShutterLineTimeNs = 15000;
    const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), initial);
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    const GlobalSolution& solution = solved.value;
    EXPECT_NEAR(solution.focalScale * scale, 1.0, 3e-5) << scale;
      // Within 9.1e-6 of the truth in every case measured, which is the search's own resolution:
    // three times that, so a tolerance ten times looser does not pass.
    EXPECT_NEAR(solution.intrinsics.fx / lens.fx, 1.0, 3e-5) << scale;
    EXPECT_NEAR(solution.intrinsics.fy / lens.fy, 1.0, 3e-5) << scale;
    EXPECT_EQ(solution.intrinsics.k1, initial.k1) << scale;
    EXPECT_EQ(solution.intrinsics.k2, initial.k2) << scale;
    EXPECT_EQ(solution.intrinsics.k3, initial.k3) << scale;
    EXPECT_EQ(solution.intrinsics.p1, initial.p1) << scale;
    EXPECT_EQ(solution.intrinsics.p2, initial.p2) << scale;
    EXPECT_EQ(solution.intrinsics.cx, initial.cx);
    EXPECT_EQ(solution.intrinsics.cy, initial.cy);
    EXPECT_EQ(solution.intrinsics.width, initial.width);
    EXPECT_EQ(solution.intrinsics.height, initial.height);
    EXPECT_EQ(solution.intrinsics.rollingShutterLineTimeNs, initial.rollingShutterLineTimeNs);

    // Scored over the frames the pairs place.
    const std::vector<Quat> placedTruth(truth.begin(), truth.begin() + placed);
    const std::vector<Quat> placedSolved(solution.rotations.begin(),
                                         solution.rotations.begin() + placed);
    const test::RotationScore shape = test::ScoreRotations(placedSolved, placedTruth);
    ASSERT_TRUE(shape.valid);
    EXPECT_LT(shape.maxDeg, 0.01) << scale;
    EXPECT_LT(solution.maxEdgeErrorDeg, 0.01) << scale;
  }

  // Just inside each end of the bracket, so a search narrower than 0.7 to 1.4 is caught here, as a
  // wider one is by the rows just past it in `ALensNothingCanSeeIsPassedThrough`.
  for (const double scale : {1.0 / 0.705, 1.0 / 1.39}) {
    const Result<GlobalSolution> solved = engine_.Refine(ring, PriorsOut(truth), Scaled(lens, scale));
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    EXPECT_TRUE(Fitted(solved.value)) << scale;
    EXPECT_NEAR(solved.value.intrinsics.fx / lens.fx, 1.0, 3e-5) << scale;
  }
}

/**
 * Under a guessed lens the right pairs of a capture that is not a whole sphere do not fit together, and
 * the one that fits least looks wrong. Under the lens fitted none does, and all are used.
 *
 * Two rows of five, each frame paired with its neighbours and across the corners.
 */
TEST_F(Refine, ARightPairThatOnlyTheGuessedLensContradictsIsUsed) {
  constexpr int kColumns = 5;
  std::vector<Quat> truth;
  for (int row = 0; row < 2; ++row) {
    for (int column = 0; column < kColumns; ++column) {
      truth.push_back(Normalize(Multiply(AboutY(30.0 * column), AboutX(30.0 * row))));
    }
  }
  for (const double scale : {0.95, 1.05}) {
    const Intrinsics guess = Scaled(TrueLens(), scale);
    std::vector<PairwiseResult> pairs;
    for (int a = 0; a < 2 * kColumns; ++a) {
      for (int b = a + 1; b < 2 * kColumns; ++b) {
        if (std::abs(a % kColumns - b % kColumns) > 1) continue;
        pairs.push_back(MeasuredUnder(Matched(a, b, truth, TrueLens()), guess));
      }
    }
    const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), guess);
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    EXPECT_TRUE(Fitted(solved.value)) << scale;
    EXPECT_EQ(solved.value.pairsLeftOut, 0) << scale;
    EXPECT_EQ(solved.value.edgesUsed, static_cast<int32_t>(pairs.size())) << scale;

    // One without matches has the turn it came with under any lens, here the right one, which the guess
    // contradicts most of all. Taken back, it allows no second fit, and the first stands.
    pairs.push_back(Pair(0, 3, truth));
    const Result<GlobalSolution> more = engine_.Refine(pairs, PriorsOut(truth), guess);
    ASSERT_TRUE(more.ok()) << more.status.detail;
    EXPECT_NEAR(more.value.focalScale * scale, 1, 1e-3) << scale;
    EXPECT_EQ(more.value.pairsLeftOut, 0) << scale;
    EXPECT_EQ(more.value.edgesUsed, static_cast<int32_t>(pairs.size())) << scale;
  }
}

/**
 * A frame hung by two pairs whose matches crowd one spot does not move the focal length the other pairs
 * fix. Its two pairs close a loop, and disagree by what noise makes of so few directions.
 */
TEST_F(Refine, PairsOfCrowdedMatchesDoNotMoveTheFocalLength) {
  const Intrinsics lens = TrueLens();
  const std::vector<Quat> ring = Ring();
  std::vector<Quat> truth = ring;
  truth.push_back(Normalize(Multiply(AboutY(30), AboutX(30))));
  const std::vector<PairwiseResult> pairs = MatchedRing(ring, lens);
  std::vector<PairwiseResult> more = pairs;
  for (const int below : {0, 2}) {
    more.push_back(Crowded(Matched(below, kFrames, truth, lens), truth, lens, 0.02));
  }
  for (uint32_t seed = 1; seed <= 5; ++seed) {
    // The noise is drawn pair by pair, so the ring's is the same in both.
    const Result<GlobalSolution> without = engine_.Refine(test::WithNoise(pairs, 0.5, seed, lens),
                                                          PriorsOut(ring), Scaled(lens, 0.95));
    const Result<GlobalSolution> with = engine_.Refine(test::WithNoise(more, 0.5, seed, lens),
                                                       PriorsOut(truth), Scaled(lens, 0.95));
    ASSERT_TRUE(without.ok() && with.ok()) << without.status.detail << with.status.detail;
    EXPECT_TRUE(Fitted(without.value)) << seed;
    EXPECT_NEAR(with.value.focalScale, without.value.focalScale, 2e-5) << seed;
  }
}

/**
 * A wrong pair hides behind a wrong lens, which puts every pair out, and is found once the lens is
 * fitted. The fit is then made again without it.
 */
TEST_F(Refine, AWrongPairIsFoundUnderTheFittedLens) {
  const std::vector<Quat> truth = Ring();
  std::vector<PairwiseResult> pairs;
  for (int i = 0; i < kFrames; ++i) {
    for (const int step : {1, 2}) {
      // One tilted, as if its matches were of something a little way up.
      const bool wrong = i == 0 && step == 2;
      std::vector<Quat> seen = truth;
      if (wrong) seen[2] = Normalize(Multiply(truth[2], AboutX(4)));
      PairwiseResult pair = Matched(i, (i + step) % kFrames, seen, TrueLens());
      // What the matches say of the turn under a lens a tenth short, more or less.
      pair.relativeRotation = Normalize(Multiply(AboutY(-33.0 * step), AboutX(wrong ? -4 : 0)));
      pairs.push_back(pair);
    }
  }
  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), Scaled(TrueLens(), 0.9));
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_EQ(solved.value.pairsLeftOut, 1);
  // The fit made with the wrong pair is 0.04 out.
  EXPECT_NEAR(solved.value.intrinsics.fx, 500.0, 0.01);
  EXPECT_LT(test::ScoreRotations(solved.value.rotations, truth).maxDeg, 0.02);
}

/**
 * A ring with every other frame taken with the phone turned a quarter, so those frames came back
 * the other way round (ADR 0082). Their matches are pixels of the turned frame, read through the
 * lens turned with it: read through the lens as handed in, the focal lengths swap and the centre
 * moves, and nothing fits. The lens is taller than it is wide, so a reading that swapped nothing
 * fits neither focal length.
 */
TEST_F(Refine, AFrameTurnedAQuarterIsReadThroughTheLensTurnedWithIt) {
  Intrinsics lens = TrueLens();
  lens.fy = 540;
  // Spelled out rather than asked of `LensForFrame`, so a turn that reads the matches wrong cannot
  // also make them.
  Intrinsics turned = lens;
  turned.fx = lens.fy;
  turned.fy = lens.fx;
  turned.cx = lens.cy;
  turned.cy = lens.cx;
  turned.width = lens.height;
  turned.height = lens.width;
  std::vector<Quat> truth = Ring();
  const Quat quarter = FromAxisAngle(Vec3{0, 0, 1}, std::numbers::pi / 2.0);
  for (size_t i = 1; i < truth.size(); i += 2) truth[i] = Normalize(Multiply(truth[i], quarter));
  const auto lensOf = [&](int i) { return i % 2 == 1 ? turned : lens; };
  std::vector<PairwiseResult> pairs;
  for (int i = 0; i < kFrames; ++i) {
    const int next = (i + 1) % kFrames;
    pairs.push_back(Matched(i, next, truth, lensOf(i), lensOf(next)));
    ASSERT_GE(pairs.back().inlierMatches.size(), 20u) << i;
  }
  std::vector<FramePrior> priors = PriorsOut(truth);
  for (size_t i = 1; i < priors.size(); i += 2) {
    priors[i].width = turned.width;
    priors[i].height = turned.height;
  }

  for (const double scale : {0.92, 1.08}) {
    const Result<GlobalSolution> solved = engine_.Refine(pairs, priors, Scaled(lens, scale));
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    EXPECT_TRUE(Fitted(solved.value)) << scale;
    EXPECT_NEAR(solved.value.intrinsics.fx / lens.fx, 1.0, 3e-5) << scale;
    EXPECT_NEAR(solved.value.intrinsics.fy / lens.fy, 1.0, 3e-5) << scale;
    EXPECT_EQ(solved.value.intrinsics.width, lens.width) << "the answer is the lens handed in";
    const test::RotationScore shape = test::ScoreRotations(solved.value.rotations, truth);
    ASSERT_TRUE(shape.valid);
    EXPECT_LT(shape.maxDeg, 0.01) << scale;
  }

  // And a match is kept for the search only where it has a direction at the shortest focal length
  // tried, read as its frame was held. Under a barrel lens folding at 0.86 of that focal length, a
  // pixel near the top of a turned frame is 0.98 from its centre and has none; read as though the
  // frame were not turned, it is 0.77 from where the centre would be, and would be kept, and the
  // search's shortest trial would then fail on it, leaving the lens unfitted.
  Intrinsics barrel = TrueLens();
  barrel.k1 = -0.2;
  Intrinsics barrelTurned = barrel;
  barrelTurned.cx = barrel.cy;
  barrelTurned.cy = barrel.cx;
  barrelTurned.width = barrel.height;
  barrelTurned.height = barrel.width;
  const auto barrelOf = [&](int i) { return i % 2 == 1 ? barrelTurned : barrel; };
  std::vector<PairwiseResult> barrelPairs;
  for (int i = 0; i < kFrames; ++i) {
    const int next = (i + 1) % kFrames;
    barrelPairs.push_back(Matched(i, next, truth, barrelOf(i), barrelOf(next)));
  }
  ASSERT_EQ(barrelPairs[1].a, Frame(1)) << "the premise: frame 1 is the turned one";
  barrelPairs[1].inlierMatches.push_back(PixelMatch{240.0f, 5.0f, 320.0f, 240.0f});
  barrelPairs[1].inliers += 1;
  barrelPairs[1].correspondences += 1;
  const Result<GlobalSolution> folded = engine_.Refine(barrelPairs, priors, Scaled(barrel, 0.92));
  ASSERT_TRUE(folded.ok()) << folded.status.detail;
  EXPECT_TRUE(Fitted(folded.value));
  EXPECT_NEAR(folded.value.intrinsics.fx / barrel.fx, 1.0, 3e-5);
}

/**
 * A frame whose shape is neither the lens's nor the lens's turned a quarter has pixels the lens
 * cannot read, so its pairs' matches mean nothing; and so does one turned under a lens that reads
 * differently turned one way than the other, which the frame's shape cannot say.
 */
TEST_F(Refine, AFrameTheLensCannotBeReadThroughIsRefused) {
  const std::vector<Quat> truth = Ring();
  const std::vector<PairwiseResult> pairs = RingPairs(truth);
  const std::vector<FramePrior> priors = PriorsOut(truth);
  ASSERT_TRUE(engine_.Refine(pairs, priors, TrueLens()).ok()) << "the premise";
  const auto refusedSaying = [&](std::vector<FramePrior> shaped, const Intrinsics& lens,
                                 const char* why) {
    const Result<GlobalSolution> solved = engine_.Refine(pairs, shaped, lens);
    EXPECT_EQ(solved.status.code, StatusCode::InvalidArgument) << why;
    EXPECT_NE(solved.status.detail.find("another shape than the lens"), std::string::npos)
        << why << ": " << solved.status.detail;
  };
  std::vector<FramePrior> unshaped = priors;
  unshaped[3].width = 0;
  unshaped[3].height = 0;
  refusedSaying(unshaped, TrueLens(), "a frame with no shape");
  std::vector<FramePrior> other = priors;
  other[3].width = 800;
  refusedSaying(other, TrueLens(), "a frame of another shape");
  std::vector<FramePrior> turnedFrame = priors;
  turnedFrame[3].width = 480;
  turnedFrame[3].height = 640;
  ASSERT_TRUE(engine_.Refine(pairs, turnedFrame, TrueLens()).ok()) << "the premise: it turns";
  Intrinsics rolling = TrueLens();
  rolling.rollingShutterLineTimeNs = 15000;
  refusedSaying(turnedFrame, rolling, "a turned frame under a rolling shutter");
  Intrinsics offCentre = TrueLens();
  offCentre.cx = 330;
  refusedSaying(turnedFrame, offCentre, "a turned frame under an off-centre lens");

  // And a shape the lens reads that is not the one its matches were measured in: a frame declared
  // turned whose matches run past the turned frame's edge would be read the wrong way round, and
  // solved, degrees out.
  const std::vector<PairwiseResult> matched = MatchedRing(truth, TrueLens());
  ASSERT_TRUE(engine_.Refine(matched, priors, TrueLens()).ok()) << "the premise";
  const Result<GlobalSolution> misdeclared = engine_.Refine(matched, turnedFrame, TrueLens());
  EXPECT_EQ(misdeclared.status.code, StatusCode::InvalidArgument);
  EXPECT_NE(misdeclared.status.detail.find("outside the frame"), std::string::npos)
      << misdeclared.status.detail;
}

/**
 * Where nothing can see the focal length, the lens comes back as it was given, every field of it,
 * and says it was not fitted.
 *
 * An open chain agrees with itself under any focal length. A pair with no matches cannot be
 * refitted under another lens at all, and one with two is refused as surely: Kabsch fits a rotation
 * from two, but with nothing to check them against. And an answer outside the range the search may
 * look in is the search reporting its own bracket, not the lens.
 */
TEST_F(Refine, ALensNothingCanSeeIsPassedThrough) {
  const std::vector<Quat> truth = Ring();
  const Intrinsics lens = TrueLens();
  const std::vector<PairwiseResult> ring = MatchedRing(truth, lens);

  std::vector<PairwiseResult> chain = ring;
  chain.pop_back();
  // A pair measured twice agrees with itself under any focal length, so it is no loop.
  std::vector<PairwiseResult> twice = chain;
  twice.push_back(chain[3]);
  // And measured the other way round, which is the same two frames.
  std::vector<PairwiseResult> reversed = chain;
  reversed.push_back(Matched(4, 3, truth, lens));
  std::vector<PairwiseResult> unmatched = ring;
  unmatched[4].inlierMatches.clear();
  unmatched[4].inliers = 100;
  unmatched[4].correspondences = 180;
  // Two matches, which `KabschRotation` would take, so only `Refine`'s own floor refuses them.
  std::vector<PairwiseResult> twoMatches = ring;
  twoMatches[4].inlierMatches.resize(2);
  twoMatches[4].inliers = 2;
  // And beside a ring that closes without it, so a thin pair that was dropped rather than refused
  // would leave a loop to fit on.
  std::vector<PairwiseResult> twoMatchChord = ring;
  twoMatchChord.push_back(Matched(0, 2, truth, lens));
  twoMatchChord.back().inlierMatches.resize(2);
  twoMatchChord.back().inliers = 2;

  // An open chain beside a closed triangle of frames nothing anchors. The solve leaves the triangle
  // unplaced, so the loop is not one the fit may score: counted, it let the chain's priors fit the
  // lens to 502.7 of 500 under an earlier rule (a reviewer's probe) — a least that is the priors'
  // rather than the pixels', which is what the loop check exists to refuse.
  std::vector<Quat> islandTruth = truth;
  islandTruth.insert(islandTruth.end(), truth.begin(), truth.begin() + 3);
  std::vector<PairwiseResult> chainAndIsland = chain;
  chainAndIsland.push_back(Matched(kFrames, kFrames + 1, islandTruth, lens));
  chainAndIsland.push_back(Matched(kFrames + 1, kFrames + 2, islandTruth, lens));
  chainAndIsland.push_back(Matched(kFrames + 2, kFrames, islandTruth, lens));
  std::vector<FramePrior> islandPriors = PriorsOut(truth);
  for (int i = kFrames; i < kFrames + 3; ++i) islandPriors.push_back(NoPrior(i));

  // A loop of turns about the viewing axis: every pixel wheels about the centre by the same angle
  // under any focal length, so the cost is flat and there is no least to find.
  std::vector<Quat> rolling;
  for (int i = 0; i < kFrames; ++i) {
    rolling.push_back(FromAxisAngle(Vec3{0, 0, 1}, 2.0 * std::numbers::pi * i / kFrames));
  }
  const std::vector<PairwiseResult> rolled = MatchedRing(rolling, lens);

  const std::vector<FramePrior> priors = PriorsOut(truth);
  const struct {
    std::vector<PairwiseResult> pairs;
    std::vector<FramePrior> priors;
    double scale;
    const char* why;
  } cases[] = {{chain, priors, 1.08, "an open chain"},
               {twice, priors, 1.08, "an open chain with a pair measured twice"},
               {reversed, priors, 1.08, "an open chain with a pair measured both ways"},
               {unmatched, priors, 1.08, "a pair with no matches"},
               {twoMatches, priors, 1.08, "a pair with two matches"},
               {twoMatches, priors, 0.92, "a pair with two matches, short"},
               {twoMatchChord, priors, 1.08, "a ring with a two-match chord"},
               {chainAndIsland, islandPriors, 1.08, "an open chain beside an unplaced loop"},
               {chainAndIsland, islandPriors, 0.92, "an open chain beside an unplaced loop, short"},
               {rolled, PriorsOut(rolling), 1.08, "a loop about the viewing axis"},
               // Each end of the bracket on its own, since each half of the rise test looks only
               // one way: at a least on the long end the cost short of it rises and past it falls.
               // Nothing else refuses these — the lens handed in is hundreds of the least's
               // standard deviations from it — and the rows further out are the same refusal from
               // a truth well past the end.
               {ring, priors, 1.0 / 1.41, "a focal length just past the long end of the search"},
               {ring, priors, 1.0 / 0.695, "a focal length just past the short end of the search"},
               {ring, priors, 1.0 / 1.6, "a focal length past the long end of the search"},
               {ring, priors, 1.0 / 0.6, "a focal length past the short end of the search"},
               {ring, priors, 2.5, "a focal length far outside the search"}};
  for (const auto& [pairs, poses, scale, why] : cases) {
    // Every field away from its default, so passing each through is told apart from resetting
    // it — the distortion small enough that the fit decision is still about the focal length.
    Intrinsics initial = Scaled(lens, scale);
    initial.k1 = -1e-3;
    initial.k2 = 2e-4;
    initial.k3 = -3e-5;
    initial.p1 = 4e-5;
    initial.p2 = -5e-5;
    initial.rollingShutterLineTimeNs = 15000;
    const Result<GlobalSolution> solved = engine_.Refine(pairs, poses, initial);
    ASSERT_TRUE(solved.ok()) << why << ": " << solved.status.detail;
    EXPECT_FALSE(Fitted(solved.value)) << why;
    const Intrinsics& out = solved.value.intrinsics;
    EXPECT_EQ(out.fx, initial.fx) << why;
    EXPECT_EQ(out.fy, initial.fy) << why;
    EXPECT_EQ(out.cx, initial.cx) << why;
    EXPECT_EQ(out.cy, initial.cy) << why;
    EXPECT_EQ(out.k1, initial.k1) << why;
    EXPECT_EQ(out.k2, initial.k2) << why;
    EXPECT_EQ(out.k3, initial.k3) << why;
    EXPECT_EQ(out.p1, initial.p1) << why;
    EXPECT_EQ(out.p2, initial.p2) << why;
    EXPECT_EQ(out.width, initial.width) << why;
    EXPECT_EQ(out.height, initial.height) << why;
    EXPECT_EQ(out.rollingShutterLineTimeNs, initial.rollingShutterLineTimeNs) << why;
    // And the rotations are the solve of the pairs' own rotations, not of a trial's: how far the
    // answer says it leaves them is how far it does.
    const std::vector<FrameId>& placed = solved.value.frames;
    const auto at = [&](const FrameId& frame) {
      return static_cast<size_t>(std::find(placed.begin(), placed.end(), frame) - placed.begin());
    };
    double furthest = 0.0;
    for (const PairwiseResult& pair : pairs) {
      if (at(pair.a) == placed.size()) continue;
      const Quat between = Multiply(Conjugate(solved.value.rotations[at(pair.b)]),
                                    solved.value.rotations[at(pair.a)]);
      furthest = std::max(furthest, SeparationDeg(Normalize(between), pair.relativeRotation));
    }
    EXPECT_NEAR(solved.value.maxEdgeErrorDeg, furthest, 1e-9) << why;
  }
}

// The shapes the noisy tests share: the ring, the ring with its closing pair swapped for one that
// skips a frame — its one loop thirty and thirty degrees against sixty — a triangle, and two rows of
// four thirty degrees apart each way, four loops none of which wraps.
struct NoisyShapes {
  std::vector<Quat> truth = Ring();
  std::vector<Quat> grid;
  std::vector<PairwiseResult> ring, skipping, triangle, gridPairs;
  NoisyShapes() {
    const Intrinsics lens = TrueLens();
    ring = MatchedRing(truth, lens);
    skipping = ring;
    skipping.pop_back();
    skipping.push_back(Matched(0, 2, truth, lens));
    triangle = {Matched(0, 1, truth, lens), Matched(1, 2, truth, lens), Matched(2, 0, truth, lens)};
    for (int row = 0; row < 2; ++row) {
      for (int column = 0; column < 4; ++column) {
        grid.push_back(Normalize(Multiply(AboutY(30.0 * column), AboutX(-30.0 * row))));
      }
    }
    for (int row = 0; row < 2; ++row) {
      for (int column = 0; column < 3; ++column) {
        gridPairs.push_back(Matched(row * 4 + column, row * 4 + column + 1, grid, lens));
      }
    }
    for (int column = 0; column < 4; ++column) {
      gridPairs.push_back(Matched(column, 4 + column, grid, lens));
    }
  }
};

/**
 * A loop too small to see the focal length through the pairs' noise is not a fit, and a ring or a
 * grid carrying the same noise is.
 *
 * Handed the right lens, with 0.8 px of noise on every match — ORB's pair residual on the photograph
 * ring — the skipping ring was fitted every time and up to 1.5% out, the rotations ten times worse
 * than the right lens gave them and the edge error reading clean (round 3). A rule that asked the
 * cost to double within half a percent of its least then took it in six seeds of two hundred, seed
 * 101 among them at 2.2% out (round 4): the cost at the least is the loops' residual, which is
 * independent of how far the noise moved the least, so judging by it selects nothing. Judged by the
 * precision the pairs' own residuals give, the skipping ring and the triangle sit at 0.39% or worse
 * at 0.4 px and the grid at 0.15% or better at 0.8, in every seed — so a handful of seeds decides it,
 * and seed 101 is here for the record. The ring and the grid are the other half: a rule that refused
 * every noisy fit would pass the first half alone.
 */
TEST_F(Refine, ALoopTooSmallToSeeThroughTheNoiseIsNotAFit) {
  const NoisyShapes shapes;
  const Intrinsics lens = TrueLens();
  for (const uint32_t seed : {1u, 2u, 3u, 4u, 5u, 6u, 101u}) {
    for (const auto& [pairs, poses, sigma, fits, why] :
         {std::tuple{shapes.skipping, shapes.truth, 0.8, false, "a ring whose one loop skips a frame"},
          std::tuple{shapes.skipping, shapes.truth, 0.4, false, "the same, at 0.4 px"},
          std::tuple{shapes.triangle, shapes.truth, 0.8, false, "a triangle"},
          std::tuple{shapes.triangle, shapes.truth, 0.4, false, "a triangle, at 0.4 px"},
          std::tuple{shapes.gridPairs, shapes.grid, 0.8, true, "a grid"},
          // Precise to 0.33% at the best: a spread that counted every axis of a pair's rotation as
          // well measured as the two across its view read it three times tighter, and took it.
          std::tuple{shapes.gridPairs, shapes.grid, 2.0, false, "a grid, at 2 px"},
          std::tuple{shapes.ring, shapes.truth, 0.8, true, "a ring"}}) {
      const Result<GlobalSolution> solved =
          engine_.Refine(test::WithNoise(pairs, sigma, seed, TrueLens()), PriorsOut(poses), lens);
      ASSERT_TRUE(solved.ok()) << why << ": " << solved.status.detail;
      EXPECT_EQ(Fitted(solved.value), fits) << why << ", seed " << seed;
      if (fits) {
        // 0.39% in the worst of two hundred of the grid's seeds, 0.03% in the ring's.
        EXPECT_NEAR(solved.value.intrinsics.fx / lens.fx, 1.0, 0.006) << why << ", seed " << seed;
      } else {
        EXPECT_EQ(solved.value.intrinsics.fx, lens.fx) << why << ", seed " << seed;
      }
    }
  }
}

/**
 * One noisy pair of a ring is enough for its focal scale not to be taken, however quiet the rest.
 *
 * The solve puts the loop's misfit where the pairs say least. Pooled with the others' noise this pair's
 * would be hidden, and every seed would be fitted, up to 0.8% out.
 */
TEST_F(Refine, ANoisyThinPairIsWeighedByItsOwnNoise) {
  const NoisyShapes shapes;
  const Intrinsics lens = TrueLens();
  PairwiseResult thin = shapes.ring[0];
  thin.inlierMatches.resize(15);
  thin.inliers = 15;
  for (const uint32_t seed : {1u, 2u, 3u, 4u, 5u, 6u}) {
    std::vector<PairwiseResult> pairs = test::WithNoise(shapes.ring, 0.8, seed, TrueLens());
    pairs[0] = test::WithNoise({thin}, 16.0, seed + 1000, TrueLens())[0];
    const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(shapes.truth), lens);
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    EXPECT_FALSE(Fitted(solved.value)) << "seed " << seed;
  }
}

/**
 * And a pair that reads quieter than the rest is no surer than them: three matches can agree by luck,
 * and taken at its word this pair would have half of these rings fitted.
 */
TEST_F(Refine, AThinPairThatHappensToAgreeIsNoSurerThanTheRest) {
  const NoisyShapes shapes;
  for (const uint32_t seed : {1u, 2u, 3u, 4u, 5u, 6u}) {
    std::vector<PairwiseResult> pairs = test::WithNoise(shapes.ring, 1.5, seed, TrueLens());
    pairs[0].inlierMatches.resize(3);
    pairs[0].inliers = 3;
    const Result<GlobalSolution> solved =
        engine_.Refine(pairs, PriorsOut(shapes.truth), TrueLens());
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    EXPECT_FALSE(Fitted(solved.value)) << "seed " << seed;
  }
}

/**
 * A pair measured both ways is one measurement: the grid at 1.5 px is too loose to be fitted and stays
 * so with every pair also carried the other way round, and at 1 px it is precise enough either way.
 */
TEST_F(Refine, APairMeasuredBothWaysIsNotTwiceAsSure) {
  const NoisyShapes shapes;
  const Intrinsics lens = TrueLens();
  for (const auto& [sigma, fits] : {std::pair{1.5, false}, std::pair{1.0, true}}) {
    for (const uint32_t seed : {1u, 2u, 3u, 4u, 5u, 6u}) {
      std::vector<PairwiseResult> pairs = test::WithNoise(shapes.gridPairs, sigma, seed, TrueLens());
      const Result<GlobalSolution> once = engine_.Refine(pairs, PriorsOut(shapes.grid), lens);
      ASSERT_TRUE(once.ok()) << once.status.detail;
      ASSERT_EQ(Fitted(once.value), fits) << sigma << " px, seed " << seed;

      const size_t count = pairs.size();
      for (size_t i = 0; i < count; ++i) {
        PairwiseResult back = pairs[i];
        std::swap(back.a, back.b);
        back.relativeRotation = Conjugate(back.relativeRotation);
        for (PixelMatch& match : back.inlierMatches) {
          std::swap(match.ax, match.bx);
          std::swap(match.ay, match.by);
        }
        pairs.push_back(back);
      }
      const Result<GlobalSolution> twice = engine_.Refine(pairs, PriorsOut(shapes.grid), lens);
      ASSERT_TRUE(twice.ok()) << twice.status.detail;
      EXPECT_EQ(Fitted(twice.value), fits) << sigma << " px, seed " << seed;
    }
  }
}

/**
 * A loop that sees the focal length only roughly does not override the lens it is handed, however
 * far from it its least lies — not the right one, and not one 8% out — and nor do many of them.
 *
 * A lens model a little wrong moves a weak loop's least by more than its noise does: such a loop
 * reads the focal length through the curve of the tangent, and reads distortion through the same
 * curve. Handed the right focal length with an unreported k1 of -0.01 — 2.6 px at the corner — the
 * skipping ring and the triangle put their least 1.6% out on exact matches, 5.0 to 5.1% at -0.03,
 * and a rule that took a least far enough from the lens handed in as refuting it fitted there, the
 * rotations seven times worse (round 6). So the lens handed in stands, right or 8% out; correcting a
 * lens a weak loop cannot see precisely is for a capture with the loops to do it, or for the lens a
 * device keeps.
 */
TEST_F(Refine, ALoopTooRoughToFitDoesNotOverrideTheLensHandedIn) {
  const NoisyShapes shapes;
  const Intrinsics lens = TrueLens();
  // Distorted as a phone's residual might be, and handed in without it.
  for (const double k1 : {-0.01, -0.03}) {
    Intrinsics distorted = lens;
    distorted.k1 = k1;
    const std::vector<PairwiseResult> skipping = [&] {
      std::vector<PairwiseResult> ring = MatchedRing(shapes.truth, distorted);
      ring.pop_back();
      ring.push_back(Matched(0, 2, shapes.truth, distorted));
      return ring;
    }();
    const std::vector<PairwiseResult> triangle{Matched(0, 1, shapes.truth, distorted),
                                               Matched(1, 2, shapes.truth, distorted),
                                               Matched(2, 0, shapes.truth, distorted)};
    for (const uint32_t seed : {0u, 1u, 2u, 3u}) {
      for (const auto& pairs : {skipping, triangle}) {
        const std::vector<PairwiseResult> noisy =
            seed == 0 ? pairs : test::WithNoise(pairs, 0.8, seed, TrueLens());
        const Result<GlobalSolution> solved = engine_.Refine(noisy, PriorsOut(shapes.truth), lens);
        ASSERT_TRUE(solved.ok()) << solved.status.detail;
        EXPECT_FALSE(Fitted(solved.value)) << k1 << ", seed " << seed;
        EXPECT_EQ(solved.value.intrinsics.fx, lens.fx) << k1 << ", seed " << seed;
      }
    }
  }
  // Many weak loops are no stronger than one against a lens model a little wrong: a ring open at one
  // pair with a chord across every other frame has matches enough for its noise to read under 0.17%
  // at 0.4 px, and under that same k1 of -0.01 its least lies 1.8% out, the rotations six times
  // worse. A half-pixel misreading moves it 0.30%, as it does one loop (round 7).
  for (const double k1 : {-0.005, -0.01}) {
    Intrinsics distorted = lens;
    distorted.k1 = k1;
    std::vector<PairwiseResult> chords = MatchedRing(shapes.truth, distorted);
    chords.pop_back();
    for (int32_t i = 0; i + 2 < 12; ++i) chords.push_back(Matched(i, i + 2, shapes.truth, distorted));
    for (const uint32_t seed : {0u, 1u, 2u, 3u}) {
      const std::vector<PairwiseResult> noisy =
          seed == 0 ? chords : test::WithNoise(chords, 0.4, seed, TrueLens());
      const Result<GlobalSolution> solved = engine_.Refine(noisy, PriorsOut(shapes.truth), lens);
      ASSERT_TRUE(solved.ok()) << solved.status.detail;
      EXPECT_FALSE(Fitted(solved.value)) << "chords, " << k1 << ", seed " << seed;
      EXPECT_EQ(solved.value.intrinsics.fx, lens.fx) << "chords, " << k1 << ", seed " << seed;
    }
  }
  // And at the size the page grabs at, twice this lens: the misreading is a fraction of the focal
  // length, not a count of pixels, since a lens's distortion does not change with the size of the
  // frame it is read into. Measured in pixels, it halved here, and the chords were fitted 1.6% out,
  // the rotations six times worse (round 8).
  Intrinsics doubled = lens;
  doubled.fx *= 2.0;
  doubled.fy *= 2.0;
  doubled.cx *= 2.0;
  doubled.cy *= 2.0;
  doubled.width *= 2;
  doubled.height *= 2;
  for (const double k1 : {-0.005, -0.01}) {
    Intrinsics distorted = doubled;
    distorted.k1 = k1;
    std::vector<PairwiseResult> chords = MatchedRing(shapes.truth, distorted);
    chords.pop_back();
    for (int32_t i = 0; i + 2 < 12; ++i) chords.push_back(Matched(i, i + 2, shapes.truth, distorted));
    for (const uint32_t seed : {0u, 1u, 2u}) {
      const std::vector<PairwiseResult> noisy =
          seed == 0 ? chords : test::WithNoise(chords, 0.4, seed, doubled);
      const Result<GlobalSolution> solved =
          engine_.Refine(noisy, ShapedFor(PriorsOut(shapes.truth), doubled), doubled);
      ASSERT_TRUE(solved.ok()) << solved.status.detail;
      EXPECT_FALSE(Fitted(solved.value)) << "chords at 1280, " << k1 << ", seed " << seed;
    }
  }
  // A ring has the loops to absorb the same distortion into a focal length a little off and keep its
  // rotations right, and is fitted: 0.24% short, the rotations within a hundredth of a degree.
  Intrinsics distorted = lens;
  distorted.k1 = -0.01;
  const Result<GlobalSolution> ring =
      engine_.Refine(MatchedRing(shapes.truth, distorted), PriorsOut(shapes.truth), lens);
  ASSERT_TRUE(ring.ok()) << ring.status.detail;
  EXPECT_TRUE(Fitted(ring.value));
  EXPECT_NEAR(ring.value.intrinsics.fx / lens.fx, 1.0, 0.005);
  const test::RotationScore absorbed = test::ScoreRotations(ring.value.rotations, shapes.truth);
  ASSERT_TRUE(absorbed.valid);
  EXPECT_LT(absorbed.maxDeg, 0.01);

  // And a lens 8% out stands too: 400 seeds of the skipping ring passed it through.
  for (const uint32_t seed : {1u, 2u, 3u, 4u, 5u, 6u}) {
    for (const double scale : {0.92, 1.08}) {
      const Result<GlobalSolution> solved =
          engine_.Refine(test::WithNoise(shapes.skipping, 0.8, seed, TrueLens()),
                         PriorsOut(shapes.truth), Scaled(lens, scale));
      ASSERT_TRUE(solved.ok()) << solved.status.detail;
      EXPECT_FALSE(Fitted(solved.value)) << scale << ", seed " << seed;
      EXPECT_EQ(solved.value.intrinsics.fx, Scaled(lens, scale).fx) << scale << ", seed " << seed;
    }
  }
}

/**
 * Noise and a lens a little wrong are added up, not judged one at a time. The grid at 1.08 px is
 * within the two tenths of a percent a fit is taken at by either alone. In the first seed the two
 * together read 0.202%, and in the second 0.196%.
 */
TEST_F(Refine, NoiseAndModelErrorEachWithinTheThresholdCanBeOverItTogether) {
  const NoisyShapes shapes;
  for (const auto& [seed, fits] : {std::pair{1u, false}, std::pair{2u, true}}) {
    const Result<GlobalSolution> solved =
        engine_.Refine(test::WithNoise(shapes.gridPairs, 1.08, seed, TrueLens()),
                       PriorsOut(shapes.grid), TrueLens());
    ASSERT_TRUE(solved.ok()) << solved.status.detail;
    EXPECT_EQ(Fitted(solved.value), fits) << "seed " << seed;
  }
}

/**
 * A lens that gives its own frame's corner no direction is not fitted: how far a wrong lens could move
 * the least is measured by misreading that corner.
 */
TEST_F(Refine, ALensThatFoldsInsideItsFrameIsNotMisreadOrFitted) {
  Intrinsics folded = TrueLens();
  folded.k1 = -0.3;
  ASSERT_FALSE(Unproject(folded, Pixel{640.0, 480.0}).valid) << "the premise: the corner folds";
  const std::vector<Quat> truth = Ring();
  const Result<GlobalSolution> solved =
      engine_.Refine(MatchedRing(truth, folded), PriorsOut(truth), folded);
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_FALSE(Fitted(solved.value));
}

/**
 * Matches that disagree with the pair's own inlier count, or that are not pixels, are refused.
 *
 * The count is the weight and the matches are what it counts, so a pair carrying both says the
 * same thing twice; where they differ one of them is wrong and nothing here can say which.
 */
TEST_F(Refine, MatchesThatAreNotThePairsInliersAreRefused) {
  const std::vector<Quat> truth = Ring();
  const std::vector<PairwiseResult> pairs = MatchedRing(truth, TrueLens());
  const std::vector<FramePrior> priors = PriorsOut(truth);
  ASSERT_TRUE(engine_.Refine(pairs, priors, TrueLens()).ok()) << "the base case must be valid";

  // Both ways, since a check that refused only more matches than inliers passes the other.
  for (const int32_t off : {-1, 1}) {
    std::vector<PairwiseResult> miscounted = pairs;
    miscounted[3].inliers += off;
    const Result<GlobalSolution> counted = engine_.Refine(miscounted, priors, TrueLens());
    EXPECT_EQ(counted.status.code, StatusCode::InvalidArgument) << off;
    EXPECT_NE(counted.status.detail.find("matches"), std::string::npos) << counted.status.detail;
  }

  // Each coordinate on its own, since a check that read some of them passes a match wrong in the
  // others.
  for (float PixelMatch::*field : {&PixelMatch::ax, &PixelMatch::ay, &PixelMatch::bx,
                                   &PixelMatch::by}) {
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity()}) {
      std::vector<PairwiseResult> notPixels = pairs;
      notPixels[3].inlierMatches[2].*field = bad;
      const Result<GlobalSolution> answer = engine_.Refine(notPixels, priors, TrueLens());
      EXPECT_EQ(answer.status.code, StatusCode::InvalidArgument) << bad;
      EXPECT_NE(answer.status.detail.find("matches"), std::string::npos) << answer.status.detail;
    }
  }

  // Nor is a match nobody set: a default `PixelMatch` is not a pixel, rather than the image's
  // corner matched to itself, which is finite, counted, and pulled a fit 3% out in a reviewer's
  // probe.
  std::vector<PairwiseResult> unset = pairs;
  unset[3].inlierMatches[2] = PixelMatch{};
  const Result<GlobalSolution> unsetAnswer = engine_.Refine(unset, priors, TrueLens());
  EXPECT_EQ(unsetAnswer.status.code, StatusCode::InvalidArgument);
  EXPECT_NE(unsetAnswer.status.detail.find("matches"), std::string::npos) << unsetAnswer.status.detail;

  // An unaccepted pair's matches are not read, as nothing else it carries is.
  std::vector<PairwiseResult> unread = pairs;
  unread[3].accepted = false;
  unread[3].inliers -= 1;
  EXPECT_TRUE(engine_.Refine(unread, priors, TrueLens()).ok());
}

/**
 * Frames the solve cannot place take no part in the fit.
 *
 * Two frames with no prior, joined only to each other, are an island the solver leaves unplaced at
 * the identity and out of its edge figures. Their pair was once scored against that identity, and
 * its whole angle — which shrinks as the focal length grows — pulled the fit: a 20-match island
 * moved it to 504.6 of 500, and a full one stopped it (a reviewer's reproduction, round 1).
 */
TEST_F(Refine, AnIslandTheSolveCannotPlaceDoesNotMoveTheFit) {
  std::vector<Quat> truth = Ring();
  truth.push_back(AboutY(5));
  truth.push_back(AboutY(25));
  const Intrinsics lens = TrueLens();
  std::vector<FramePrior> priors = PriorsOut(Ring());
  priors.push_back(NoPrior(kFrames));
  priors.push_back(NoPrior(kFrames + 1));

  PairwiseResult full = Matched(kFrames, kFrames + 1, truth, lens);
  PairwiseResult small = full;
  small.inlierMatches.resize(20);
  small.inliers = 20;
  // And one too thin to refit, which is no reason to pass through: the fewest-matches rule is about
  // the pairs the fit is scored on, and this one is not.
  PairwiseResult thin = full;
  thin.inlierMatches.resize(2);
  thin.inliers = 2;
  for (const PairwiseResult& island : {small, full, thin}) {
    std::vector<PairwiseResult> pairs = MatchedRing(Ring(), lens);
    pairs.push_back(island);
    for (const double scale : {0.92, 1.08}) {
      const Result<GlobalSolution> solved = engine_.Refine(pairs, priors, Scaled(lens, scale));
      ASSERT_TRUE(solved.ok()) << solved.status.detail;
      EXPECT_EQ(solved.value.droppedFrames.size(), 2u);
      EXPECT_TRUE(Fitted(solved.value)) << island.inliers << " at " << scale;
      EXPECT_NEAR(solved.value.intrinsics.fx / lens.fx, 1.0, 3e-5) << island.inliers << " at " << scale;
    }
  }
}

/**
 * A focal length the search cannot score at an end of its range is not an answer.
 *
 * Under a lens that folds, a pixel near the edge of the frame has no direction once the focal length
 * is scaled down far enough. A pair whose matches are all out there lost them at the low end of the
 * bracket, the end's cost went infinite, and infinity passed for a cost that rose: the fit was taken
 * at the scale where that pair's matches ran out, with rotations tens of degrees out (a reviewer's
 * reproduction, round 1). Here the truth is outside the bracket, so the answer is the lens as given.
 *
 * The rows reach that answer two ways, and both are wanted. From -1.5 down, the edge pair keeps
 * fewer than three matches with a direction at the short end, so there is no search at all. At
 * -0.8 and -1.0 it keeps six: the search runs on those six at every scale, and it is the rise test
 * that refuses a truth past its end — which is the path the round-1 defect was on, and which the
 * first three rows never reached (a reviewer's instrumentation, round 2).
 */
TEST_F(Refine, AScaleThatLosesMatchesIsNotAFit) {
  const std::vector<Quat> truth = Ring();
  const Intrinsics lens = TrueLens();
  std::vector<PairwiseResult> pairs = MatchedRing(truth, lens);
  PairwiseResult& edgeOnly = pairs[5];
  std::vector<PixelMatch> far;
  for (const PixelMatch& match : edgeOnly.inlierMatches) {
    if (std::hypot(match.ax - lens.cx, match.ay - lens.cy) > 300.0) far.push_back(match);
  }
  ASSERT_GE(far.size(), 3u);
  edgeOnly.inlierMatches = far;
  edgeOnly.inliers = static_cast<int32_t>(far.size());

  for (const double k3 : {-0.8, -1.0, -1.5, -2.0, -3.0}) {
    Intrinsics initial = Scaled(lens, 1.0 / 0.66);
    initial.k3 = k3;
    // Which of the two ways the row takes, so a row that stopped reaching the search would say so.
    const Intrinsics shortest = Scaled(initial, 0.7);
    size_t kept = 0;
    for (const PixelMatch& match : edgeOnly.inlierMatches) {
      if (Unproject(shortest, Pixel{match.ax, match.ay}).valid &&
          Unproject(shortest, Pixel{match.bx, match.by}).valid) {
        ++kept;
      }
    }
    if (k3 > -1.5) {
      ASSERT_GE(kept, 3u) << k3;
    } else {
      ASSERT_LT(kept, 3u) << k3;
    }
    const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), initial);
    ASSERT_TRUE(solved.ok()) << k3 << ": " << solved.status.detail;
    EXPECT_FALSE(Fitted(solved.value)) << k3;
    EXPECT_EQ(solved.value.intrinsics.fx, initial.fx) << k3;
    // Not the rotations: passed through, they are the solve of the pairs' own `relativeRotation`s,
    // which `Matched` leaves half a degree out on purpose.
  }
}

/**
 * The two trials the rise test adds are trials like any other: one that cannot be scored means no
 * fit, rather than an infinite cost that passes for one that rose.
 *
 * A radial lens that folds, with the truth just past the short end of the bracket. The least is at
 * 0.7, and the rise test's shorter trial lies half a percent below it — below where the matches were
 * filtered. One match sits just inside the fold at 0.7, so it has a direction at every scale the
 * search tries and none at that one trial. Scored as infinity and not as a failure, that trial would
 * pass for a rise, and the longer one rises anyway, so the bracket's own end came back as the focal
 * length (round 3, where the ends of the bracket were the trials in question).
 */
TEST_F(Refine, ATrialTheRiseTestAddsIsScoredLikeTheRest) {
  const std::vector<Quat> truth = Ring();
  Intrinsics handed = Scaled(TrueLens(), 1.0 / 0.695);
  handed.k3 = -1.0;
  std::vector<PairwiseResult> pairs = MatchedRing(truth, Scaled(handed, 0.695));

  // The fold along the image's horizontal through the centre, at the short end of the bracket.
  const Intrinsics shortest = Scaled(handed, 0.7);
  double inside = 0.0;
  double outside = shortest.cx;
  for (int step = 0; step < 60; ++step) {
    const double middle = (inside + outside) / 2.0;
    (Unproject(shortest, Pixel{shortest.cx - middle, shortest.cy}).valid ? inside : outside) = middle;
  }
  const Pixel stray{shortest.cx - inside * 0.999, shortest.cy};
  // The premise: a direction at the short end and none half a percent below it.
  ASSERT_TRUE(Unproject(shortest, stray).valid);
  ASSERT_FALSE(Unproject(Scaled(handed, 0.7 * std::exp(-0.005)), stray).valid);
  const UnprojectedDirection from = Unproject(shortest, stray);
  const Quat exact = Normalize(Multiply(Conjugate(truth[4]), truth[3]));
  const ProjectedPixel to = Project(shortest, Rotate(exact, from.direction));
  ASSERT_TRUE(to.valid);
  ASSERT_TRUE(Unproject(shortest, to.pixel).valid);
  pairs[3].inlierMatches.push_back(
      PixelMatch{static_cast<float>(stray.x), static_cast<float>(stray.y),
                 static_cast<float>(to.pixel.x), static_cast<float>(to.pixel.y)});
  pairs[3].inliers += 1;

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), handed);
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_FALSE(Fitted(solved.value));
  EXPECT_EQ(solved.value.intrinsics.fx, handed.fx);
}

/**
 * A match that loses its direction at a scale the search tries means the fit is not taken, not only
 * one that loses it at the shortest focal length. Not anywhere in the range: a window narrower than
 * the search's steps, 0.7127 to 0.7155 in a reviewer's probe, goes unseen (round 3).
 *
 * Under tangential distortion the pixels `Unproject` accepts are not a star about the centre, so a
 * match with a direction at the short end can lose it partway along and regain it: one pixel of
 * ninety did, and the golden section settled at the edge of the window where it had none — a lens
 * 3.2% out and a median of 0.31 degrees, reported as fitted (a reviewer's reproduction, round 2).
 * The same ring without that one match is fitted, so it is the match that is refused.
 */
TEST_F(Refine, AMatchThatLosesItsDirectionMidRangeIsNotAFit) {
  const std::vector<Quat> truth = Ring();
  Intrinsics handed = Scaled(TrueLens(), 0.6132);
  handed.k1 = -0.1696;
  handed.k2 = -0.1004;
  handed.k3 = 0.0833;
  handed.p1 = -0.0632;
  handed.p2 = 0.0737;
  const Intrinsics lens = Scaled(handed, 1.05);
  std::vector<PairwiseResult> pairs = MatchedRing(truth, lens);

  const Result<GlobalSolution> clean = engine_.Refine(pairs, PriorsOut(truth), handed);
  ASSERT_TRUE(clean.ok()) << clean.status.detail;
  ASSERT_TRUE(Fitted(clean.value)) << "the ring without the stray match must fit";
  EXPECT_NEAR(clean.value.intrinsics.fx / lens.fx, 1.0, 3e-5);

  // A pixel the lens as handed takes, and so one an engine working under it could keep; its
  // partner is built under the same lens.
  const Pixel stray{165.966, 467.627};
  const UnprojectedDirection from = Unproject(handed, stray);
  ASSERT_TRUE(from.valid);
  const Quat exact = Normalize(Multiply(Conjugate(truth[4]), truth[3]));
  const ProjectedPixel to = Project(handed, Rotate(exact, from.direction));
  ASSERT_TRUE(to.valid);
  // The premise the test rests on: a direction at the short end and none somewhere longer.
  ASSERT_TRUE(Unproject(Scaled(handed, 0.7), stray).valid);
  ASSERT_FALSE(Unproject(Scaled(handed, 1.05), stray).valid);
  ASSERT_FALSE(Unproject(Scaled(handed, 1.3), stray).valid);
  pairs[3].inlierMatches.push_back(
      PixelMatch{static_cast<float>(stray.x), static_cast<float>(stray.y),
                 static_cast<float>(to.pixel.x), static_cast<float>(to.pixel.y)});
  pairs[3].inliers += 1;

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), handed);
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_FALSE(Fitted(solved.value));
  EXPECT_EQ(solved.value.intrinsics.fx, handed.fx);
}

// The lens `AMatchThatLosesItsDirectionMidRangeIsNotAFit` is handed, whose tangential terms make
// the pixels `Unproject` accepts something other than a star about the centre.
Intrinsics Tangential() {
  Intrinsics handed = Scaled(TrueLens(), 0.6132);
  handed.k1 = -0.1696;
  handed.k2 = -0.1004;
  handed.k3 = 0.0833;
  handed.p1 = -0.0632;
  handed.p2 = 0.0737;
  return handed;
}

// A match from `stray` in frame 3 to where its direction lands in frame 4, built under `handed`,
// appended to the ring's pair between them.
void AddStray(std::vector<PairwiseResult>& pairs, const std::vector<Quat>& truth,
              const Intrinsics& handed, const Pixel& stray) {
  const UnprojectedDirection from = Unproject(handed, stray);
  ASSERT_TRUE(from.valid);
  const Quat exact = Normalize(Multiply(Conjugate(truth[4]), truth[3]));
  const ProjectedPixel to = Project(handed, Rotate(exact, from.direction));
  ASSERT_TRUE(to.valid);
  pairs[3].inlierMatches.push_back(
      PixelMatch{static_cast<float>(stray.x), static_cast<float>(stray.y),
                 static_cast<float>(to.pixel.x), static_cast<float>(to.pixel.y)});
  pairs[3].inliers += 1;
}

/**
 * The search's own trials count, not only the two the rise test adds: a match that loses its
 * direction at one scale the golden section tries, far from the least, means no fit.
 *
 * Its third trial is fixed by the bracket whatever the cost, since the first two are and the truth
 * lies between them. This match has no direction in a window around that scale and one everywhere
 * else — at the least and half a percent either side of it among them — so the search's trials are
 * the only thing that sees it (round 4, where the rise test's shorter trial had been refusing the
 * mid-range test's match too, and no test told the two apart).
 */
TEST_F(Refine, ATrialTheSearchMakesFarFromTheLeastCounts) {
  const std::vector<Quat> truth = Ring();
  const Intrinsics handed = Tangential();
  std::vector<PairwiseResult> pairs = MatchedRing(truth, Scaled(handed, 1.05));
  ASSERT_TRUE(Fitted(engine_.Refine(pairs, PriorsOut(truth), handed).value));

  const double golden = (std::sqrt(5.0) - 1.0) / 2.0;
  const double lo = std::log(0.7);
  const double hi = std::log(1.4);
  const double first = hi - golden * (hi - lo);
  const double third = std::exp(first + golden * (hi - first));
  const Pixel stray{196.0, 426.0};
  const auto directed = [&](double scale) { return Unproject(Scaled(handed, scale), stray).valid; };
  ASSERT_FALSE(directed(third)) << third;
  for (const double scale : {0.7, 1.0, 1.05 * std::exp(-0.005), 1.05, 1.05 * std::exp(0.005), 1.4}) {
    ASSERT_TRUE(directed(scale)) << scale;
  }
  AddStray(pairs, truth, handed, stray);

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), handed);
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_FALSE(Fitted(solved.value));
  EXPECT_EQ(solved.value.intrinsics.fx, handed.fx);
}

/**
 * And the rise test's longer trial counts as its shorter one does: a match that loses its direction
 * just past the least's upper step, with the truth just inside the long end of the bracket, means no
 * fit. A radial lens cannot build this — a longer focal length only brings a pixel nearer the centre
 * — and the tangential one can (round 4).
 */
TEST_F(Refine, TheRiseTestsLongerTrialCountsToo) {
  const std::vector<Quat> truth = Ring();
  const Intrinsics handed = Tangential();
  std::vector<PairwiseResult> pairs = MatchedRing(truth, Scaled(handed, 1.398));
  ASSERT_TRUE(Fitted(engine_.Refine(pairs, PriorsOut(truth), handed).value));

  const Pixel stray{173.5, 460.0};
  const auto directed = [&](double scale) { return Unproject(Scaled(handed, scale), stray).valid; };
  for (const double scale : {0.7, 1.0, 1.398 * std::exp(-0.005), 1.398, 1.4}) {
    ASSERT_TRUE(directed(scale)) << scale;
  }
  ASSERT_FALSE(directed(1.398 * std::exp(0.005)));
  AddStray(pairs, truth, handed, stray);

  const Result<GlobalSolution> solved = engine_.Refine(pairs, PriorsOut(truth), handed);
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  EXPECT_FALSE(Fitted(solved.value));
  EXPECT_EQ(solved.value.intrinsics.fx, handed.fx);
}

}  // namespace
}  // namespace sphanorama
