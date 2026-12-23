// Orientation maths. The expected output of a fused pose is not knowable in advance, but these
// invariants are — and they are the ones the coverage planner and the registration engine will
// silently violate if this is wrong (docs/00 §0.2).
#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <utility>
#include <vector>

#include "support/same_rotation.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

using test::kSameRotationDeg;
using test::kSameRotationRad;

constexpr double kDegPerRad = 180.0 / std::numbers::pi;

Quat Yaw(double degrees) {
  return FromAxisAngle(Vec3{0, 1, 0}, degrees / kDegPerRad);
}

TEST(Normalize, MakesAUnitQuaternion) {
  const Quat q = Normalize(Quat{2, 0, 0, 0});
  EXPECT_NEAR(Norm(q), 1.0, 1e-12);
}

TEST(Normalize, LeavesADegenerateQuaternionAsIdentityRatherThanNaN) {
  // A zero quaternion arrives from uninitialised sensor data more often than it should. Dividing
  // by its norm would poison every downstream rotation with NaN, and NaN does not fail loudly.
  const Quat q = Normalize(Quat{0, 0, 0, 0});
  EXPECT_DOUBLE_EQ(q.w, 1.0);
  EXPECT_NEAR(Norm(q), 1.0, 1e-12);
}

TEST(AngleBetween, IsZeroForIdenticalOrientations) {
  EXPECT_NEAR(AngleBetween(Yaw(30), Yaw(30)), 0.0, kSameRotationRad);
}

TEST(AngleBetween, MeasuresTheRotationSeparatingTwoOrientations) {
  EXPECT_NEAR(AngleBetween(Yaw(0), Yaw(45)) * kDegPerRad, 45.0, 1e-6);
  EXPECT_NEAR(AngleBetween(Yaw(10), Yaw(100)) * kDegPerRad, 90.0, 1e-6);
}

TEST(AngleBetween, IsSymmetric) {
  EXPECT_NEAR(AngleBetween(Yaw(20), Yaw(95)), AngleBetween(Yaw(95), Yaw(20)), 1e-12);
}

TEST(AngleBetween, TreatsQAndMinusQAsTheSameOrientation) {
  // A quaternion and its negation are the same rotation. A planner that missed this would report
  // a cell as 180 degrees away the moment the sensor's sign flipped, and the reticle would jump.
  const Quat q = Yaw(37);
  const Quat negated{-q.w, -q.x, -q.y, -q.z};
  EXPECT_NEAR(AngleBetween(q, negated), 0.0, kSameRotationRad);
}

TEST(AngleBetween, NeverExceedsPi) {
  for (double degrees = 0; degrees <= 360.0; degrees += 15.0) {
    const double angle = AngleBetween(Yaw(0), Yaw(degrees));
    EXPECT_GE(angle, 0.0);
    EXPECT_LE(angle, std::numbers::pi + 1e-9) << "at " << degrees << " degrees";
  }
}

// A caller's threshold reads the answer, so what is not a rotation has to read as no turn at all: not
// NaN, which loses every comparison, and not the angle from a level phone, which is what measuring
// against the identity `Normalize` puts in its place would give.
TEST(AngleBetween, IsZeroWhereEitherIsNotARotation) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  for (const Quat& unusable : {Quat{0, 0, 0, 0}, Quat{nan, 0, 0, 0}, Quat{0, 1e200, 0, 0}}) {
    ASSERT_FALSE(IsUsableRotation(unusable)) << "the premise";
    EXPECT_EQ(AngleBetween(unusable, Yaw(180)), 0.0);
    EXPECT_EQ(AngleBetween(Yaw(180), unusable), 0.0);
    EXPECT_EQ(AngleBetween(unusable, unusable), 0.0);
  }
}

// The cosine of half a small angle is one to rounding, so an angle read from it is noise below a
// millionth of a degree, and a solver waiting for its answers to stop moving waits on that noise.
TEST(AngleBetween, MeasuresATurnFarBelowAMillionthOfADegree) {
  const Quat from = Normalize(Multiply(Yaw(37), FromAxisAngle(Vec3{1, 0.3, -0.2}, 0.9)));
  for (const double radians : {1e-3, 1e-6, 1e-8, 1e-10, 1e-12}) {
    const Quat to = Normalize(Multiply(from, FromAxisAngle(Vec3{0.2, -1, 0.5}, radians)));
    EXPECT_NEAR(AngleBetween(from, to), radians, 1e-15) << radians;
    EXPECT_NEAR(AngleBetween(Yaw(0), Yaw(180.0 - radians * kDegPerRad)),
                std::numbers::pi - radians, 1e-15) << "and as near a half turn, " << radians;
  }
  EXPECT_LT(AngleBetween(from, from), 1e-15);
}

// An angle that is not a measurement gives the identity, like an axis that is not one.
//
// This file's header promises that *every* function here is total — degenerate input yields the
// identity rather than NaN — and the examples beside that promise are all about the axis, which is
// how the angle came to be unguarded. `sin` and `cos` of a NaN are NaN, so every component came back
// NaN and the promise was false for one of its two arguments.
//
// `IsUsableRotation` would have caught the result downstream, which is why nothing failed. That is
// the difference between a defect and a crash, not between a defect and nothing: the header says
// identity, and a caller that trusts it and skips the check gets four NaNs.
TEST(FromAxisAngle, AnAngleThatIsNotAMeasurementGivesTheIdentity) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double infinity = std::numeric_limits<double>::infinity();
  const Vec3 axis{0, 1, 0};

  for (const double degenerate : {nan, infinity, -infinity}) {
    const Quat q = FromAxisAngle(axis, degenerate);
    EXPECT_EQ(q.w, 1.0) << "angle " << degenerate;
    EXPECT_EQ(q.x, 0.0) << "angle " << degenerate;
    EXPECT_EQ(q.y, 0.0) << "angle " << degenerate;
    EXPECT_EQ(q.z, 0.0) << "angle " << degenerate;
    EXPECT_TRUE(IsUsableRotation(q)) << "the identity is a rotation; angle " << degenerate;
  }

  // A finite angle still turns, so the guard is refusing the degenerate case rather than everything.
  const Quat real = FromAxisAngle(axis, 1.0);
  EXPECT_NE(real.w, 1.0);
}

