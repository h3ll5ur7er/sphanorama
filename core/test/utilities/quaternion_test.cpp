// Orientation maths. The right value of a fused pose is not known in advance, and these invariants
// are (docs/00 §0.2).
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
  // Uninitialised sensor data brings a zero quaternion. Divided by its norm it would turn every
  // rotation after it into NaN, which does not fail loudly.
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
  // A planner that missed this would move the reticle whenever the sensor's sign flipped.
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

// A caller compares the answer with a threshold. A NaN would lose every comparison, and the angle
// from the identity that `Normalize` puts in its place is one nobody measured.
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
// millionth of a degree, and a solver waiting for its answers to stop moving would wait on that
// noise.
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

// `sin` and `cos` of a NaN are NaN, and a caller that trusts the header's promise of the identity
// would get four of them.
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

  // A finite angle still turns.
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
  // Callers pass axes of any length, and a longer axis is not a larger turn.
  const double a = AngleBetween(Quat{}, FromAxisAngle(Vec3{0, 1, 0}, 0.7));
  const double b = AngleBetween(Quat{}, FromAxisAngle(Vec3{0, 5, 0}, 0.7));
  EXPECT_NEAR(a, b, 1e-12);
}

TEST(FromAxisAngle, ADegenerateAxisYieldsIdentityRatherThanNaN) {
  const Quat q = FromAxisAngle(Vec3{0, 0, 0}, 1.0);
  EXPECT_TRUE(std::isfinite(q.w));
  EXPECT_NEAR(Norm(q), 1.0, 1e-12);
}

// Finite components, and a *length* that is not. Divided by an infinity the axis leaves {cos(half),
// 0, 0, 0}, which `IsUsableRotation` accepts and `Normalize` answers with the identity: "straight
// ahead" where a turn was asked for. Asserted on the norm, because comparing rotations normalises
// the difference away.
TEST(FromAxisAngle, AnAxisWhoseLengthOverflowsYieldsIdentityRatherThanAShortenedQuaternion) {
  const Quat q = FromAxisAngle(Vec3{1e200, 1e200, 0}, 1.0);
  EXPECT_TRUE(std::isfinite(Norm(q)));
  EXPECT_NEAR(Norm(q), 1.0, 1e-12) << "an axis of infinite length produced a sub-unit quaternion";
  EXPECT_TRUE(IsUsableRotation(q));
}

// A quaternion the gate admits is one `Normalize` can derive a rotation from, at both ends of the
// range. A compiler free to fuse a sum of squares may do so differently in different places, and
// one admitted within an ulp of a threshold would then come back as the identity. `Norm` is one
// compiled copy for that reason. Only a build that fuses can fail this, as `clang++ -O3
// -ffp-contract=fast -march=x86-64-v3` does where `Norm` may be inlined.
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
    // The walk has to straddle each threshold, or it never reached the edge it is for. This also
    // catches its own copy of 1e-12 drifting from the gate's.
    EXPECT_GT(end.admitted, 0) << end.name;
    EXPECT_LT(end.admitted, kPool * kSteps) << end.name;
    EXPECT_EQ(end.wrong, 0) << "at the " << end.name << " the gate admitted " << end.wrong
                            << " quaternions Normalize could not use";
  }
}

TEST(Quaternion, TheTotalityPromiseNamesThreeExceptionsAndTheyBehaveAsNamed) {
  // `Multiply` is algebra: zero in, zero out, and `IsUsableRotation` can still refuse it.
  const Quat zeroProduct = Multiply(Quat{0, 0, 0, 0}, Quat{});
  EXPECT_EQ(zeroProduct.w, 0.0);
  EXPECT_EQ(zeroProduct.x, 0.0);
  EXPECT_EQ(zeroProduct.y, 0.0);
  EXPECT_EQ(zeroProduct.z, 0.0);
  EXPECT_FALSE(IsUsableRotation(zeroProduct)) << "the zero has to stay detectable downstream";

  // `Conjugate` normalises first, so it answers the identity, and `IsUsableRotation` accepts that.
  const Quat conjugated = Conjugate(Quat{0, 0, 0, 0});
  EXPECT_NEAR(Norm(conjugated), 1.0, 1e-12) << "it is the identity, not the zero";
  EXPECT_TRUE(IsUsableRotation(conjugated));
  // Component by component, because `AngleBetween` answers zero for what is not a rotation.
  EXPECT_EQ(conjugated.w, 1.0);
  EXPECT_EQ(conjugated.x, 0.0);
  EXPECT_EQ(conjugated.y, 0.0);
  EXPECT_EQ(conjugated.z, 0.0);

  // `Norm` answers NaN and infinity as they are, because `IsUsableRotation` is built on it.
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
  // Rotating -Z about +Y by theta gives (-sin theta, 0, -cos theta).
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
  // `Direction` is defined as the forward axis rotated. If the two disagreed, the planner and its
  // tests would measure different geometry.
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
  // `tools/test_synth_dataset.py`. Both assert these decimals, so the two implementations meet an
  // outside reference and not each other: a dataset rendered in a wrong convention that both shared
  // would register wrong in the compensating way, and score perfect (ADR 0050).
  //
  // Worked out from the right-hand rule. `FromAzimuthElevation(az, el)` is a yaw about +Y and then a
  // pitch about +X in the yawed frame, so forward is
  //   (-cos el * sin az, sin el, -cos el * cos az)
  // and the camera's +X axis, which the pitch leaves alone, is
  //   (cos az, 0, -sin az)
  // The second catches a convention that has the forward axis right and the roll wrong.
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
  // A degenerate input gives a zero vector, which a caller can test for, and never a NaN.
  const Vec3 zero = Normalize(Vec3{0, 0, 0});
  EXPECT_DOUBLE_EQ(zero.x, 0.0);
  EXPECT_DOUBLE_EQ(zero.y, 0.0);
  EXPECT_DOUBLE_EQ(zero.z, 0.0);
  const Vec3 unit = Normalize(Vec3{0, 3, 4});
  EXPECT_NEAR(std::sqrt(Dot(unit, unit)), 1.0, 1e-12);

  // `Dot` squares before it sums, so a large component makes the length an infinity, and dividing
  // by that gives NaN or half a vector.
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
  // An angular error is compared with a threshold, and a NaN loses every comparison: `angle > cone`
  // would read as inside the cone, and `angle <= cone` as outside it.
  const double inf = std::numeric_limits<double>::infinity();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  for (const Vec3 degenerate : {Vec3{inf, 0, 0}, Vec3{-inf, 0, 0}, Vec3{nan, 0, 0}, Vec3{0, 0, 0},
                                Vec3{inf, inf, inf}}) {
    EXPECT_DOUBLE_EQ(AngleBetweenDirections(degenerate, Vec3{1, 0, 0}), 0.0);
    EXPECT_DOUBLE_EQ(AngleBetweenDirections(Vec3{1, 0, 0}, degenerate), 0.0);
  }
}

