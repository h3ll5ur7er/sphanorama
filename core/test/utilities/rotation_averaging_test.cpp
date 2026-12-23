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

// Twelve frames is what the accuracy dataset renders and what a ring of this lens plans, so the
// solver is exercised at the size it will actually be asked to work at rather than at two.
constexpr int kFrames = 12;

Quat AboutY(double degrees) { return FromAxisAngle(Vec3{0, 1, 0}, degrees / kDegPerRad); }

double SeparationDeg(const Quat& a, const Quat& b) { return AngleBetween(a, b) * kDegPerRad; }

// A ring of frames turning about `y`, which is what a phone sweeping the horizon produces.
std::vector<Quat> Ring(int frames) {
  std::vector<Quat> truth;
  truth.reserve(static_cast<size_t>(frames));
  for (int i = 0; i < frames; ++i) {
    truth.push_back(AboutY(360.0 * i / frames));
  }
  return truth;
}

// A ring whose steps are **not** all the same size, which the one above cannot substitute for.
//
// A uniform ring is symmetric about every frame, and that symmetry hides an inverted edge
// convention completely: read the wrong way round, frame `i`'s two neighbours predict where frames
// `i-2` and `i+2` sit, and on an evenly spaced ring the average of those two is frame `i` again —
// exactly the right answer, by accident. Measured: with the convention inverted in the sweep,
// `ConsistentEdgesAndTruthfulAnchorsReproduceTheTruth` still passes.
//
// Uneven steps break the symmetry, so the two wrong predictions no longer average back to the truth.
// The angles are arbitrary and add to 360 so the ring still closes.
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

// The relative rotation `IRegistrationEngine` would answer with for this pair, exactly.
//
// Spelled from the convention in the header rather than reused from the solver, so the two are
// independent: a solver that inverted the convention and a fixture that inverted it with them would
// agree with each other and with nothing else.
Quat TrueEdge(const Quat& from, const Quat& to) {
  return Normalize(Multiply(Conjugate(to), from));
}

// Every consecutive pair of a ring, **and the pair that closes it**. The closing edge is the whole
// point: chaining throws it away, and it is the only measurement that says how much drift a chain
// accumulated.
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

// What a chain does with the same edges, for the comparison the header's justification rests on.
// It walks the consecutive edges from frame zero and never reads the closing one.
std::vector<Quat> Chained(const std::vector<Quat>& truth,
                          const std::vector<RelativeRotation>& edges) {
  std::vector<Quat> chained{truth.front()};
  for (size_t i = 0; i + 1 < truth.size(); ++i) {
    chained.push_back(Normalize(Multiply(chained.back(), Conjugate(edges[i].rotation))));
  }
  return chained;
}

/**
 * Exact edges and exact anchors give back exactly the rotations they were built from.
 *
 * The weakest thing the solver can be asked and the one every other case is read against: the input
 * is already a fixed point, every prediction for every frame agrees, and anything that moves is the
 * solver moving for reasons of its own.
 *
 * **What it cannot see is an inverted edge convention**, and that is a property of the fixture
 * rather than of the assertion. Found by sabotage: reading every edge the wrong way round leaves
 * this test green, because a uniform ring is symmetric about each frame and the two wrong
 * predictions average back onto the right answer. `AnUnevenRingCatchesAnInvertedEdgeConvention` is
 * the one that does see it.
 */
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
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg) << "frame " << i;
  }
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.0, kSameRotationDeg);
}

/**
 * Exact edges pull a set of anchors that are three degrees out back onto the truth.
 *
 * Three degrees is the order a fused phone orientation is wrong by when it is working — it is the
 * perturbation `registration_accuracy_test.cpp` uses, for the same reason — so this is the solver
 * being asked to do the job it exists for: the anchors say roughly where the frames are, the edges
 * say precisely how they sit relative to each other, and the answer should be the second with the
 * gauge taken from the first.
 *
 * Scored gauge-free, because the answer is determined only up to a common rotation and the anchors
 * fix that common rotation imprecisely — comparing frame by frame would report the anchors' shared
 * error on every frame at once, which is exactly the confusion `rotation_scoring` exists to remove.
 *
 * **The answer is not the truth, and the residual has a cause worth pinning.** At `anchorWeight`
 * 0.01 each frame's average is two exact edge predictions against one anchor that is three degrees
 * wrong, so about a two-hundredth of that error survives — measured, 0.0477 degrees of median
 * against the anchors' own 2.97, a factor of 62. Turning the anchors down to a millionth takes it to
 * 0.0000049, four orders down, which is what says the 0.0477 is the anchors being believed rather
 * than the solver being approximate.
 *
 * An earlier version also asserted the median below 1e-6 at `anchorWeight` 0.01, which assumed the
 * anchors contribute nothing — the thing they are passed in order to do.
 */
TEST(AverageRotations, ExactEdgesRecoverTheTruthFromAnchorsThatAreDegreesOut) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  // A different axis per frame, so the perturbation is not one common rotation the gauge would
  // absorb for free — which would let a solver that ignored the edges entirely pass this.
  std::vector<Quat> anchors;
  for (int i = 0; i < kFrames; ++i) {
    const Vec3 axis{std::sin(i * 1.0), std::cos(i * 1.0), std::sin(i * 2.0)};
    anchors.push_back(
        Normalize(Multiply(truth[static_cast<size_t>(i)], FromAxisAngle(axis, 3.0 / kDegPerRad))));
  }

  const test::RotationScore before = test::ScoreRotations(anchors, truth);
  ASSERT_TRUE(before.valid);
  EXPECT_NEAR(before.medianDeg, 2.971980, 1e-5) << "the anchors are not the ones these figures come from";

  const AveragedRotations believed = AverageRotations(edges, anchors, 0.01);
  ASSERT_TRUE(believed.valid);
  EXPECT_TRUE(believed.converged);
  // Within one, because the count is where a rounding-dependent iteration first fell under
  // `kSettledDeg`.
  EXPECT_NEAR(believed.sweeps, 4, 1);

  const test::RotationScore after = test::ScoreRotations(believed.rotations, truth);
  ASSERT_TRUE(after.valid);
  std::fprintf(stderr, "[averaging] anchors median=%.4f deg; solved median=%.6f deg in %d sweeps\n",
               before.medianDeg, after.medianDeg, believed.sweeps);
  EXPECT_NEAR(after.medianDeg, 0.047665, 1e-5);
  EXPECT_NEAR(after.maxDeg, 0.050549, 1e-5);

  // The same edges and the same anchors, with the anchors weighed at a millionth instead of a
  // hundredth. If the residual above were the solver rather than the anchors, this would not move.
  const AveragedRotations barely = AverageRotations(edges, anchors, 1e-6);
  ASSERT_TRUE(barely.valid);
  EXPECT_TRUE(barely.converged);
  const test::RotationScore trusted = test::ScoreRotations(barely.rotations, truth);
  ASSERT_TRUE(trusted.valid);
  EXPECT_NEAR(trusted.medianDeg, 0.0000049, 1e-7);
}

/**
 * The closing edge is what removes a chain's drift, and removing one edge puts all of it back.
 *
 * This is the claim the header rests on, so it is a controlled comparison rather than an assertion.
 * Every edge carries the same 0.2-degree bias, the closing one included, so a chain around the ring
 * arrives 2.4 degrees from where it started and its worst frame is 1.1 degrees out. The chain is
 * then handed to the solver *as the anchors*, so both arms start from the identical drifted
 * estimate, and the only difference between them is whether the twelfth edge is in the input.
 *
 * With it, the answer comes back on the truth. Without it, it does not move at all — an open chain
 * is already a fixed point of this iteration, which is why the arm that loses the edge settles in a
 * single sweep and reports exactly the drift it was given.
 *
 * **Why the answer is the truth exactly, rather than merely better.** A bias that is the same on
 * every edge of a closed ring is a drift the closure measures in full: twelve steps each claiming
 * 0.2 degrees too much cannot all be right when the ring has to close, and the compromise that
 * disagrees with each of them equally is the one that turns 30 degrees per step. So every edge is
 * left 0.2 degrees unsatisfied and every frame lands where it started. That is a property of a
 * *uniform* bias and not of the solver being exact — `TheEdgeErrorReportsWhatTheAnswerLeaves
 * Unsatisfied` is the companion that reads the 0.2 back out.
 */
