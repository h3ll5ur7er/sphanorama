#include "utilities/rotation_averaging.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <vector>

#include "support/rotation_scoring.h"
#include "support/same_rotation.h"
#include "utilities/quaternion.h"
#include "utilities/quaternion_average.h"

namespace sphanorama {
namespace {

using test::kSameRotationDeg;
using test::kSameRotationRad;

constexpr double kDegPerRad = 180.0 / std::numbers::pi;

// What the accuracy dataset renders, and what a ring of its lens plans.
constexpr int kFrames = 12;

Quat AboutY(double degrees) {
  return FromAxisAngle(Vec3{0, 1, 0}, degrees / kDegPerRad);
}

double SeparationDeg(const Quat& a, const Quat& b) {
  return AngleBetween(a, b) * kDegPerRad;
}

// As from a phone sweeping the horizon.
std::vector<Quat> Ring(int frames) {
  std::vector<Quat> truth;
  truth.reserve(static_cast<size_t>(frames));
  for (int i = 0; i < frames; ++i) {
    truth.push_back(AboutY(360.0 * i / frames));
  }
  return truth;
}

// Uneven steps, because a uniform ring hides an edge convention read the wrong way round: frame
// `i`'s two neighbours then predict where frames `i-2` and `i+2` sit, and the average of those is
// frame `i` again. The steps add to 360, so the ring closes.
std::vector<Quat> UnevenRing() {
  const double steps[] = {17.0, 41.0, 8.0, 63.0, 22.0, 35.0, 51.0, 12.0, 29.0, 44.0, 19.0, 19.0};
  std::vector<Quat> truth;
  double at = 0;
  for (const double step : steps) {
    truth.push_back(AboutY(at));
    at += step;
  }
  return truth;
}

// The relative rotation `IRegistrationEngine` would answer for this pair. Spelled out from the
// convention in the header, because a fixture that shared an inverted one with the solver would
// agree with it.
Quat TrueEdge(const Quat& from, const Quat& to) {
  return Normalize(Multiply(Conjugate(to), from));
}

// Every consecutive pair of a ring, and the pair that closes it, which is the only one that says
// how much drift a chain gathered.
std::vector<RelativeRotation> RingEdges(const std::vector<Quat>& truth, double biasDeg) {
  const Quat bias = AboutY(biasDeg);
  std::vector<RelativeRotation> edges;
  for (size_t i = 0; i < truth.size(); ++i) {
    const size_t next = (i + 1) % truth.size();
    edges.push_back(RelativeRotation{static_cast<int32_t>(i), static_cast<int32_t>(next),
                                     Normalize(Multiply(TrueEdge(truth[i], truth[next]), bias)),
                                     1.0});
  }
  return edges;
}

// What a chain makes of the same edges: it walks them from frame zero and never reads the closing
// one.
std::vector<Quat> Chained(const std::vector<Quat>& truth,
                          const std::vector<RelativeRotation>& edges) {
  std::vector<Quat> chained{truth.front()};
  for (size_t i = 0; i + 1 < truth.size(); ++i) {
    chained.push_back(Normalize(Multiply(chained.back(), Conjugate(edges[i].rotation))));
  }
  return chained;
}

// The input is a fixed point, so anything that moves is the solver moving for reasons of its own. A
// uniform ring does not show an inverted edge convention;
// `AnUnevenRingCatchesAnInvertedEdgeConvention` does.
TEST(AverageRotations, ConsistentEdgesAndTruthfulAnchorsReproduceTheTruth) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  const AveragedRotations solved = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  ASSERT_TRUE(solved.unplaced.empty());
  ASSERT_EQ(solved.rotations.size(), truth.size());
  EXPECT_TRUE(solved.converged);
  EXPECT_EQ(solved.pieces, 1);

  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg)
        << "frame " << i;
  }
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.0, kSameRotationDeg);
}

// The anchors say roughly where the frames are and the edges say exactly how they sit to each
// other, so the answer should be the second with the gauge of the first. Three degrees is what
// `registration_accuracy_test.cpp` puts its priors out by.
//
// At an `anchorWeight` of 0.01 each frame averages two exact predictions with one anchor three
// degrees out, which leaves 0.0477 degrees. At a millionth it is 0.0000049, so what is left is the
// anchors being believed and not the solver being approximate. Scored without the gauge, which the
// anchors fix only roughly.
TEST(AverageRotations, ExactEdgesRecoverTheTruthFromAnchorsThatAreDegreesOut) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  // A different axis for each frame, so that it is not one common turn, which the gauge would
  // absorb.
  std::vector<Quat> anchors;
  for (int i = 0; i < kFrames; ++i) {
    const Vec3 axis{std::sin(i * 1.0), std::cos(i * 1.0), std::sin(i * 2.0)};
    anchors.push_back(
        Normalize(Multiply(truth[static_cast<size_t>(i)], FromAxisAngle(axis, 3.0 / kDegPerRad))));
  }

  const test::RotationScore before = test::ScoreRotations(anchors, truth);
  ASSERT_TRUE(before.valid);
  EXPECT_NEAR(before.medianDeg, 2.971980, 1e-5)
      << "the anchors are not the ones these figures come from";

  const AveragedRotations believed = AverageRotations(edges, anchors, 0.01);
  ASSERT_TRUE(believed.valid);
  EXPECT_TRUE(believed.converged);
  // Within one, because rounding decides when a sweep first moves less than `kSettledDeg`.
  EXPECT_NEAR(believed.sweeps, 4, 1);

  const test::RotationScore after = test::ScoreRotations(believed.rotations, truth);
  ASSERT_TRUE(after.valid);
  std::fprintf(stderr, "[averaging] anchors median=%.4f deg; solved median=%.6f deg in %d sweeps\n",
               before.medianDeg, after.medianDeg, believed.sweeps);
  EXPECT_NEAR(after.medianDeg, 0.047665, 1e-5);
  EXPECT_NEAR(after.maxDeg, 0.050549, 1e-5);

  // The anchors at a millionth. If what is left above were the solver's, this would not move.
  const AveragedRotations barely = AverageRotations(edges, anchors, 1e-6);
  ASSERT_TRUE(barely.valid);
  EXPECT_TRUE(barely.converged);
  const test::RotationScore trusted = test::ScoreRotations(barely.rotations, truth);
  ASSERT_TRUE(trusted.valid);
  EXPECT_NEAR(trusted.medianDeg, 0.0000049, 1e-7);
}

// Every edge carries the same 0.2 degrees too much, the closing one included, and both solves start
// from the chain's drifted answer. With the twelfth edge the answer comes back on the truth: steps
// that are all too long cannot close the ring, and what disagrees with each of them equally is 30
// degrees a step. Without it nothing moves, because an open chain is already a fixed point.
//
// That it is the truth exactly is a property of a uniform bias.
// `TheEdgeErrorReportsWhatTheAnswerLeavesUnsatisfied` reads the 0.2 back out.
TEST(AverageRotations, TheClosingEdgeIsWhatRemovesAChainsDrift) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.2);
  const std::vector<Quat> chained = Chained(truth, edges);

  const test::RotationScore drifted = test::ScoreRotations(chained, truth);
  ASSERT_TRUE(drifted.valid);
  EXPECT_NEAR(drifted.maxDeg, 1.100000, 1e-6) << "the chain's worst frame has moved";
  EXPECT_NEAR(drifted.medianDeg, 0.600000, 1e-6);

  // A millionth is enough to start from, and far too little to correct the frames.
  const AveragedRotations closed = AverageRotations(edges, chained, 1e-6);
  ASSERT_TRUE(closed.valid);
  EXPECT_TRUE(closed.converged);
  const test::RotationScore recovered = test::ScoreRotations(closed.rotations, truth);
  ASSERT_TRUE(recovered.valid);
  std::fprintf(stderr, "[averaging] drift max=%.4f deg; closed max=%.7f deg in %d sweeps\n",
               drifted.maxDeg, recovered.maxDeg, closed.sweeps);

  // Not zero, because the anchors carry the drift and weigh a millionth.
  EXPECT_NEAR(recovered.maxDeg, 0.0000029, 1e-7);

  // The same input without the twelfth edge.
  const std::vector<RelativeRotation> open(edges.begin(), edges.end() - 1);
  const AveragedRotations unclosed = AverageRotations(open, chained, 1e-6);
  ASSERT_TRUE(unclosed.valid);
  EXPECT_TRUE(unclosed.converged);
  EXPECT_EQ(unclosed.sweeps, 1) << "an open chain should already be a fixed point of the sweep";
  const test::RotationScore stuck = test::ScoreRotations(unclosed.rotations, truth);
  ASSERT_TRUE(stuck.valid);
  EXPECT_NEAR(stuck.maxDeg, 1.100000, 1e-6)
      << "without the closing edge the drift should survive untouched";
}

