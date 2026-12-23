#include "utilities/quaternion_average.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

#include "support/same_rotation.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

using test::kSameRotationDeg;
using test::kSameRotationRad;

constexpr double kDegPerRad = 180.0 / std::numbers::pi;

Quat AboutY(double degrees) { return FromAxisAngle(Vec3{0, 1, 0}, degrees / kDegPerRad); }

double SeparationDeg(const Quat& a, const Quat& b) { return AngleBetween(a, b) * kDegPerRad; }

// Where a weighted average of rotations about one axis lands. A turn of `a` degrees is the
// quaternion `(cos(a/2), sin(a/2) * axis)`, and the traceless part of its outer product is built
// from `cos(a)` and `sin(a)`, so the principal eigenvector of the weighted sum sits at `atan2(sum w
// sin a, sum w cos a)`. Derived and not measured from the implementation, so the tests below can
// assert a number.
double ExpectedAngleDeg(const std::vector<double>& degrees, const std::vector<double>& weights) {
  double s = 0;
  double c = 0;
  for (size_t i = 0; i < degrees.size(); ++i) {
    s += weights[i] * std::sin(degrees[i] / kDegPerRad);
    c += weights[i] * std::cos(degrees[i] / kDegPerRad);
  }
  return std::atan2(s, c) * kDegPerRad;
}

// With one input the outer-product sum has rank one and its principal eigenvector is the input.
// Anything else means that the eigensolver does not solve.
TEST(AverageQuaternions, OneRotationIsItsOwnAverage) {
  const std::vector<Quat> only{AboutY(37.0)};
  const QuaternionAverage average = AverageQuaternions(only, {});
  ASSERT_TRUE(average.valid);
  EXPECT_NEAR(SeparationDeg(average.rotation, only[0]), 0.0, kSameRotationDeg);
}

// `q` and `-q` are the same orientation, and their mean by components is the zero quaternion, which
// `Normalize` answers with the identity. The outer product is the same for both. Nothing upstream
// settles a measured quaternion's sign, so a capture can hold both.
TEST(AverageQuaternions, ASignFlippedCopyIsTheSameOrientationAndNotACancellingOne) {
  const Quat turn = AboutY(37.0);
  const std::vector<Quat> both{turn, Quat{-turn.w, -turn.x, -turn.y, -turn.z}};
  const QuaternionAverage average = AverageQuaternions(both, {});
  ASSERT_TRUE(average.valid);
  EXPECT_NEAR(SeparationDeg(average.rotation, turn), 0.0, kSameRotationDeg);
}

// With a literal, so that a mistake in `ExpectedAngleDeg` and a matching one in the implementation
// cannot agree.
TEST(AverageQuaternions, TwoTurnsAboutOneAxisAverageToTheAngleBetweenThem) {
  const std::vector<Quat> pair{AboutY(10.0), AboutY(50.0)};
  ASSERT_NEAR(ExpectedAngleDeg({10.0, 50.0}, {1.0, 1.0}), 30.0, 1e-9);

  const QuaternionAverage average = AverageQuaternions(pair, {});
  ASSERT_TRUE(average.valid);
  EXPECT_NEAR(SeparationDeg(average.rotation, AboutY(30.0)), 0.0, kSameRotationDeg);
}