TEST(AverageRotations, TheClosingEdgeIsWhatRemovesAChainsDrift) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.2);
  const std::vector<Quat> chained = Chained(truth, edges);

  const test::RotationScore drifted = test::ScoreRotations(chained, truth);
  ASSERT_TRUE(drifted.valid);
  EXPECT_NEAR(drifted.maxDeg, 1.100000, 1e-6) << "the chain's worst frame has moved";
  EXPECT_NEAR(drifted.medianDeg, 0.600000, 1e-6);

  // The anchors weigh a millionth: enough to be the starting point, far too little to be the thing
  // correcting the frames. Without that this would be measuring how good the anchors are.
  const AveragedRotations closed = AverageRotations(edges, chained, 1e-6);
  ASSERT_TRUE(closed.valid);
  EXPECT_TRUE(closed.converged);
  const test::RotationScore recovered = test::ScoreRotations(closed.rotations, truth);
  ASSERT_TRUE(recovered.valid);
  std::fprintf(stderr, "[averaging] drift max=%.4f deg; closed max=%.7f deg in %d sweeps\n",
               drifted.maxDeg, recovered.maxDeg, closed.sweeps);

  // Not zero, because the anchors carry the drift and weigh a millionth.
  EXPECT_NEAR(recovered.maxDeg, 0.0000029, 1e-7);

  // The identical input with the twelfth edge taken out. Nothing else changes.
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

/**
 * The gauge follows the anchors: turn every anchor by one rotation and the whole answer turns with
 * it.
 *
 * The edges cannot decide this — they are relative, and a reconstruction turned bodily is the same
 * reconstruction — so if the answer did *not* follow the anchors, something other than the anchors
 * would be choosing which way is north, and that something would be an accident of the solver's
 * initialisation.
 */
TEST(AverageRotations, TurningEveryAnchorTurnsTheWholeAnswer) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  const Quat turn = FromAxisAngle(Vec3{1, 2, 3}, 40.0 / kDegPerRad);

  // **Anchors that are three degrees out, not the truth**, and that is the difference between
  // testing the solver and testing the walk. With truthful anchors and exact edges the input is
  // already a fixed point, so the sweep changes nothing and the equivariance asserted below is the
  // breadth-first placement's rather than the solve's — replacing the whole sweep with
  // `(void)average` leaves it green. Perturbed anchors make the solver
  // do work, and the assertion below then says that work commutes with a common rotation.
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

  // The answer has to have moved off the anchors, or a solver that returned its input unchanged
  // would satisfy the equivariance below for free.
  double worstMove = 0;
  for (size_t i = 0; i < anchors.size(); ++i) {
    worstMove = std::max(worstMove, SeparationDeg(plain.rotations[i], anchors[i]));
  }
  EXPECT_GT(worstMove, 1.0) << "the solve left the anchors where they were";

  for (size_t i = 0; i < anchors.size(); ++i) {
    const Quat expected = Normalize(Multiply(turn, plain.rotations[i]));
    EXPECT_NEAR(SeparationDeg(moved.rotations[i], expected), 0.0, kSameRotationDeg) << "frame " << i;
  }
}

// Anchors each `degrees` out about an axis of their own, so the perturbation is not one common
// rotation the gauge would absorb for free.
std::vector<Quat> AnchorsOut(const std::vector<Quat>& truth, double degrees) {
  std::vector<Quat> anchors;
  for (size_t i = 0; i < truth.size(); ++i) {
    const double at = static_cast<double>(i);
    const Vec3 axis{std::sin(at), std::cos(at), std::sin(2.0 * at)};
    anchors.push_back(Normalize(Multiply(truth[i], FromAxisAngle(axis, degrees / kDegPerRad))));
  }
  return anchors;
}

/**
 * The gauge is the one all the anchors agree on best, however lightly they are weighed.
 *
 * The edges say nothing about it, so the anchors are the only evidence there is, and the answer
 * that fits them best is the common rotation nearest all of them at once — which is what
 * `BestGaugeAlignment` finds when it is handed the anchors themselves. Weighing them lightly is how
 * a caller says the edges decide the *shape*; it is not a request to let the gauge fall wherever
 * the start happened to leave it.
 *
 * Which is what it did before each piece's gauge was chosen outright (ADR 0064). A sweep moves the
 * gauge by about as much as the anchors weigh against the edges, so at a ten-thousandth this ran out
 * of sweeps with the gauge 0.32 degrees from here, and at a millionth it stopped after 48 with the
 * gauge 0.35 degrees away and said it had converged.
 */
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

/**
 * Two pieces of a reconstruction that no edge joins each take their gauge from their own anchors.
 *
 * Nothing relates one piece's orientation to the other's, so a gauge chosen from every anchor at
 * once would turn each piece by the other's anchors — which no evidence supports. The pieces are
 * turned tens of degrees apart and their anchors are three degrees out, so neither starts where it
 * ends and a leak between the two shows at full size. One frame of the second piece has no anchor
 * of its own; it has to turn with its piece, but on this ring the next sweep drags it back onto its
 * edges before anything reads it, so this test does not see it left behind —
 * `Refine.APairCountsForItsInliers`, with one anchor of two, does.
 */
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
  EXPECT_EQ(solved.pieces, 2) << "the anchors alone relate the two pieces, and the count has to say so";

  const auto slice = [](const std::vector<Quat>& all, size_t from, size_t to, size_t skip) {
    std::vector<Quat> part;
    for (size_t i = from; i < to; ++i) {
      if (i != skip) part.push_back(all[i]);
    }
    return part;
  };
  const size_t none = truth.size();
  for (const auto& [from, to] : {std::pair{size_t{0}, first.size()}, std::pair{first.size(), truth.size()}}) {
    const test::GaugeAlignment agreed =
        test::BestGaugeAlignment(slice(anchors, from, to, unanchored), slice(truth, from, to, unanchored));
    const test::GaugeAlignment gauge = test::BestGaugeAlignment(
        slice(solved.rotations, from, to, unanchored), slice(truth, from, to, unanchored));
    ASSERT_TRUE(agreed.valid && gauge.valid);
    // Not exact: anchors weighed at a ten-thousandth still bend the shape a little.
    EXPECT_NEAR(SeparationDeg(gauge.rotation, agreed.rotation), 0.0, 1e-4)
        << "the piece starting at frame " << from << " is not where its own anchors agree";

    // And the piece's shape is the edges', its anchorless frame included.
    const test::RotationScore shape =
        test::ScoreRotations(slice(solved.rotations, from, to, none), slice(truth, from, to, none));
    ASSERT_TRUE(shape.valid);
    EXPECT_LT(shape.maxDeg, 1e-3) << "the piece starting at frame " << from;
  }
}

/**
 * A gauge the anchors barely determine is still settled before the solve says it has.
 *
 * Three frames on exact edges whose anchors turn them a third of a turn apart, less a tenth of a
 * degree, about one axis: nearly every gauge fits them equally badly, so the best one moves a long
 * way for a small change in the shape. The frames settle long before their gauge does, and a
 * stopping rule that watched only the averages would stop with it 0.0116 degrees short. It comes to
 * rest 0.134225 degrees from where the anchors alone agree.
 */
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

/**
 * Anchors that disagree by a half turn about where a piece sits leave its gauge to chance, and every
 * frame in the piece is named for it.
 *
 * Two frames and an exact edge between them, with the second frame's anchor turned a half turn from
 * where the edge and the first anchor put it. Weighed lightly, each frame's own average is decided
 * by the edge and has a single answer, so nothing per frame is unsure — but the piece as a whole
 * sides with one anchor or the other, and which one is the order the frames are visited in. Before
 * the gauge was chosen for the piece, that was decided silently: the first frame visited moved onto
 * the second's anchor and `ambiguous` stayed empty.
 */
TEST(AverageRotations, AnchorsAHalfTurnApartLeaveTheWholePieceAmbiguous) {
  // A third frame hangs off the second with no anchor of its own: it sides with whichever anchor
  // the piece does, so it is named too.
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

  // The same anchors agreeing with the edge leave nobody unsure, so it is the half turn being
  // reported and not the lightness of the anchors.
  const AveragedRotations agreed =
      AverageRotations(edges, std::vector<Quat>{truth[0], truth[1], Quat{0, 0, 0, 0}}, 1e-6);
  ASSERT_TRUE(agreed.valid);
  EXPECT_TRUE(agreed.ambiguous.empty());

  // **And nearly a half turn is judged by the same separation as a frame's own average.** Five
  // hundredths of a degree short leaves the gauge's top two eigenvalues a relative 8.7e-4 apart, a
  // tie by the solver's measure and not by the eigensolver's; 0.065 short leaves 1.13e-3, which is
  // not one by either.
  const auto turned = [&](double degrees) {
    return std::vector<Quat>{
        truth[0],
        Normalize(Multiply(FromAxisAngle(Vec3{1, 0, 0}, degrees / kDegPerRad), truth[1])),
        Quat{0, 0, 0, 0}};
  };
  const AveragedRotations close = AverageRotations(edges, turned(179.95), 1e-6);
  ASSERT_TRUE(close.valid);
  EXPECT_EQ(close.ambiguous, (std::vector<int32_t>{0, 1, 2}));
  const AveragedRotations clear = AverageRotations(edges, turned(179.935), 1e-6);
  ASSERT_TRUE(clear.valid);
  EXPECT_TRUE(clear.ambiguous.empty());
}