TEST(FromAxisAngle, ProducesAUnitQuaternion) {
  EXPECT_NEAR(Norm(FromAxisAngle(Vec3{0, 0, 1}, 1.2)), 1.0, 1e-12);
}

TEST(FromAxisAngle, ARotationOfZeroIsIdentity) {
  const Quat q = FromAxisAngle(Vec3{0, 1, 0}, 0.0);
  EXPECT_NEAR(AngleBetween(q, Quat{}), 0.0, kSameRotationRad);
}

TEST(FromAxisAngle, IgnoresAxisLength) {
  // Callers pass unnormalised axes constantly; scaling the axis must not scale the rotation.
  const double a = AngleBetween(Quat{}, FromAxisAngle(Vec3{0, 1, 0}, 0.7));
  const double b = AngleBetween(Quat{}, FromAxisAngle(Vec3{0, 5, 0}, 0.7));
  EXPECT_NEAR(a, b, 1e-12);
}

TEST(FromAxisAngle, ADegenerateAxisYieldsIdentityRatherThanNaN) {
  const Quat q = FromAxisAngle(Vec3{0, 0, 0}, 1.0);
  EXPECT_TRUE(std::isfinite(q.w));
  EXPECT_NEAR(Norm(q), 1.0, 1e-12);
}

/**
 * An axis whose components are finite and whose *length* is not.
 *
 * The declaration promises identity for "a degenerate axis — zero, or one whose length is not
 * finite", and only the first half had a test: deleting `!std::isfinite(length)` left the whole
 * suite green. The two halves are not the same guard. A zero axis fails `length > 1e-12` and is
 * caught by the other operand; an overflowing one passes it, divides by an infinity, and returns
 * `{cos(half), 0, 0, 0}`.
 *
 * **What makes that worse than the usual degradation is that it is a rotation.** `Norm` is
 * `|cos(half)|`, which for a 57-degree turn is 0.878 — comfortably past `IsUsableRotation`'s 1e-12,
 * so a caller asking "was this measured?" is told yes, and `Normalize` then answers the identity.
 * A caller that did everything right gets "straight ahead" where it asked for a turn. The
 * implementation comment beside the guard reaches for a half turn as its example, where `cos(half)`
 * is zero and the usability gate catches it; the ordinary angle is the dangerous one.
 *
 * Asserted on the norm rather than on the separation from identity, because the wrong answer
 * *normalises* to the identity — a test comparing rotations cannot tell the two apart, and that is
 * how this survived.
 */
TEST(FromAxisAngle, AnAxisWhoseLengthOverflowsYieldsIdentityRatherThanAShortenedQuaternion) {
  const Quat q = FromAxisAngle(Vec3{1e200, 1e200, 0}, 1.0);
  EXPECT_TRUE(std::isfinite(Norm(q)));
  EXPECT_NEAR(Norm(q), 1.0, 1e-12) << "an axis of infinite length produced a sub-unit quaternion";
  EXPECT_TRUE(IsUsableRotation(q));
}

// A quaternion the gate admits is one `Normalize` can derive a rotation from, at both ends of the
// admissible range. Rounds 9, 10 and 11 on PR #80 each found a caller where the two disagreed under
// `clang -O3 -ffp-contract=fast`: the gate's sum of squares compiled to a fused chain and
// `Normalize`'s to a vectorised multiply and three plain adds, so within an ulp of 1e-12 or of
// `sqrt(DBL_MAX)` an admitted quaternion came back as the identity. `Norm` fuses by hand now, and
// this walks across both thresholds to hold it to that.
TEST(Quaternion, EveryQuaternionTheGateAdmitsNormalizesToItsOwnRotation) {
  std::mt19937_64 rng(0x5eed);
  std::normal_distribution<double> gauss(0.0, 1.0);
  struct End {
    const char* name;
    double threshold;
    int admitted = 0;
    int wrong = 0;
  };
  End ends[] = {{"bottom", 1e-12}, {"top", std::sqrt(std::numeric_limits<double>::max())}};
  constexpr int kPool = 64;
  constexpr int kSteps = 4096;
  for (int i = 0; i < kPool; ++i) {
    const Quat unit = Normalize(Quat{gauss(rng), gauss(rng), gauss(rng), gauss(rng)});
    for (End& end : ends) {
      double scale = end.threshold;
      for (int step = 0; step < kSteps / 2; ++step) scale = std::nextafter(scale, 0.0);
      for (int step = 0; step < kSteps; ++step) {
        const Quat scaled{unit.w * scale, unit.x * scale, unit.y * scale, unit.z * scale};
        if (IsUsableRotation(scaled)) {
          ++end.admitted;
          if (AngleBetween(Normalize(scaled), unit) * 180.0 / std::numbers::pi > kSameRotationDeg) {
            ++end.wrong;
          }
        }
        scale = std::nextafter(scale, std::numeric_limits<double>::infinity());
      }
    }
  }
  for (const End& end : ends) {
    // Each end on its own: the walk has to straddle that threshold, admitting some inputs and not
    // all of them, or it never reached the edge it exists to cross. This is also what catches the
    // walk's own copy of 1e-12 drifting from the gate's.
    EXPECT_GT(end.admitted, 0) << end.name;
    EXPECT_LT(end.admitted, kPool * kSteps) << end.name;
    EXPECT_EQ(end.wrong, 0) << "at the " << end.name << " the gate admitted " << end.wrong
                            << " quaternions Normalize could not use";
  }
}