// The edges are relative, so they cannot decide which way is north. If the answer did not follow
// the anchors, an accident of where the solver starts would.
TEST(AverageRotations, TurningEveryAnchorTurnsTheWholeAnswer) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  const Quat turn = FromAxisAngle(Vec3{1, 2, 3}, 40.0 / kDegPerRad);

  // Anchors three degrees out, because truthful ones are already a fixed point: the sweeps would
  // change nothing, and this would test only where the frames are first placed.
  std::vector<Quat> anchors;
  for (int i = 0; i < kFrames; ++i) {
    const Vec3 axis{std::sin(i * 1.0), std::cos(i * 1.0), std::sin(i * 2.0)};
    anchors.push_back(
        Normalize(Multiply(truth[static_cast<size_t>(i)], FromAxisAngle(axis, 3.0 / kDegPerRad))));
  }
  std::vector<Quat> turned;
  for (const Quat& q : anchors) turned.push_back(Normalize(Multiply(turn, q)));

  const AveragedRotations plain = AverageRotations(edges, anchors, 0.01);
  const AveragedRotations moved = AverageRotations(edges, turned, 0.01);
  ASSERT_TRUE(plain.valid && moved.valid);
  ASSERT_TRUE(plain.converged && moved.converged);

  // The answer has to have left the anchors, or a solver that returned its input would pass.
  double worstMove = 0;
  for (size_t i = 0; i < anchors.size(); ++i) {
    worstMove = std::max(worstMove, SeparationDeg(plain.rotations[i], anchors[i]));
  }
  EXPECT_GT(worstMove, 1.0) << "the solve left the anchors where they were";

  for (size_t i = 0; i < anchors.size(); ++i) {
    const Quat expected = Normalize(Multiply(turn, plain.rotations[i]));
    EXPECT_NEAR(SeparationDeg(moved.rotations[i], expected), 0.0, kSameRotationDeg)
        << "frame " << i;
  }
}

// Each out about an axis of its own, so that it is not one common turn, which the gauge would
// absorb.
std::vector<Quat> AnchorsOut(const std::vector<Quat>& truth, double degrees) {
  std::vector<Quat> anchors;
  for (size_t i = 0; i < truth.size(); ++i) {
    const double at = static_cast<double>(i);
    const Vec3 axis{std::sin(at), std::cos(at), std::sin(2.0 * at)};
    anchors.push_back(Normalize(Multiply(truth[i], FromAxisAngle(axis, degrees / kDegPerRad))));
  }
  return anchors;
}

// The anchors are the only evidence of the gauge there is, so the best one is the common turn
// nearest all of them, which `BestGaugeAlignment` finds. Weighing them lightly says that the edges
// decide the shape, and not that the gauge may stay where the start left it. Left to the averages
// it moves too little a sweep to arrive (ADR 0064).
TEST(AverageRotations, TheGaugeIsWhereTheAnchorsAgreeHoweverLightlyTheyAreWeighed) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  const std::vector<Quat> anchors = AnchorsOut(truth, 3.0);

  const test::GaugeAlignment agreed = test::BestGaugeAlignment(anchors, truth);
  ASSERT_TRUE(agreed.valid && agreed.isUnique);

  for (const double weight : {1e-2, 1e-4, 1e-6}) {
    const AveragedRotations solved = AverageRotations(edges, anchors, weight);
    ASSERT_TRUE(solved.valid);
    EXPECT_TRUE(solved.converged) << "at anchor weight " << weight;
    const test::GaugeAlignment gauge = test::BestGaugeAlignment(solved.rotations, truth);
    ASSERT_TRUE(gauge.valid);
    std::fprintf(stderr, "[averaging] weight %g: gauge %.7f deg from the anchors' in %d sweeps\n",
                 weight, SeparationDeg(gauge.rotation, agreed.rotation), solved.sweeps);
    EXPECT_NEAR(SeparationDeg(gauge.rotation, agreed.rotation), 0.0, kSameRotationDeg)
        << "at anchor weight " << weight;
  }
}

// Nothing relates one piece's orientation to the other's, so a gauge chosen from every anchor at
// once would turn each piece by the other's. The pieces are turned tens of degrees apart and their
// anchors are three degrees out, so a leak between them shows at full size.
//
// The frame without an anchor has to turn with its piece. Left behind it would come back on the
// next sweep here, so what checks that is `Refine.APairCountsForWhatItsMatchesFix`.
TEST(AverageRotations, EachPieceNoEdgeJoinsTakesItsGaugeFromItsOwnAnchors) {
  const std::vector<Quat> first = Ring(6);
  const std::vector<Quat> second = UnevenRing();
  const Quat turnFirst = FromAxisAngle(Vec3{1, 0, 0}, 25.0 / kDegPerRad);
  const Quat turnSecond = FromAxisAngle(Vec3{0, 0, 1}, -40.0 / kDegPerRad);

  std::vector<Quat> truth;
  for (const Quat& q : first) truth.push_back(Normalize(Multiply(turnFirst, q)));
  for (const Quat& q : second) truth.push_back(Normalize(Multiply(turnSecond, q)));
  std::vector<Quat> anchors = AnchorsOut(truth, 3.0);
  const size_t unanchored = first.size() + 4;
  anchors[unanchored] = Quat{0, 0, 0, 0};

  std::vector<RelativeRotation> edges = RingEdges(first, 0.0);
  for (RelativeRotation edge : RingEdges(second, 0.0)) {
    edge.from += static_cast<int32_t>(first.size());
    edge.to += static_cast<int32_t>(first.size());
    edges.push_back(edge);
  }

  const AveragedRotations solved = AverageRotations(edges, anchors, 1e-4);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.converged);
  ASSERT_EQ(solved.rotations.size(), truth.size());
  EXPECT_EQ(solved.pieces, 2)
      << "the anchors alone relate the two pieces, and the count has to say so";

  const auto slice = [](const std::vector<Quat>& all, size_t from, size_t to, size_t skip) {
    std::vector<Quat> part;
    for (size_t i = from; i < to; ++i) {
      if (i != skip) part.push_back(all[i]);
    }
    return part;
  };
  const size_t none = truth.size();
  for (const auto& [from, to] :
       {std::pair{size_t{0}, first.size()}, std::pair{first.size(), truth.size()}}) {
    const test::GaugeAlignment agreed = test::BestGaugeAlignment(
        slice(anchors, from, to, unanchored), slice(truth, from, to, unanchored));
    const test::GaugeAlignment gauge = test::BestGaugeAlignment(
        slice(solved.rotations, from, to, unanchored), slice(truth, from, to, unanchored));
    ASSERT_TRUE(agreed.valid && gauge.valid);
    // Anchors weighed at a ten-thousandth still bend the shape a little.
    EXPECT_NEAR(SeparationDeg(gauge.rotation, agreed.rotation), 0.0, 1e-4)
        << "the piece starting at frame " << from << " is not where its own anchors agree";

    // The piece's shape is the edges', its anchorless frame included.
    const test::RotationScore shape =
        test::ScoreRotations(slice(solved.rotations, from, to, none), slice(truth, from, to, none));
    ASSERT_TRUE(shape.valid);
    EXPECT_LT(shape.maxDeg, 1e-3) << "the piece starting at frame " << from;
  }
}

// Exact edges, and anchors that turn the three frames about a third of a turn apart about one axis.
// Nearly every gauge fits those equally badly, so the best one still moves a long way when the
// shape has all but settled.
TEST(AverageRotations, AGaugeTheAnchorsBarelyDetermineIsSettledBeforeTheSolveSaysSo) {
  const std::vector<Quat> truth{AboutY(0.0), AboutY(30.0), AboutY(60.0)};
  const std::vector<RelativeRotation> edges{
      RelativeRotation{0, 1, TrueEdge(truth[0], truth[1]), 1.0},
      RelativeRotation{1, 2, TrueEdge(truth[1], truth[2]), 1.0}};
  const double turnsDeg[] = {0.0, 120.1, 240.0};
  std::vector<Quat> anchors;
  for (size_t i = 0; i < truth.size(); ++i) {
    anchors.push_back(
        Normalize(Multiply(FromAxisAngle(Vec3{1, 0, 0}, turnsDeg[i] / kDegPerRad), truth[i])));
  }

  const AveragedRotations solved = AverageRotations(edges, anchors, 1e-3);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.converged);
  EXPECT_TRUE(solved.ambiguous.empty()) << "nearly undetermined is still determined";

  const test::GaugeAlignment agreed = test::BestGaugeAlignment(anchors, truth);
  const test::GaugeAlignment gauge = test::BestGaugeAlignment(solved.rotations, truth);
  ASSERT_TRUE(agreed.valid && gauge.valid);
  EXPECT_NEAR(SeparationDeg(gauge.rotation, agreed.rotation), 0.134225, 1e-4);
}

// Weighed lightly, each frame's own average is decided by the edge and has one answer. But the
// piece as a whole sides with one anchor or the other, and which one is decided by the order the
// frames are visited in.
TEST(AverageRotations, AnchorsAHalfTurnApartLeaveTheWholePieceAmbiguous) {
  // With no anchor of its own it sides with whichever anchor the piece does, so it is named too.
  const std::vector<Quat> truth{AboutY(0.0), AboutY(30.0), AboutY(60.0)};
  const std::vector<RelativeRotation> edges{
      RelativeRotation{0, 1, TrueEdge(truth[0], truth[1]), 1.0},
      RelativeRotation{1, 2, TrueEdge(truth[1], truth[2]), 1.0}};
  const Quat halfTurn = FromAxisAngle(Vec3{1, 0, 0}, std::numbers::pi);
  const std::vector<Quat> anchors{truth[0], Normalize(Multiply(halfTurn, truth[1])),
                                  Quat{0, 0, 0, 0}};

  const AveragedRotations solved = AverageRotations(edges, anchors, 1e-6);
  ASSERT_TRUE(solved.valid);
  ASSERT_EQ(solved.ambiguous.size(), 3u);
  EXPECT_EQ(solved.ambiguous[0], 0);
  EXPECT_EQ(solved.ambiguous[1], 1);
  EXPECT_EQ(solved.ambiguous[2], 2) << "the frame with no anchor was not named with its piece";

  // Anchors that agree leave nobody unsure, so it is the half turn that is reported and not how
  // lightly they weigh.
  const AveragedRotations agreed =
      AverageRotations(edges, std::vector<Quat>{truth[0], truth[1], Quat{0, 0, 0, 0}}, 1e-6);
  ASSERT_TRUE(agreed.valid);
  EXPECT_TRUE(agreed.ambiguous.empty());

  // Judged by the same separation as a frame's own average. Five hundredths of a degree short
  // leaves the gauge's top two eigenvalues a relative 8.7e-4 apart, and 0.065 leaves 1.13e-3, which
  // is no tie.
  const auto turned = [&](double degrees) {
    return std::vector<Quat>{
        truth[0], Normalize(Multiply(FromAxisAngle(Vec3{1, 0, 0}, degrees / kDegPerRad), truth[1])),
        Quat{0, 0, 0, 0}};
  };
  const AveragedRotations close = AverageRotations(edges, turned(179.95), 1e-6);
  ASSERT_TRUE(close.valid);
  EXPECT_EQ(close.ambiguous, (std::vector<int32_t>{0, 1, 2}));
  const AveragedRotations clear = AverageRotations(edges, turned(179.935), 1e-6);
  ASSERT_TRUE(clear.valid);
  EXPECT_TRUE(clear.ambiguous.empty());
}