/**
 * An `anchorWeight` of zero places the frames and then believes only the edges.
 *
 * Three paragraphs of the header describe this and no test passed it until this one — the file used 0.01, 1e-4, 1e-6, 1000 and the refusals. It is not a cosmetic gap: the "this call
 * cannot refuse" argument in the sweep rests on `anchorWeight > 0.0` keeping a zero-weight anchor
 * out of the prediction list. Relaxing that comparison to `>=` gets the edgeless case's first
 * average refused, because a lone prediction at weight zero is a matrix the averager cannot read,
 * and that refuses the solve — where otherwise each frame would be stored on the identity a refusal
 * carries, up to 177.5 degrees from its anchor, with `valid` and `converged` both true.
 *
 * What the case should do is recover the truth exactly: the anchors are three degrees out, they fix
 * the gauge by placing the frames, and the exact edges then decide everything else with nothing
 * pulling back toward the priors.
 */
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

  // **The gauge is a compromise among all twelve anchors, not a copy of one of them**, and getting
  // that wrong is what this block is for. The assertion here was first written as "frame zero ends
  // where its own anchor put it", on the theory that the walk chains outward from a single seed. It
  // does not: it seeds *every* anchored frame at its own anchor, so the starting set is twelve
  // mutually inconsistent placements and the sweep relaxes them into one consistent reconstruction
  // whose gauge none of them chose. Measured, frame zero lands 2.42 degrees from its own anchor —
  // the scale of the perturbation, which is what a compromise among twelve three-degree errors
  // should cost.
  //
  // So the answer is on the truth up to a gauge (asserted above) and is not on any particular
  // anchor, and both halves are needed: the first alone is satisfied by a solver that ignores the
  // anchors, the second alone by one that ignores the edges.
  EXPECT_NEAR(SeparationDeg(solved.rotations[0], anchors[0]), 2.4199, 1e-3);

  // **And the same weight with no edges at all**, which is the case that makes `anchorWeight > 0.0`
  // load-bearing rather than tidy. With edges present a zero-weighted anchor is harmless — it enters
  // the prediction list beside two edge predictions and the averager ignores a zero. With no edges
  // it would be the *only* prediction, and a lone prediction at weight zero is a set the averager
  // refuses, and a refused average refuses the solve. Relaxing the comparison to `>=` fails the
  // `valid` assertion below.
  //
  // The right answer is the anchors, untouched: nothing was measured, so nothing should move.
  const AveragedRotations untouched = AverageRotations({}, anchors, 0.0);
  ASSERT_TRUE(untouched.valid);
  EXPECT_TRUE(untouched.converged);
  EXPECT_TRUE(untouched.unplaced.empty());
  EXPECT_EQ(untouched.edgesUsed, 0);
  for (size_t i = 0; i < anchors.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(untouched.rotations[i], anchors[i]), 0.0, kSameRotationDeg) << "frame " << i;
  }
}

/**
 * An edge weighted at zero is not consulted, however wrong it is.
 *
 * What ADR 0056 leaves a caller holding: a pair that was estimated, was not accepted, and still
 * carries the best rotation the pixels offered. Weighing it at nothing has to be the same as not
 * having it — and the second half of this test is what makes the first half mean something, because
 * an edge that is ignored for any other reason would satisfy the first half alone.
 */
TEST(AverageRotations, AZeroWeightedEdgeIsNotConsulted) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  edges.push_back(RelativeRotation{0, 6, AboutY(90.0), 0.0});

  const AveragedRotations solved = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg) << "frame " << i;
  }

  // The same edge at weight one moves the answer a long way, so the zero is doing the work and not
  // the edge being harmless.
  edges.back().weight = 1.0;
  const AveragedRotations disturbed = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(disturbed.valid);
  double worst = 0;
  for (size_t i = 0; i < truth.size(); ++i) {
    worst = std::max(worst, SeparationDeg(disturbed.rotations[i], truth[i]));
  }
  EXPECT_GT(worst, 5.0) << "the wrong edge does not disturb the answer even when it is counted";
}

/**
 * An edge the gate admits is used at the scale the gate admits it, not at the scale it overflows.
 *
 * `IsUsableRotation` accepts any finite norm above 1e-12, so the top of the admissible range is
 * `sqrt(DBL_MAX)` — a quaternion whose square is exactly `DBL_MAX`. Multiplying a unit quaternion by
 * one rounds four components before `Normalize` squares and sums them again, and half an ulp tips
 * that sum to an infinity — at which point `Normalize` answers its `Quat{}` fallback, the identity,
 * and the frame is placed at a rotation nobody measured. The bottom of the gate does the mirror:
 * a norm just above 1e-12 rounds down through it.
 *
 * **The asymmetry is what made it survive.** Each of the two ternaries in the solver passed
 * `edge.rotation` raw down one branch and `Conjugate(edge.rotation)` down the other, and
 * `Conjugate` normalises first. The same edge was safe traversed one way and not the other.
 *
 * Measured at exactly `sqrt(DBL_MAX)`: 13.26% of gate-passing rotations produce a non-finite
 * product; one ulp below, 5.30%; two ulps below, 0.38% — a band rather than a cliff, which is why
 * "the gate and the product overflow at the same threshold" was the wrong argument. End to end over
 * sixty tipped cases the answer was a mean of 118 degrees from where the same edge normalised puts
 * it, worst 180 — while `maxEdgeErrorDeg` reported a mean of **0.37**.
 *
 * **The witnesses are found at run time, not hard-coded, because the tipping is a property of the
 * build.** The first version of this test carried two hand-copied quaternions from a fixed seed,
 * and under FMA contraction (`-ffp-contract=fast` on a fusing target)
 * `Norm` fuses its four products, the bottom witness's norm rounds to exactly 1e-12, the gate
 * refuses it, and the test went red on **correct** code. Worse, it only ever asserted half its
 * premise — that the gate admits the witness — and never that the raw product actually tips, so a
 * witness that stopped tipping would have left the test green on the broken code. Both halves are
 * asserted now: the search below walks a seeded pool of (edge, anchor) pairs and a few thousand ulps
 * of scale until the gate says yes *and* the raw product fails, and refuses to proceed if no such
 * pair exists on this build. Under FMA about 18% of pairs tip at the bottom within 4096 ulps, so a
 * pool of a few dozen always finds one.
 *
 * **Which site each witness pins, established by sabotage rather than assumed.** On a consistent
 * two-frame graph the walk only chooses where a frame starts and the sweep relaxes it to the same
 * fixed point either way — so reverting the *walk* alone left the whole suite green, and this
 * docblock once said so as if it were a property of the code. It was a property of the fixtures.
 * The third witness is a **contradictory** triangle — three edges that cannot all be satisfied, one
 * of them at the top of the gate — where the starting basin decides the answer: under a walk-only
 * revert frames 1 and 2 land **120 degrees** from where the normalised edge puts them, both solves
 * converged, `ambiguous` empty, `maxEdgeErrorDeg` 76.6 against 43.4. Now all three sites are pinned.
 */