/**
 * The three exceptions the totality promise names, asserted rather than asserted *about*.
 *
 * `quaternion.h`'s opening paragraph says the functions answering a question about orientations are
 * total, and then names three that are not: `Multiply`, which is algebra and answers the zero
 * quaternion; `Conjugate`, which normalises first and so answers the *identity* — the paragraph's
 * own example of a worse failure; and `Norm`, which propagates NaN and infinity because
 * `IsUsableRotation` is built on exactly that.
 *
 * All three were named in a commit whose argument was that a published claim gets an assertion
 * under it, and none of the three got one. The header is the specification and this is the copy
 * that runs — if the two ever disagree, something here fails rather than a reader believing the
 * wrong one.
 */
TEST(Quaternion, TheTotalityPromiseNamesThreeExceptionsAndTheyBehaveAsNamed) {
  // `Multiply` is algebra: zero in, zero out. `IsUsableRotation` then refuses it, which is the
  // whole reason this is the *safer* of the two possible behaviours.
  const Quat zeroProduct = Multiply(Quat{0, 0, 0, 0}, Quat{});
  EXPECT_EQ(zeroProduct.w, 0.0);
  EXPECT_EQ(zeroProduct.x, 0.0);
  EXPECT_EQ(zeroProduct.y, 0.0);
  EXPECT_EQ(zeroProduct.z, 0.0);
  EXPECT_FALSE(IsUsableRotation(zeroProduct)) << "the zero has to stay detectable downstream";

  // `Conjugate` normalises first, so it answers the identity — and `IsUsableRotation` says yes to
  // it. That is the substitution the header calls the worse failure, and it is pinned here so the
  // carve-out cannot quietly stop being true.
  const Quat conjugated = Conjugate(Quat{0, 0, 0, 0});
  EXPECT_NEAR(Norm(conjugated), 1.0, 1e-12) << "it is the identity, not the zero";
  EXPECT_TRUE(IsUsableRotation(conjugated));
  // `Quat{}` by name — `w == 1` exactly — and not merely some representative of the identity
  // rotation. An `AngleBetween(conjugated, Quat{})` arm stood here captioned "not the zero", and it
  // was the one arm of the three that could not tell: `AngleBetween` normalises both inputs and
  // `Normalize(Quat{0,0,0,0})` *is* `Quat{}`, so the zero, `{-1,0,0,0}` and `{2,0,0,0}` all read as
  // zero degrees from it. The `Norm` arm above is what catches the zero; this one catches a sign.
  EXPECT_EQ(conjugated.w, 1.0);
  EXPECT_EQ(conjugated.x, 0.0);
  EXPECT_EQ(conjugated.y, 0.0);
  EXPECT_EQ(conjugated.z, 0.0);

  // `Norm` propagates. A `Norm` that answered zero for a NaN would break the predicate that catches
  // the NaN, so this is correct rather than tolerated.
  EXPECT_TRUE(std::isnan(Norm(Quat{std::numeric_limits<double>::quiet_NaN(), 0, 0, 0})));
  EXPECT_TRUE(std::isinf(Norm(Quat{0, 1e200, 0, 0})));
}

TEST(Direction, PointsForwardForIdentity) {
  const Vec3 forward = Direction(Quat{});
  EXPECT_NEAR(forward.x, 0.0, 1e-12);
  EXPECT_NEAR(forward.y, 0.0, 1e-12);
  EXPECT_NEAR(forward.z, -1.0, 1e-12);
}

TEST(Direction, TurnsWithTheOrientation) {
  // Rotating the forward vector (-Z) about +Y by theta gives (-sin theta, 0, -cos theta), so a
  // quarter turn lands the view on the X axis with the sign following the rotation direction.
  const Vec3 quarter = Direction(Yaw(90));
  EXPECT_NEAR(quarter.x, -1.0, 1e-6);
  EXPECT_NEAR(quarter.z, 0.0, 1e-6);

  const Vec3 opposite = Direction(Yaw(-90));
  EXPECT_NEAR(opposite.x, 1.0, 1e-6);
  EXPECT_NEAR(opposite.z, 0.0, 1e-6);
}

TEST(Direction, AHalfTurnLooksBackwards) {
  const Vec3 behind = Direction(Yaw(180));
  EXPECT_NEAR(behind.z, 1.0, 1e-6);
}

TEST(Direction, IsAlwaysUnitLength) {
  for (double degrees = 0; degrees < 360.0; degrees += 30.0) {
    const Vec3 d = Direction(Yaw(degrees));
    EXPECT_NEAR(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), 1.0, 1e-9);
  }
}

TEST(Conjugate, UndoesARotation) {
  const Quat q = FromAxisAngle(Vec3{0.3, 1.0, -0.2}, 0.8);
  EXPECT_NEAR(AngleBetween(Multiply(q, Conjugate(q)), Quat{}), 0.0, kSameRotationRad);
}