// The anchors fix the gauge by placing the frames, and the exact edges decide everything else.
TEST(AverageRotations, AnAnchorWeightOfZeroPlacesTheFramesAndIsNotConsultedAgain) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  std::vector<Quat> anchors;
  for (int i = 0; i < kFrames; ++i) {
    const Vec3 axis{std::sin(i * 1.0), std::cos(i * 1.0), std::sin(i * 2.0)};
    anchors.push_back(
        Normalize(Multiply(truth[static_cast<size_t>(i)], FromAxisAngle(axis, 3.0 / kDegPerRad))));
  }

  const AveragedRotations solved = AverageRotations(edges, anchors, 0.0);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.unplaced.empty()) << "the anchors did not place the frames";
  EXPECT_TRUE(solved.converged);
  EXPECT_EQ(solved.edgesUsed, kFrames);

  const test::RotationScore score = test::ScoreRotations(solved.rotations, truth);
  ASSERT_TRUE(score.valid);
  // Nothing pulls back toward the anchors and the edges are exact, so only rounding is left.
  EXPECT_LT(score.maxDeg, 1e-9);

  // The gauge is a compromise among all twelve anchors and a copy of none: every anchored frame
  // starts at its own, and the sweeps relax the twelve into one reconstruction. A solver that
  // ignored the anchors would pass the score above, and one that ignored the edges would answer
  // zero here.
  EXPECT_NEAR(SeparationDeg(solved.rotations[0], anchors[0]), 2.4199, 1e-3);

  // With no edges the anchor would be the only prediction. The averager refuses a lone one that
  // weighs nothing, and that would refuse the solve. Nothing was measured, so nothing should move.
  const AveragedRotations untouched = AverageRotations({}, anchors, 0.0);
  ASSERT_TRUE(untouched.valid);
  EXPECT_TRUE(untouched.converged);
  EXPECT_TRUE(untouched.unplaced.empty());
  EXPECT_EQ(untouched.edgesUsed, 0);
  for (size_t i = 0; i < anchors.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(untouched.rotations[i], anchors[i]), 0.0, kSameRotationDeg)
        << "frame " << i;
  }
}

// A pair that was estimated and not accepted still carries the best rotation the pixels offered
// (ADR 0056). Weighed at nothing, it has to count as absent.
TEST(AverageRotations, AZeroWeightedEdgeIsNotConsulted) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  edges.push_back(RelativeRotation{0, 6, AboutY(90.0), 0.0});

  const AveragedRotations solved = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg)
        << "frame " << i;
  }

  // At weight one it moves the answer a long way, so it is the zero that keeps it out.
  edges.back().weight = 1.0;
  const AveragedRotations disturbed = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(disturbed.valid);
  double worst = 0;
  for (size_t i = 0; i < truth.size(); ++i) {
    worst = std::max(worst, SeparationDeg(disturbed.rotations[i], truth[i]));
  }
  EXPECT_GT(worst, 5.0) << "the wrong edge does not disturb the answer even when it is counted";
}

// `IsUsableRotation` admits a norm up to `sqrt(DBL_MAX)`, and down to 1e-12. A product with an edge
// at either end can round past it, and `Normalize` then answers the identity: the frame would be
// placed at a rotation nobody measured, and nothing would say so. So an edge has to be used as a
// unit rotation and not as it came.
//
// Whether a product tips depends on how the build rounds, so the witnesses are searched for on the
// build that runs this.
TEST(AverageRotations, AnEdgeAtTheEdgeOfTheGateIsUsedRatherThanOverflowed) {
  // The same pairs on every run and every build.
  std::mt19937_64 rng(0x5eed);
  std::normal_distribution<double> gauss(0.0, 1.0);
  const auto randomUnit = [&] {
    return Normalize(Quat{gauss(rng), gauss(rng), gauss(rng), gauss(rng)});
  };
  std::vector<std::pair<Quat, Quat>> pool;
  for (int i = 0; i < 64; ++i) {
    // Two statements, because the order in which arguments are evaluated is unspecified, and GCC
    // and Clang pair the stream the other way round.
    const Quat edge = randomUnit();
    const Quat anchor = randomUnit();
    pool.emplace_back(edge, anchor);
  }

  // Walks the scale from the gate's edge until the gate admits the scaled edge and its product with
  // the anchor tips. NaN if none does within the budget.
  const auto tippingScale = [](const Quat& edge, const Quat& anchor, double start, bool top) {
    double scale = start;
    for (int step = 0; step < 4096; ++step) {
      const Quat scaled{edge.w * scale, edge.x * scale, edge.y * scale, edge.z * scale};
      if (IsUsableRotation(scaled)) {
        // `Normalize(anchor)`, because the solver multiplies by the anchor as a unit rotation, and
        // an ulp between the two decides whether the product tips.
        const double norm = Norm(Multiply(Normalize(anchor), scaled));
        if (top ? !std::isfinite(norm) : !(norm > 1e-12)) return scale;
      }
      scale = top ? std::nextafter(scale, 0.0) : std::nextafter(scale, 1.0);
    }
    return std::numeric_limits<double>::quiet_NaN();
  };

  struct Witness {
    const char* what;
    Quat rotation;
    Quat anchor;
    double scale;
  };
  std::vector<Witness> witnesses;
  for (const bool top : {true, false}) {
    const double start = top ? std::sqrt(std::numeric_limits<double>::max()) : 1e-12;
    for (const auto& [edge, anchor] : pool) {
      const double scale = tippingScale(edge, anchor, start, top);
      if (!std::isnan(scale)) {
        witnesses.push_back({top ? "top of the gate" : "bottom of the gate", edge, anchor, scale});
        break;
      }
    }
  }
  ASSERT_EQ(witnesses.size(), 2u) << "no (edge, anchor) pair in the pool tips on this build — the "
                                     "test cannot see the defect here";

  for (const Witness& w : witnesses) {
    const Quat scaled{w.rotation.w * w.scale, w.rotation.x * w.scale, w.rotation.y * w.scale,
                      w.rotation.z * w.scale};
    // The premise: admitted, and tipping raw.
    ASSERT_TRUE(IsUsableRotation(scaled)) << w.what;
    const double rawNorm = Norm(Multiply(Normalize(w.anchor), scaled));
    ASSERT_TRUE(w.scale > 1.0 ? !std::isfinite(rawNorm) : !(rawNorm > 1e-12))
        << w.what << ": the raw product did not tip, so the arm below cannot distinguish anything";

    // Frame 0 has no usable anchor, so it is placed from frame 1 across the edge.
    const std::vector<Quat> anchors{Quat{0, 0, 0, 0}, w.anchor};
    const std::vector<RelativeRotation> scaledEdge{RelativeRotation{0, 1, scaled, 1.0}};
    const std::vector<RelativeRotation> unitEdge{RelativeRotation{0, 1, w.rotation, 1.0}};
    const AveragedRotations got = AverageRotations(scaledEdge, anchors, 0.01);
    const AveragedRotations want = AverageRotations(unitEdge, anchors, 0.01);
    ASSERT_TRUE(got.valid) << w.what;
    ASSERT_TRUE(want.valid) << w.what;

    // A rotation and the same rotation times any admissible constant are one measurement, so they
    // have to place the frame identically.
    EXPECT_NEAR(SeparationDeg(got.rotations[0], want.rotations[0]), 0.0, kSameRotationDeg)
        << w.what << ": the scaled edge placed the frame somewhere else";
  }

  // Three edges that contradict each other, so where the frames start decides which answer the
  // sweeps settle on, and a wrong start shows. Frame 2 starts across the edge at the top of the
  // gate. Found by a seeded search. On a build where that product does not tip, the two solves
  // agree and this checks nothing.
  {
    const double top = std::sqrt(std::numeric_limits<double>::max());
    const Quat A{0.43878364022034455, 0.68063647960042006, -0.3101546627047056,
                 0.49800299689325211};
    const Quat r10{-0.23944522930708118, 0.12455265009765085, 0.7831054172279619,
                   -0.56026647679827424};
    const Quat r20{-0.28727398563401113, -0.19952800768733256, -0.1521751301939713,
                   -0.92439437529483148};
    const Quat r21{0.19940249302043805, 0.28420178869418866, 0.40918182963451877,
                   -0.84382357123820939};
    const Quat r20Scaled{r20.w * top, r20.x * top, r20.y * top, r20.z * top};
    ASSERT_TRUE(IsUsableRotation(r20Scaled));

    const std::vector<Quat> anchors{A, Quat{0, 0, 0, 0}, Quat{0, 0, 0, 0}};
    const std::vector<RelativeRotation> scaled{RelativeRotation{1, 0, r10, 1.0},
                                               RelativeRotation{2, 0, r20Scaled, 1.0},
                                               RelativeRotation{2, 1, r21, 1.0}};
    const std::vector<RelativeRotation> unit{RelativeRotation{1, 0, r10, 1.0},
                                             RelativeRotation{2, 0, r20, 1.0},
                                             RelativeRotation{2, 1, r21, 1.0}};
    const AveragedRotations got = AverageRotations(scaled, anchors, 1000.0);
    const AveragedRotations want = AverageRotations(unit, anchors, 1000.0);
    ASSERT_TRUE(got.valid);
    ASSERT_TRUE(want.valid);
    for (size_t i = 0; i < 3; ++i) {
      EXPECT_NEAR(SeparationDeg(got.rotations[i], want.rotations[i]), 0.0, kSameRotationDeg)
          << "frame " << i << ": the walk placed it in the wrong basin from a raw product";
    }
  }
}