// Two unit quaternions with a positive dot product have Markley's average in closed form,
// `Normalize(a + b)`, to 1e-14 up to about 170 degrees apart. Past that the conditioning decides
// the error and not the solver.
//
// So these say how far the eigensolver goes, in the debug and in the fused build: the first fails a
// stop of 1e-28 or looser in place of 1e-30, and the second a budget of 4 sweeps in place of 24.
TEST(AverageQuaternions, TwoRotationsAnyDistanceApartAverageToTheirNormalisedSum) {
  struct Pair { Vec3 axis; double deg; Vec3 turnAxis; double turnDeg; const char* catches; };
  const Pair pairs[] = {
      {{-1, 0, 3}, 40.0, {-2, -2, 1}, 170.0, "a stop of 1e-28 or looser, 8.4e-14 out"},
      {{0, 1, 2}, 135.0, {-1, -1, 1}, 149.0, "a budget of four sweeps, 5.9e-9 out"},
  };
  for (const Pair& pair : pairs) {
    const Quat a = FromAxisAngle(pair.axis, pair.deg / kDegPerRad);
    const Quat b = Multiply(FromAxisAngle(pair.turnAxis, pair.turnDeg / kDegPerRad), a);
    ASSERT_GT(a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z, 0.0)
        << "the closed form needs the two on the same side";
    const Quat expected = Normalize(Quat{a.w + b.w, a.x + b.x, a.y + b.y, a.z + b.z});

    const std::vector<Quat> both{a, b};
    const QuaternionAverage average = AverageQuaternions(both, {});
    ASSERT_TRUE(average.valid);
    const Quat& q = average.rotation;
    const double side = q.w * expected.w + q.x * expected.x + q.y * expected.y + q.z * expected.z;
    const double sign = side < 0 ? -1.0 : 1.0;
    EXPECT_NEAR(q.w, sign * expected.w, 1e-14) << "the pair that catches " << pair.catches;
    EXPECT_NEAR(q.x, sign * expected.x, 1e-14) << "the pair that catches " << pair.catches;
    EXPECT_NEAR(q.y, sign * expected.y, 1e-14) << "the pair that catches " << pair.catches;
    EXPECT_NEAR(q.z, sign * expected.z, 1e-14) << "the pair that catches " << pair.catches;
  }
}

// A value, because "closer to the heavier one" is satisfied by a function that ignores the weights
// and answers the heavier input.
TEST(AverageQuaternions, AWeightMovesTheAnswerTowardTheHeavierRotationByAMeasuredAmount) {
  const std::vector<Quat> pair{AboutY(10.0), AboutY(50.0)};
  const std::vector<double> weights{3.0, 1.0};

  const double expected = ExpectedAngleDeg({10.0, 50.0}, weights);
  ASSERT_NEAR(expected, 19.685895, 1e-6) << "the closed form these figures come from has moved";

  const QuaternionAverage average = AverageQuaternions(pair, weights);
  ASSERT_TRUE(average.valid);
  EXPECT_NEAR(SeparationDeg(average.rotation, pair[0]), expected - 10.0, 1e-9);
  EXPECT_NEAR(SeparationDeg(average.rotation, pair[1]), 50.0 - expected, 1e-9);
}

// What the solver needs for an unaccepted pair (ADR 0056). Leaving it out of the input would shift
// the index that every parallel array is addressed by.
TEST(AverageQuaternions, AZeroWeightRemovesARotationFromTheAverage) {
  const std::vector<Quat> three{AboutY(10.0), AboutY(50.0), AboutY(170.0)};

  const QuaternionAverage without = AverageQuaternions(three, std::vector<double>{1, 1, 0});
  ASSERT_TRUE(without.valid);
  EXPECT_NEAR(SeparationDeg(without.rotation, AboutY(30.0)), 0.0, kSameRotationDeg);

  // Counted, the third input moves the answer to 60 degrees, so it is the zero that removes it.
  const QuaternionAverage with = AverageQuaternions(three, std::vector<double>{1, 1, 1});
  ASSERT_TRUE(with.valid);
  EXPECT_NEAR(SeparationDeg(with.rotation, AboutY(60.0)), 0.0, kSameRotationDeg);
}