TEST(Rotate, LeavesAVectorAloneUnderIdentity) {
  const Vec3 v = Rotate(Quat{}, Vec3{1, 2, 3});
  EXPECT_NEAR(v.x, 1.0, 1e-12);
  EXPECT_NEAR(v.y, 2.0, 1e-12);
  EXPECT_NEAR(v.z, 3.0, 1e-12);
}

TEST(Rotate, PreservesLength) {
  const Quat q = FromAxisAngle(Vec3{1, 2, 3}, 1.1);
  const Vec3 v = Rotate(q, Vec3{0, 0, -1});
  EXPECT_NEAR(std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z), 1.0, 1e-9);
}

TEST(Rotate, AgreesWithDirection) {
  // Direction(q) is defined as the forward axis rotated by q; if these two ever disagree the
  // planner and the tests that check it would be measuring different geometry.
  const Quat q = FromAzimuthElevation(37.0, -12.0);
  const Vec3 byRotate = Rotate(q, Vec3{0, 0, -1});
  const Vec3 byDirection = Direction(q);
  EXPECT_NEAR(byRotate.x, byDirection.x, 1e-12);
  EXPECT_NEAR(byRotate.y, byDirection.y, 1e-12);
  EXPECT_NEAR(byRotate.z, byDirection.z, 1e-12);
}

TEST(Rotate, RoundTripsThroughTheConjugate) {
  const Quat q = FromAzimuthElevation(120.0, 40.0);
  const Vec3 original{0.2, -0.5, 0.84};
  const Vec3 back = Rotate(Conjugate(q), Rotate(q, original));
  EXPECT_NEAR(back.x, original.x, 1e-9);
  EXPECT_NEAR(back.y, original.y, 1e-9);
  EXPECT_NEAR(back.z, original.z, 1e-9);
}

TEST(FromAzimuthElevation, PointsForwardAtTheOrigin) {
  EXPECT_NEAR(AngleBetween(FromAzimuthElevation(0, 0), Quat{}), 0.0, kSameRotationRad);
}

TEST(FromAzimuthElevation, ElevationLooksUpAndDown) {
  EXPECT_NEAR(Direction(FromAzimuthElevation(0, 90)).y, 1.0, 1e-6);
  EXPECT_NEAR(Direction(FromAzimuthElevation(0, -90)).y, -1.0, 1e-6);
}

TEST(FromAzimuthElevation, AzimuthSweepsTheHorizon) {
  for (double azimuth = 0; azimuth < 360.0; azimuth += 45.0) {
    EXPECT_NEAR(Direction(FromAzimuthElevation(azimuth, 0)).y, 0.0, 1e-9)
        << "at azimuth " << azimuth;
  }
}

TEST(FromAzimuthElevation, MeetsTheDatasetGeneratorAtNumbersNeitherDerived) {
  // The twin of `test_from_azimuth_elevation_meets_the_core_at_numbers_neither_derived` in
  // `tools/test_synth_dataset.py`. Both assert these same decimals, so the two implementations meet
  // an outside reference rather than each other.
  //
  // Why this exists: `synth_dataset.py` promises in a docstring that its poses name the same
  // directions the coverage planner would, and until now nothing executable checked it. Each side
  // was pinned to hand-derived vectors *separately*, which catches a mistake in one but not a
  // convention both share — and a dataset rendered in the wrong rotation convention would register
  // wrong in exactly the compensating way, and score perfect. That is the failure ADR 0050 exists
  // to prevent, so the promise with the largest consequence should not be the one resting on two
  // files having been read side by side.
  //
  // The numbers are worked out from the right-hand rule, calling neither implementation.
  // `FromAzimuthElevation(az, el)` is a yaw about +Y followed by a pitch about +X *in the yawed
  // frame*, so `Rotate(q, v) = yaw(pitch(v))`. Applied to forward (0, 0, -1):
  //   pitch about +X:  (0, +sin el, -cos el)
  //   then yaw about +Y: (-cos el * sin az, sin el, -cos el * cos az)
  // and applied to the camera's +X axis, which the pitch leaves alone:
  //   (cos az, 0, -sin az)
  //
  // The second row is what makes this more than a restatement of `Direction`: a convention that got
  // the forward axis right and the roll wrong would pass on forward alone. And the pair separates a
  // *reversed* composition order — pitch-then-yaw at (37, -12) differs by 0.0419 in its largest
  // component, seven orders over the tolerance here.
  struct Case {
    double azimuth, elevation;
    Vec3 forward, right;
  };
  const Case cases[] = {
      {37.0, -12.0,
       {-0.5886639210, -0.2079116908, -0.7811834080},
       {0.7986355100, 0.0000000000, -0.6018150232}},
      {120.0, 40.0,
       {-0.6634139482, 0.6427876097, 0.3830222216},
       {-0.5000000000, 0.0000000000, -0.8660254038}},
      {250.0, -63.0,
       {0.4266115225, -0.8910065242, 0.1552738958},
       {-0.3420201433, 0.0000000000, 0.9396926208}},
  };

  for (const Case& c : cases) {
    const Quat q = FromAzimuthElevation(c.azimuth, c.elevation);
    const Vec3 f = Rotate(q, Vec3{0, 0, -1});
    const Vec3 r = Rotate(q, Vec3{1, 0, 0});
    SCOPED_TRACE(::testing::Message() << "azimuth " << c.azimuth << ", elevation " << c.elevation);
    EXPECT_NEAR(f.x, c.forward.x, 1e-9);
    EXPECT_NEAR(f.y, c.forward.y, 1e-9);
    EXPECT_NEAR(f.z, c.forward.z, 1e-9);
    EXPECT_NEAR(r.x, c.right.x, 1e-9);
    EXPECT_NEAR(r.y, c.right.y, 1e-9);
    EXPECT_NEAR(r.z, c.right.z, 1e-9);
  }
}