// The identity is an ordinary rotation, as of a phone held level, so a caller cannot tell one that
// was solved for from one that was given up on.
TEST(AverageRotations, AFrameWithNoAnchorAndNoEdgeIsNamedUnplaced) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  std::vector<Quat> anchors = truth;
  anchors.push_back(Quat{0, 0, 0, 0});  // a thirteenth frame the sensor never answered for

  const AveragedRotations solved = AverageRotations(edges, anchors, 0.01);
  ASSERT_TRUE(solved.valid);
  ASSERT_EQ(solved.rotations.size(), anchors.size());
  ASSERT_EQ(solved.unplaced.size(), 1u);
  EXPECT_EQ(solved.unplaced.front(), kFrames);
  EXPECT_NEAR(SeparationDeg(solved.rotations[kFrames], Quat{}), 0.0, kSameRotationDeg);

  // An unplaced frame rests on nothing, and not on its prior, so it is in one list and not both.
  EXPECT_TRUE(solved.priorOnly.empty());

  // The twelve that could be placed are unaffected.
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg)
        << "frame " << i;
  }

  // Frame zero and the last one, so that a loop which starts at 1 or runs backwards is caught.
  const std::vector<Quat> ends{Quat{0, 0, 0, 0}, AboutY(0.0), AboutY(30.0), Quat{0, 0, 0, 0}};
  const std::vector<RelativeRotation> middle{
      RelativeRotation{1, 2, TrueEdge(AboutY(0.0), AboutY(30.0)), 1.0},
  };
  const AveragedRotations bothEnds = AverageRotations(middle, ends, 0.01);
  ASSERT_TRUE(bothEnds.valid);
  ASSERT_EQ(bothEnds.unplaced.size(), 2u);
  EXPECT_EQ(bothEnds.unplaced[0], 0) << "the list skips index zero";
  EXPECT_EQ(bothEnds.unplaced[1], 3) << "the list is not ascending";
}

// So `unplaced` means that nothing reached it, and not that it had no anchor. A sensor that drops
// one sample should not cost a frame.
TEST(AverageRotations, AFrameWithNoAnchorThatAnEdgeReachesIsStillSolvedFor) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  std::vector<Quat> anchors = truth;
  anchors[5] = Quat{0, 0, 0, 0};

  const AveragedRotations solved = AverageRotations(edges, anchors, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.unplaced.empty());
  EXPECT_NEAR(SeparationDeg(solved.rotations[5], truth[5]), 0.0, kSameRotationDeg);
}

// A caller with priors and no registered pair yet. A refusal would say that the input was
// unreadable.
TEST(AverageRotations, NoEdgesLeavesTheAnchorsAloneAndReportsNoEdgeError) {
  const std::vector<Quat> truth = Ring(kFrames);
  const AveragedRotations solved = AverageRotations({}, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.unplaced.empty());
  EXPECT_TRUE(solved.converged);
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg)
        << "frame " << i;
  }
  EXPECT_EQ(solved.medianEdgeErrorDeg, 0.0);
  EXPECT_EQ(solved.maxEdgeErrorDeg, 0.0);
}

// With every edge 0.2 degrees too long the ring cannot close, so that much is left on each.
TEST(AverageRotations, TheEdgeErrorReportsWhatTheAnswerLeavesUnsatisfied) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.2);

  const AveragedRotations solved = AverageRotations(edges, truth, 1e-6);
  ASSERT_TRUE(solved.valid);
  EXPECT_NEAR(solved.medianEdgeErrorDeg, 0.200000, 1e-4);
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.200000, 1e-4);
}

// Two edges between the same pair, twenty degrees apart and three to one in weight. The answer is
// where the weighted average puts it: about one axis `atan2(sum w sin a, sum w cos a)`, 34.9616
// degrees. Frame zero's anchor weighs a thousand so that it stays, and frame one has none, so that
// only the edges speak for it.
TEST(AverageRotations, TwoEdgesThatDisagreeAreWeighedAgainstEachOther) {
  const std::vector<Quat> anchors{AboutY(0.0), Quat{0, 0, 0, 0}};
  const std::vector<RelativeRotation> edges{
      RelativeRotation{0, 1, TrueEdge(AboutY(0.0), AboutY(30.0)), 3.0},
      RelativeRotation{0, 1, TrueEdge(AboutY(0.0), AboutY(50.0)), 1.0},
  };

  const AveragedRotations solved = AverageRotations(edges, anchors, 1000.0);
  ASSERT_TRUE(solved.valid);
  ASSERT_TRUE(solved.unplaced.empty());
  EXPECT_TRUE(solved.converged);
  EXPECT_NEAR(SeparationDeg(solved.rotations[0], AboutY(0.0)), 0.0, 1e-6)
      << "the heavily anchored frame moved, so the figure below is not about the edges";
  EXPECT_NEAR(SeparationDeg(solved.rotations[1], AboutY(34.961631)), 0.0, 1e-5);

  // At equal weight they land at forty, so the number above is the three to one.
  std::vector<RelativeRotation> even = edges;
  even[0].weight = 1.0;
  const AveragedRotations balanced = AverageRotations(even, anchors, 1000.0);
  ASSERT_TRUE(balanced.valid);
  EXPECT_NEAR(SeparationDeg(balanced.rotations[1], AboutY(40.0)), 0.0, 1e-5);
}

// Every edge of this ring says that its two frames face the same way, and the anchors go round
// once. Bending the ring out of the plane costs the edges next to nothing, and light anchors say
// little about how far, so it creeps. What comes back leaves every edge out by its share of the
// turn.
TEST(AverageRotations, ASolveThatRunsOutOfSweepsSaysSoAndStillAnswers) {
  const std::vector<Quat> truth = Ring(6);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  for (RelativeRotation& edge : edges) edge.rotation = Quat{};

  const AveragedRotations solved = AverageRotations(edges, AnchorsOut(truth, 3.0), 1e-3);
  ASSERT_TRUE(solved.valid);
  EXPECT_FALSE(solved.converged);
  EXPECT_EQ(solved.sweeps, 1000) << "the budget is not what stopped it";
  EXPECT_NEAR(solved.medianEdgeErrorDeg, 60.0, 0.1);
  EXPECT_LT(solved.maxEdgeErrorDeg, 61.0);
}

// The averages alone, each frame in turn: where a solve comes to rest, reached without the step
// that turns all the frames at once.
std::vector<Quat> AveragedOneByOne(const std::vector<RelativeRotation>& edges,
                                   const std::vector<Quat>& anchors, double anchorWeight,
                                   int sweeps) {
  std::vector<Quat> at = anchors;
  for (int sweep = 0; sweep < sweeps; ++sweep) {
    for (size_t i = 0; i < at.size(); ++i) {
      std::vector<Quat> says{anchors[i]};
      std::vector<double> weights{anchorWeight};
      for (const RelativeRotation& edge : edges) {
        const size_t from = static_cast<size_t>(edge.from);
        const size_t to = static_cast<size_t>(edge.to);
        if (i != from && i != to) continue;
        says.push_back(Normalize(i == from ? Multiply(at[to], edge.rotation)
                                           : Multiply(at[from], Conjugate(edge.rotation))));
        weights.push_back(edge.weight);
      }
      at[i] = AverageQuaternions(says, weights).rotation;
    }
  }
  return at;
}

// Two triangles whose edges agree, joined by two edges that weigh a thousandth and say headings four
// degrees apart. The anchors have the second triangle five degrees round from either.
struct LightlyJoined {
  std::vector<RelativeRotation> edges;
  std::vector<Quat> anchors;
};
LightlyJoined TwoTrianglesOnLightEdges() {
  std::vector<Quat> truth;
  for (const double heading : {0.0, 30.0, 60.0, 90.0, 120.0, 150.0})
    truth.push_back(AboutY(heading));
  LightlyJoined joined;
  const auto add = [&](int32_t from, int32_t to, double weight, double biasDeg) {
    const Quat edge = TrueEdge(truth[static_cast<size_t>(from)], truth[static_cast<size_t>(to)]);
    joined.edges.push_back(
        RelativeRotation{from, to, Normalize(Multiply(edge, AboutY(biasDeg))), weight});
  };
  for (const auto& [from, to] : {std::pair{0, 1}, {1, 2}, {2, 0}, {3, 4}, {4, 5}, {5, 3}}) {
    add(from, to, 1.0, 0.0);
  }
  add(2, 3, 1e-3, 2.0);
  add(0, 5, 1e-3, -2.0);
  joined.anchors = truth;
  for (size_t i = 3; i < 6; ++i) {
    joined.anchors[i] =
        Normalize(Multiply(FromAxisAngle(Vec3{1, 2, 0}, 5.0 / kDegPerRad), truth[i]));
  }
  return joined;
}