// `IsUsableRotation` admits any finite norm above 1e-12, and an unnormalised quaternion adds its
// squared norm to the sum, a second weight nobody asked for. A rotation fitted as a 3x3 matrix is
// unit only to the precision of the fit.
TEST(AverageQuaternions, ALongerThanUnitRotationDoesNotCountForMore) {
  const Quat ten = AboutY(10.0);
  const std::vector<Quat> pair{Quat{3 * ten.w, 3 * ten.x, 3 * ten.y, 3 * ten.z}, AboutY(50.0)};
  ASSERT_TRUE(IsUsableRotation(pair[0])) << "the tripled input does not reach the average at all";

  const QuaternionAverage average = AverageQuaternions(pair, {});
  ASSERT_TRUE(average.valid);
  EXPECT_NEAR(SeparationDeg(average.rotation, AboutY(30.0)), 0.0, kSameRotationDeg);

  // What it would be if the triple weighed nine.
  EXPECT_NEAR(ExpectedAngleDeg({10.0, 50.0}, {9.0, 1.0}), 13.765698, 1e-6);
}

// So a caller can pass raw inlier counts. A threshold on an absolute weight would break that.
TEST(AverageQuaternions, TheAnswerDependsOnTheRatioOfWeightsAndNotTheirScale) {
  const std::vector<Quat> pair{AboutY(10.0), AboutY(50.0)};
  const QuaternionAverage small = AverageQuaternions(pair, std::vector<double>{3.0, 1.0});
  const QuaternionAverage large = AverageQuaternions(pair, std::vector<double>{3.0e6, 1.0e6});
  ASSERT_TRUE(small.valid && large.valid);
  EXPECT_NEAR(SeparationDeg(small.rotation, large.rotation), 0.0, kSameRotationDeg);
}

// `rotation_scoring` passes no weights, so the two have to be one function.
TEST(AverageQuaternions, NoWeightsMeansEqualWeights) {
  const std::vector<Quat> three{AboutY(10.0), AboutY(50.0), AboutY(-20.0)};
  const QuaternionAverage implicitly = AverageQuaternions(three, {});
  const QuaternionAverage explicitly = AverageQuaternions(three, std::vector<double>{2, 2, 2});
  ASSERT_TRUE(implicitly.valid && explicitly.valid);
  EXPECT_NEAR(SeparationDeg(implicitly.rotation, explicitly.rotation), 0.0, kSameRotationDeg);

  // Against the closed form too, so that two identical wrong answers do not pass.
  EXPECT_NEAR(SeparationDeg(implicitly.rotation, AboutY(ExpectedAngleDeg({10, 50, -20}, {1, 1, 1}))),
              0.0, kSameRotationDeg);
}

// At every weight the gate admits. The eigensolver's stop is relative to the squared trace, and the
// trace is the sum of the weights. Past `sqrt(DBL_MAX)`, or at the bottom where squares round to
// zero, it would stop before it rotated anything and answer the first input, with `valid` and
// `isUnique` both true. So the weights are divided by the heaviest before they are added.
TEST(AverageQuaternions, TheRatioStillDecidesAtWeightsNearTheEdgeOfTheRange) {
  const std::vector<Quat> pair{AboutY(0.0), AboutY(60.0)};

  // Either side of where the squared total overflows, far past it, and where it underflows. At
  // `DBL_MAX` the total itself overflows, so dividing by the total fails there and nowhere else in
  // the list.
  for (const double weight : {1.0, 1e100, 6.7039039644650269e153, 6.71e153, 1e200, 1e300,
                              std::numeric_limits<double>::max(),
                              1e-100, 4.76837e-162, 1e-170, 1e-300}) {
    const QuaternionAverage average = AverageQuaternions(pair, std::vector<double>{weight, weight});
    ASSERT_TRUE(average.valid) << "weight " << weight;
    EXPECT_NEAR(SeparationDeg(average.rotation, AboutY(30.0)), 0.0, kSameRotationDeg) << "weight " << weight;
  }

  // The ratio still decides at the top of the range, so the weights are not all clamped to one.
  const QuaternionAverage lopsided =
      AverageQuaternions(pair, std::vector<double>{3e300, 1e300});
  ASSERT_TRUE(lopsided.valid);
  EXPECT_NEAR(SeparationDeg(lopsided.rotation, AboutY(ExpectedAngleDeg({0, 60}, {3, 1}))), 0.0,
              kSameRotationDeg);

  // A ratio as wide as the range, which says that the divisor is the heaviest. Divided by the
  // smallest or by the first, either pair overflows the squared trace. An anchor's weight beside
  // raw inlier counts is already a ratio of millions.
  for (const std::vector<double>& ratio :
       {std::vector<double>{1.0, 1e308}, std::vector<double>{1e-300, 1.0}}) {
    const QuaternionAverage dominated = AverageQuaternions(pair, ratio);
    ASSERT_TRUE(dominated.valid) << ratio[0] << " " << ratio[1];
    EXPECT_NEAR(SeparationDeg(dominated.rotation, AboutY(60.0)), 0.0, kSameRotationDeg)
        << "the heavier of " << ratio[0] << " and " << ratio[1] << " did not decide the answer";
  }
}