TEST(FromAzimuthElevation, IsPeriodicInAzimuth) {
  EXPECT_NEAR(AngleBetween(FromAzimuthElevation(10, 20), FromAzimuthElevation(370, 20)),
              0.0, 1e-9);
}


TEST(Vec3Maths, DotAndCrossFollowTheRightHandRule) {
  const Vec3 x{1, 0, 0};
  const Vec3 y{0, 1, 0};
  EXPECT_DOUBLE_EQ(Dot(x, y), 0.0);
  EXPECT_DOUBLE_EQ(Dot(x, x), 1.0);
  const Vec3 z = Cross(x, y);
  EXPECT_NEAR(z.x, 0.0, 1e-12);
  EXPECT_NEAR(z.y, 0.0, 1e-12);
  EXPECT_NEAR(z.z, 1.0, 1e-12);
}

TEST(Vec3Maths, NormalizeIsTotal) {
  // Same rule as the quaternion side: a degenerate input yields a zero vector a caller can test
  // for, never a NaN that propagates silently through a whole session.
  const Vec3 zero = Normalize(Vec3{0, 0, 0});
  EXPECT_DOUBLE_EQ(zero.x, 0.0);
  EXPECT_DOUBLE_EQ(zero.y, 0.0);
  EXPECT_DOUBLE_EQ(zero.z, 0.0);
  const Vec3 unit = Normalize(Vec3{0, 3, 4});
  EXPECT_NEAR(std::sqrt(Dot(unit, unit)), 1.0, 1e-12);

  // A finite length is not enough: `Dot` squares before it sums, so a component large enough
  // overflows and the length is an infinity that `length > 1e-12` waves through. Dividing by it
  // gives NaN wherever the component was itself infinite, and zero elsewhere — half a vector.
  // The `isfinite` half of the guard is what makes this the origin like every other degenerate
  // input, and it had no test: dropping it left all 554 green, because `AngleBetweenDirections`
  // catches both spellings one call later.
  const double inf = std::numeric_limits<double>::infinity();
  for (const Vec3 unusable : {Vec3{inf, 0, 0}, Vec3{1e300, 1e300, 1e300}, Vec3{-inf, inf, 0}}) {
    const Vec3 answered = Normalize(unusable);
    EXPECT_DOUBLE_EQ(answered.x, 0.0);
    EXPECT_DOUBLE_EQ(answered.y, 0.0);
    EXPECT_DOUBLE_EQ(answered.z, 0.0);
  }
}

TEST(AngleBetweenDirections, IgnoresLengthAndMeasuresTheAngle) {
  EXPECT_NEAR(AngleBetweenDirections(Vec3{5, 0, 0}, Vec3{0, 2, 0}) * kDegPerRad, 90.0, 1e-9);
  EXPECT_NEAR(AngleBetweenDirections(Vec3{1, 0, 0}, Vec3{-1, 0, 0}) * kDegPerRad, 180.0, 1e-9);
  EXPECT_NEAR(AngleBetweenDirections(Vec3{1, 0, 0}, Vec3{1, 0, 0}), 0.0, kSameRotationRad);
}

TEST(AngleBetweenDirections, ADegenerateDirectionIsNotAnAngleEvenWhenItIsInfinite) {
  // The function's own comment says "a degenerate direction is not an angle" and returns 0.0 for
  // one. It got that right for a zero vector and for NaN — both normalise to zero, and the
  // `Dot(x, x) < 0.5` test catches them — and wrong for an infinite component, which normalises to
  // `inf/inf` = NaN *per element*: `Dot(x, x)` is then NaN, `NaN < 0.5` is false, and the
  // degeneracy check hands NaN through to `acos`.
  //
  // It matters because the answer is an angular error, and every caller compares it against a
  // threshold. A NaN loses every comparison, so `angle > cone` reads as "inside the cone" and
  // `angle <= cone` reads as "outside" — the same number arriving at two callers as two different
  // answers, which is the shape of defect this branch has now closed three times.
  const double inf = std::numeric_limits<double>::infinity();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  for (const Vec3 degenerate : {Vec3{inf, 0, 0}, Vec3{-inf, 0, 0}, Vec3{nan, 0, 0}, Vec3{0, 0, 0},
                                Vec3{inf, inf, inf}}) {
    EXPECT_DOUBLE_EQ(AngleBetweenDirections(degenerate, Vec3{1, 0, 0}), 0.0);
    EXPECT_DOUBLE_EQ(AngleBetweenDirections(Vec3{1, 0, 0}, degenerate), 0.0);
  }
}