// An average moves a frame by what its light edge weighs beside the others at it, and each triangle
// holds its own. So the averages alone are still two thirds of a degree away after a thousand
// sweeps.
TEST(AverageRotations, PartsThatLightEdgesJoinSettleInAFewSweepsWhereTheAveragesWould) {
  const LightlyJoined joined = TwoTrianglesOnLightEdges();
  const AveragedRotations solved = AverageRotations(joined.edges, joined.anchors, 1e-5);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.converged);
  EXPECT_LT(solved.sweeps, 12);

  const std::vector<Quat> settled = AveragedOneByOne(joined.edges, joined.anchors, 1e-5, 20000);
  EXPECT_GT(SeparationDeg(settled[4], joined.anchors[4]), 2.0)
      << "the light edges decide nothing here";
  const test::RotationScore apart = test::ScoreRotations(solved.rotations, settled);
  ASSERT_TRUE(apart.valid);
  EXPECT_LT(apart.maxDeg, kSameRotationDeg);
}

// Both parts start with every edge inside them met, and the edge between them weighs so little that
// no frame's average moves by what the stopping rule notices. What does move is the whole second
// part, by forty degrees, which one turn does not land exactly.
TEST(AverageRotations, APartThatHasYetToTurnAsAWholeHasNotSettled) {
  const std::vector<Quat> truth{AboutY(0.0), AboutY(30.0), AboutY(60.0), AboutY(90.0)};
  const std::vector<RelativeRotation> edges{{0, 1, TrueEdge(truth[0], truth[1]), 1.0},
                                            {1, 2, TrueEdge(truth[1], truth[2]), 1e-7},
                                            {2, 3, TrueEdge(truth[2], truth[3]), 1.0}};
  std::vector<Quat> anchors = truth;
  const Quat round = FromAxisAngle(Vec3{1, 0, 1}, 40.0 / kDegPerRad);
  for (size_t i = 2; i < 4; ++i) anchors[i] = Normalize(Multiply(round, truth[i]));

  const AveragedRotations solved = AverageRotations(edges, anchors, 0.0);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.converged);
  const test::RotationScore score = test::ScoreRotations(solved.rotations, truth);
  ASSERT_TRUE(score.valid);
  EXPECT_LT(score.maxDeg, kSameRotationDeg);
}

// The edge between two of them weighs like any other, and no one knows where either sits.
TEST(AverageRotations, FramesThatCouldNotBePlacedDoNotSlowTheOthers) {
  std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  std::vector<Quat> anchors = AnchorsOut(truth, 3.0);
  edges.push_back(RelativeRotation{kFrames, kFrames + 1, AboutY(30.0), 1.0});
  anchors.insert(anchors.end(), 2, Quat{0, 0, 0, 0});

  const AveragedRotations solved = AverageRotations(edges, anchors, 1e-3);
  ASSERT_TRUE(solved.valid);
  EXPECT_EQ(solved.unplaced, (std::vector<int32_t>{kFrames, kFrames + 1}));
  EXPECT_LT(solved.sweeps, 12);
}

// Beside an edge that weighs one, a double loses an edge that weighs 1e-20 altogether. The averages
// alone answer then.
TEST(AverageRotations, WeightsTooFarApartToAddUpAreStillAnswered) {
  const std::vector<Quat> truth{AboutY(0.0), AboutY(30.0), AboutY(60.0)};
  const std::vector<RelativeRotation> edges{{0, 1, TrueEdge(truth[0], truth[1]), 1.0},
                                            {1, 2, TrueEdge(truth[1], truth[2]), 1e-20}};
  const AveragedRotations solved = AverageRotations(edges, truth, 0.0);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.converged);
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg)
        << "frame " << i;
  }
}

// A caller reading `maxEdgeErrorDeg` to judge a reconstruction would see the error of an edge it
// had discarded.
TEST(AverageRotations, AZeroWeightedEdgeIsNotCountedInTheReportedError) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  edges.push_back(RelativeRotation{0, 6, AboutY(90.0), 0.0});

  const AveragedRotations solved = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.0, kSameRotationDeg);

  // Counted, it shows, so it is the zero that keeps it out.
  edges.back().weight = 1.0;
  const AveragedRotations counted = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(counted.valid);
  EXPECT_GT(counted.maxEdgeErrorDeg, 10.0);
}

// The steps are not all equal, so the two wrong predictions of an inverted convention do not
// cancel, as they do on the uniform ring.
TEST(AverageRotations, AnUnevenRingCatchesAnInvertedEdgeConvention) {
  const std::vector<Quat> truth = UnevenRing();
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  const AveragedRotations solved = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.converged);
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg)
        << "frame " << i;
  }
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.0, kSameRotationDeg);
}

// What leaving an edge out by its weight is for. An average ignores a weight of zero anyway, but
// placing the frames reads no weights, and would put one where a discarded measurement says.
TEST(AverageRotations, AFrameReachedOnlyByAZeroWeightedEdgeIsUnplaced) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  std::vector<Quat> anchors = truth;
  anchors.push_back(Quat{0, 0, 0, 0});
  edges.push_back(RelativeRotation{0, kFrames, TrueEdge(truth[0], AboutY(75.0)), 0.0});

  const AveragedRotations discarded = AverageRotations(edges, anchors, 0.01);
  ASSERT_TRUE(discarded.valid);
  ASSERT_EQ(discarded.unplaced.size(), 1u);
  EXPECT_EQ(discarded.unplaced.front(), kFrames);
  EXPECT_NEAR(SeparationDeg(discarded.rotations[kFrames], Quat{}), 0.0, kSameRotationDeg);

  // Believed, the same edge places the frame, so it is the zero that withheld it.
  edges.back().weight = 1.0;
  const AveragedRotations believed = AverageRotations(edges, anchors, 0.01);
  ASSERT_TRUE(believed.valid);
  EXPECT_TRUE(believed.unplaced.empty());
  EXPECT_NEAR(SeparationDeg(believed.rotations[kFrames], AboutY(75.0)), 0.0, 1e-6);
}

// A reconstruction no pixel touched and one that every measurement agrees with report the same
// errors, zero. `edgesUsed` tells them apart.
TEST(AverageRotations, TheEdgeErrorCarriesTheCountItWasComputedOver) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> satisfied = RingEdges(truth, 0.0);

  const AveragedRotations solved = AverageRotations(satisfied, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_EQ(solved.edgesUsed, kFrames);
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.0, kSameRotationDeg);

  // Every edge discarded.
  std::vector<RelativeRotation> discarded = satisfied;
  for (RelativeRotation& edge : discarded) edge.weight = 0.0;
  const AveragedRotations priorsOnly = AverageRotations(discarded, truth, 0.01);
  ASSERT_TRUE(priorsOnly.valid);
  EXPECT_TRUE(priorsOnly.converged);
  EXPECT_NEAR(priorsOnly.maxEdgeErrorDeg, 0.0, kSameRotationDeg)
      << "the two cases have to be indistinguishable on this field, or the test proves nothing";
  EXPECT_NEAR(priorsOnly.medianEdgeErrorDeg, 0.0, kSameRotationDeg);
  EXPECT_EQ(priorsOnly.edgesUsed, 0);

  // Nor is an edge counted whose frames were never placed. Frames 12 and 13 have no anchor and are
  // joined only to each other.
  std::vector<Quat> anchors = truth;
  anchors.push_back(Quat{0, 0, 0, 0});
  anchors.push_back(Quat{0, 0, 0, 0});
  std::vector<RelativeRotation> stranded = satisfied;
  stranded.push_back(RelativeRotation{kFrames, kFrames + 1, AboutY(90.0), 1.0});

  const AveragedRotations partial = AverageRotations(stranded, anchors, 0.01);
  ASSERT_TRUE(partial.valid);
  ASSERT_EQ(partial.unplaced.size(), 2u);
  EXPECT_EQ(partial.unplaced[0], kFrames);
  EXPECT_EQ(partial.unplaced[1], kFrames + 1) << "the list is not ascending";
  EXPECT_EQ(partial.edgesUsed, kFrames) << "the stranded edge was counted";
  EXPECT_NEAR(partial.maxEdgeErrorDeg, 0.0, kSameRotationDeg);

  // Both still hold the identity. Averaged against each other they would drift from it, while
  // `unplaced` still named them.
  EXPECT_NEAR(SeparationDeg(partial.rotations[kFrames], Quat{}), 0.0, kSameRotationDeg);
  EXPECT_NEAR(SeparationDeg(partial.rotations[kFrames + 1], Quat{}), 0.0, kSameRotationDeg);
}

// Every other case here leaves every edge equally satisfied, so the first error, the mean or the
// maximum would pass for the median. An even count too, where the median is the mean of the two in
// the middle.
TEST(AverageRotations, TheMedianEdgeErrorIsAMedianOverErrorsThatDiffer) {
  // Anchored so hard that the solve leaves the frames where they are, so each error is what its
  // edge disagrees with the anchors by.
  const std::vector<Quat> anchors{AboutY(0.0), AboutY(30.0), AboutY(60.0), AboutY(90.0)};
  const std::vector<RelativeRotation> edges{
      RelativeRotation{0, 1, TrueEdge(AboutY(0.0), AboutY(32.0)), 1.0},   // 2 degrees out
      RelativeRotation{1, 2, TrueEdge(AboutY(30.0), AboutY(68.0)), 1.0},  // 8 degrees out
      RelativeRotation{2, 3, TrueEdge(AboutY(60.0), AboutY(94.0)), 1.0},  // 4 degrees out
  };

  const AveragedRotations solved = AverageRotations(edges, anchors, 1e6);
  ASSERT_TRUE(solved.valid);
  ASSERT_EQ(solved.edgesUsed, 3);
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 8.0, 1e-3);
  EXPECT_NEAR(solved.medianEdgeErrorDeg, 4.0, 1e-3)
      << "2, 4 and 8 have a median of 4 — the first, the mean and the max are all something else";

  // An even count.
  const std::vector<RelativeRotation> two(edges.begin(), edges.begin() + 2);
  const AveragedRotations pair = AverageRotations(two, anchors, 1e6);
  ASSERT_TRUE(pair.valid);
  ASSERT_EQ(pair.edgesUsed, 2);
  EXPECT_NEAR(pair.medianEdgeErrorDeg, 5.0, 1e-3) << "2 and 8 average to 5, they do not pick one";
}