// The degenerate case `rotation_scoring.h` names. The objective has no single best answer, so what
// comes back is one of them, with a flag and not a refusal.
TEST(AverageQuaternions, AHalfTurnApartIsReportedAsNotUnique) {
  const std::vector<Quat> opposed{AboutY(0.0), AboutY(180.0)};
  const QuaternionAverage average = AverageQuaternions(opposed, {});
  ASSERT_TRUE(average.valid);
  EXPECT_FALSE(average.isUnique);
}

// So the flag above reports the tie and not the number of inputs.
TEST(AverageQuaternions, AnOrdinarySpreadIsUnique) {
  const std::vector<Quat> three{AboutY(0.0), AboutY(20.0), AboutY(-15.0)};
  const QuaternionAverage average = AverageQuaternions(three, {});
  ASSERT_TRUE(average.valid);
  EXPECT_TRUE(average.isUnique);
}

// What holds `kEigenvalueGap` from both sides, to [2e-14, 1.7e-9]: it is for ties, and not a
// measure of conditioning. The relative gap is `sin(180 - sep)`, so at 179.9 degrees it is
// 1.744e-3.
TEST(AverageQuaternions, ATenthOfADegreeShortOfAHalfTurnIsStillUnique) {
  const std::vector<Quat> nearly{AboutY(0.0), AboutY(179.9)};
  const QuaternionAverage average = AverageQuaternions(nearly, {});
  ASSERT_TRUE(average.valid);
  EXPECT_TRUE(average.isUnique)
      << "a relative eigenvalue gap of 1.7e-3 is being read as a tie";

  // The exact half turn beside it.
  const std::vector<Quat> exactly{AboutY(0.0), AboutY(180.0)};
  const QuaternionAverage tied = AverageQuaternions(exactly, {});
  ASSERT_TRUE(tied.valid);
  EXPECT_FALSE(tied.isUnique);

  // A tie a few ulps wide, as Jacobi's own rounding leaves one. The eigenvalues of an exact half
  // turn are equal to the bit, so a threshold of zero would pass the case above and call this one
  // unique.
  const std::vector<Quat> almostTied{AboutY(0.0), AboutY(179.999999999999)};
  const QuaternionAverage barely = AverageQuaternions(almostTied, {});
  ASSERT_TRUE(barely.valid);
  EXPECT_FALSE(barely.isUnique)
      << "a tie a few ulps wide is being read as a single maximiser";

  // The other side, as near to a tie as the range goes: 1.745e-9.
  const std::vector<Quat> hairsbreadth{AboutY(0.0), AboutY(179.9999999)};
  const QuaternionAverage sharp = AverageQuaternions(hairsbreadth, {});
  ASSERT_TRUE(sharp.valid);
  EXPECT_TRUE(sharp.isUnique) << "a relative eigenvalue gap of 1.7e-9 is being read as a tie";
}