// Every degenerate *quaternion* comes back through `Direction` as something one of the two guards
// above catches, so no caller has ever seen a NaN angle from one.
//
// **This test cannot fail on either guard alone, and that is worth stating rather than fixing.**
// Delete `AngleBetweenDirections`'s degeneracy check and this stays green, because
// `Normalize(Vec3)`'s own gate catches the same inputs one line earlier; delete that instead and
// this guard catches them. Two independent holders of one guarantee, so no test can name which is
// load-bearing here. `ADegenerateDirectionIsNotAnAngleEvenWhenItIsInfinite` above is the one that
// pins `AngleBetweenDirections`'s guard: deleting it alone fails that test and nothing else.
//
// The *reason* it reaches the guard changed on this branch and this paragraph did not follow.
// It used to be that `Normalize` turned an infinite component into NaN per element, which only
// `!(Dot > 0.5)` could catch. `Normalize(Vec3)` now refuses a non-finite length outright, so the
// same input arrives as the origin — still caught, by the same line, for a different reason.
// `Vec3Maths.NormalizeIsTotal` pins that half; it had nothing before, which is how the stale
// sentence survived.
//
// What this test is for, then, is the *guarantee* rather than a guard: that nothing arriving as a
// quaternion can produce an unusable angle. `CaptureSessionManager::ArmBurst` no longer rests on
// it — it checks both of its rotations first — but `Locate` and the reticle still measure angles
// against directions, and this says what those measurements can be.
TEST(AngleBetweenDirections, EveryDegenerateQuaternionStillMeasuresAFiniteAngle) {
  const double inf = std::numeric_limits<double>::infinity();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  for (const Quat broken : {Quat{inf, 0, 0, 0}, Quat{nan, 1, 0, 0}, Quat{0, 0, 0, 0},
                            Quat{1e300, 1e300, 1e300, 1e300}, Quat{-inf, inf, nan, 0}}) {
    const double angle = AngleBetweenDirections(Direction(broken), Vec3{1, 0, 0});
    EXPECT_TRUE(std::isfinite(angle)) << "a degenerate quaternion produced an unusable angle";
    EXPECT_GE(angle, 0.0);
    EXPECT_LE(angle, 3.15);
  }
}

TEST(IsUsableRotation, RefusesAQuaternionWhoseNormIsNotFinite) {
  // Every component finite and the *norm* infinite, which is the case the finiteness check was
  // written for and cannot see: `Norm` squares before it sums, so anything above about 1.34e154
  // overflows on the way. `inf > 1e-12` is true, so the predicate said yes and `Normalize` then
  // divided by infinity and answered `{0,0,0,0}` — neither the input's rotation nor the identity
  // this header promises as the fallback.
  //
  // What that cost, run end to end by the reviewer who found it: `Quat{0, 1e200, 0, 0}` is a 180°
  // flip about X whose real `Direction` is `(0,0,+1)`, and what came out was `(0,0,-1)` — straight
  // ahead. `OrientationPoseEngine::Integrate` then anchored the pose at **confidence 1.0** on a
  // direction 180 degrees from the sample, after which `ArmBurst`'s confidence guard, the cone
  // check (`offBy` exactly 0) and the dwell all pass.
  //
  // `IsUsableRotation` had no test of its own at all. The nearest one, below, feeds `Quat{1e300,…}`
  // through `Direction` and passes because it asserts only that the *angle* comes back finite.
  for (const Quat overflowing : {Quat{0, 1e200, 0, 0}, Quat{1e300, 1e300, 1e300, 1e300},
                                 Quat{1e155, 0, 0, 0}, Quat{0, 0, -1e200, 0}}) {
    EXPECT_FALSE(IsUsableRotation(overflowing))
        << "a quaternion `Normalize` cannot use was reported usable";
    const Quat normalized = Normalize(overflowing);
    EXPECT_DOUBLE_EQ(normalized.w, 1.0) << "the fallback was not the identity the header promises";
    EXPECT_DOUBLE_EQ(normalized.x, 0.0);
    EXPECT_DOUBLE_EQ(normalized.y, 0.0);
    EXPECT_DOUBLE_EQ(normalized.z, 0.0);
  }
}

TEST(IsUsableRotation, AcceptsTheRotationsAPhoneActuallyProduces) {
  // The other side of it, because a predicate that refuses everything is also wrong and would have
  // passed the test above. A unit quaternion, an unnormalised but honest one, and the identity.
  EXPECT_TRUE(IsUsableRotation(FromAzimuthElevation(37.0, -12.0)));
  EXPECT_TRUE(IsUsableRotation(Quat{2, 0, 0, 0}));
  EXPECT_TRUE(IsUsableRotation(Quat{}));
  EXPECT_FALSE(IsUsableRotation(Quat{0, 0, 0, 0}));
}

TEST(RollBetween, IsZeroForTheSameOrientation) {
  const Quat q = FromAzimuthElevation(37.0, -12.0);
  EXPECT_NEAR(RollBetween(q, q), 0.0, kSameRotationRad);
}

TEST(RollBetween, MeasuresRotationAboutTheViewingAxisAndIsSigned) {
  const Quat target = FromAzimuthElevation(20.0, 5.0);
  const Vec3 axis = Direction(target);
  for (const double degrees : {15.0, -40.0, 90.0}) {
    const Quat rolled = Multiply(FromAxisAngle(axis, degrees / kDegPerRad), target);
    EXPECT_NEAR(RollBetween(rolled, target) * kDegPerRad, degrees, 1e-6) << "at " << degrees;
  }
}

// A phone rolled by some angle about its own view reads that angle, wherever it looks relative to
// the target: the roll is what is left once the shortest turn has carried one view onto the other.
// Pure azimuth and pure elevation are both that shortest turn, so the roll put on comes back whole —
// at ninety degrees of separation, where projecting an axis used to collapse, and either side of it.
TEST(RollBetween, IsTheRollAboutTheCurrentViewWhereverTheTwoLook) {
  const Quat target = FromAzimuthElevation(0.0, 0.0);
  std::vector<Quat> places;
  for (const double azimuth : {3.0, 45.0, 89.0, 90.0, 91.0, 135.0, 179.0}) {
    places.push_back(FromAzimuthElevation(azimuth, 0.0));
  }
  for (const double elevation : {30.0, 89.0, -60.0}) {
    places.push_back(FromAzimuthElevation(0.0, elevation));
  }
  for (const Quat& place : places) {
    for (const double degrees : {0.0, 15.0, -40.0, 170.0}) {
      const Quat rolled = Multiply(FromAxisAngle(Direction(place), degrees / kDegPerRad), place);
      EXPECT_NEAR(RollBetween(rolled, target) * kDegPerRad, degrees, 1e-6)
          << "rolled " << degrees << " looking along " << Direction(place).x << ", "
          << Direction(place).y << ", " << Direction(place).z;
    }
  }
}