// A tie means that every rotation in a whole plane fits equally well, and the one returned is
// decided by the order of a scan. Frame 1 has no anchor and two edges that say 0 and 180 degrees,
// as after a registration gone badly wrong. Its neighbours average a prediction made from wherever
// it was put, so they are named with it (ADR 0073).
TEST(AverageRotations, AFrameWhoseEvidenceCancelsIsNamedAmbiguousWithItsPiece) {
  const std::vector<Quat> anchors{AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(0.0)};
  const std::vector<RelativeRotation> opposed{
      RelativeRotation{0, 1, TrueEdge(AboutY(0.0), AboutY(0.0)), 1.0},
      RelativeRotation{2, 1, TrueEdge(AboutY(0.0), AboutY(180.0)), 1.0},
  };

  const AveragedRotations solved = AverageRotations(opposed, anchors, 1000.0);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.unplaced.empty())
      << "frame 1 was reachable, so it is placed and merely unsure";
  EXPECT_EQ(solved.ambiguous, (std::vector<int32_t>{0, 1, 2}));

  // The whole piece, however far out. A tail of four frames with no anchor reaches five hops from
  // the tie, so naming only a frame's neighbours, or theirs, would miss its end.
  std::vector<Quat> withTail{AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(0.0)};
  std::vector<RelativeRotation> tail = opposed;
  for (int32_t next = 3; next <= 6; ++next) {
    withTail.push_back(Quat{0, 0, 0, 0});
    const int32_t onto = next == 3 ? 2 : next - 1;
    tail.push_back(RelativeRotation{next, onto, TrueEdge(AboutY(0.0), AboutY(0.0)), 1.0});
  }
  const AveragedRotations reached = AverageRotations(tail, withTail, 1000.0);
  ASSERT_TRUE(reached.valid);
  EXPECT_EQ(reached.ambiguous, (std::vector<int32_t>{0, 1, 2, 3, 4, 5, 6}));

  // A frame that ties only partway through still names its piece. Here it settles exactly between
  // two neighbours that point opposite ways, and on the last sweep its average has one answer.
  //
  // At an anchor weight of zero, because these two anchors disagree by a half turn about where the
  // piece sits, which would name all three frames on every sweep.
  const std::vector<Quat> opposedAnchors{AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(180.0)};
  const Quat halfTurn = TrueEdge(AboutY(0.0), AboutY(180.0));
  const std::vector<RelativeRotation> transient{
      RelativeRotation{1, 0, halfTurn, 1.0},
      RelativeRotation{2, 1, halfTurn, 1.0},
  };
  const AveragedRotations partway = AverageRotations(transient, opposedAnchors, 0.0);
  ASSERT_TRUE(partway.valid);
  EXPECT_TRUE(partway.converged);
  EXPECT_EQ(partway.sweeps, 3);
  EXPECT_EQ(partway.ambiguous, (std::vector<int32_t>{0, 1, 2}));

  // What makes this the passing tie and not a second copy of the first: frame 1 at rest between two
  // neighbours a half turn apart.
  EXPECT_NEAR(SeparationDeg(partway.rotations[1], Quat{}), 0.0, kSameRotationDeg);
  EXPECT_NEAR(SeparationDeg(partway.rotations[0], AboutY(180.0)), 0.0, kSameRotationDeg);

  // The same shape with edges that agree leaves nobody ambiguous.
  const std::vector<RelativeRotation> agreed{
      RelativeRotation{0, 1, TrueEdge(AboutY(0.0), AboutY(0.0)), 1.0},
      RelativeRotation{2, 1, TrueEdge(AboutY(0.0), AboutY(0.0)), 1.0},
  };
  const AveragedRotations settled = AverageRotations(agreed, anchors, 1000.0);
  ASSERT_TRUE(settled.valid);
  EXPECT_TRUE(settled.ambiguous.empty());
  EXPECT_NEAR(SeparationDeg(settled.rotations[1], AboutY(0.0)), 0.0, kSameRotationDeg);
}

// Frame zero is in the first piece and frame five in the second, so a loop that skips index zero or
// stops one short is caught. The first piece is walked 0, 3, 1, so a list in the order of the walk
// would not be ascending.
TEST(AverageRotations, AmbiguousNamesTheTiedPiecesAscendingAndNoOthers) {
  const Quat agreeing = TrueEdge(AboutY(0.0), AboutY(0.0));
  const Quat opposing = TrueEdge(AboutY(0.0), AboutY(180.0));
  const std::vector<Quat> anchors{Quat{0, 0, 0, 0}, AboutY(0.0), AboutY(0.0),
                                  AboutY(0.0),      AboutY(0.0), Quat{0, 0, 0, 0}};
  // Frame 0 is told 0 and 180 by frames 3 and 1; frame 5 is told the same twice by 2 and 4.
  const auto pieces = [&](const Quat& intoZero, const Quat& intoFive) {
    return std::vector<RelativeRotation>{
        RelativeRotation{3, 0, agreeing, 1.0}, RelativeRotation{1, 0, intoZero, 1.0},
        RelativeRotation{2, 5, agreeing, 1.0}, RelativeRotation{4, 5, intoFive, 1.0}};
  };

  const AveragedRotations first = AverageRotations(pieces(opposing, agreeing), anchors, 1000.0);
  ASSERT_TRUE(first.valid);
  EXPECT_EQ(first.pieces, 2);
  EXPECT_EQ(first.ambiguous, (std::vector<int32_t>{0, 1, 3}));

  const AveragedRotations second = AverageRotations(pieces(agreeing, opposing), anchors, 1000.0);
  ASSERT_TRUE(second.valid);
  EXPECT_EQ(second.ambiguous, (std::vector<int32_t>{2, 4, 5}));

  const AveragedRotations both = AverageRotations(pieces(opposing, opposing), anchors, 1000.0);
  ASSERT_TRUE(both.valid);
  EXPECT_EQ(both.ambiguous, (std::vector<int32_t>{0, 1, 2, 3, 4, 5}));
}

// Frame 1 ties. Frame 4 does not: its two predictions have one best answer, but one of them is made
// from wherever the tie put frame 1. Frames 2 and 3 are joined to no anchor, so they are unplaced
// and not ambiguous.
TEST(AverageRotations, AFrameThatInheritsATieThroughAnEdgeIsNamed) {
  const Quat aboutZ = FromAxisAngle(Vec3{0, 0, 1}, std::numbers::pi);
  const Quat aboutDiagonal =
      FromAxisAngle(Vec3{std::numbers::sqrt2 / 2, std::numbers::sqrt2 / 2, 0}, std::numbers::pi);
  const std::vector<RelativeRotation> edges{
      RelativeRotation{4, 1, aboutZ, 2.0},
      RelativeRotation{4, 0, aboutDiagonal, 3.0},
      RelativeRotation{1, 0, Quat{}, 2.0},
      RelativeRotation{2, 3, aboutZ, 3.0},
  };
  std::vector<Quat> anchors(5, Quat{0, 0, 0, 0});
  anchors[0] = Quat{};

  const AveragedRotations solved = AverageRotations(edges, anchors, 1.0);
  ASSERT_TRUE(solved.valid);
  EXPECT_EQ(solved.unplaced, (std::vector<int32_t>{2, 3}));
  EXPECT_EQ(solved.ambiguous, (std::vector<int32_t>{0, 1, 4}));

  // The premise: frame 4 does sit where the tie left it, since a trillionth of a radian on an edge
  // moves it by degrees.
  std::vector<RelativeRotation> nudged = edges;
  nudged[0].rotation = Normalize(Multiply(FromAxisAngle(Vec3{1, 0, 0}, 1e-12), aboutZ));
  const AveragedRotations moved = AverageRotations(nudged, anchors, 1.0);
  ASSERT_TRUE(moved.valid);
  EXPECT_GT(SeparationDeg(moved.rotations[4], solved.rotations[4]), 1.0);
}