TEST(AverageRotations, AnEdgeAtTheEdgeOfTheGateIsUsedRatherThanOverflowed) {
  // A pool of unit (edge, anchor) pairs from a fixed seed, paired the same way on every run and
  // every build. Nothing below depends on their exact bits: each witness is searched for on the
  // build running it, and its premise asserted on what was found.
  std::mt19937_64 rng(0x5eed);
  std::normal_distribution<double> gauss(0.0, 1.0);
  const auto randomUnit = [&] { return Normalize(Quat{gauss(rng), gauss(rng), gauss(rng), gauss(rng)}); };
  std::vector<std::pair<Quat, Quat>> pool;
  for (int i = 0; i < 64; ++i) {
    // Two statements, not `emplace_back(randomUnit(), randomUnit())`: argument evaluation order is
    // unspecified, and GCC and Clang pair the stream the other way round. "The same on every build"
    // was false until this was sequenced.
    const Quat edge = randomUnit();
    const Quat anchor = randomUnit();
    pool.emplace_back(edge, anchor);
  }

  // Walk the scale from the gate's edge until both halves of the premise hold: the gate admits the
  // scaled edge, and the raw product with the anchor tips. Returns the scale, or NaN if this build
  // never tips for this pair within the budget.
  const auto tippingScale = [](const Quat& edge, const Quat& anchor, double start, bool top) {
    double scale = start;
    for (int step = 0; step < 4096; ++step) {
      const Quat scaled{edge.w * scale, edge.x * scale, edge.y * scale, edge.z * scale};
      if (IsUsableRotation(scaled)) {
        // `Normalize(anchor)`, not `anchor`: production multiplies the *solved* frame, which is the
        // anchor after `Normalize`, and the two differ by an ulp often enough that a premise
        // asserted on the raw anchor tipped where the walk's product did not — 61% of bottom pairs.
        const double norm = Norm(Multiply(Normalize(anchor), scaled));
        if (top ? !std::isfinite(norm) : !(norm > 1e-12)) return scale;
      }
      scale = top ? std::nextafter(scale, 0.0) : std::nextafter(scale, 1.0);
    }
    return std::numeric_limits<double>::quiet_NaN();
  };

  struct Witness { const char* what; Quat rotation; Quat anchor; double scale; };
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
  ASSERT_EQ(witnesses.size(), 2u)
      << "no (edge, anchor) pair in the pool tips on this build — the test cannot see the defect here";

  for (const Witness& w : witnesses) {
    const Quat scaled{w.rotation.w * w.scale, w.rotation.x * w.scale, w.rotation.y * w.scale,
                      w.rotation.z * w.scale};
    // Both halves of the premise, asserted rather than assumed: admitted, and tipping raw.
    ASSERT_TRUE(IsUsableRotation(scaled)) << w.what;
    const double rawNorm = Norm(Multiply(Normalize(w.anchor), scaled));
    ASSERT_TRUE(w.scale > 1.0 ? !std::isfinite(rawNorm) : !(rawNorm > 1e-12))
        << w.what << ": the raw product did not tip, so the arm below cannot distinguish anything";

    // Frame 0 has no usable anchor, so the walk travels `to -> from` and the sweep re-reads the edge.
    const std::vector<Quat> anchors{Quat{0, 0, 0, 0}, w.anchor};
    const std::vector<RelativeRotation> scaledEdge{RelativeRotation{0, 1, scaled, 1.0}};
    const std::vector<RelativeRotation> unitEdge{RelativeRotation{0, 1, w.rotation, 1.0}};
    const AveragedRotations got = AverageRotations(scaledEdge, anchors, 0.01);
    const AveragedRotations want = AverageRotations(unitEdge, anchors, 0.01);
    ASSERT_TRUE(got.valid) << w.what;
    ASSERT_TRUE(want.valid) << w.what;

    // **Scale is not evidence.** A rotation and the same rotation times any admissible constant are
    // the same measurement, so they have to place the frame identically. This single assertion is
    // what pins both witnesses; an earlier "was not handed the identity" arm beside it was implied by
    // this one whenever this one passed, and under the revert fired for only one witness, because
    // a frame the walk parks at the identity can still be relaxed *off* it by the sweep.
    EXPECT_NEAR(SeparationDeg(got.rotations[0], want.rotations[0]), 0.0, kSameRotationDeg)
        << w.what << ": the scaled edge placed the frame somewhere else";
  }

  // **The contradictory triangle, which is the only shape that can see the walk site.** Frame 0 is
  // anchored and is `to` on both edges that touch it, so the walk places 1 and 2 through the branch
  // that once read the raw value; the three edges disagree, so which basin the sweep relaxes into
  // is decided by where the walk started it. Quaternions found by a seeded search for a triangle
  // whose scaled edge tips *and* whose basins differ under the walk-only revert, then hard-coded —
  // this one does not need to tip on every build to be worth having, because on a build where it
  // does not tip the two solves trivially agree and the arm is simply inert rather than wrong.
  {
    const double top = std::sqrt(std::numeric_limits<double>::max());
    const Quat A{0.43878364022034455, 0.68063647960042006, -0.3101546627047056, 0.49800299689325211};
    const Quat r10{-0.23944522930708118, 0.12455265009765085, 0.7831054172279619, -0.56026647679827424};
    const Quat r20{-0.28727398563401113, -0.19952800768733256, -0.1521751301939713, -0.92439437529483148};
    const Quat r21{0.19940249302043805, 0.28420178869418866, 0.40918182963451877, -0.84382357123820939};
    const Quat r20Scaled{r20.w * top, r20.x * top, r20.y * top, r20.z * top};
    ASSERT_TRUE(IsUsableRotation(r20Scaled));

    const std::vector<Quat> anchors{A, Quat{0, 0, 0, 0}, Quat{0, 0, 0, 0}};
    const std::vector<RelativeRotation> scaled{
        RelativeRotation{1, 0, r10, 1.0}, RelativeRotation{2, 0, r20Scaled, 1.0},
        RelativeRotation{2, 1, r21, 1.0}};
    const std::vector<RelativeRotation> unit{
        RelativeRotation{1, 0, r10, 1.0}, RelativeRotation{2, 0, r20, 1.0},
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

/**
 * A frame no edge reaches and no anchor places is named, not silently handed the identity.
 *
 * The identity is a perfectly ordinary rotation — a phone held level reports it — so a caller
 * cannot tell one that was solved for from one that was given up on. It has to be told.
 */
TEST(AverageRotations, AFrameWithNoAnchorAndNoEdgeIsNamedUnplaced) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  std::vector<Quat> anchors = truth;
  anchors.push_back(Quat{0, 0, 0, 0});   // a thirteenth frame the sensor never answered for

  const AveragedRotations solved = AverageRotations(edges, anchors, 0.01);
  ASSERT_TRUE(solved.valid);
  ASSERT_EQ(solved.rotations.size(), anchors.size());
  ASSERT_EQ(solved.unplaced.size(), 1u);
  EXPECT_EQ(solved.unplaced.front(), kFrames);
  EXPECT_NEAR(SeparationDeg(solved.rotations[kFrames], Quat{}), 0.0, kSameRotationDeg);

  // And it is not *also* in `priorOnly`: the two lists answer different questions, and an unplaced
  // frame rests on nothing rather than on its prior. Without this the placed test in that loop can
  // be deleted with the suite green.
  EXPECT_TRUE(solved.priorOnly.empty());

  // And the twelve that could be placed are unaffected by the one that could not.
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg) << "frame " << i;
  }

  // **Frame zero unplaced, and two of them, so the list's promises are properties of the loop.**
  // Every other unplaced fixture on this branch appends the frame nobody reached, so it is always at
  // the highest index — which leaves a loop starting at 1, or running backwards, indistinguishable
  // from the right one, and both of those passed the whole suite. The same hole was found and closed
  // in `ambiguous` a round earlier; the two lists are built by copies of one loop and only one copy
  // was fixed, which is the more useful half of this fixture's existence.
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

/**
 * A frame with no anchor that an edge does reach is solved for, and is not unplaced.
 *
 * The companion to the case above, and the one that says `unplaced` means "nothing reached it"
 * rather than "it had no anchor". A sensor that drops one sample should not cost a frame.
 */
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

/**
 * With no edges at all the answer is the anchors, and nothing disagrees.
 *
 * Reachable the moment a caller has priors and no registered pair yet, and the honest answer is the
 * priors rather than a refusal — a refusal would say the input was unreadable, which it is not.
 * `medianEdgeErrorDeg` is zero because no edge was used, which is a different zero from "every edge
 * is satisfied"; the header says which.
 */
TEST(AverageRotations, NoEdgesLeavesTheAnchorsAloneAndReportsNoEdgeError) {
  const std::vector<Quat> truth = Ring(kFrames);
  const AveragedRotations solved = AverageRotations({}, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.unplaced.empty());
  EXPECT_TRUE(solved.converged);
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg) << "frame " << i;
  }
  EXPECT_EQ(solved.medianEdgeErrorDeg, 0.0);
  EXPECT_EQ(solved.maxEdgeErrorDeg, 0.0);
}

/**
 * The reported edge error is the disagreement the solver actually left, not a constant.
 *
 * With every edge biased by the same 0.2 degrees the ring cannot close, so some disagreement has to
 * survive, and the number that comes back has to be it. Asserted as a value rather than "greater
 * than zero", which a solver that reported the bias itself would also satisfy.
 */