// A quaternion and its negative are one rotation, and a sensor may hand over either. The negative's
// half-angle lands a half-turn away, so the doubled angle is a whole turn off until it is wrapped.
TEST(RollBetween, ReadsTheSameRollFromEitherSignOfTheSameRotation) {
  const Quat target = FromAzimuthElevation(0.0, 0.0);
  const Quat place = FromAzimuthElevation(60.0, 20.0);
  for (const double degrees : {40.0, -40.0, 170.0}) {
    const Quat rolled = Multiply(FromAxisAngle(Direction(place), degrees / kDegPerRad), place);
    const Quat negated{-rolled.w, -rolled.x, -rolled.y, -rolled.z};
    EXPECT_NEAR(RollBetween(negated, target), RollBetween(rolled, target), 1e-12)
        << "rolled " << degrees;
    EXPECT_NEAR(RollBetween(rolled, Quat{-target.w, -target.x, -target.y, -target.z}),
                RollBetween(rolled, target), 1e-12)
        << "rolled " << degrees;
  }
}

// Level is not zero apart away from the horizon: the shortest turn between views at different
// azimuths tips the horizon on the way, by about the azimuth times the sine of the elevation. The
// figure the declaration quotes, and the horizon where it is exactly zero.
TEST(RollBetween, TwoLevelOrientationsAwayFromTheHorizonAreRolledApart) {
  EXPECT_NEAR(RollBetween(FromAzimuthElevation(15.0, 30.0), FromAzimuthElevation(0.0, 30.0)) *
                  kDegPerRad,
              7.532, 1e-3);
  EXPECT_NEAR(RollBetween(FromAzimuthElevation(15.0, 0.0), FromAzimuthElevation(0.0, 0.0)), 0.0,
              1e-12);
}

// Asking the other way round is the inverse turn, so the roll is the same size and the other sign.
TEST(RollBetween, IsAntisymmetric) {
  const Quat a = Multiply(FromAxisAngle(Vec3{0.3, -0.8, 0.5}, 0.7), FromAzimuthElevation(37.0, -12.0));
  const Quat b = Multiply(FromAxisAngle(Vec3{-0.2, 0.4, 0.9}, -1.9), FromAzimuthElevation(-81.0, 48.0));
  const double forward = RollBetween(a, b);
  ASSERT_GT(std::abs(forward), 0.1) << "a pair with no roll between them cannot show a sign";
  EXPECT_NEAR(RollBetween(b, a), -forward, 1e-12);
}

// Looking exactly opposite ways, every axis perpendicular to the view is a shortest turn and each
// leaves a different roll, so there is none to report — and zero is what is reported, as for a
// level pair. Just short of it the turn is unique again and the roll comes back.
TEST(RollBetween, IsZeroOnlyNearWhereTheTwoLookOppositeWays) {
  const Quat target = FromAzimuthElevation(0.0, 0.0);
  const Quat away = FromAzimuthElevation(180.0, 0.0);
  for (const double degrees : {0.0, 30.0, -150.0}) {
    const Quat rolled = Multiply(FromAxisAngle(Direction(away), degrees / kDegPerRad), away);
    EXPECT_EQ(RollBetween(rolled, target), 0.0) << "rolled " << degrees;
  }
  const Quat nearly = FromAzimuthElevation(179.9, 0.0);
  const Quat rolled = Multiply(FromAxisAngle(Direction(nearly), 30.0 / kDegPerRad), nearly);
  EXPECT_NEAR(RollBetween(rolled, target) * kDegPerRad, 30.0, 1e-6);
}

// Where the band the declaration names sits: about two millionths of a radian of separation either
// side of opposite. A floor ten times tighter or looser moves one of these across it.
TEST(RollBetween, ReadsZeroWithinTwoMillionthsOfARadianOfOpposite) {
  const Quat target{};
  for (const auto& [shortOf, expected] : {std::pair{4e-6, 90.0}, std::pair{2.5e-6, 90.0},
                                          std::pair{1e-6, 0.0}, std::pair{1e-7, 0.0}}) {
    const Quat place = FromAxisAngle(Vec3{1, 0, 0}, std::numbers::pi - shortOf);
    const Quat rolled = Multiply(FromAxisAngle(Direction(place), 90.0 / kDegPerRad), place);
    EXPECT_NEAR(RollBetween(rolled, target) * kDegPerRad, expected, 1e-6)
        << shortOf << " rad short of opposite";
  }
}

// A half-turn of roll is pi, the one end of (-pi, pi] the range keeps, so it reads pi from either
// side rather than pi and -pi.
TEST(RollBetween, AHalfTurnOfRollReadsPiWhicheverWayItIsAsked) {
  const Quat target = FromAzimuthElevation(20.0, 10.0);
  const Quat rolled = Multiply(FromAxisAngle(Direction(target), std::numbers::pi), target);
  EXPECT_NEAR(RollBetween(rolled, target), std::numbers::pi, 1e-12);
  EXPECT_NEAR(RollBetween(target, rolled), std::numbers::pi, 1e-12);
}