// A leaf's only edge runs to frame 1, so its prediction for frame 1 is frame 1's own place echoed
// back. Averaged in, it would outvote the half-turn tie between frames 0 and 2. So a neighbour
// whose side of the edge holds no anchor is not averaged into the frame it hangs from.
TEST(AverageRotations, ALeafThatEchoesItsNeighbourDoesNotHideATie) {
  const Quat agreeing = TrueEdge(AboutY(0.0), AboutY(0.0));
  const Quat opposing = TrueEdge(AboutY(0.0), AboutY(180.0));
  const std::vector<Quat> anchors{AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(0.0), Quat{0, 0, 0, 0}};
  const auto withLeaf = [&](const Quat& fromZero, const Quat& fromTwo) {
    return std::vector<RelativeRotation>{RelativeRotation{0, 1, fromZero, 1.0},
                                         RelativeRotation{2, 1, fromTwo, 1.0},
                                         RelativeRotation{3, 1, agreeing, 1.0}};
  };
  for (const double weight : {0.0, 1000.0}) {
    const AveragedRotations solved =
        AverageRotations(withLeaf(agreeing, opposing), anchors, weight);
    ASSERT_TRUE(solved.valid);
    EXPECT_EQ(solved.ambiguous, (std::vector<int32_t>{0, 1, 2, 3})) << "anchor weight " << weight;
    const AveragedRotations swapped =
        AverageRotations(withLeaf(opposing, agreeing), anchors, weight);
    ASSERT_TRUE(swapped.valid);
    EXPECT_EQ(swapped.ambiguous, (std::vector<int32_t>{0, 1, 2, 3})) << "anchor weight " << weight;
  }

  // An echo need not hang by one edge. A leaf held by two, or a triangle with no anchor, is still
  // placed from frame 1 and nothing else.
  const std::vector<Quat> withTriangle{AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(0.0), Quat{0, 0, 0, 0},
                                       Quat{0, 0, 0, 0}};
  for (const bool swap : {false, true}) {
    const Quat fromZero = swap ? opposing : agreeing;
    const Quat fromTwo = swap ? agreeing : opposing;
    std::vector<RelativeRotation> doubled = withLeaf(fromZero, fromTwo);
    doubled.push_back(RelativeRotation{3, 1, agreeing, 1.0});
    const AveragedRotations twice = AverageRotations(doubled, anchors, 1000.0);
    ASSERT_TRUE(twice.valid);
    EXPECT_EQ(twice.ambiguous, (std::vector<int32_t>{0, 1, 2, 3})) << "swapped " << swap;

    const std::vector<RelativeRotation> triangle{
        RelativeRotation{0, 1, fromZero, 1.0}, RelativeRotation{2, 1, fromTwo, 1.0},
        RelativeRotation{3, 1, agreeing, 1.0}, RelativeRotation{4, 1, agreeing, 1.0},
        RelativeRotation{3, 4, agreeing, 1.0}};
    const AveragedRotations hung = AverageRotations(triangle, withTriangle, 1000.0);
    ASSERT_TRUE(hung.valid);
    EXPECT_EQ(hung.ambiguous, (std::vector<int32_t>{0, 1, 2, 3, 4})) << "swapped " << swap;
  }

  // An edge that weighs nothing joins nothing, so a leaf whose only other edge is one is still an
  // echo.
  std::vector<RelativeRotation> unbelieved = withLeaf(agreeing, opposing);
  unbelieved.push_back(RelativeRotation{3, 0, agreeing, 0.0});
  const AveragedRotations ignored = AverageRotations(unbelieved, anchors, 1000.0);
  ASSERT_TRUE(ignored.valid);
  EXPECT_EQ(ignored.ambiguous, (std::vector<int32_t>{0, 1, 2, 3}));

  // A frame with an anchor of its own hears no echo either. At an anchor weight of zero nothing but
  // the leaf could settle the tie.
  const std::vector<Quat> anchoredTie{AboutY(0.0), AboutY(0.0), AboutY(0.0), Quat{0, 0, 0, 0}};
  const AveragedRotations held = AverageRotations(withLeaf(agreeing, opposing), anchoredTie, 0.0);
  ASSERT_TRUE(held.valid);
  EXPECT_EQ(held.ambiguous, (std::vector<int32_t>{0, 1, 2, 3}));

  // Agreeing, nothing is named.
  const AveragedRotations agreed = AverageRotations(withLeaf(agreeing, agreeing), anchors, 1000.0);
  ASSERT_TRUE(agreed.valid);
  EXPECT_TRUE(agreed.ambiguous.empty());

  // The leaf still hears the frame it hangs from. The walk puts both at frame 0's prediction, and
  // the average then takes frame 1 halfway to frame 2's sixty degrees.
  const AveragedRotations moved =
      AverageRotations(withLeaf(agreeing, TrueEdge(AboutY(0.0), AboutY(60.0))), anchors, 1000.0);
  ASSERT_TRUE(moved.valid);
  EXPECT_GT(SeparationDeg(moved.rotations[1], AboutY(0.0)), 20.0);
  EXPECT_NEAR(SeparationDeg(moved.rotations[3], moved.rotations[1]), 0.0, kSameRotationDeg);

  // Numbered the other way about, so that no order of visiting is what finds the echo.
  const std::vector<Quat> renumbered{Quat{0, 0, 0, 0}, AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(0.0)};
  const std::vector<RelativeRotation> reversed{RelativeRotation{1, 2, agreeing, 1.0},
                                               RelativeRotation{3, 2, opposing, 1.0},
                                               RelativeRotation{0, 2, agreeing, 1.0}};
  const AveragedRotations other = AverageRotations(reversed, renumbered, 1000.0);
  ASSERT_TRUE(other.valid);
  EXPECT_EQ(other.ambiguous, (std::vector<int32_t>{0, 1, 2, 3}));
}

// Frame 4's three predictions are each a half turn from the others, so its top two eigenvalues are
// equal in the input. Frame 3 is averaged first and moves a tenth of a degree, which splits the tie
// by a relative 1e-6, a million times the eigensolver's threshold. Frame 2 is joined to nothing and
// has no anchor, so it is unplaced.
TEST(AverageRotations, ATieTheSweepsOwnResidualsSplitIsStillNamed) {
  const Quat halfX = FromAxisAngle(Vec3{1, 0, 0}, std::numbers::pi);
  const Quat halfY = FromAxisAngle(Vec3{0, 1, 0}, std::numbers::pi);
  const Quat halfZ = FromAxisAngle(Vec3{0, 0, 1}, std::numbers::pi);
  const Quat halfDiagonal =
      FromAxisAngle(Vec3{std::numbers::sqrt2 / 2, std::numbers::sqrt2 / 2, 0}, std::numbers::pi);
  const std::vector<Quat> anchors{FromAxisAngle(Vec3{0, 0, 1}, std::numbers::pi / 2),
                                  halfX,
                                  Quat{0, 0, 0, 0},
                                  halfY,
                                  Quat{0, 0, 0, 0},
                                  halfDiagonal};
  const std::vector<RelativeRotation> edges{
      RelativeRotation{4, 5, halfZ, 2.0}, RelativeRotation{4, 3, halfX, 1.0},
      RelativeRotation{5, 3, halfZ, 2.0}, RelativeRotation{0, 3, halfZ, 3.0},
      RelativeRotation{1, 4, halfX, 2.0}};

  const AveragedRotations solved = AverageRotations(edges, anchors, 1000.0);
  ASSERT_TRUE(solved.valid);
  EXPECT_EQ(solved.unplaced, (std::vector<int32_t>{2}));
  EXPECT_EQ(solved.ambiguous, (std::vector<int32_t>{0, 1, 3, 4, 5}));

  // The premise: frame 4 sits where an arbitrary choice put it.
  std::vector<RelativeRotation> nudged = edges;
  nudged[0].rotation = Normalize(Multiply(FromAxisAngle(Vec3{1, 0, 0}, 1e-12), halfZ));
  const AveragedRotations moved = AverageRotations(nudged, anchors, 1000.0);
  ASSERT_TRUE(moved.valid);
  EXPECT_GT(SeparationDeg(moved.rotations[4], solved.rotations[4]), 1.0);
}

// Frame 1 is told 0 degrees by one neighbour and nearly a half turn by the other. Five hundredths
// of a degree short leaves a relative eigenvalue gap of 8.7e-4, under the solver's threshold, and
// 0.065 leaves 1.13e-3, over it. The anchors are heavy so that the gap is the one the edges give.
TEST(AverageRotations, ATieIsCalledWithinTheMeasuredSeparationOfAHalfTurnAndNoWider) {
  const std::vector<Quat> anchors{AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(0.0)};
  const auto told = [&](double degrees) {
    return std::vector<RelativeRotation>{
        RelativeRotation{0, 1, TrueEdge(AboutY(0.0), AboutY(0.0)), 1.0},
        RelativeRotation{2, 1, TrueEdge(AboutY(0.0), AboutY(degrees)), 1.0}};
  };
  const AveragedRotations close = AverageRotations(told(179.95), anchors, 1000.0);
  ASSERT_TRUE(close.valid);
  EXPECT_EQ(close.ambiguous, (std::vector<int32_t>{0, 1, 2}));
  const AveragedRotations clear = AverageRotations(told(179.935), anchors, 1000.0);
  ASSERT_TRUE(clear.valid);
  EXPECT_TRUE(clear.ambiguous.empty());
}