TEST(AverageRotations, TheEdgeErrorReportsWhatTheAnswerLeavesUnsatisfied) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.2);

  const AveragedRotations solved = AverageRotations(edges, truth, 1e-6);
  ASSERT_TRUE(solved.valid);
  EXPECT_NEAR(solved.medianEdgeErrorDeg, 0.200000, 1e-4);
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.200000, 1e-4);
}

/**
 * An edge's weight decides how much of it survives, not merely whether it is used at all.
 *
 * Every other test here passes edges at one weight or at zero, which between them cannot tell a
 * weight from a flag. Two edges are offered between the same pair, disagreeing by twenty degrees,
 * with three to one between them — and the answer has to land where the weighted average puts it,
 * which about a common axis is `atan2(sum w sin a, sum w cos a)` and is 34.9616 degrees.
 *
 * Frame one carries no anchor, so the two edges are the only things speaking for it. Frame zero's
 * anchor is weighed at a thousand so that it stays where it is put and the measurement is about the
 * edges rather than about where both frames drifted to.
 */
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

  // The same two edges at equal weight land at forty, which is what says the number above is the
  // three-to-one and not the pair.
  std::vector<RelativeRotation> even = edges;
  even[0].weight = 1.0;
  const AveragedRotations balanced = AverageRotations(even, anchors, 1000.0);
  ASSERT_TRUE(balanced.valid);
  EXPECT_NEAR(SeparationDeg(balanced.rotations[1], AboutY(40.0)), 0.0, 1e-5);
}

/**
 * A solve that runs out of sweeps says so, and still answers.
 *
 * `converged` is reported rather than promised, and a flag nothing can set to false is not a report.
 * It takes pairs that contradict each other by a whole turn: every edge of this ring says that its two
 * frames face the same way, and the anchors go round once. Bending the ring out of the plane costs the
 * edges next to nothing, and light anchors say little about how far, so it creeps.
 *
 * What comes back is still the best there is, which leaves every edge out by its share of the turn.
 */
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

// The averages alone, each frame in turn and as often as asked: where a solve comes to rest, reached
// without the solver's own step for all the frames at once.
std::vector<Quat> AveragedOneByOne(const std::vector<RelativeRotation>& edges,
                                   const std::vector<Quat>& anchors, double anchorWeight, int sweeps) {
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
  for (const double heading : {0.0, 30.0, 60.0, 90.0, 120.0, 150.0}) truth.push_back(AboutY(heading));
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
    joined.anchors[i] = Normalize(Multiply(FromAxisAngle(Vec3{1, 2, 0}, 5.0 / kDegPerRad), truth[i]));
  }
  return joined;
}

/**
 * Parts that only light edges join come to rest in a few sweeps, where the averages alone would.
 *
 * An average moves a frame by what its light edge weighs beside the others at it, and each of the two
 * triangles holds its own. So the averages alone are still two thirds of a degree away after a
 * thousand sweeps.
 */
TEST(AverageRotations, PartsThatLightEdgesJoinSettleInAFewSweepsWhereTheAveragesWould) {
  const LightlyJoined joined = TwoTrianglesOnLightEdges();
  const AveragedRotations solved = AverageRotations(joined.edges, joined.anchors, 1e-5);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.converged);
  EXPECT_LT(solved.sweeps, 12);

  const std::vector<Quat> settled = AveragedOneByOne(joined.edges, joined.anchors, 1e-5, 20000);
  EXPECT_GT(SeparationDeg(settled[4], joined.anchors[4]), 2.0) << "the light edges decide nothing here";
  const test::RotationScore apart = test::ScoreRotations(solved.rotations, settled);
  ASSERT_TRUE(apart.valid);
  EXPECT_LT(apart.maxDeg, kSameRotationDeg);
}

/**
 * A part that has yet to turn as a whole is not taken to have settled.
 *
 * Both parts start with every edge inside them met, and the one edge between them weighs so little that
 * no frame's average moves by what the stopping rule notices. What does move is the whole second part,
 * by forty degrees, which one turn does not land exactly.
 */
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

/**
 * Frames that could not be placed leave the rest to settle as they would alone.
 *
 * The edge between two of them weighs like any other, and no one knows where either sits.
 */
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

/**
 * Weights too far apart to be added up are still answered, by the averages alone.
 *
 * Beside an edge that weighs one, a double loses an edge that weighs 1e-20 altogether.
 */
TEST(AverageRotations, WeightsTooFarApartToAddUpAreStillAnswered) {
  const std::vector<Quat> truth{AboutY(0.0), AboutY(30.0), AboutY(60.0)};
  const std::vector<RelativeRotation> edges{{0, 1, TrueEdge(truth[0], truth[1]), 1.0},
                                            {1, 2, TrueEdge(truth[1], truth[2]), 1e-20}};
  const AveragedRotations solved = AverageRotations(edges, truth, 0.0);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.converged);
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg) << "frame " << i;
  }
}

/**
 * A zero-weighted edge is left out of the reported error as well as out of the solve.
 *
 * Counting it would be the same defect in the other direction from consulting it: an edge nobody
 * asked the solver to satisfy would read as a disagreement the answer is responsible for, and a
 * caller reading `maxEdgeErrorDeg` to decide whether a reconstruction is trustworthy would see a
 * number about an edge it had already discarded.
 */
TEST(AverageRotations, AZeroWeightedEdgeIsNotCountedInTheReportedError) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  edges.push_back(RelativeRotation{0, 6, AboutY(90.0), 0.0});

  const AveragedRotations solved = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.0, kSameRotationDeg);

  // The same edge counted, so the zero is what keeps it out rather than the edge agreeing.
  edges.back().weight = 1.0;
  const AveragedRotations counted = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(counted.valid);
  EXPECT_GT(counted.maxEdgeErrorDeg, 10.0);
}

/**
 * A ring with uneven steps catches an edge convention read the wrong way round.
 *
 * The companion to the blind spot named on `ConsistentEdgesAndTruthfulAnchorsReproduceTheTruth`, and
 * the reason a second ring fixture exists at all. The input is the same shape — consistent edges,
 * truthful anchors, a closed ring — and the only difference is that the steps are not all equal, so
 * the symmetry that made two wrong predictions cancel is gone.
 *
 * Measured: with the convention inverted in the sweep this reports tens of degrees of error, where
 * the uniform ring reports none.
 */
TEST(AverageRotations, AnUnevenRingCatchesAnInvertedEdgeConvention) {
  const std::vector<Quat> truth = UnevenRing();
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);

  const AveragedRotations solved = AverageRotations(edges, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.converged);
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg) << "frame " << i;
  }
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.0, kSameRotationDeg);
}

/**
 * A frame an edge reaches *only* at weight zero is unplaced, not placed by the edge it discarded.
 *
 * This is the job the weight filter actually does, and nothing else was testing it: the sweep would
 * ignore a zero-weighted edge anyway, because the averager is handed the weight and a zero removes
 * a prediction there too. So `AZeroWeightedEdgeIsNotConsulted` passes with the filter deleted —
 * verified by sabotage — and the only thing that notices is the placement walk, which has no weights
 * and would otherwise put a frame somewhere on the strength of a measurement the caller discarded.
 */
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

  // The same edge believed places the frame where it says, so the zero is what withheld it.
  edges.back().weight = 1.0;
  const AveragedRotations believed = AverageRotations(edges, anchors, 0.01);
  ASSERT_TRUE(believed.valid);
  EXPECT_TRUE(believed.unplaced.empty());
  EXPECT_NEAR(SeparationDeg(believed.rotations[kFrames], AboutY(75.0)), 0.0, 1e-6);
}

/**
 * Zero disagreement over no edges is told apart from zero disagreement over eleven.
 *
 * The two report the identical pair of numbers — `medianEdgeErrorDeg` and `maxEdgeErrorDeg` both
 * zero, `valid` true, `converged` true — and they are not the same fact. The first is a
 * reconstruction the pixels never touched; the second is one every measurement agrees with. A caller
 * writing `valid && maxEdgeErrorDeg < 0.5` to decide whether to trust a sphere accepts the first.
 *
 * `edgesUsed` is the denominator that separates them, and it exists because the numerator was
 * published without one.
 */