// Every degenerate quaternion comes back through `Direction` as something that measures a finite
// angle. `Normalize` and `AngleBetweenDirections` each catch these, so removing either alone leaves
// this green, and each has a test of its own above.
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
  // Every component is finite and the norm is not: `Norm` squares before it sums, so anything above
  // about 1.34e154 overflows. `Quat{0, 1e200, 0, 0}` is a half turn about X that looks backward;
  // taken for usable, it would normalise to straight ahead.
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
  // The other side, because a predicate that refuses everything would pass the test above.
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

// The roll is what is left once the shortest turn has carried one view onto the other. Pure azimuth
// and pure elevation are both that shortest turn, so the roll put on comes back whole, at ninety
// degrees of separation too, where projecting an axis would collapse.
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

// A sensor may hand over either sign. The negative's half-angle lands a half turn away, so the
// doubled angle is a whole turn off until it is wrapped.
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

// The shortest turn between views at different azimuths tips the horizon on the way, by about the
// azimuth times the sine of the elevation. The figure the declaration quotes, and the horizon,
// where it is zero.
TEST(RollBetween, TwoLevelOrientationsAwayFromTheHorizonAreRolledApart) {
  EXPECT_NEAR(RollBetween(FromAzimuthElevation(15.0, 30.0), FromAzimuthElevation(0.0, 30.0)) *
                  kDegPerRad,
              7.532, 1e-3);
  EXPECT_NEAR(RollBetween(FromAzimuthElevation(15.0, 0.0), FromAzimuthElevation(0.0, 0.0)), 0.0,
              1e-12);
}

// Asking the other way round is the inverse turn.
TEST(RollBetween, IsAntisymmetric) {
  const Quat a = Multiply(FromAxisAngle(Vec3{0.3, -0.8, 0.5}, 0.7), FromAzimuthElevation(37.0, -12.0));
  const Quat b = Multiply(FromAxisAngle(Vec3{-0.2, 0.4, 0.9}, -1.9), FromAzimuthElevation(-81.0, 48.0));
  const double forward = RollBetween(a, b);
  ASSERT_GT(std::abs(forward), 0.1) << "a pair with no roll between them cannot show a sign";
  EXPECT_NEAR(RollBetween(b, a), -forward, 1e-12);
}

// Looking exactly opposite ways, every axis perpendicular to the view is a shortest turn and each
// leaves another roll, so there is none to report.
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

// The band the declaration names. A floor ten times tighter or looser moves one of these across it.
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

// pi is the one end of (-pi, pi] that the range keeps.
TEST(RollBetween, AHalfTurnOfRollReadsPiWhicheverWayItIsAsked) {
  const Quat target = FromAzimuthElevation(20.0, 10.0);
  const Quat rolled = Multiply(FromAxisAngle(Direction(target), std::numbers::pi), target);
  EXPECT_NEAR(RollBetween(rolled, target), std::numbers::pi, 1e-12);
  EXPECT_NEAR(RollBetween(target, rolled), std::numbers::pi, 1e-12);
}

// The floor for opposite views is a fraction of a unit turn, and a short quaternion must not fall
// under it for being short.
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
  // Unlike `RollBetween` against some cell, nothing here depends on where else the phone might be
  // asked to look.
  for (double az = 0.0; az < 360.0; az += 30.0) {
    for (double el = -85.0; el <= 85.0; el += 17.0) {
      EXPECT_NEAR(RollFromLevel(FromAzimuthElevation(az, el)), 0.0, 1e-9) << az << "," << el;
    }
  }
}

TEST(RollFromLevel, MeasuresRotationAboutTheViewingAxisAndIsSigned) {
  // The same sign as `RollBetween`: positive is a right-handed turn about the view, clockwise to
  // the user looking along it.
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
// At zero confidence the orientation is not read: an unset pose and a gyroscope's unanchored one
// are both well formed.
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
  // The least double outside each end too, so that no tolerance around [0, 1] passes.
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
  // Down to the least above zero.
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