// Exact edges and one anchor of twelve are a fixed point at once, so the errors are better than a
// healthy solve's. And frames no believed edge touches are placed by their own anchors, while
// `edgesUsed` counts edges and not frames. `anchorsUsed` and `priorOnly` show the two.
TEST(AverageRotations, HowMuchOfTheAnswerRestsOnPriorsIsReadable) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  std::vector<Quat> anchors;
  for (int i = 0; i < kFrames; ++i) {
    const Vec3 axis{std::sin(i * 1.0), std::cos(i * 1.0), std::sin(i * 2.0)};
    anchors.push_back(
        Normalize(Multiply(truth[static_cast<size_t>(i)], FromAxisAngle(axis, 3.0 / kDegPerRad))));
  }

  const AveragedRotations healthy = AverageRotations(edges, anchors, 0.01);
  ASSERT_TRUE(healthy.valid);
  EXPECT_EQ(healthy.anchorsUsed, kFrames);
  EXPECT_TRUE(healthy.priorOnly.empty());

  // One anchor of twelve. The other fields are equal here, or better.
  std::vector<Quat> lonely(static_cast<size_t>(kFrames), Quat{0, 0, 0, 0});
  lonely[0] = anchors[0];
  const AveragedRotations starved = AverageRotations(edges, lonely, 0.01);
  ASSERT_TRUE(starved.valid);
  EXPECT_EQ(starved.edgesUsed, healthy.edgesUsed)
      << "the old fields have to agree, or this proves nothing";
  EXPECT_TRUE(starved.unplaced.empty());
  EXPECT_LT(starved.maxEdgeErrorDeg, healthy.maxEdgeErrorDeg)
      << "the starved solve should look better on the old fields, which is the point";
  EXPECT_EQ(starved.anchorsUsed, 1) << "the one field that tells them apart";

  // Frames no believed edge touches. Eleven edges, all among the first six frames.
  std::vector<RelativeRotation> lopsided;
  for (int32_t a = 0; a < 6 && lopsided.size() < 11; ++a) {
    for (int32_t b = a + 1; b < 6 && lopsided.size() < 11; ++b) {
      lopsided.push_back(RelativeRotation{
          a, b, TrueEdge(truth[static_cast<size_t>(a)], truth[static_cast<size_t>(b)]), 1.0});
    }
  }
  ASSERT_EQ(lopsided.size(), 11u);

  const AveragedRotations partial = AverageRotations(lopsided, anchors, 0.1);
  ASSERT_TRUE(partial.valid);
  EXPECT_EQ(partial.edgesUsed, 11) << "edges are counted, and six frames have none";
  EXPECT_TRUE(partial.unplaced.empty()) << "they are placed, by their anchors";
  ASSERT_EQ(partial.priorOnly.size(), 6u);
  for (size_t i = 0; i < partial.priorOnly.size(); ++i) {
    EXPECT_EQ(partial.priorOnly[i], static_cast<int32_t>(i) + 6) << "ascending, from frame six";
  }

  // A discarded edge does not count as touching a frame.
  std::vector<RelativeRotation> discarded = lopsided;
  discarded.push_back(RelativeRotation{6, 7, TrueEdge(truth[6], truth[7]), 0.0});
  const AveragedRotations stillPriorOnly = AverageRotations(discarded, anchors, 0.1);
  ASSERT_TRUE(stillPriorOnly.valid);
  EXPECT_EQ(stillPriorOnly.priorOnly.size(), 6u);

  // And believed, it takes two of them out.
  discarded.back().weight = 1.0;
  const AveragedRotations joined = AverageRotations(discarded, anchors, 0.1);
  ASSERT_TRUE(joined.valid);
  ASSERT_EQ(joined.priorOnly.size(), 4u);
  EXPECT_EQ(joined.priorOnly.front(), 8);

  // Frame zero has an anchor and no edge, so a loop that starts at 1 answers none.
  const std::vector<Quat> threeAnchors{AboutY(0.0), AboutY(10.0), AboutY(40.0)};
  const std::vector<RelativeRotation> edgeAwayFromZero{
      RelativeRotation{1, 2, TrueEdge(AboutY(10.0), AboutY(40.0)), 1.0},
  };
  const AveragedRotations firstAlone = AverageRotations(edgeAwayFromZero, threeAnchors, 0.01);
  ASSERT_TRUE(firstAlone.valid);
  EXPECT_TRUE(firstAlone.unplaced.empty()) << "every frame has a prior";
  ASSERT_EQ(firstAlone.priorOnly.size(), 1u);
  EXPECT_EQ(firstAlone.priorOnly.front(), 0) << "the list skips index zero";
}

// ----------------------------------------------------------------- refusals
//
// One at a time, because a loop over bad inputs would show that something refused and not that the
// right thing did.

TEST(AverageRotations, NoFramesIsARefusal) {
  EXPECT_FALSE(AverageRotations({}, {}, 0.01).valid);
}

// `anchors.size()` is a `size_t` and a frame index an `int32_t`. Past `INT32_MAX` the cast would
// wrap, to a negative size or to a few frames with a valid answer for those. A span built over a
// null pointer is a real span of that length, and the refusal comes before anything reads it.
TEST(AverageRotations, MoreFramesThanAnIndexCanNameIsARefusal) {
  const size_t tooMany = static_cast<size_t>(std::numeric_limits<int32_t>::max()) + 1;
  const std::span<const Quat> unreadable(static_cast<const Quat*>(nullptr), tooMany);
  EXPECT_FALSE(AverageRotations({}, unreadable, 0.01).valid);

  // The edge list too, which is counted into an `int32_t`.
  const std::vector<Quat> truth = Ring(kFrames);
  const std::span<const RelativeRotation> tooManyEdges(
      static_cast<const RelativeRotation*>(nullptr),
      static_cast<size_t>(std::numeric_limits<int32_t>::max()) + 1);
  EXPECT_FALSE(AverageRotations(tooManyEdges, truth, 0.01).valid);
}

TEST(AverageRotations, AnEdgeNamingAFrameThatIsNotThereIsARefusal) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> tooHigh = RingEdges(truth, 0.0);
  tooHigh.push_back(RelativeRotation{0, kFrames, AboutY(10.0), 1.0});
  EXPECT_FALSE(AverageRotations(tooHigh, truth, 0.01).valid);

  std::vector<RelativeRotation> negative = RingEdges(truth, 0.0);
  negative.push_back(RelativeRotation{-1, 0, AboutY(10.0), 1.0});
  EXPECT_FALSE(AverageRotations(negative, truth, 0.01).valid);
}

// The weight says how far a measurement is believed, and an index that names no frame is no
// measurement.
TEST(AverageRotations, AnOutOfRangeEdgeIsRefusedEvenAtWeightZero) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  edges.push_back(RelativeRotation{0, kFrames + 4, AboutY(10.0), 0.0});
  EXPECT_FALSE(AverageRotations(edges, truth, 0.01).valid);
}

// `conjugate(q) * q` is the identity whatever `q` is, so an edge from a frame to itself says
// nothing or something impossible, and would pull the frame by a fixed amount every sweep.
TEST(AverageRotations, AnEdgeFromAFrameToItselfIsARefusal) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  edges.push_back(RelativeRotation{4, 4, AboutY(10.0), 1.0});
  EXPECT_FALSE(AverageRotations(edges, truth, 0.01).valid);
}

TEST(AverageRotations, AnEdgeWhoseRotationIsNotOneIsARefusal) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  edges[3].rotation = Quat{0, 0, 0, 0};
  EXPECT_FALSE(AverageRotations(edges, truth, 0.01).valid);
}

// `Quat` defaults to the identity, so an edge whose rotation a caller forgot would claim that its
// two frames share an orientation, a perfect measurement nobody made. So
// `RelativeRotation::rotation` defaults to the zero quaternion, which the gate refuses. The
// aggregate form compiles, because a field with a default initialiser is exempt from
// `-Wmissing-field-initializers`.
TEST(AverageRotations, AnEdgeWhoseRotationWasNeverWrittenIsARefusal) {
  const std::vector<Quat> anchors{AboutY(0.0), AboutY(30.0)};

  RelativeRotation assigned;
  assigned.from = 0;
  assigned.to = 1;
  assigned.weight = 1.0;
  const AveragedRotations byAssignment =
      AverageRotations(std::vector<RelativeRotation>{assigned}, anchors, 0.01);
  EXPECT_FALSE(byAssignment.valid) << "an edge nobody wrote a rotation into was answered";
  EXPECT_TRUE(byAssignment.rotations.empty());

  const std::vector<RelativeRotation> aggregate{RelativeRotation{0, 1}};
  const AveragedRotations byAggregate = AverageRotations(aggregate, anchors, 0.01);
  EXPECT_FALSE(byAggregate.valid)
      << "the aggregate spelling compiles now, and it has to be refused too";
  EXPECT_TRUE(byAggregate.rotations.empty());
}

TEST(AverageRotations, AnEdgeWeightThatIsNotAMeasurementIsARefusal) {
  const std::vector<Quat> truth = Ring(kFrames);
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double infinity = std::numeric_limits<double>::infinity();

  std::vector<RelativeRotation> negative = RingEdges(truth, 0.0);
  negative[2].weight = -1.0;
  EXPECT_FALSE(AverageRotations(negative, truth, 0.01).valid);

  std::vector<RelativeRotation> notANumber = RingEdges(truth, 0.0);
  notANumber[2].weight = nan;
  EXPECT_FALSE(AverageRotations(notANumber, truth, 0.01).valid);

  std::vector<RelativeRotation> unbounded = RingEdges(truth, 0.0);
  unbounded[2].weight = infinity;
  EXPECT_FALSE(AverageRotations(unbounded, truth, 0.01).valid);
}

TEST(AverageRotations, AnAnchorWeightThatIsNotAMeasurementIsARefusal) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  EXPECT_FALSE(AverageRotations(edges, truth, -1.0).valid);
  EXPECT_FALSE(AverageRotations(edges, truth, std::numeric_limits<double>::quiet_NaN()).valid);
  EXPECT_FALSE(AverageRotations(edges, truth, std::numeric_limits<double>::infinity()).valid);
}

// With edges alone every common turn of the answer is as good as any other, and the one that came
// back would be an accident of where the solver starts. One usable anchor is enough.
TEST(AverageRotations, NoUsableAnchorAnywhereIsARefusal) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  std::vector<Quat> none(static_cast<size_t>(kFrames), Quat{0, 0, 0, 0});
  EXPECT_FALSE(AverageRotations(edges, none, 0.01).valid);

  std::vector<Quat> one = none;
  one[7] = truth[7];
  const AveragedRotations solved = AverageRotations(edges, one, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.unplaced.empty());
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg)
        << "frame " << i;
  }
}

}  // namespace
}  // namespace sphanorama