TEST(AverageRotations, TheEdgeErrorCarriesTheCountItWasComputedOver) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> satisfied = RingEdges(truth, 0.0);

  const AveragedRotations solved = AverageRotations(satisfied, truth, 0.01);
  ASSERT_TRUE(solved.valid);
  EXPECT_EQ(solved.edgesUsed, kFrames);
  EXPECT_NEAR(solved.maxEdgeErrorDeg, 0.0, kSameRotationDeg);

  // Every edge discarded. The error figures are identical and the count is what says why.
  std::vector<RelativeRotation> discarded = satisfied;
  for (RelativeRotation& edge : discarded) edge.weight = 0.0;
  const AveragedRotations priorsOnly = AverageRotations(discarded, truth, 0.01);
  ASSERT_TRUE(priorsOnly.valid);
  EXPECT_TRUE(priorsOnly.converged);
  EXPECT_NEAR(priorsOnly.maxEdgeErrorDeg, 0.0, kSameRotationDeg)
      << "the two cases have to be indistinguishable on this field, or the test proves nothing";
  EXPECT_NEAR(priorsOnly.medianEdgeErrorDeg, 0.0, kSameRotationDeg);
  EXPECT_EQ(priorsOnly.edgesUsed, 0);

  // And an edge whose endpoints were never placed is not counted either, which is the second
  // exclusion the header names. Frames 12 and 13 have no anchor and are reachable only from each
  // other, so the edge between them is believed and never used.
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

  // **And the stranded pair still holds the identity**, which is what the sweep's own `placed`
  // guards are for and what nothing else here asserts. A component with no anchor in it is the input
  // that makes them load-bearing — every other unplaced case in this file is a single isolated frame
  // with no edge to be moved by — and without them frames 12 and 13 would be averaged against each
  // other's identities and drift away from it while `unplaced` went on naming them.
  EXPECT_NEAR(SeparationDeg(partial.rotations[kFrames], Quat{}), 0.0, kSameRotationDeg);
  EXPECT_NEAR(SeparationDeg(partial.rotations[kFrames + 1], Quat{}), 0.0, kSameRotationDeg);
}

/**
 * The median edge error is a median, over errors that are not all the same.
 *
 * Every other case here leaves every edge equally satisfied — exactly, or by the same uniform bias —
 * so `medianEdgeErrorDeg` and `maxEdgeErrorDeg` carry the same number and returning the first
 * element, or the mean, or the maximum would satisfy all of them: `errors.front()` passes the whole
 * suite.
 *
 * Three edges with three different errors, and an even-count case beside it, because the even branch
 * averages the two middle values and is a second thing that can be wrong on its own.
 */
TEST(AverageRotations, TheMedianEdgeErrorIsAMedianOverErrorsThatDiffer) {
  // A chain of four frames, anchored hard at every one so the solve leaves them where they are and
  // the edge errors are whatever the edges disagree with the anchors by. That makes the three
  // residuals knowable in advance rather than a property of the iteration.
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

  // Even count: drop the last edge and the median is the mean of the two that remain.
  const std::vector<RelativeRotation> two(edges.begin(), edges.begin() + 2);
  const AveragedRotations pair = AverageRotations(two, anchors, 1e6);
  ASSERT_TRUE(pair.valid);
  ASSERT_EQ(pair.edgesUsed, 2);
  EXPECT_NEAR(pair.medianEdgeErrorDeg, 5.0, 1e-3) << "2 and 8 average to 5, they do not pick one";
}

/**
 * A frame whose evidence cancels is named, not silently placed by the eigensolver's scan order —
 * and so is every frame in its piece.
 *
 * `AverageQuaternions` reports when the top two eigenvalues tie, which means every rotation in a
 * whole plane maximises the objective equally and the one returned is decided by the order the
 * diagonal was scanned in. The solver computed that flag on every frame of every sweep and threw it
 * away, so a frame placed by a coin flip came back looking exactly like one the edges agreed on.
 *
 * Reachable rather than theoretical: two neighbours predicting orientations a half turn apart is a
 * registration that has gone badly wrong, which is precisely when a caller wants to be told. Frame 1
 * here has no anchor and two edges saying it is at 0 and at 180 degrees. Its neighbours average a
 * prediction made from wherever the coin put it, so they are named with it (ADR 0073).
 */
TEST(AverageRotations, AFrameWhoseEvidenceCancelsIsNamedAmbiguousWithItsPiece) {
  const std::vector<Quat> anchors{AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(0.0)};
  const std::vector<RelativeRotation> opposed{
      RelativeRotation{0, 1, TrueEdge(AboutY(0.0), AboutY(0.0)), 1.0},
      RelativeRotation{2, 1, TrueEdge(AboutY(0.0), AboutY(180.0)), 1.0},
  };

  const AveragedRotations solved = AverageRotations(opposed, anchors, 1000.0);
  ASSERT_TRUE(solved.valid);
  EXPECT_TRUE(solved.unplaced.empty()) << "frame 1 was reachable, so it is placed and merely unsure";
  EXPECT_EQ(solved.ambiguous, (std::vector<int32_t>{0, 1, 2}));

  // **The whole piece, however far out.** A tail of four frames with no anchor hangs off frame 2,
  // reaching five hops from the frame that tied: naming only what lies within a few hops of a tie
  // leaves its far end out, though all of it is in the piece. No fixture can rule out every
  // distance; this rules out the ones a frame's neighbours, or theirs, would give.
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

  // **And a frame that is unsure only partway through still names its piece**, which is the case
  // that decided "any sweep" over "the last". Three frames, the middle one unanchored, two believed
  // edges a half turn apart: it settles in three sweeps with the middle frame at the identity,
  // exactly between two neighbours pointing opposite ways. On the final sweep its average has a
  // single maximiser — so a per-sweep `clear()` reported nothing, and the frame whose placement was
  // a coin flip came back looking like one the edges agreed on. Constructed after this file claimed
  // the case was not constructible.
  //
  // At an anchor weight of zero, because consulted, these two anchors disagree by a half turn about
  // where the whole piece sits, which would name all three frames on every sweep — right, and
  // `AnchorsAHalfTurnApartLeaveTheWholePieceAmbiguous`, but not transient.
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

  // The settling point the docblock describes, asserted rather than described — without it this
  // arm could drift into a duplicate of the first and stay green, since both would name the same
  // piece. Frame 1 at the identity between two neighbours a half turn apart is what makes this the
  // *transient* case: it is unsure on sweep one and not on sweep three.
  EXPECT_NEAR(SeparationDeg(partway.rotations[1], Quat{}), 0.0, kSameRotationDeg);
  EXPECT_NEAR(SeparationDeg(partway.rotations[0], AboutY(180.0)), 0.0, kSameRotationDeg);

  // The same shape with the two edges agreeing leaves nobody ambiguous, so the flag is reporting the
  // cancellation rather than the topology.
  const std::vector<RelativeRotation> agreed{
      RelativeRotation{0, 1, TrueEdge(AboutY(0.0), AboutY(0.0)), 1.0},
      RelativeRotation{2, 1, TrueEdge(AboutY(0.0), AboutY(0.0)), 1.0},
  };
  const AveragedRotations settled = AverageRotations(agreed, anchors, 1000.0);
  ASSERT_TRUE(settled.valid);
  EXPECT_TRUE(settled.ambiguous.empty());
  EXPECT_NEAR(SeparationDeg(settled.rotations[1], AboutY(0.0)), 0.0, kSameRotationDeg);
}

/**
 * The list names whole pieces, each frame once and ascending, and only the pieces a tie touched.
 *
 * Two pieces of three frames, so a tie in one leaves the other unnamed and the list has edges for a
 * loop to get wrong. **Frame zero is in the first piece and frame five in the second**, so a loop
 * that skips index zero, or stops one short, names the wrong set. And the first piece is walked
 * 0, 3, 1 — its edges list frame 3 before frame 1 — so a list appended to in walk order rather than
 * built from flags comes back out of order.
 */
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

/**
 * A frame that never ties itself but averages a prediction from one that did is named too.
 *
 * Found by a review of PR #94 in a five-frame graph, kept as it was found. Frame 1 is told 0 by
 * frame 0 and a half turn by frame 4, and ties. Frame 4 does not: its two predictions, from frames
 * 1 and 0 at weights 2 and 3, have a single maximiser — but one of them is made from wherever the
 * coin put frame 1, so frame 4 sits where that choice left it: a ten-trillionth of a radian about X
 * or Y on any of the first three edges moves it 38.9 degrees. Frames 2 and 3 are joined to each
 * other and to no anchor, so they are unplaced and named there, not here.
 */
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

  // The premise, asserted: frame 4 does sit where the choice left it, so naming it is not a
  // courtesy. Any turn of a degree or more under a trillionth of a radian is that.
  std::vector<RelativeRotation> nudged = edges;
  nudged[0].rotation = Normalize(Multiply(FromAxisAngle(Vec3{1, 0, 0}, 1e-12), aboutZ));
  const AveragedRotations moved = AverageRotations(nudged, anchors, 1.0);
  ASSERT_TRUE(moved.valid);
  EXPECT_GT(SeparationDeg(moved.rotations[4], solved.rotations[4]), 1.0);
}