// A rotation is a rotation at any length, and a short one must not fall under the opposite-views
// floor just for being short: that floor is a fraction of a unit turn.
TEST(RollBetween, ReadsARotationAtAnyLength) {
  const Quat target = FromAzimuthElevation(0.0, 20.0);
  const Quat rolled = Multiply(FromAxisAngle(Direction(target), 30.0 / kDegPerRad), target);
  for (const double scale : {1e-7, 1e7}) {
    const Quat scaled{rolled.w * scale, rolled.x * scale, rolled.y * scale, rolled.z * scale};
    EXPECT_NEAR(RollBetween(scaled, target) * kDegPerRad, 30.0, 1e-6) << "scaled by " << scale;
  }
}

TEST(RollBetween, ReadsZeroForWhatIsNotARotation) {
  const Quat target = FromAzimuthElevation(10.0, 20.0);
  const double nan = std::numeric_limits<double>::quiet_NaN();
  EXPECT_EQ(RollBetween(Quat{0, 0, 0, 0}, target), 0.0);
  EXPECT_EQ(RollBetween(Quat{nan, 0, 0, 0}, target), 0.0);
  EXPECT_EQ(RollBetween(target, Quat{nan, 0.1, 0.2, 0.3}), 0.0);
}

// ------------------------------------------------------------------ roll from level

TEST(RollFromLevel, ALevelOrientationReadsZeroWhereverItLooks) {
  // The point of it: unlike `RollBetween` against some cell, nothing here depends on where else the
  // phone might be asked to look, so a level phone reads level everywhere a level is defined.
  for (double az = 0.0; az < 360.0; az += 30.0) {
    for (double el = -85.0; el <= 85.0; el += 17.0) {
      EXPECT_NEAR(RollFromLevel(FromAzimuthElevation(az, el)), 0.0, 1e-9) << az << "," << el;
    }
  }
}

TEST(RollFromLevel, MeasuresRotationAboutTheViewingAxisAndIsSigned) {
  // The same sign as `RollBetween`: positive is clockwise as the user, looking along the view, sees
  // the phone turn — a right-handed turn about the view.
  for (const double el : {-60.0, 0.0, 45.0, 89.0}) {
    const Quat level = FromAzimuthElevation(40.0, el);
    for (const double degrees : {30.0, -45.0, 170.0}) {
      const Quat rolled = Multiply(FromAxisAngle(Direction(level), degrees / kDegPerRad), level);
      EXPECT_NEAR(RollFromLevel(rolled) * kDegPerRad, degrees, 1e-6) << el << " up, " << degrees;
      EXPECT_NEAR(RollFromLevel(rolled), RollBetween(rolled, level), 1e-9);
    }
  }
}

TEST(RollFromLevel, ReadsZeroForWhatIsNotARotation) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  EXPECT_EQ(RollFromLevel(Quat{0, 0, 0, 0}), 0.0);
  EXPECT_EQ(RollFromLevel(Quat{nan, 0, 0, 0}), 0.0);
}

}  // namespace
// No pose is spelled with `confidence` zero, and at zero the orientation is not read: an unset pose
// and a gyroscope's unanchored one are both well-formed. Everything else outside [0, 1], and an
// orientation that is not a rotation where the confidence claims one, is a defect with a reason.
TEST(PoseSampleDefect, ZeroConfidenceIsNoPoseWhateverTheOrientationSays) {
  EXPECT_FALSE(PoseSampleDefect(PoseSample{}).has_value());
  PoseSample unread;
  unread.orientation = Quat{0, 0, 0, 0};
  EXPECT_FALSE(PoseSampleDefect(unread).has_value());
}

TEST(PoseSampleDefect, EveryConfidenceThePoseEngineWritesIsWellFormed) {
  for (const double confidence : {0.5, 1.0}) {
    PoseSample pose;
    pose.confidence = confidence;
    EXPECT_FALSE(PoseSampleDefect(pose).has_value()) << confidence;
  }
}

TEST(PoseSampleDefect, AConfidenceOutsideTheUnitIntervalIsADefect) {
  // The least double outside each end too, so no tolerance around [0, 1] can pass for the rule.
  for (const double confidence :
       {-std::numeric_limits<double>::denorm_min(), std::nextafter(1.0, 2.0), -0.25, 1.5,
        std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
    PoseSample pose;
    pose.confidence = confidence;
    const std::optional<std::string_view> defect = PoseSampleDefect(pose);
    ASSERT_TRUE(defect.has_value()) << confidence;
    EXPECT_NE(defect->find("confidence outside"), std::string_view::npos) << *defect;
  }
}

TEST(PoseSampleDefect, AClaimedOrientationThatIsNotARotationIsADefect) {
  // At every confidence that claims one, down to the least above zero.
  for (const double confidence : {std::numeric_limits<double>::denorm_min(), 0.5, 1.0}) {
    for (const Quat& orientation :
         {Quat{0, 0, 0, 0}, Quat{std::numeric_limits<double>::quiet_NaN(), 0, 0, 0}}) {
      PoseSample pose;
      pose.orientation = orientation;
      pose.confidence = confidence;
      const std::optional<std::string_view> defect = PoseSampleDefect(pose);
      ASSERT_TRUE(defect.has_value()) << confidence;
      EXPECT_NE(defect->find("an orientation that is not a rotation"), std::string_view::npos)
          << *defect;
    }
  }
}

}  // namespace sphanorama
