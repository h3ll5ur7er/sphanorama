#include "support/rotation_scoring.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

#include <gtest/gtest.h>

#include "support/same_rotation.h"
#include "utilities/quaternion.h"

namespace sphanorama::test {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;

Quat Yaw(double deg) {
  return FromAxisAngle(Vec3{0, 1, 0}, deg / kDegPerRad);
}
Quat Pitch(double deg) {
  return FromAxisAngle(Vec3{1, 0, 0}, deg / kDegPerRad);
}
Quat Roll(double deg) {
  return FromAxisAngle(Vec3{0, 0, 1}, deg / kDegPerRad);
}

std::vector<Quat> ARing(int count) {
  std::vector<Quat> ring;
  for (int i = 0; i < count; ++i) {
    ring.push_back(Multiply(Yaw(360.0 * i / count), Pitch(i % 3 == 0 ? 12.0 : -7.0)));
  }
  return ring;
}

// On the left, because `Quat` is device to world and the gauge is in the world.
std::vector<Quat> TurnedBy(const Quat& gauge, const std::vector<Quat>& frames) {
  std::vector<Quat> turned;
  for (const Quat& q : frames) turned.push_back(Multiply(gauge, q));
  return turned;
}

double DegBetween(const Quat& a, const Quat& b) {
  return AngleBetween(a, b) * kDegPerRad;
}

TEST(RotationScoring, TruthScoredAgainstItselfIsZeroEverywhere) {
  const std::vector<Quat> truth = ARing(8);

  const RotationScore score = ScoreRotations(truth, truth);

  ASSERT_TRUE(score.valid);
  ASSERT_EQ(score.perFrameDeg.size(), truth.size());
  for (double deg : score.perFrameDeg) EXPECT_NEAR(deg, 0.0, kSameRotationDeg);
  EXPECT_NEAR(score.medianDeg, 0.0, kSameRotationDeg);
  EXPECT_NEAR(score.maxDeg, 0.0, kSameRotationDeg);
}

// Every frame is wrong by the same 32 degrees and the reconstruction is perfect.
TEST(RotationScoring, AWholeReconstructionTurnedByOneRotationScoresZero) {
  const std::vector<Quat> truth = ARing(8);
  const Quat gauge = Multiply(Yaw(30.0), Roll(12.0));
  const std::vector<Quat> estimated = TurnedBy(Conjugate(gauge), truth);

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  for (double deg : score.perFrameDeg) EXPECT_NEAR(deg, 0.0, kSameRotationDeg);
  EXPECT_NEAR(DegBetween(score.alignment, gauge), 0.0, kSameRotationDeg);
}

// What makes the test above mean something: with the gauge left in, every frame reads as wrong by
// the gauge's angle.
TEST(RotationScoring, WithoutTheGaugeThatSameReconstructionWouldReadAsWrongOnEveryFrame) {
  const std::vector<Quat> truth = ARing(8);
  const Quat gauge = Multiply(Yaw(30.0), Roll(12.0));
  const std::vector<Quat> estimated = TurnedBy(Conjugate(gauge), truth);
  const double gaugeDeg = DegBetween(gauge, Quat{});

  ASSERT_GT(gaugeDeg, 30.0) << "a gauge worth quotienting";
  for (size_t i = 0; i < truth.size(); ++i) {
    EXPECT_NEAR(DegBetween(estimated[i], truth[i]), gaugeDeg, 1e-9);
  }
  const RotationScore score = ScoreRotations(estimated, truth);
  ASSERT_TRUE(score.valid);
  EXPECT_NEAR(score.maxDeg, 0.0, kSameRotationDeg);
}

// With one pair, some gauge always lands the estimate exactly on the truth.
TEST(RotationScoring, ASingleFrameAlwaysScoresZeroBecauseTheGaugeAbsorbsAllOfIt) {
  const std::vector<Quat> truth{Yaw(15.0)};
  const std::vector<Quat> estimated{Multiply(Pitch(80.0), Yaw(15.0))};

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  ASSERT_EQ(score.perFrameDeg.size(), 1u);
  EXPECT_NEAR(score.perFrameDeg[0], 0.0, kSameRotationDeg);
}

// The gauge takes the common half, so a relative error of theta is theta/2 on each.
TEST(RotationScoring, TwoFramesSplitTheirRelativeErrorBetweenThem) {
  const std::vector<Quat> truth{Quat{}, Yaw(40.0)};
  const std::vector<Quat> estimated{Quat{}, Yaw(50.0)};

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  EXPECT_NEAR(score.perFrameDeg[0], 5.0, 1e-6);
  EXPECT_NEAR(score.perFrameDeg[1], 5.0, 1e-6);
  EXPECT_NEAR(score.medianDeg, 5.0, 1e-6);
}

// Against the sorted errors and not against bounds, which could not tell the median from the
// minimum.
TEST(RotationScoring, OneFrameOffByItselfMovesTheMaxFarAndTheMedianOnlyALittle) {
  const std::vector<Quat> truth = ARing(9);
  std::vector<Quat> estimated = truth;
  estimated[4] = Multiply(Pitch(20.0), estimated[4]);

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  std::vector<double> sorted = score.perFrameDeg;
  std::sort(sorted.begin(), sorted.end());

  EXPECT_NEAR(score.medianDeg, sorted[4], 1e-12);
  EXPECT_GT(score.medianDeg, sorted[0]) << "median is indistinguishable from the minimum";
  EXPECT_NEAR(score.maxDeg, sorted[8], 1e-12);

  // The outlier moves the median through the alignment, so the eight untouched frames carry the
  // same error.
  EXPECT_GT(score.medianDeg, 1.0) << "the outlier left no trace at all in the middle value";
  EXPECT_LT(score.medianDeg, 3.0);
  EXPECT_GT(score.maxDeg, 15.0);
  for (size_t i = 0; i < 8; ++i) EXPECT_NEAR(sorted[i], sorted[0], 1e-9);
}

// q and -q are the same rotation, and a sensor's stream may flip sign. Exactly half are flipped:
// summed instead of averaged, the residuals then cancel to nothing, and any other split outvotes
// the flipped ones. The gauge is there because without one that sum falls back to the identity, the
// right answer by accident.
TEST(RotationScoring, NegatingHalfTheQuaternionsChangesNothing) {
  const std::vector<Quat> truth = ARing(6);
  const Quat gauge = Multiply(Yaw(60.0), Pitch(20.0));
  std::vector<Quat> estimated = TurnedBy(Conjugate(gauge), truth);
  const auto negate = [](const Quat& q) { return Quat{-q.w, -q.x, -q.y, -q.z}; };
  estimated[1] = negate(estimated[1]);
  estimated[3] = negate(estimated[3]);
  estimated[5] = negate(estimated[5]);

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  for (double deg : score.perFrameDeg) EXPECT_NEAR(deg, 0.0, kSameRotationDeg);
  EXPECT_NEAR(DegBetween(score.alignment, gauge), 0.0, kSameRotationDeg);

  // And in the truth, which reaches the residual another way.
  std::vector<Quat> negatedTruth = truth;
  negatedTruth[0] = negate(truth[0]);
  negatedTruth[2] = negate(truth[2]);
  negatedTruth[4] = negate(truth[4]);
  const RotationScore fromTruthSide =
      ScoreRotations(TurnedBy(Conjugate(gauge), truth), negatedTruth);
  ASSERT_TRUE(fromTruthSide.valid);
  for (double deg : fromTruthSide.perFrameDeg) EXPECT_NEAR(deg, 0.0, kSameRotationDeg);
}

// Nudged six ways, the objective has to get worse each time. The gauge is large so that the
// identity, or an answer that was not searched for, is far from the best.
TEST(RotationScoring, NoNearbyRotationAlignsBetterThanTheOneChosen) {
  const std::vector<Quat> truth = ARing(7);
  const Quat gauge = Multiply(Yaw(55.0), Roll(-24.0));
  std::vector<Quat> estimated;
  for (size_t i = 0; i < truth.size(); ++i) {
    // Errors large enough that the alignment is a genuine compromise rather than exact.
    const double wobble = (i % 2 == 0) ? 4.0 : -6.0;
    estimated.push_back(Multiply(FromAxisAngle(Vec3{0.3, 0.8, -0.5}, wobble / kDegPerRad),
                                 Multiply(Conjugate(gauge), truth[i])));
  }

  const GaugeAlignment best = BestGaugeAlignment(estimated, truth);
  ASSERT_TRUE(best.valid);

  // What the alignment maximises.
  const auto objective = [&](const Quat& g) {
    double total = 0;
    for (size_t i = 0; i < truth.size(); ++i) {
      const Quat aligned = Normalize(Multiply(g, estimated[i]));
      const Quat t = Normalize(truth[i]);
      const double dot = aligned.w * t.w + aligned.x * t.x + aligned.y * t.y + aligned.z * t.z;
      total += dot * dot;
    }
    return total;
  };

  const double atBest = objective(best.rotation);
  const Vec3 axes[3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  for (const Vec3& axis : axes) {
    for (double nudge : {0.5, -0.5}) {
      const Quat perturbed = Multiply(FromAxisAngle(axis, nudge / kDegPerRad), best.rotation);
      EXPECT_LT(objective(perturbed), atBest) << "a nudge beat the chosen alignment";
    }
  }
  // Rules out a distant second maximum, which the nudges cannot see. It says little about
  // precision: of 2,000 draws none fires until the alignment is 13 degrees out.
  std::mt19937_64 rng(11071988);
  std::normal_distribution<double> gaussian(0.0, 1.0);
  for (int trial = 0; trial < 2000; ++trial) {
    const Quat far = Normalize(Quat{gaussian(rng), gaussian(rng), gaussian(rng), gaussian(rng)});
    EXPECT_LT(objective(far), atBest + 1e-9);
  }
}

// Residuals with no common direction leave almost no gap between the eigenvalues, which is where
// power iteration stops converging and Jacobi does not (ADR 0049).
TEST(RotationScoring, TheAlignmentIsStillTheBestOneWhenHalfTheEstimatesAreWorthless) {
  std::mt19937_64 rng(20260908);
  std::normal_distribution<double> gaussian(0.0, 1.0);
  const auto randomRotation = [&] {
    return Normalize(Quat{gaussian(rng), gaussian(rng), gaussian(rng), gaussian(rng)});
  };

  const std::vector<Quat> truth = ARing(12);
  const Quat gauge = Multiply(Yaw(63.0), Pitch(21.0));
  std::vector<Quat> estimated;
  for (size_t i = 0; i < truth.size(); ++i) {
    estimated.push_back(i % 2 == 0 ? Multiply(Conjugate(gauge), truth[i]) : randomRotation());
  }

  const GaugeAlignment best = BestGaugeAlignment(estimated, truth);
  ASSERT_TRUE(best.valid);

  const auto objective = [&](const Quat& g) {
    double total = 0;
    for (size_t i = 0; i < truth.size(); ++i) {
      const Quat aligned = Normalize(Multiply(g, estimated[i]));
      const Quat t = Normalize(truth[i]);
      const double dot = aligned.w * t.w + aligned.x * t.x + aligned.y * t.y + aligned.z * t.z;
      total += dot * dot;
    }
    return total;
  };

  const double atBest = objective(best.rotation);
  const Vec3 axes[3]{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  for (const Vec3& axis : axes) {
    for (double nudge : {0.25, -0.25, 3.0, -3.0}) {
      const Quat perturbed = Multiply(FromAxisAngle(axis, nudge / kDegPerRad), best.rotation);
      EXPECT_LT(objective(perturbed), atBest) << "a nudge beat the chosen alignment";
    }
  }
  for (int trial = 0; trial < 2000; ++trial) {
    EXPECT_LT(objective(randomRotation()), atBest + 1e-9);
  }
}

TEST(RotationScoring, ALargeGaugeIsRemovedJustAsCompletelyAsASmallOne) {
  const std::vector<Quat> truth = ARing(8);
  const Quat gauge = Multiply(Yaw(170.0), Pitch(85.0));
  std::vector<Quat> estimated = TurnedBy(Conjugate(gauge), truth);
  estimated[3] = Multiply(Roll(2.0), estimated[3]);

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  // Known in closed form: seven frames are exact and one is 2 degrees out, so the gauge takes 2/8
  // of it, the seven inherit that and the eighth keeps the rest.
  std::vector<double> sorted = score.perFrameDeg;
  std::sort(sorted.begin(), sorted.end());
  for (size_t i = 0; i < 7; ++i) EXPECT_NEAR(sorted[i], 2.0 / 8.0, 1e-3) << "frame " << i;
  EXPECT_NEAR(sorted[7], 2.0 - 2.0 / 8.0, 1e-3);
  EXPECT_NEAR(score.medianDeg, 2.0 / 8.0, 1e-3);
  EXPECT_NEAR(score.maxDeg, 2.0 - 2.0 / 8.0, 1e-3);
}

TEST(RotationScoring, ThePerFrameErrorsComeBackInTheOrderTheFramesWereGiven) {
  const std::vector<Quat> truth = ARing(6);
  std::vector<Quat> estimated = truth;
  estimated[1] = Multiply(Roll(4.0), estimated[1]);
  estimated[4] = Multiply(Pitch(16.0), estimated[4]);

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  ASSERT_EQ(score.perFrameDeg.size(), 6u);
  // Index 4 is out furthest, index 1 next, and the untouched frames sit below both.
  EXPECT_GT(score.perFrameDeg[4], score.perFrameDeg[1]);
  for (size_t i : {0u, 2u, 3u, 5u}) {
    EXPECT_LT(score.perFrameDeg[i], score.perFrameDeg[1]) << "untouched frame " << i;
    EXPECT_LT(score.perFrameDeg[i], score.perFrameDeg[4]) << "untouched frame " << i;
  }
}

// Walks across the largest norm the gate admits. If the gate and `Normalize` disagreed there in the
// last digit, an admitted estimate would become the identity (ADR 0102).
TEST(RotationScoring, AnEstimateOnlyScaledFromTheTruthScoresZero) {
  std::mt19937_64 rng(0x5eed);
  std::normal_distribution<double> gauss(0.0, 1.0);
  const Quat a = Normalize(Quat{gauss(rng), gauss(rng), gauss(rng), gauss(rng)});
  int scored = 0;
  int wrong = 0;
  for (int i = 0; i < 64; ++i) {
    const Quat b = Normalize(Quat{gauss(rng), gauss(rng), gauss(rng), gauss(rng)});
    double scale = std::sqrt(std::numeric_limits<double>::max());
    for (int step = 0; step < 256; ++step) scale = std::nextafter(scale, 0.0);
    for (int step = 0; step < 512; ++step) {
      const std::vector<Quat> estimated{a,
                                        Quat{b.w * scale, b.x * scale, b.y * scale, b.z * scale}};
      const RotationScore score = ScoreRotations(estimated, {a, b});
      if (score.valid) {
        ++scored;
        if (!(score.maxDeg < kSameRotationDeg)) ++wrong;
      }
      scale = std::nextafter(scale, std::numeric_limits<double>::infinity());
    }
  }
  EXPECT_GT(scored, 0);
  EXPECT_LT(scored, 64 * 512);
  EXPECT_EQ(wrong, 0) << wrong << " estimates equal to the truth up to scale scored as wrong";
}

// The error is multiplied on the right, in each camera's own frame, where it differs with the
// frame. On the left it cancels the frames out: every residual is the same whatever `ARing` holds,
// so the other tests here do not depend on the ring.
TEST(RotationScoring, AnErrorInEachCamerasOwnFrameMakesTheFramesThemselvesMatter) {
  const std::vector<Quat> truth = ARing(8);
  // Large, because the spread between frames grows faster than the error: on this ring 0.03 degrees
  // at an error of 5, 0.94 at 30, 4.18 at 60.
  const Quat localError = Multiply(Roll(60.0), Pitch(22.0));
  std::vector<Quat> estimated;
  for (const Quat& q : truth) estimated.push_back(Multiply(q, localError));

  const RotationScore score = ScoreRotations(estimated, truth);
  ASSERT_TRUE(score.valid);

  double smallest = score.perFrameDeg[0];
  double largest = score.perFrameDeg[0];
  for (double deg : score.perFrameDeg) {
    smallest = std::min(smallest, deg);
    largest = std::max(largest, deg);
  }
  // Identical frames give a spread of zero, so this fails if `ARing` stops giving distinct ones.
  EXPECT_GT(largest - smallest, 1.0) << "the per-frame errors do not depend on the frames";

  // The control: on the left the same error is one residual, and every frame reports the same
  // number but for rounding.
  std::vector<Quat> leftInstead;
  for (const Quat& q : truth) leftInstead.push_back(Multiply(localError, q));
  const RotationScore collapsed = ScoreRotations(leftInstead, truth);
  ASSERT_TRUE(collapsed.valid);
  for (double deg : collapsed.perFrameDeg) {
    EXPECT_NEAR(deg, collapsed.perFrameDeg[0], kSameRotationDeg);
  }
}

// Two frames 180 degrees apart leave the top two eigenvalues equal, so a whole plane of rotations
// maximises the objective.
TEST(RotationScoring, AnAlignmentThatCouldHaveBeenAnythingSaysSo) {
  const std::vector<Quat> truth{Quat{}, Yaw(40.0)};
  const std::vector<Quat> estimated{Quat{}, Multiply(Yaw(180.0), Yaw(40.0))};

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  EXPECT_FALSE(score.alignmentIsUnique);

  // Which one comes back depends on the order of the input. Neither is an even split.
  const std::vector<Quat> swappedTruth{truth[1], truth[0]};
  const std::vector<Quat> swappedEstimate{estimated[1], estimated[0]};
  const RotationScore swapped = ScoreRotations(swappedEstimate, swappedTruth);
  ASSERT_TRUE(swapped.valid);
  EXPECT_FALSE(swapped.alignmentIsUnique);
  EXPECT_NEAR(score.perFrameDeg[0] + score.perFrameDeg[1], 180.0, 1e-6);
  EXPECT_NEAR(swapped.perFrameDeg[0] + swapped.perFrameDeg[1], 180.0, 1e-6);
  EXPECT_NEAR(score.perFrameDeg[0], swapped.perFrameDeg[1], 1e-6);
}

TEST(RotationScoring, AnOrdinaryReconstructionsAlignmentIsUnique) {
  const std::vector<Quat> truth = ARing(8);
  std::vector<Quat> estimated = TurnedBy(Conjugate(Yaw(25.0)), truth);
  estimated[3] = Multiply(Roll(2.0), estimated[3]);

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  EXPECT_TRUE(score.alignmentIsUnique);
}

// A promise of the score, whichever call keeps it: `AngleBetween` normalises too.
TEST(RotationScoring, AScaledQuaternionIsTheSameRotationAndScoresTheSame) {
  const std::vector<Quat> truth = ARing(5);
  std::vector<Quat> unit = TurnedBy(Conjugate(Yaw(18.0)), truth);
  unit[2] = Multiply(Pitch(11.0), unit[2]);

  const RotationScore reference = ScoreRotations(unit, truth);
  ASSERT_TRUE(reference.valid);

  const auto scale = [](const Quat& q, double k) {
    return Quat{q.w * k, q.x * k, q.y * k, q.z * k};
  };
  for (double k : {1e-11, 1e-3, 7.0, 1e6, 1e120}) {
    std::vector<Quat> scaled = unit;
    for (size_t i = 0; i < scaled.size(); ++i) scaled[i] = scale(scaled[i], k);
    const RotationScore score = ScoreRotations(scaled, truth);
    ASSERT_TRUE(score.valid) << "scale " << k;
    for (size_t i = 0; i < score.perFrameDeg.size(); ++i) {
      EXPECT_NEAR(score.perFrameDeg[i], reference.perFrameDeg[i], 1e-9) << "scale " << k;
    }
  }
}

TEST(RotationScoring, AnOutlierMovesTheMedianToo) {
  struct Case {
    int frames;
    double lower;
    double upper;
  };
  // One frame turned by 120 degrees and the rest exact.
  const Case cases[]{{9, 6.0, 7.2}, {31, 1.4, 2.0}, {61, 0.7, 1.0}};

  for (const Case& c : cases) {
    const std::vector<Quat> truth = ARing(c.frames);
    std::vector<Quat> estimated = truth;
    estimated[c.frames / 2] = Multiply(Pitch(120.0), estimated[c.frames / 2]);

    const RotationScore score = ScoreRotations(estimated, truth);

    ASSERT_TRUE(score.valid);
    EXPECT_GT(score.medianDeg, c.lower) << c.frames << " frames";
    EXPECT_LT(score.medianDeg, c.upper) << c.frames << " frames";
    // Still steadier than the mean, which is why it is the number to quote.
    EXPECT_LT(score.medianDeg, score.meanDeg) << c.frames << " frames";
  }
}

TEST(RotationScoring, MismatchedLengthsAreRefused) {
  const RotationScore score = ScoreRotations(ARing(4), ARing(5));

  EXPECT_FALSE(score.valid);
  EXPECT_TRUE(score.perFrameDeg.empty());
}

TEST(RotationScoring, AnEmptyReconstructionIsRefused) {
  const RotationScore score = ScoreRotations({}, {});

  EXPECT_FALSE(score.valid);
}

TEST(RotationScoring, AQuaternionThatIsNotARotationIsRefused) {
  const std::vector<Quat> truth = ARing(3);

  std::vector<Quat> zeroed = truth;
  zeroed[1] = Quat{0, 0, 0, 0};
  EXPECT_FALSE(ScoreRotations(zeroed, truth).valid);

  std::vector<Quat> notANumber = truth;
  notANumber[2] = Quat{std::numeric_limits<double>::quiet_NaN(), 0, 0, 0};
  EXPECT_FALSE(ScoreRotations(notANumber, truth).valid);

  std::vector<Quat> brokenTruth = truth;
  brokenTruth[0] = Quat{0, 0, 0, 0};
  EXPECT_FALSE(ScoreRotations(truth, brokenTruth).valid);

  // Every component is finite and the norm is not, because squaring overflows. A check of the
  // components alone would admit it.
  std::vector<Quat> finiteButNotARotation = truth;
  finiteButNotARotation[1] = Quat{0, 1e200, 0, 0};
  EXPECT_FALSE(ScoreRotations(finiteButNotARotation, truth).valid);

  std::vector<Quat> infinite = truth;
  infinite[2] = Quat{std::numeric_limits<double>::infinity(), 0, 0, 0};
  EXPECT_FALSE(ScoreRotations(infinite, truth).valid);
}

TEST(RotationScoring, TheMedianOfAnEvenCountIsTheMeanOfTheTwoMiddleValues) {
  const std::vector<Quat> truth = ARing(4);
  std::vector<Quat> estimated = truth;
  estimated[1] = Multiply(Roll(2.0), estimated[1]);
  estimated[2] = Multiply(Pitch(6.0), estimated[2]);
  estimated[3] = Multiply(Yaw(12.0), estimated[3]);

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  std::vector<double> sorted = score.perFrameDeg;
  std::sort(sorted.begin(), sorted.end());

  // Far enough apart that the mean of the two is not also one of them.
  ASSERT_GT(sorted[2] - sorted[1], 1.0);
  EXPECT_NEAR(score.medianDeg, (sorted[1] + sorted[2]) * 0.5, 1e-9);
}

// Every frame is off by a different amount: with one outlier against a flat rest, the middle value
// equals its neighbours and a wrong index would not show.
TEST(RotationScoring, TheMedianOfAnOddCountIsTheMiddleValueAndNotItsNeighbour) {
  const std::vector<Quat> truth = ARing(5);
  std::vector<Quat> estimated = truth;
  estimated[1] = Multiply(Roll(2.0), estimated[1]);
  estimated[2] = Multiply(Pitch(6.0), estimated[2]);
  estimated[3] = Multiply(Yaw(12.0), estimated[3]);
  estimated[4] = Multiply(Roll(20.0), estimated[4]);

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  ASSERT_EQ(score.perFrameDeg.size(), 5u);
  std::vector<double> sorted = score.perFrameDeg;
  std::sort(sorted.begin(), sorted.end());

  ASSERT_GT(sorted[2] - sorted[1], 1.0) << "the index below is not distinguishable";
  ASSERT_GT(sorted[3] - sorted[2], 1.0) << "the index above is not distinguishable";
  EXPECT_NEAR(score.medianDeg, sorted[2], 1e-12);
}

TEST(RotationScoring, TheMeanAndMaxDescribeTheSamePerFrameNumbers) {
  const std::vector<Quat> truth = ARing(5);
  std::vector<Quat> estimated = truth;
  estimated[1] = Multiply(Pitch(3.0), estimated[1]);
  estimated[4] = Multiply(Yaw(9.0), estimated[4]);

  const RotationScore score = ScoreRotations(estimated, truth);

  ASSERT_TRUE(score.valid);
  double sum = 0;
  double worst = 0;
  for (double deg : score.perFrameDeg) {
    sum += deg;
    worst = std::max(worst, deg);
  }
  EXPECT_NEAR(score.meanDeg, sum / static_cast<double>(score.perFrameDeg.size()), 1e-12);
  EXPECT_NEAR(score.maxDeg, worst, 1e-12);
}

}  // namespace
}  // namespace sphanorama::test