/**
 * A neighbour joined to nothing else carries no evidence about the frame it hangs from.
 *
 * Found by a review of PR #97. A leaf's only edge runs to frame 1, so its prediction for frame 1 is
 * frame 1's own place echoed back: averaged in, it outvotes the half-turn tie between frames 0 and
 * 2 and frame 1 stays wherever the walk first put it, which the anchors' index order decides. So a
 * neighbour whose side of the edge holds no anchor is not averaged into the frame it hangs from.
 */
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

  // **An echo need not be a bridge.** A leaf held by two edges, or an unanchored triangle hanging
  // off frame 1, is still placed from frame 1 and nothing else: removing frame 1 leaves it with no
  // anchor. Neither shape has a bridge to find.
  const std::vector<Quat> withTriangle{AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(0.0),
                                       Quat{0, 0, 0, 0}, Quat{0, 0, 0, 0}};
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

  // **An edge weighed at zero joins nothing**, so a leaf whose only other edge is one is still an
  // echo: the flood follows believed edges, as the sweep does.
  std::vector<RelativeRotation> unbelieved = withLeaf(agreeing, opposing);
  unbelieved.push_back(RelativeRotation{3, 0, agreeing, 0.0});
  const AveragedRotations ignored = AverageRotations(unbelieved, anchors, 1000.0);
  ASSERT_TRUE(ignored.valid);
  EXPECT_EQ(ignored.ambiguous, (std::vector<int32_t>{0, 1, 2, 3}));

  // **And a frame with an anchor of its own hears no echo either.** At an anchor weight of zero
  // frame 1's prior is not consulted, so nothing but the leaf could settle the tie.
  const std::vector<Quat> anchoredTie{AboutY(0.0), AboutY(0.0), AboutY(0.0), Quat{0, 0, 0, 0}};
  const AveragedRotations held = AverageRotations(withLeaf(agreeing, opposing), anchoredTie, 0.0);
  ASSERT_TRUE(held.valid);
  EXPECT_EQ(held.ambiguous, (std::vector<int32_t>{0, 1, 2, 3}));

  // Agreeing, nothing is named.
  const AveragedRotations agreed = AverageRotations(withLeaf(agreeing, agreeing), anchors, 1000.0);
  ASSERT_TRUE(agreed.valid);
  EXPECT_TRUE(agreed.ambiguous.empty());

  // **The leaf still hears the frame it hangs from**, which only a frame the sweeps move can show:
  // the walk puts frame 1 at frame 0's prediction and the leaf with it, and the average then takes
  // frame 1 halfway to frame 2's sixty degrees. A leaf that stopped averaging its frame would stay
  // where the walk left it.
  const AveragedRotations moved = AverageRotations(
      withLeaf(agreeing, TrueEdge(AboutY(0.0), AboutY(60.0))), anchors, 1000.0);
  ASSERT_TRUE(moved.valid);
  EXPECT_GT(SeparationDeg(moved.rotations[1], AboutY(0.0)), 20.0);
  EXPECT_NEAR(SeparationDeg(moved.rotations[3], moved.rotations[1]), 0.0, kSameRotationDeg);

  // And numbered the other way about, the leaf frame 0 and the tie frame 2, so no order in which
  // frames are visited is what finds the echo.
  const std::vector<Quat> renumbered{Quat{0, 0, 0, 0}, AboutY(0.0), Quat{0, 0, 0, 0}, AboutY(0.0)};
  const std::vector<RelativeRotation> reversed{RelativeRotation{1, 2, agreeing, 1.0},
                                               RelativeRotation{3, 2, opposing, 1.0},
                                               RelativeRotation{0, 2, agreeing, 1.0}};
  const AveragedRotations other = AverageRotations(reversed, renumbered, 1000.0);
  ASSERT_TRUE(other.valid);
  EXPECT_EQ(other.ambiguous, (std::vector<int32_t>{0, 1, 2, 3}));
}

/**
 * A tie the sweep's own residuals split is still a tie.
 *
 * Found by a review of PR #97 and kept as found. Frame 4's three predictions are each a half turn
 * from the others, so its top two eigenvalues are equal in the input. Frame 3 is averaged first and
 * its priors pull it a tenth of a degree, which splits frame 4's tie by a relative 1e-6: a million
 * times the eigensolver's threshold, and so read as unique on every sweep. Frame 2 is joined to
 * nothing and has no anchor, so it is unplaced rather than named.
 */
TEST(AverageRotations, ATieTheSweepsOwnResidualsSplitIsStillNamed) {
  const Quat halfX = FromAxisAngle(Vec3{1, 0, 0}, std::numbers::pi);
  const Quat halfY = FromAxisAngle(Vec3{0, 1, 0}, std::numbers::pi);
  const Quat halfZ = FromAxisAngle(Vec3{0, 0, 1}, std::numbers::pi);
  const Quat halfDiagonal =
      FromAxisAngle(Vec3{std::numbers::sqrt2 / 2, std::numbers::sqrt2 / 2, 0}, std::numbers::pi);
  const std::vector<Quat> anchors{FromAxisAngle(Vec3{0, 0, 1}, std::numbers::pi / 2), halfX,
                                  Quat{0, 0, 0, 0}, halfY, Quat{0, 0, 0, 0}, halfDiagonal};
  const std::vector<RelativeRotation> edges{
      RelativeRotation{4, 5, halfZ, 2.0}, RelativeRotation{4, 3, halfX, 1.0},
      RelativeRotation{5, 3, halfZ, 2.0}, RelativeRotation{0, 3, halfZ, 3.0},
      RelativeRotation{1, 4, halfX, 2.0}};

  const AveragedRotations solved = AverageRotations(edges, anchors, 1000.0);
  ASSERT_TRUE(solved.valid);
  EXPECT_EQ(solved.unplaced, (std::vector<int32_t>{2}));
  EXPECT_EQ(solved.ambiguous, (std::vector<int32_t>{0, 1, 3, 4, 5}));

  // The premise: frame 4 sits where an arbitrary choice put it, so naming it is not a courtesy.
  std::vector<RelativeRotation> nudged = edges;
  nudged[0].rotation = Normalize(Multiply(FromAxisAngle(Vec3{1, 0, 0}, 1e-12), halfZ));
  const AveragedRotations moved = AverageRotations(nudged, anchors, 1000.0);
  ASSERT_TRUE(moved.valid);
  EXPECT_GT(SeparationDeg(moved.rotations[4], solved.rotations[4]), 1.0);
}

/**
 * A tie is called within the measured separation of a half turn, and no wider.
 *
 * Frame 1 has no anchor and is told 0 degrees by one neighbour and nearly a half turn by the other.
 * Five hundredths of a degree short leaves a relative eigenvalue gap of 8.7e-4, under the solver's
 * threshold, and 0.065 leaves 1.13e-3, over it, which holds the threshold within about 13% of
 * itself. The anchors are heavy so the neighbours stay put and the gap is the one the edges give.
 */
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