// For two rotations at equal weight with quaternion dot `d`, the eigenvalues are `1 ± |d|`, so the
// separation is `2|d| / (1 + |d|)`: one for a single rotation, zero for a half turn. The solver
// reads this against a threshold of its own, where `isUnique` keeps the eigensolver's.
TEST(AverageQuaternions, TheSeparationIsTheRelativeGapOfTheTopTwoEigenvalues) {
  const auto expected = [](double separationDeg) {
    const double d = std::cos(separationDeg / kDegPerRad / 2.0);
    return 2.0 * std::abs(d) / (1.0 + std::abs(d));
  };
  for (const double sep : {90.0, 179.9, 179.97}) {
    const std::vector<Quat> pair{AboutY(0.0), AboutY(sep)};
    const QuaternionAverage average = AverageQuaternions(pair, {});
    ASSERT_TRUE(average.valid);
    EXPECT_NEAR(average.separation, expected(sep), 1e-9) << sep << " degrees apart";
  }
  const std::vector<Quat> one{AboutY(30.0)};
  EXPECT_NEAR(AverageQuaternions(one, {}).separation, 1.0, 1e-12);
  const std::vector<Quat> opposed{AboutY(0.0), AboutY(180.0)};
  EXPECT_LT(AverageQuaternions(opposed, {}).separation, 1e-12);
}

// ----------------------------------------------------------------- refusals
//
// One at a time, because a loop over bad inputs would show that something refused and not that the
// right thing did. The identity is what a silent failure would return, and a caller cannot tell it
// from a measurement.

TEST(AverageQuaternions, NoRotationsIsARefusal) {
  const std::vector<Quat> none;
  const QuaternionAverage refused = AverageQuaternions(none, {});
  EXPECT_FALSE(refused.valid);
  // Both measures of a tie say "not one" on a refusal, so a reader that skips `valid` errs the same
  // way with either.
  EXPECT_TRUE(refused.isUnique);
  EXPECT_EQ(refused.separation, 1.0);
}

TEST(AverageQuaternions, AWeightSpanOfTheWrongLengthIsARefusal) {
  const std::vector<Quat> pair{AboutY(10.0), AboutY(50.0)};
  EXPECT_FALSE(AverageQuaternions(pair, std::vector<double>{1.0}).valid);
  EXPECT_FALSE(AverageQuaternions(pair, std::vector<double>{1.0, 1.0, 1.0}).valid);
}

TEST(AverageQuaternions, AQuaternionThatIsNotARotationIsARefusal) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const std::vector<Quat> zeroed{AboutY(10.0), Quat{0, 0, 0, 0}};
  const std::vector<Quat> notANumber{AboutY(10.0), Quat{nan, 0, 0, 0}};
  EXPECT_FALSE(AverageQuaternions(zeroed, {}).valid);
  EXPECT_FALSE(AverageQuaternions(notANumber, {}).valid);
}

TEST(AverageQuaternions, AWeightThatIsNotAMeasurementIsARefusal) {
  const std::vector<Quat> pair{AboutY(10.0), AboutY(50.0)};
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double infinity = std::numeric_limits<double>::infinity();
  // Three against minus one. A pair that sums to zero is refused for having no weight, and would
  // pass with the negative check gone.
  EXPECT_FALSE(AverageQuaternions(pair, std::vector<double>{3.0, -1.0}).valid)
      << "a negative weight is not less evidence, it is evidence for the opposite";
  EXPECT_FALSE(AverageQuaternions(pair, std::vector<double>{1.0, nan}).valid);
  EXPECT_FALSE(AverageQuaternions(pair, std::vector<double>{1.0, infinity}).valid);
}

// A caller weighting by inlier count, over pairs that were all refused, passes exactly this. The
// sum would be the zero matrix, and the answer whichever axis the eigensolver reads first, with
// `valid` true.
TEST(AverageQuaternions, EveryWeightZeroIsARefusal) {
  const std::vector<Quat> pair{AboutY(10.0), AboutY(50.0)};
  EXPECT_FALSE(AverageQuaternions(pair, std::vector<double>{0.0, 0.0}).valid);
}

}  // namespace
}  // namespace sphanorama