/**
 * How much of the answer rests on priors rather than on pixels is readable.
 *
 * **Two ways a reconstruction can be mostly priors, and until these fields existed neither showed.**
 *
 * The first is the worse one, because the degraded input reports *better* than the healthy one on
 * every field there was. Twelve frames, exact edges, and one usable prior instead of twelve: a
 * single anchor plus a spanning tree is an exact fixed point, so the solve settles in one sweep with
 * `medianEdgeErrorDeg` and `maxEdgeErrorDeg` at zero, `edgesUsed` at twelve and `unplaced` empty —
 * against the healthy solve's 46 sweeps and a residual, because there twelve mutually inconsistent
 * priors have to be compromised. A caller reading those fields would pick the broken one.
 *
 * The second is quieter: frames no believed edge touches at all. They are placed, by their own
 * anchors, and `edgesUsed` counts edges rather than frames — so eleven edges among half the sphere
 * reads exactly like eleven edges across all of it.
 *
 * `anchorsUsed` and `priorOnly` are the two denominators that were missing.
 */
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

  // One prior of twelve. Every field the struct had before is equal or *better* here.
  std::vector<Quat> lonely(static_cast<size_t>(kFrames), Quat{0, 0, 0, 0});
  lonely[0] = anchors[0];
  const AveragedRotations starved = AverageRotations(edges, lonely, 0.01);
  ASSERT_TRUE(starved.valid);
  EXPECT_EQ(starved.edgesUsed, healthy.edgesUsed) << "the old fields have to agree, or this proves nothing";
  EXPECT_TRUE(starved.unplaced.empty());
  EXPECT_LT(starved.maxEdgeErrorDeg, healthy.maxEdgeErrorDeg)
      << "the starved solve should look better on the old fields, which is the point";
  EXPECT_EQ(starved.anchorsUsed, 1) << "the one field that tells them apart";

  // Frames no believed edge touches. Eleven edges, all among the first six frames.
  std::vector<RelativeRotation> lopsided;
  for (int32_t a = 0; a < 6 && lopsided.size() < 11; ++a) {
    for (int32_t b = a + 1; b < 6 && lopsided.size() < 11; ++b) {
      lopsided.push_back(RelativeRotation{a, b, TrueEdge(truth[static_cast<size_t>(a)],
                                                        truth[static_cast<size_t>(b)]), 1.0});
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

  // A discarded edge does not count as touching a frame, which is the same rule `edgesUsed` keeps.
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

  // **Frame zero, because this list is the third copy of a loop whose other two were given exactly
  // this fixture and it was not.** `unplaced` and `ambiguous` are built by the same four lines and
  // both are pinned against a start at index 1; this one was written in the commit that pinned
  // them, twelve lines under a comment spelling out that skipping index 0 is a one-token change
  // leaving the promise false, and every fixture above puts its prior-only frames at 6 or higher.
  // Three frames: the first has a prior and no edge, the other two have a believed edge between
  // them, so `priorOnly` is exactly `{0}` and a loop starting at 1 answers `{}`.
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
// Asserted one at a time rather than in a loop over "bad inputs", because a loop proves that
// something refused and not that the right thing did.

TEST(AverageRotations, NoFramesIsARefusal) {
  EXPECT_FALSE(AverageRotations({}, {}, 0.01).valid);
}

/**
 * More frames than an `int32_t` can name is a refusal, not a cast.
 *
 * `anchors.size()` is a `size_t` and the frame index is an `int32_t`, so the conversion between them
 * is where this stops being arithmetic. Both ends reproduce on a `MAP_NORESERVE` mapping, which
 * hands out a span of any length for no physical pages: at `2^31` the cast wraps
 * negative and the first allocation throws, which under `-fno-exceptions` is `std::terminate` rather
 * than a refusal; at `2^32 + 3` it wraps to 3 and answers `valid == true` over a silently truncated
 * solve whose `rotations` is not parallel to its `anchors`.
 *
 * The test cannot allocate that, so it asserts the gate rather than the wrap: a span constructed over
 * a null pointer with a length past `INT32_MAX` is refused before anything reads it. That is a real
 * span of that length — `std::span` does no dereferencing to be built — and the refusal happens on
 * the first two lines of the function, which is the whole claim.
 */
TEST(AverageRotations, MoreFramesThanAnIndexCanNameIsARefusal) {
  const size_t tooMany = static_cast<size_t>(std::numeric_limits<int32_t>::max()) + 1;
  const std::span<const Quat> unreadable(static_cast<const Quat*>(nullptr), tooMany);
  EXPECT_FALSE(AverageRotations({}, unreadable, 0.01).valid);

  // And the same on the edge list, which is counted into an `int32_t` for `Incidence::edge`.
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

/**
 * An out-of-range edge is refused even at weight zero.
 *
 * The weight says how much an edge is believed, which is a question about a measurement; an index
 * that names no frame is not a measurement at all. Refusing it only when it is consulted would make
 * the same malformed input readable or not depending on a number beside it — and would leave the
 * bounds check load-bearing on the weight rather than on the index.
 */
TEST(AverageRotations, AnOutOfRangeEdgeIsRefusedEvenAtWeightZero) {
  const std::vector<Quat> truth = Ring(kFrames);
  std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  edges.push_back(RelativeRotation{0, kFrames + 4, AboutY(10.0), 0.0});
  EXPECT_FALSE(AverageRotations(edges, truth, 0.01).valid);
}

/**
 * An edge from a frame to itself is a refusal.
 *
 * `conjugate(q) * q` is the identity whatever `q` is, so a self edge says either nothing at all or
 * something impossible — and the solver would read it as a prediction that frame `i` should be
 * `q[i] * rotation`, which pulls the frame a fixed amount every sweep and never settles. It is not a
 * measurement to disbelieve at a low weight; it is not a measurement.
 */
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

/**
 * An edge whose rotation was never written is refused, not answered as the identity.
 *
 * `Quat` defaults to the identity — the contract's choice, and the right one for a value that has to
 * be *some* rotation — so `RelativeRotation{0, 1}` used to carry a perfectly admissible claim that
 * frames 0 and 1 share an orientation, at full weight. `valid = 1`, `edgesUsed = 1`,
 * `maxEdgeErrorDeg = 0`: a measurement nobody made, reported as a perfect one. The header's
 * asymmetry argument — an unusable *edge* rotation is a refusal because "an edge exists because
 * something measured it" — covered a broken rotation and not an absent one, and the absent one is
 * the more ordinary mistake: a caller filling `from`, `to` and `weight` from a `PairwiseResult` and
 * forgetting the field.
 *
 * So `RelativeRotation::rotation` defaults to the zero quaternion, a value the gate refuses — one of
 * many; the test pins the refusal, not the zero, and NaN or a norm under 1e-12 would do as well. Every edge in this file spells its rotation, so nothing else moves — and the default
 * `RelativeRotation{}` was already refused, but only because `from == to`, which is not the reason
 * that should be doing the work.
 *
 * Both spellings of forgetting the field are here, and the docblock first said only one was
 * possible. It claimed `-Werror=missing-field-initializers` refuses `RelativeRotation{0, 1}` at
 * compile time — which it did, against the header before the default was added. A field with a
 * default member initialiser is exempt from that warning in both GCC and Clang, so the fix that
 * introduced the default is what made the aggregate form compile. The claim was an observation of
 * the old header carried into the commit that changed it. Both arms now reach the zero default and
 * both are refused, which is the property that matters.
 */
TEST(AverageRotations, AnEdgeWhoseRotationWasNeverWrittenIsARefusal) {
  const std::vector<Quat> anchors{AboutY(0.0), AboutY(30.0)};

  RelativeRotation assigned;
  assigned.from = 0;
  assigned.to = 1;
  assigned.weight = 1.0;
  const AveragedRotations byAssignment = AverageRotations(std::vector<RelativeRotation>{assigned}, anchors, 0.01);
  EXPECT_FALSE(byAssignment.valid) << "an edge nobody wrote a rotation into was answered";
  EXPECT_TRUE(byAssignment.rotations.empty());

  const std::vector<RelativeRotation> aggregate{RelativeRotation{0, 1}};
  const AveragedRotations byAggregate = AverageRotations(aggregate, anchors, 0.01);
  EXPECT_FALSE(byAggregate.valid) << "the aggregate spelling compiles now, and it has to be refused too";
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

/**
 * No usable anchor anywhere is a refusal, and it is the gauge that makes it one.
 *
 * With edges alone the answer is determined only up to a common rotation, so every reconstruction
 * is as good as every other and the one that would come back is whatever the solver's
 * initialisation happened to start from — an arbitrary choice dressed as a measurement. The same
 * input with a single usable anchor is answerable, which is the second half of this test and is
 * what says the refusal is about the gauge rather than about the anchors being present.
 */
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
    EXPECT_NEAR(SeparationDeg(solved.rotations[i], truth[i]), 0.0, kSameRotationDeg) << "frame " << i;
  }
}

/**
 * An anchor span shorter than the frames the edges name is a refusal.
 *
 * `anchors` is what says how many frames there are, so an edge naming a frame beyond it is the
 * out-of-range case above. This is the same fact asserted from the other side: there is no frame
 * count hiding anywhere else that the two could be checked against separately.
 */
TEST(AverageRotations, EdgesReachingPastTheAnchorsAreRefused) {
  const std::vector<Quat> truth = Ring(kFrames);
  const std::vector<RelativeRotation> edges = RingEdges(truth, 0.0);
  const std::vector<Quat> shorter(truth.begin(), truth.begin() + 4);
  EXPECT_FALSE(AverageRotations(edges, shorter, 0.01).valid);
}

}  // namespace
}  // namespace sphanorama
