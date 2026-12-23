// The lens as maths. A focal length out by a factor of two still renders a plausible frame, and a
// flipped Y axis still stitches, upside down. So most of these are invariants (docs/00 §0.2): a
// direction projected and unprojected is the same direction, the edge of the field of view is the
// edge of the image, and having no answer is a refusal and never a pixel.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

#include "utilities/camera_model.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

// 66 degrees across the short edge of a 960x1280 portrait frame, so fx and fy differ (739 and 1372)
// and a test that confuses the axes fails. The app puts the angle on the long edge: see
// `deriveFieldOfView` in `shell/src/access/capture-host.ts`.
Intrinsics Phone() { return LensFromFieldOfView(66.0, 50.0, 960, 1280); }

// A direction `degrees` off the forward axis, toward +X (right) when `axis` is 0 and toward +Y (up)
// when it is 1. Not built from a quaternion, so a bug in the rotation utilities cannot make this
// agree with itself.
Vec3 OffAxis(double degrees, int axis) {
  const double t = degrees / kDegPerRad;
  return axis == 0 ? Vec3{std::sin(t), 0, -std::cos(t)} : Vec3{0, std::sin(t), -std::cos(t)};
}

// Every distortion term, and strong enough that ignoring them moves a corner by tens of pixels.
Intrinsics Distorted() {
  Intrinsics lens = Phone();
  lens.k1 = -0.28;
  lens.k2 = 0.12;
  lens.k3 = -0.02;
  lens.p1 = 0.001;
  lens.p2 = -0.0015;
  return lens;
}

// ------------------------------------------------------------------ what counts as a lens

TEST(IsUsableLens, TheIntrinsicsACaptureHoldsTodayAreNotALens) {
  // A focal length of zero is not a measurement.
  Intrinsics held;
  held.width = 960;
  held.height = 1280;
  EXPECT_FALSE(IsUsableLens(held));
  EXPECT_FALSE(IsUsableLens(Intrinsics{}));
}

TEST(IsUsableLens, ALensNeedsAnImageWithArea) {
  Intrinsics lens = Phone();
  lens.width = 0;
  EXPECT_FALSE(IsUsableLens(lens));
  lens = Phone();
  lens.height = -1280;
  EXPECT_FALSE(IsUsableLens(lens));
}

TEST(IsUsableLens, ALensNeedsItsOpticalCentreInsideItsImage) {
  // Without this a field of view could read as the contract's word for "will not say" (types.h).
  // Each half-angle is measured from the optical centre, so a centre far outside makes one of them
  // negative and it nearly cancels the other: at cx = 1e11 `HorizontalFovDeg` would answer exactly
  // 0.0.
  Intrinsics lens = Phone();
  lens.cx = 1e11;
  EXPECT_FALSE(IsUsableLens(lens));
  EXPECT_DOUBLE_EQ(HorizontalFovDeg(lens), 0.0);

  for (double cx : {-1.0, 0.0, 960.0, 961.0}) {
    Intrinsics outside = Phone();
    outside.cx = cx;
    EXPECT_FALSE(IsUsableLens(outside)) << "cx=" << cx;
  }
  Intrinsics low = Phone();
  low.cy = -0.5;
  EXPECT_FALSE(IsUsableLens(low));

  // Off centre but inside is an ordinary calibration.
  Intrinsics decentred = Phone();
  decentred.cx = 300.0;
  EXPECT_TRUE(IsUsableLens(decentred));
}

TEST(IsUsableLens, ALensNeedsAPositiveFocalLengthOnBothAxes) {
  Intrinsics lens = Phone();
  lens.fx = 0;
  EXPECT_FALSE(IsUsableLens(lens));
  lens = Phone();
  lens.fy = -800;
  EXPECT_FALSE(IsUsableLens(lens));
}

TEST(IsUsableLens, AFieldThatIsNotANumberIsNotALens) {
  // These arrive from JavaScript as doubles, where NaN and Infinity are ordinary values.
  const double bad[] = {kNaN, kInf, -kInf};
  for (double value : bad) {
    Intrinsics lens = Phone();
    lens.fx = value;
    EXPECT_FALSE(IsUsableLens(lens)) << "fx";
    lens = Phone();
    lens.cx = value;
    EXPECT_FALSE(IsUsableLens(lens)) << "cx";
    lens = Phone();
    lens.k1 = value;
    EXPECT_FALSE(IsUsableLens(lens)) << "k1";
    lens = Phone();
    lens.p2 = value;
    EXPECT_FALSE(IsUsableLens(lens)) << "p2";
  }
}

// ---------------------------------------------------- building one from a field of view

TEST(LensFromFieldOfView, AFieldOfViewSurvivesTheTripThroughAFocalLength) {
  // A focal length is only right relative to the angle it was meant to subtend.
  const Intrinsics lens = Phone();
  ASSERT_TRUE(IsUsableLens(lens));
  EXPECT_NEAR(HorizontalFovDeg(lens), 66.0, 1e-9);
  EXPECT_NEAR(VerticalFovDeg(lens), 50.0, 1e-9);
}

TEST(LensFromFieldOfView, TheOpticalCentreIsTheMiddleOfTheImage) {
  const Intrinsics lens = Phone();
  EXPECT_DOUBLE_EQ(lens.cx, 480.0);
  EXPECT_DOUBLE_EQ(lens.cy, 640.0);
}

TEST(LensFromFieldOfView, AnAngleThatIsNotALensYieldsNoLens) {
  const double bad[] = {0.0, -66.0, 180.0, 181.0, kNaN, kInf};
  for (double angle : bad) {
    EXPECT_FALSE(IsUsableLens(LensFromFieldOfView(angle, 50.0, 960, 1280))) << angle;
    EXPECT_FALSE(IsUsableLens(LensFromFieldOfView(66.0, angle, 960, 1280))) << angle;
  }
  EXPECT_FALSE(IsUsableLens(LensFromFieldOfView(66.0, 50.0, 0, 1280)));
  EXPECT_FALSE(IsUsableLens(LensFromFieldOfView(66.0, 50.0, 960, -1)));
}

TEST(HorizontalFovDeg, AnUnusableLensSaysNothingRatherThanZeroDegrees) {
  // 0 is the contract's word for "will not say", and the planner refuses it.
  EXPECT_DOUBLE_EQ(HorizontalFovDeg(Intrinsics{}), 0.0);
  EXPECT_DOUBLE_EQ(VerticalFovDeg(Intrinsics{}), 0.0);
}

TEST(HorizontalFovDeg, TheAngleIsMeasuredThroughTheLensRatherThanAroundIt) {
  // With barrel distortion a lens sees more of the world than its focal length alone implies: fx
  // says 66 degrees, and the frame subtends nearly 73.
  const Intrinsics lens = Distorted();
  const UnprojectedDirection left = Unproject(lens, Pixel{0.0, lens.cy});
  const UnprojectedDirection right = Unproject(lens, Pixel{960.0, lens.cy});
  ASSERT_TRUE(left.valid);
  ASSERT_TRUE(right.valid);
  const double subtended = AngleBetweenDirections(left.direction, right.direction) * kDegPerRad;
  EXPECT_GT(subtended, 70.0);
  // The second is a baseline, measured from this implementation. The third is how the function is
  // defined.
  EXPECT_GT(HorizontalFovDeg(lens), 66.0);
  EXPECT_NEAR(HorizontalFovDeg(lens), 72.8642, 1e-3);
  EXPECT_NEAR(HorizontalFovDeg(lens), subtended, 1e-9);
}

TEST(HorizontalFovDeg, ALensWhoseEdgeHasNoPreimageSaysNothingRatherThanAnAngle) {
  // With k1 = -1 the frame's own edge is past the fold, and no direction lands there. The focal
  // length alone would say 66 degrees.
  Intrinsics lens = Phone();
  lens.k1 = -1.0;
  ASSERT_TRUE(IsUsableLens(lens));
  ASSERT_FALSE(Unproject(lens, Pixel{0.0, lens.cy}).valid);
  EXPECT_DOUBLE_EQ(HorizontalFovDeg(lens), 0.0);
}

TEST(HorizontalFovDeg, AnOffCentreLensSeesLessThanACentredOneOfTheSameFocalLength) {
  // The two angles' tangents sum to width/fx however the centre moves, and atan is concave, so the
  // angles' own sum is largest when they are equal. Twice the angle to a half-width would overstate
  // this lens by 2.1 degrees.
  Intrinsics lens = Phone();
  const double centred = HorizontalFovDeg(lens);
  EXPECT_NEAR(centred, 66.0, 1e-9);

  lens.cx = 300.0;
  const double offCentre = HorizontalFovDeg(lens);
  EXPECT_LT(offCentre, centred);
  EXPECT_NEAR(offCentre, 63.854, 1e-3);

  // Still the whole image: the far edge is further away.
  const ProjectedPixel right = Project(lens, OffAxis(41.0, 0));
  ASSERT_TRUE(right.valid);
  EXPECT_GT(right.pixel.x, 900.0);
}

// A caller skips a frame on this answer, so a direction it rules out that the frame does see is a
// hole in a picture. Walked along the whole border, because the corner is farthest only for some
// lenses.
TEST(WidestAngleRad, NoPartOfTheFrameLooksFartherOffAndOneCornerLooksThatFar) {
  Intrinsics barrel = Phone();
  barrel.k1 = -0.2;
  barrel.k2 = 0.05;
  Intrinsics pincushion = Phone();
  pincushion.k1 = 0.15;
  Intrinsics decentred = Phone();
  decentred.cx = 300.0;
  for (const Intrinsics& lens : {Phone(), barrel, pincushion, decentred}) {
    double farthest = 0.0;
    constexpr int kAlong = 200;
    for (int i = 0; i <= kAlong; ++i) {
      const double x = lens.width * static_cast<double>(i) / kAlong;
      const double y = lens.height * static_cast<double>(i) / kAlong;
      for (const Pixel& at : {Pixel{x, 0.0}, Pixel{x, lens.height * 1.0}, Pixel{0.0, y},
                              Pixel{lens.width * 1.0, y}}) {
        const UnprojectedDirection ray = Unproject(lens, at);
        ASSERT_TRUE(ray.valid) << at.x << " " << at.y;
        farthest = std::max(farthest, std::acos(-ray.direction.z));
      }
    }
    EXPECT_NEAR(WidestAngleRad(lens), farthest, 1e-12) << "k1=" << lens.k1 << " cx=" << lens.cx;
  }
}

// Where the corner does not settle it, nothing in front of the lens is ruled out.
TEST(WidestAngleRad, IsAQuarterTurnWhereTheFarthestPointIsNotKnown) {
  constexpr double kQuarterTurn = std::numbers::pi / 2.0;
  Intrinsics tangential = Phone();
  tangential.p1 = 0.001;
  EXPECT_EQ(WidestAngleRad(tangential), kQuarterTurn);
  tangential.p1 = 0.0;
  tangential.p2 = 0.001;
  EXPECT_EQ(WidestAngleRad(tangential), kQuarterTurn);

  Intrinsics folded = Phone();
  folded.k1 = -0.5;
  ASSERT_FALSE(Unproject(folded, Pixel{0.0, 0.0}).valid) << "the premise: no direction lands there";
  EXPECT_EQ(WidestAngleRad(folded), kQuarterTurn);

  EXPECT_EQ(WidestAngleRad(Intrinsics{}), kQuarterTurn);
}

// ------------------------------------------------------------------ which way is up

TEST(Project, TheForwardAxisLandsOnTheOpticalCentre) {
  for (const Intrinsics& lens : {Phone(), Distorted()}) {
    const ProjectedPixel p = Project(lens, Vec3{0, 0, -1});
    ASSERT_TRUE(p.valid);
    // Exactly, even distorted: every Brown-Conrady term is a multiple of the radius, which is zero
    // here.
    EXPECT_NEAR(p.pixel.x, lens.cx, 1e-12);
    EXPECT_NEAR(p.pixel.y, lens.cy, 1e-12);
  }
}

TEST(Project, UpInTheWorldIsUpTheImageWhichIsADecreasingY) {
  // Y flips between camera space and raster space, and a model that is upside down both ways
  // round-trips perfectly.
  const Intrinsics lens = Phone();
  const ProjectedPixel up = Project(lens, OffAxis(10.0, 1));
  ASSERT_TRUE(up.valid);
  EXPECT_LT(up.pixel.y, lens.cy);
  EXPECT_NEAR(up.pixel.x, lens.cx, 1e-9);
}

TEST(Project, RightInTheWorldIsRightTheImage) {
  const Intrinsics lens = Phone();
  const ProjectedPixel right = Project(lens, OffAxis(10.0, 0));
  ASSERT_TRUE(right.valid);
  EXPECT_GT(right.pixel.x, lens.cx);
  EXPECT_NEAR(right.pixel.y, lens.cy, 1e-9);
}

TEST(Project, TheEdgeOfTheFieldOfViewIsTheEdgeOfTheImage) {
  // This ties the focal length to the angle. With fx worked out from the full width and not the
  // half, this would land at one and a half times the image.
  const Intrinsics lens = Phone();
  const ProjectedPixel right = Project(lens, OffAxis(33.0, 0));
  ASSERT_TRUE(right.valid);
  EXPECT_NEAR(right.pixel.x, 960.0, 1e-9);

  const ProjectedPixel top = Project(lens, OffAxis(25.0, 1));
  ASSERT_TRUE(top.valid);
  EXPECT_NEAR(top.pixel.y, 0.0, 1e-9);
}

TEST(Project, EveryDirectionInsideTheFieldOfViewHasAnImageInsideTheFrame) {
  // A lens that claims 66 by 50 degrees has to put all of them on the sensor, or a plan laid from
  // that claim has gaps.
  const Intrinsics lens = Phone();
  // Counted in integers: adding 2.0 from -32.9 stops at 31.1 and never reaches the far edge, where
  // an error would show.
  for (int hi = 0; hi <= 34; ++hi) {
    const double h = -32.9 + 65.8 * static_cast<double>(hi) / 34.0;
    for (int vi = 0; vi <= 26; ++vi) {
      const double v = -24.9 + 49.8 * static_cast<double>(vi) / 26.0;
      const double th = h / kDegPerRad, tv = v / kDegPerRad;
      const Vec3 d{std::tan(th), std::tan(tv), -1.0};
      const ProjectedPixel p = Project(lens, d);
      ASSERT_TRUE(p.valid) << h << "," << v;
      EXPECT_GE(p.pixel.x, 0.0) << h << "," << v;
      EXPECT_LE(p.pixel.x, 960.0) << h << "," << v;
      EXPECT_GE(p.pixel.y, 0.0) << h << "," << v;
      EXPECT_LE(p.pixel.y, 1280.0) << h << "," << v;
    }
  }
}

TEST(Project, TheLengthOfTheDirectionIsNotRead) {
  const Intrinsics lens = Distorted();
  const Vec3 d = OffAxis(15.0, 0);
  const ProjectedPixel unit = Project(lens, d);
  const ProjectedPixel long_ = Project(lens, Vec3{d.x * 1e6, d.y * 1e6, d.z * 1e6});
  ASSERT_TRUE(unit.valid);
  ASSERT_TRUE(long_.valid);
  EXPECT_NEAR(unit.pixel.x, long_.pixel.x, 1e-6);
  EXPECT_NEAR(unit.pixel.y, long_.pixel.y, 1e-6);
}

// ------------------------------------------------------------------ having no answer

TEST(Project, ADirectionBehindTheCameraHasNoImage) {
  // Without this the divide by depth changes sign, and the direction lands, mirrored, somewhere
  // plausible inside the frame.
  const Intrinsics lens = Phone();
  EXPECT_FALSE(Project(lens, Vec3{0, 0, 1}).valid);
  EXPECT_FALSE(Project(lens, OffAxis(179.0, 0)).valid);
}

TEST(Project, ADirectionAlongThePrincipalPlaneHasNoImage) {
  const Intrinsics lens = Phone();
  EXPECT_FALSE(Project(lens, Vec3{1, 0, 0}).valid);
  EXPECT_FALSE(Project(lens, Vec3{0, 1, 0}).valid);
}

TEST(Project, ADirectionThatIsNotAMeasurementHasNoImage) {
  const Intrinsics lens = Phone();
  EXPECT_FALSE(Project(lens, Vec3{kNaN, 0, -1}).valid);
  EXPECT_FALSE(Project(lens, Vec3{0, kInf, -1}).valid);
  EXPECT_FALSE(Project(lens, Vec3{0, 0, 0}).valid);
  // 1 / inf is a finite zero, so without a check on the way in this would answer the optical centre
  // for a direction nobody measured.
  EXPECT_FALSE(Project(lens, Vec3{1, 1, -kInf}).valid);
  EXPECT_FALSE(Project(lens, Vec3{1, 1, kInf}).valid);
}

TEST(Project, AFocalProductThatOverflowsHasNoImage) {
  // Everything on the way is finite: r2 = 1e4, radial = 1e305, xd = 1e307. Only `fx * xd`
  // overflows.
  Intrinsics lens = Phone();
  lens.k3 = 1e293;
  ASSERT_TRUE(IsUsableLens(lens));
  EXPECT_FALSE(Project(lens, Vec3{100, 0, -1}).valid);
}

TEST(Project, AnUnusableLensProjectsNothing) {
  EXPECT_FALSE(Project(Intrinsics{}, Vec3{0, 0, -1}).valid);
}

TEST(Project, ARadiusPastTheFirstFoldIsRefusedEvenWhereTheSlopeHasTurnedPositiveAgain) {
  // The fold check is about the whole way out from the optical centre and not only the radius it is
  // handed. `RadialSlope` is a cubic in r^2 that can dip below zero and come back: with k1 = -1 and
  // k2 = +0.3 it is negative between r = 0.650 and r = 1.256.
  //
  // On this lens 12.65 and 51.93 degrees land 1.4e-06 pixels apart, and the round trip cannot
  // object, because both directions really do project there.
  Intrinsics lens = Phone();
  lens.k1 = -1.0;
  lens.k2 = 0.3;
  ASSERT_TRUE(IsUsableLens(lens));
  EXPECT_TRUE(Project(lens, OffAxis(12.65, 0)).valid);
  EXPECT_FALSE(Project(lens, OffAxis(51.93, 0)).valid);
}

TEST(Unproject, ATangentialLensNeverAnswersWithTheOtherPreimage) {
  // p1 and p2 are not radial, so the radial polynomial says nothing about them. Without the
  // Jacobian's check this lens answers an in-frame pixel with a bearing 86.8 degrees wrong, and the
  // round trip cannot object: it is the pixel's other preimage.
  Intrinsics lens = Distorted();
  lens.p2 = 0.2;
  ASSERT_TRUE(IsUsableLens(lens));

  int accepted = 0;
  for (double h = -60.0; h <= 60.0; h += 1.5) {
    for (double v = -45.0; v <= 45.0; v += 1.5) {
      const Vec3 d = Normalize(Vec3{std::tan(h / kDegPerRad), std::tan(v / kDegPerRad), -1.0});
      const ProjectedPixel p = Project(lens, d);
      if (!p.valid) continue;
      if (p.pixel.x < 0.0 || p.pixel.x > 960.0 || p.pixel.y < 0.0 || p.pixel.y > 1280.0) continue;
      const UnprojectedDirection back = Unproject(lens, p.pixel);
      if (!back.valid) continue;
      ++accepted;
      EXPECT_LT(AngleBetweenDirections(back.direction, d) * kDegPerRad, 1e-3) << h << "," << v;
    }
  }
  // Refusing everything would satisfy the loop above. About 1415 are accepted.
  EXPECT_GT(accepted, 200);
}

TEST(Project, CoefficientsThatOverflowTheDiscriminantAreRefusedRatherThanWavedThrough) {
  // The fold check solves a quadratic for the slope's turning points, and `b*b - 4ac` can overflow
  // to `inf - inf`, a NaN. That is "could not tell" and not "no roots", which would skip both
  // interior checks.
  //
  // The slope here is 1 + M*u*(u - 0.2)*(u - 0.4) with M = 1e155: negative at u = 0.3 and positive
  // at u = 0.5. So these two directions, 15.75 degrees apart, share a pixel to within one ulp.
  constexpr double kM = 1e155;
  Intrinsics lens = Phone();
  lens.k1 = 0.08 * kM / 3.0;
  lens.k2 = -0.6 * kM / 5.0;
  lens.k3 = kM / 7.0;
  ASSERT_TRUE(IsUsableLens(lens));

  const ProjectedPixel near = Project(lens, OffAxis(18.588, 0));
  const ProjectedPixel far = Project(lens, OffAxis(34.342, 0));
  EXPECT_FALSE(near.valid);
  EXPECT_FALSE(far.valid);
}

TEST(Unproject, APincushionLensAnswersThePixelItsOwnProjectionProduced) {
  // Newton's first guess is the distorted coordinate itself. On a pincushion lens that lies outside
  // the solution, so a full step can overshoot the fold, or the guess can already be past it.
  Intrinsics lens = Phone();
  lens.k1 = 0.9;
  lens.k2 = -1.35;
  ASSERT_TRUE(IsUsableLens(lens));

  const double theta = std::atan(0.7195);
  const double diagonal = std::sin(theta) / std::sqrt(2.0);
  const Vec3 d{diagonal, diagonal, -std::cos(theta)};
  const ProjectedPixel p = Project(lens, d);
  ASSERT_TRUE(p.valid);

  const UnprojectedDirection back = Unproject(lens, p.pixel);
  ASSERT_TRUE(back.valid);
  EXPECT_LT(AngleBetweenDirections(back.direction, d) * kDegPerRad, 1e-3);
}

TEST(Unproject, ADampedStepHasToImproveOnWhereItStands) {
  // A step to somewhere the model is merely defined can walk the iterate away and back for the
  // whole budget, so a step has to bring the residual down. Of 462,969 pixels over a grid of lenses
  // 15 are answered only because of that, and this is one.
  Intrinsics lens = Phone();
  lens.k1 = -0.5;
  lens.k2 = -1.5;
  lens.p2 = 0.4;
  ASSERT_TRUE(IsUsableLens(lens));
  EXPECT_TRUE(Unproject(lens, Pixel{960.0, 300.0}).valid);
}

TEST(Unproject, WhateverProjectAcceptsUnprojectTakesBack) {
  // A round trip from a direction, so it cannot be satisfied by refusing more: `Project` produced
  // every pixel tested here.
  Intrinsics lens = Phone();
  lens.k1 = 2.0;
  lens.k2 = -3.0;
  ASSERT_TRUE(IsUsableLens(lens));

  int checked = 0;
  for (int hi = 0; hi <= 20; ++hi) {
    const double h = -30.0 + 3.0 * static_cast<double>(hi);
    for (int vi = 0; vi <= 16; ++vi) {
      const double v = -22.0 + 2.75 * static_cast<double>(vi);
      const Vec3 d = Normalize(Vec3{std::tan(h / kDegPerRad), std::tan(v / kDegPerRad), -1.0});
      const ProjectedPixel p = Project(lens, d);
      if (!p.valid) continue;
      if (p.pixel.x < 0.0 || p.pixel.x > 960.0 || p.pixel.y < 0.0 || p.pixel.y > 1280.0) continue;
      ++checked;
      const UnprojectedDirection back = Unproject(lens, p.pixel);
      ASSERT_TRUE(back.valid) << h << "," << v;
      EXPECT_LT(AngleBetweenDirections(back.direction, d) * kDegPerRad, 1e-3) << h << "," << v;
    }
  }
  EXPECT_GT(checked, 100);
}

TEST(Unproject, APixelThatIsNotAMeasurementYieldsNoDirection) {
  const Intrinsics lens = Phone();
  EXPECT_FALSE(Unproject(lens, Pixel{kNaN, 640}).valid);
  EXPECT_FALSE(Unproject(lens, Pixel{480, kInf}).valid);
}

TEST(Unproject, AnUnusableLensYieldsNoDirection) {
  EXPECT_FALSE(Unproject(Intrinsics{}, Pixel{480, 640}).valid);
}

// ------------------------------------------------------------------ the round trip

TEST(Unproject, TheOpticalCentreLooksStraightAhead) {
  for (const Intrinsics& lens : {Phone(), Distorted()}) {
    const UnprojectedDirection u = Unproject(lens, Pixel{lens.cx, lens.cy});
    ASSERT_TRUE(u.valid);
    EXPECT_NEAR(AngleBetweenDirections(u.direction, Vec3{0, 0, -1}), 0.0, 1e-12);
  }
}

TEST(Unproject, ADirectionSurvivesTheTripToAPixelAndBack) {
  const Intrinsics lens = Phone();
  for (int hi = 0; hi <= 16; ++hi) {
    const double h = -32.0 + 4.0 * static_cast<double>(hi);
    for (int vi = 0; vi <= 12; ++vi) {
      const double v = -24.0 + 4.0 * static_cast<double>(vi);
      const Vec3 d = Normalize(Vec3{std::tan(h / kDegPerRad), std::tan(v / kDegPerRad), -1.0});
      const ProjectedPixel p = Project(lens, d);
      ASSERT_TRUE(p.valid) << h << "," << v;
      const UnprojectedDirection back = Unproject(lens, p.pixel);
      ASSERT_TRUE(back.valid) << h << "," << v;
      // Far under what registration is asked for, which is a median well under a degree.
      EXPECT_LT(AngleBetweenDirections(back.direction, d) * kDegPerRad, 1e-3) << h << "," << v;
    }
  }
}

TEST(Unproject, TheRoundTripSurvivesDistortion) {
  // Brown-Conrady has no closed-form inverse, so this is the evidence that the iteration converges
  // to the right place and not merely to a stable one.
  const Intrinsics lens = Distorted();
  for (int hi = 0; hi <= 16; ++hi) {
    const double h = -32.0 + 4.0 * static_cast<double>(hi);
    for (int vi = 0; vi <= 12; ++vi) {
      const double v = -24.0 + 4.0 * static_cast<double>(vi);
      const Vec3 d = Normalize(Vec3{std::tan(h / kDegPerRad), std::tan(v / kDegPerRad), -1.0});
      const ProjectedPixel p = Project(lens, d);
      ASSERT_TRUE(p.valid) << h << "," << v;
      const UnprojectedDirection back = Unproject(lens, p.pixel);
      ASSERT_TRUE(back.valid) << h << "," << v;
      EXPECT_LT(AngleBetweenDirections(back.direction, d) * kDegPerRad, 1e-3) << h << "," << v;
    }
  }
}

TEST(Project, MeetsTheDatasetGeneratorAcrossLensFamilies) {
  // The twin of `test_the_distortion_matches_the_core_across_lens_families` in
  // `tools/test_synth_dataset.py`: fifteen points over five families, across sign quadrants and out
  // to radii where `k3` matters. Every value is computed from the published Brown-Conrady form in
  // exact decimal arithmetic, so the two implementations meet an outside reference and not each
  // other (ADR 0050).
  struct Case {
    double k1, k2, k3, p1, p2, xn, yn, xd, yd;
  };
  const Case cases[] = {
      // no distortion
      {0.0, 0.0, 0.0, 0.0, 0.0, 0.3, 0.2, 0.3000000000, 0.2000000000},
      {0.0, 0.0, 0.0, 0.0, 0.0, -0.45, 0.12, -0.4500000000, 0.1200000000},
      {0.0, 0.0, 0.0, 0.0, 0.0, 0.05, -0.55, 0.0500000000, -0.5500000000},
      // typical phone
      {-0.28, 0.09, 0.0, 0.002, -0.003, 0.3, 0.2, 0.2888463000, 0.1930842000},
      {-0.28, 0.09, 0.0, 0.002, -0.003, -0.45, 0.12, -0.4266576472, 0.1140356526},
      {-0.28, 0.09, 0.0, 0.002, -0.003, 0.05, -0.55, 0.0451086125, -0.5056497375},
      // strong barrel
      {-0.5, 0.25, -0.05, 0.0, 0.0, 0.3, 0.2, 0.2817345450, 0.1878230300},
      {-0.5, 0.25, -0.05, 0.0, 0.0, -0.45, 0.12, -0.4062605368, 0.1083361431},
      {-0.5, 0.25, -0.05, 0.0, 0.0, 0.05, -0.55, 0.0434668809, -0.4781356903},
      // pincushion
      {0.3, 0.1, 0.01, -0.001, 0.002, 0.3, 0.2, 0.3127135910, 0.2081723940},
      {0.3, 0.1, 0.01, -0.001, 0.002, -0.45, 0.12, -0.4800926713, 0.1279234924},
      {0.3, 0.1, 0.01, -0.001, 0.002, 0.05, -0.55, 0.0557293113, -0.6066174244},
      // tangential heavy
      {-0.1, 0.0, 0.0, 0.05, 0.07, 0.3, 0.2, 0.3238000000, 0.2163000000},
      {-0.1, 0.0, 0.0, 0.05, 0.07, -0.45, 0.12, -0.4021065000, 0.1221222000},
      {-0.1, 0.0, 0.0, 0.05, 0.07, 0.05, -0.55, 0.0674250000, -0.4915750000},
  };

  for (const Case& c : cases) {
    Intrinsics lens = LensFromFieldOfView(66.0, 50.0, 64, 48);
    lens.k1 = c.k1;
    lens.k2 = c.k2;
    lens.k3 = c.k3;
    lens.p1 = c.p1;
    lens.p2 = c.p2;
    SCOPED_TRACE(::testing::Message() << "k=(" << c.k1 << ", " << c.k2 << ", " << c.k3 << ") p=("
                                      << c.p1 << ", " << c.p2 << ") at (" << c.xn << ", " << c.yn
                                      << ")");
    const ProjectedPixel pixel = Project(lens, Vec3{c.xn, -c.yn, -1.0});
    ASSERT_TRUE(pixel.valid);
    EXPECT_NEAR((pixel.pixel.x - lens.cx) / lens.fx, c.xd, 1e-9);
    EXPECT_NEAR((pixel.pixel.y - lens.cy) / lens.fy, c.yd, 1e-9);

    // The Python twin also checks the Jacobian. `DistortAt` is not reachable from here, so a wrong
    // one that still converges is not caught in this suite.
  }
}

TEST(Project, TheDistortionTermsAreOpenCVsInOpenCVsOrder) {
  // The header takes `k1 k2 p1 p2 k3` from a calibration done elsewhere, which is a promise about
  // which coefficient multiplies what. One point, worked out by hand from the published form, because
  // a test that repeats the implementation cannot disagree with it. At xn = 0.3, yn = 0.2 with
  // k1..k3 = 0.1, 0.02, 0.003 and p1, p2 = 0.05, 0.07:
  //   r2     = 0.13
  //   radial = 1 + k1*r2 + k2*r2^2 + k3*r2^3            = 1.013344591
  //   xd     = xn*radial + 2*p1*xn*yn + p2*(r2 + 2xn^2) = 0.3317033773
  //   yd     = yn*radial + p1*(r2 + 2yn^2) + 2*p2*xn*yn = 0.2215689182
  // A k2/k3 swap moves xd by 7.5e-05 and a p1/p2 swap by 3.8e-03, against a tolerance of 1e-09.
  Intrinsics lens = Phone();
  lens.k1 = 0.1;
  lens.k2 = 0.02;
  lens.k3 = 0.003;
  lens.p1 = 0.05;
  lens.p2 = 0.07;

  // yn is the negated camera-space y.
  const ProjectedPixel p = Project(lens, Vec3{0.3, -0.2, -1.0});
  ASSERT_TRUE(p.valid);
  EXPECT_NEAR((p.pixel.x - lens.cx) / lens.fx, 0.3317033773, 1e-9);
  EXPECT_NEAR((p.pixel.y - lens.cy) / lens.fy, 0.2215689182, 1e-9);
}

// A lens with no coefficient is projected without them, so one with any single one of the five must
// not be taken for it.
TEST(Project, AnyOneCoefficientAloneBendsTheImage) {
  const Vec3 off{0.3, -0.2, -1.0};
  const Pixel straight = Project(Phone(), off).pixel;
  for (double Intrinsics::*coefficient : {&Intrinsics::k1, &Intrinsics::k2, &Intrinsics::k3,
                                          &Intrinsics::p1, &Intrinsics::p2}) {
    Intrinsics lens = Phone();
    lens.*coefficient = 0.05;
    const ProjectedPixel bent = Project(lens, off);
    ASSERT_TRUE(bent.valid);
    EXPECT_GT(std::hypot(bent.pixel.x - straight.x, bent.pixel.y - straight.y), 0.01);

    // And one too small to bend anything lands on the straight lens's pixel, to the bit.
    lens.*coefficient = 1e-300;
    const ProjectedPixel barely = Project(lens, off);
    ASSERT_TRUE(barely.valid);
    EXPECT_EQ(barely.pixel.x, straight.x);
    EXPECT_EQ(barely.pixel.y, straight.y);
  }
}

TEST(Unproject, DistortionIsNotQuietlyIgnored) {
  // A `Project` and an `Unproject` that both dropped the coefficients would round-trip perfectly,
  // and both be wrong.
  const ProjectedPixel plain = Project(Phone(), OffAxis(30.0, 0));
  const ProjectedPixel bent = Project(Distorted(), OffAxis(30.0, 0));
  ASSERT_TRUE(plain.valid);
  ASSERT_TRUE(bent.valid);
  EXPECT_GT(std::abs(plain.pixel.x - bent.pixel.x), 20.0);
}

// ---------------------------------------------------- a lens this model cannot describe

TEST(Project, ADistortionThatFoldsTheImageBackOnItselfIsRefusedRatherThanGuessed) {
  // With k1 = -1 the radial map r(1 - r^2) runs backwards past r = 1/sqrt(3) ~= 0.5774, so beyond
  // that two directions share a pixel. tan(20 deg) = 0.364 is inside it, and tan(33 deg) = 0.649 is
  // not.
  Intrinsics lens = Phone();
  lens.k1 = -1.0;
  ASSERT_TRUE(IsUsableLens(lens));
  EXPECT_TRUE(Project(lens, OffAxis(20.0, 0)).valid);
  EXPECT_FALSE(Project(lens, OffAxis(33.0, 0)).valid);
}

TEST(Unproject, APixelTheSolverCannotAccountForIsRefusedRatherThanAnswered) {
  // The damping finds nowhere both defined and closer, and stops 0.247 normalised units from the
  // answer, whatever the budget. Only comparing the round trip with the input can tell, because
  // neither the fold test nor the Jacobian objects to where it landed.
  Intrinsics lens = Phone();
  lens.k1 = -0.6;
  lens.k2 = 0.3;
  lens.p1 = 0.3;
  lens.p2 = 0.6;
  ASSERT_TRUE(IsUsableLens(lens));
  EXPECT_FALSE(Unproject(lens, Pixel{348.0, 1452.0}).valid);

  // One that a fixed point never reaches, and Newton does.
  Intrinsics slow = Phone();
  slow.k1 = -0.9;
  slow.p2 = 0.6;
  const UnprojectedDirection back = Unproject(slow, Pixel{1010.0, 260.0});
  ASSERT_TRUE(back.valid);
  const ProjectedPixel there = Project(slow, back.direction);
  ASSERT_TRUE(there.valid);
  EXPECT_NEAR(there.pixel.x, 1010.0, 1e-9);
  EXPECT_NEAR(there.pixel.y, 260.0, 1e-9);
}

TEST(Unproject, TheTopLeftPixelIsNotAnsweredByTheThingThatMeansRefusal) {
  // A refused `ProjectedPixel` carries the pixel (0, 0). `Unproject` checks its answer by
  // projecting it and comparing, so for an input of exactly (0, 0) a refusal compares equal to the
  // question. On this lens the iteration settles on a point `Project` refuses, so without the check
  // of `valid` the corner would get a direction.
  Intrinsics lens = Phone();
  lens.k1 = -0.9;
  lens.k2 = -0.6;
  lens.p1 = -0.3;
  lens.p2 = -0.35;
  ASSERT_TRUE(IsUsableLens(lens));
  EXPECT_FALSE(Unproject(lens, Pixel{0.0, 0.0}).valid);
}

TEST(Unproject, AnUltraWideLensThatNeverFoldsIsSolvedRatherThanRefused) {
  // The radial slope 1 - 0.9u + 0.5u^2 is positive for every u, so every pixel has exactly one
  // preimage. A fixed-point iteration enters a 2-cycle 0.7 normalised units away, at any budget.
  Intrinsics lens = LensFromFieldOfView(115.0, 90.0, 960, 1280);
  lens.k1 = -0.3;
  lens.k2 = 0.1;
  ASSERT_TRUE(IsUsableLens(lens));

  const UnprojectedDirection left = Unproject(lens, Pixel{0.0, lens.cy});
  ASSERT_TRUE(left.valid);
  const ProjectedPixel back = Project(lens, left.direction);
  ASSERT_TRUE(back.valid);
  EXPECT_NEAR(back.pixel.x, 0.0, 1e-6);

  // So the field of view is a number: 2*atan(1.6691603).
  EXPECT_NEAR(HorizontalFovDeg(lens), 118.148044, 1e-4);
}

TEST(Unproject, EveryPixelOfAnUltraWideFrameIsSolved) {
  // On a lens that folds nowhere, nothing in the frame may be refused.
  Intrinsics lens = LensFromFieldOfView(115.0, 90.0, 960, 1280);
  lens.k1 = -0.3;
  lens.k2 = 0.1;
  int refused = 0;
  for (int xi = 0; xi <= 24; ++xi) {
    for (int yi = 0; yi <= 32; ++yi) {
      const Pixel px{960.0 * xi / 24.0, 1280.0 * yi / 32.0};
      if (!Unproject(lens, px).valid) ++refused;
    }
  }
  EXPECT_EQ(refused, 0);
}

TEST(Unproject, ANearFoldPixelIsAnsweredRatherThanGivenUpOn) {
  // With k1 = -0.9 the fold is at r = 0.609, so r = 0.55 has exactly one preimage. An inverse that
  // converges linearly lands short of it this near the fold: twenty passes of a fixed point reach
  // 89.6% of the largest invertible radius.
  Intrinsics lens = Phone();
  lens.k1 = -0.9;
  const double theta = std::atan(0.55);
  const Vec3 d{std::sin(theta), 0, -std::cos(theta)};
  const ProjectedPixel p = Project(lens, d);
  ASSERT_TRUE(p.valid);
  const UnprojectedDirection back = Unproject(lens, p.pixel);
  ASSERT_TRUE(back.valid);
  EXPECT_LT(AngleBetweenDirections(back.direction, d) * kDegPerRad, 1e-3);
}

TEST(Unproject, APixelPastTheLastOneWithAPreimageIsRefused) {
  // With k1 = -1 the largest pixel radius with a preimage is 0.5774 * (1 - 1/3) = 0.3849, at x = cx
  // + 0.3849 * fx = 764.49. What refuses past it is the round-trip tolerance and not the fold
  // check: the loop stops where it finds nowhere both defined and closer, and the round trip
  // misses.
  Intrinsics lens = Phone();
  lens.k1 = -1.0;
  const ProjectedPixel inside = Project(lens, OffAxis(20.0, 0));
  ASSERT_TRUE(inside.valid);
  EXPECT_TRUE(Unproject(lens, inside.pixel).valid);

  EXPECT_TRUE(Unproject(lens, Pixel{764.0, lens.cy}).valid);
  EXPECT_FALSE(Unproject(lens, Pixel{765.0, lens.cy}).valid);
  EXPECT_FALSE(Unproject(lens, Pixel{5000.0, lens.cy}).valid);
}

TEST(Unproject, BelowAThousandPixelFocalLengthEveryAnswerProjectsBackWithinAMillionthOfAPixel) {
  // The round-trip tolerance, by what it lets through. Approaching the last pixel with a preimage
  // from outside, Newton settles on the fold and the round trip misses by the distance past it, so
  // there the tolerance alone decides how wrong an answer may be. `k1 = -1` puts a fold in the
  // frame.
  //
  // The tolerance is normalised, so in pixels it grows with the focal length, and its comment
  // promises a millionth of a pixel below f = 1000. At f = 990, one above 1e-6 / f = 1.0101e-9
  // fails here.
  Intrinsics lens = Phone();
  lens.fx = 990.0;
  lens.fy = 990.0;
  lens.k1 = -1.0;
  // r * (1 + k1 r^2) peaks at r = 1 / sqrt(3), where it is 2 / (3 sqrt(3)).
  const double reach = 2.0 / (3.0 * std::sqrt(3.0));

  // Along both axes and both diagonals, because on an axis a max or a sum of the miss's two
  // components reads the same as its length.
  const double d = 1.0 / std::sqrt(2.0);
  const Vec3 ways[] = {{1, 0, 0}, {0, 1, 0}, {-1, 0, 0}, {0, -1, 0}, {d, d, 0}, {-d, d, 0}};
  for (const Vec3& way : ways) {
    const double edge = reach * lens.fx;
    int answeredPastTheEdge = 0;
    for (const double side : {-1.0, 1.0}) {
      for (int decade = -12; decade <= 1; ++decade) {
        for (int step = 0; step < 10; ++step) {
          const double distance = std::pow(10.0, decade + step / 10.0);
          const double at = edge + side * distance;
          const Pixel pixel{lens.cx + way.x * at, lens.cy + way.y * at};
          const UnprojectedDirection back = Unproject(lens, pixel);
          // A pixel with a preimage is never refused for rounding, however near the fold, and one
          // further out than an answer may miss by is never answered. The pair also holds `edge` to
          // within about a millionth of a pixel of the real one.
          if (side < 0) {
            ASSERT_TRUE(back.valid)
                << distance << " px inside the edge toward " << way.x << "," << way.y;
          }
          if (side > 0 && distance >= 1e-6) {
            EXPECT_FALSE(back.valid)
                << distance << " px past the edge toward " << way.x << "," << way.y;
          }
          if (!back.valid) continue;
          if (side > 0) ++answeredPastTheEdge;
          const ProjectedPixel there = Project(lens, back.direction);
          ASSERT_TRUE(there.valid);
          EXPECT_LT(std::hypot(there.pixel.x - pixel.x, there.pixel.y - pixel.y), 1e-6)
              << side * distance << " px from the edge toward " << way.x << "," << way.y;
        }
      }
    }
    // Or the sweep never reached the band the tolerance decides.
    EXPECT_GT(answeredPastTheEdge, 0) << "toward " << way.x << "," << way.y;
  }
}

TEST(Unproject, EveryDirectionIsHeldToTheToleranceInItsOwnFocalLengths) {
  // The square lens above cannot tell `fx` from `fy`, and here they differ by nearly a factor of
  // two. A radial lens folds at the same normalised radius in every direction, so a step past the
  // fold by a share of the tolerance is answered below one share and refused above, all the way
  // round. Every 15 degrees and not on the axes alone, where any way of combining the two
  // components reads the same.
  Intrinsics lens = Phone();
  lens.k1 = -1.0;
  const double reach = 2.0 / (3.0 * std::sqrt(3.0));
  for (int degrees = 0; degrees < 360; degrees += 15) {
    const double t = degrees / kDegPerRad;
    for (const double share : {0.9, 1.1}) {
      const double r = reach + share * 1e-9;
      const Pixel pixel{lens.cx + lens.fx * std::cos(t) * r, lens.cy + lens.fy * std::sin(t) * r};
      EXPECT_EQ(Unproject(lens, pixel).valid, share < 1.0)
          << share << " of the tolerance past the edge at " << degrees << " degrees";
    }
  }
}

TEST(Unproject, OnATangentialLensTheLastAnswerOnEveryRayIsHeldToTheTolerance) {
  // On a radial lens every miss points along the pixel's own radius, so a check of only that part
  // of the miss would pass both tests above. Tangential terms turn it. The fold is wherever it
  // lands here, so it is bisected for along each ray from the optical centre.
  Intrinsics lens = Phone();
  lens.k1 = -1.0;
  lens.p1 = 0.3;
  lens.p2 = 0.3;
  int raysWithAnEdge = 0;
  for (int degrees = 0; degrees < 360; degrees += 15) {
    const double t = degrees / kDegPerRad;
    const double dx = std::cos(t), dy = std::sin(t);
    // As far along the ray as the frame goes.
    const double acrossToEdge = dx > 0 ? lens.width - lens.cx : lens.cx;
    const double downToEdge = dy > 0 ? lens.height - lens.cy : lens.cy;
    const double out = std::min(dx != 0.0 ? acrossToEdge / std::abs(dx) : 1e300,
                                dy != 0.0 ? downToEdge / std::abs(dy) : 1e300);
    const auto at = [&](double s) { return Pixel{lens.cx + dx * s, lens.cy + dy * s}; };
    if (Unproject(lens, at(out)).valid) continue;
    ++raysWithAnEdge;
    double answered = 0.0, refused = out;
    for (int i = 0; i < 80; ++i) {
      const double middle = 0.5 * (answered + refused);
      (Unproject(lens, at(middle)).valid ? answered : refused) = middle;
    }
    const Pixel pixel = at(answered);
    const UnprojectedDirection back = Unproject(lens, pixel);
    ASSERT_TRUE(back.valid) << degrees << " degrees";
    const ProjectedPixel there = Project(lens, back.direction);
    ASSERT_TRUE(there.valid) << degrees << " degrees";
    const double miss =
        std::hypot((there.pixel.x - pixel.x) / lens.fx, (there.pixel.y - pixel.y) / lens.fy);
    EXPECT_LE(miss, 1e-9 * (1.0 + 1e-6))
        << degrees << " degrees, at " << pixel.x << "," << pixel.y;
  }
  // Or the frame holds no fold on most rays and the loop above asserted nothing. 18 of 24 have one.
  EXPECT_GE(raysWithAnEdge, 12);
}

// How many of a frame's pixels `Unproject` refuses, at every pixel centre, because a keypoint is at
// a pixel of a real image.
long RefusedCountOfFrame(const Intrinsics& lens) {
  long refused = 0;
  for (int32_t y = 0; y < lens.height; ++y) {
    for (int32_t x = 0; x < lens.width; ++x) {
      if (!Unproject(lens, Pixel{x + 0.5, y + 0.5}).valid) ++refused;
    }
  }
  return refused;
}

double RefusedPercentOfFrame(const Intrinsics& lens) {
  const long total = static_cast<long>(lens.width) * static_cast<long>(lens.height);
  return 100.0 * static_cast<double>(RefusedCountOfFrame(lens)) / static_cast<double>(total);
}

TEST(Unproject, TheTwoLensesTheEngineCitesRefuseTheFractionsItCites) {
  // `Bearing` in `feature_registration_engine.cpp` rests on these two figures (ADR 0060). They
  // hardly depend on the size of the frame: from 80x60 to 1280x960 they span a third of the
  // tolerance here.
  Intrinsics wide = LensFromFieldOfView(78.0, 60.0, 320, 240);
  wide.k1 = -0.20;
  EXPECT_NEAR(RefusedPercentOfFrame(wide), 4.47, 0.5);

  Intrinsics ultraWide = LensFromFieldOfView(100.0, 80.0, 320, 240);
  ultraWide.k1 = -0.35;
  EXPECT_NEAR(RefusedPercentOfFrame(ultraWide), 66.76, 0.5);
}

TEST(Unproject, TheFoldReachesTheFrameBeforeItReachesAnyDatasetsLens) {
  // Every rendered dataset uses a lens that refuses no pixel of its own frame, because
  // `tools/synth_dataset.py` will not render one that does. So distortion added to a dataset does
  // not reach the engine's refused row. The first pixel centre goes at k1 = -0.2334.
  Intrinsics rendered = LensFromFieldOfView(66.0, 50.0, 320, 240);
  rendered.k1 = -0.23;
  EXPECT_EQ(RefusedPercentOfFrame(rendered), 0.0);

  // The count pins where the boundary is. It is the same under gcc and clang at five optimisation
  // settings, and in the renderer's own solver.
  Intrinsics folding = rendered;
  folding.k1 = -0.24;
  EXPECT_EQ(RefusedCountOfFrame(folding), 48);
}

// What half a pixel does to one bearing. Both axes move, so one alone, `atan(0.5 / fx)`,
// understates it. A fitted rotation absorbs most of it (ADR 0061).
TEST(Unproject, TheHalfPixelOffsetMovesABearingFurtherThanItMovesAFit) {
  const Intrinsics lens = LensFromFieldOfView(66.0, 50.0, 640, 480);

  const auto displacementDeg = [&lens](const Pixel& centre) {
    const UnprojectedDirection truth = Unproject(lens, centre);
    const UnprojectedDirection read = Unproject(lens, Pixel{centre.x - 0.5, centre.y - 0.5});
    // A refused direction is zero, and would read as a displacement of 90 degrees.
    EXPECT_TRUE(truth.valid && read.valid) << "no ray at pixel " << centre.x << ", " << centre.y;
    return std::acos(std::clamp(Dot(truth.direction, read.direction), -1.0, 1.0)) * kDegPerRad;
  };

  EXPECT_NEAR(displacementDeg(Pixel{lens.cx, lens.cy}), 0.0805, 1e-4);

  double smallest = 180.0, largest = 0.0;
  for (int32_t y = 0; y < lens.height; ++y) {
    for (int32_t x = 0; x < lens.width; ++x) {
      const double moved =
          displacementDeg(Pixel{static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5});
      smallest = std::min(smallest, moved);
      largest = std::max(largest, moved);
    }
  }
  // Largest at the centre and smallest at a corner, as a shift of the image plane is and a radial
  // distortion is not.
  EXPECT_NEAR(largest, 0.0805, 1e-4);
  EXPECT_NEAR(smallest, 0.0494, 1e-4);
  // One axis alone.
  EXPECT_NEAR(std::atan(0.5 / lens.fx) * kDegPerRad, 0.0581, 1e-4);
}

// Asserted directly, because a sweep of turns about +Y cannot see it: flipping y in `Project` and
// `Unproject` together closes the round trip and commutes with the turn. The accuracy dataset's
// ring turns about that axis.
TEST(Unproject, ImageYRunsDownAndCameraYRunsUp) {
  const Intrinsics lens = LensFromFieldOfView(66.0, 50.0, 640, 480);

  const UnprojectedDirection below = Unproject(lens, Pixel{lens.cx, lens.cy + 40.0});
  const UnprojectedDirection right = Unproject(lens, Pixel{lens.cx + 40.0, lens.cy});
  const UnprojectedDirection centre = Unproject(lens, Pixel{lens.cx, lens.cy});
  ASSERT_TRUE(below.valid && right.valid && centre.valid);

  EXPECT_LT(below.direction.y, 0.0) << "a pixel below the optical centre does not look downward";
  EXPECT_GT(right.direction.x, 0.0) << "a pixel right of the optical centre does not look right";
  EXPECT_LT(centre.direction.z, 0.0) << "the optical centre does not look along -Z";
}

// ------------------------------------------------------------------ a lens as a frame was held

// Radial distortion only, and fx and fy apart: a lens a frame turned a quarter can still be read
// through, and one on which a turn that swapped the wrong pair would show.
Intrinsics RadialPhone() {
  Intrinsics lens = Phone();
  lens.k1 = -0.28;
  lens.k2 = 0.12;
  lens.k3 = -0.02;
  return lens;
}

TEST(LensForFrame, AFrameOfTheLensesOwnShapeIsReadThroughTheLensItself) {
  const Intrinsics lens = Distorted();
  const Intrinsics held = LensForFrame(lens, lens.width, lens.height);
  EXPECT_EQ(held.fx, lens.fx);
  EXPECT_EQ(held.fy, lens.fy);
  EXPECT_EQ(held.cx, lens.cx);
  EXPECT_EQ(held.cy, lens.cy);
  EXPECT_EQ(held.p1, lens.p1);
  EXPECT_EQ(held.p2, lens.p2);
  EXPECT_EQ(held.width, lens.width);
  EXPECT_EQ(held.height, lens.height);
}

TEST(LensForFrame, ADirectionLandsWhereTheTurnedFrameHoldsThePixelItLandedOnBefore) {
  // The camera's right becomes its down, or its up, and the frame comes back the other way round.
  // Whichever way the phone turned, a direction lands on the turned frame's copy of the pixel it
  // landed on before.
  const Intrinsics lens = RadialPhone();
  const Intrinsics turned = LensForFrame(lens, lens.height, lens.width);
  ASSERT_TRUE(IsUsableLens(turned));
  const double w = lens.width, h = lens.height;
  for (const Vec3& d :
       {OffAxis(20, 0), OffAxis(-15, 1), Vec3{0.3, -0.2, -1}, Vec3{-0.4, 0.5, -1}}) {
    const ProjectedPixel before = Project(lens, d);
    ASSERT_TRUE(before.valid);
    // Turned clockwise: right is down, up is right, and the old top-left is the new top-right.
    const ProjectedPixel clockwise = Project(turned, Vec3{d.y, -d.x, d.z});
    ASSERT_TRUE(clockwise.valid);
    EXPECT_NEAR(clockwise.pixel.x, h - before.pixel.y, 1e-9);
    EXPECT_NEAR(clockwise.pixel.y, before.pixel.x, 1e-9);
    const ProjectedPixel anticlockwise = Project(turned, Vec3{-d.y, d.x, d.z});
    ASSERT_TRUE(anticlockwise.valid);
    EXPECT_NEAR(anticlockwise.pixel.x, before.pixel.y, 1e-9);
    EXPECT_NEAR(anticlockwise.pixel.y, w - before.pixel.x, 1e-9);
  }
}

TEST(LensForFrame, TurningTwiceIsTheLensItself) {
  const Intrinsics lens = RadialPhone();
  const Intrinsics back = LensForFrame(LensForFrame(lens, lens.height, lens.width), lens.width,
                                       lens.height);
  EXPECT_EQ(back.fx, lens.fx);
  EXPECT_EQ(back.fy, lens.fy);
  EXPECT_EQ(back.cx, lens.cx);
  EXPECT_EQ(back.cy, lens.cy);
  EXPECT_EQ(back.k1, lens.k1);
}

TEST(LensForFrame, AFrameOfNeitherShapeHasNoLens) {
  const Intrinsics lens = Phone();
  EXPECT_FALSE(IsUsableLens(LensForFrame(lens, 640, 480)));
  EXPECT_FALSE(IsUsableLens(LensForFrame(lens, lens.width, lens.width)));
  EXPECT_FALSE(IsUsableLens(LensForFrame(lens, 0, 0)));
  EXPECT_FALSE(IsUsableLens(LensForFrame(Intrinsics{}, 0, 0)));
}

TEST(LensForFrame, ATurnThatDependsOnWhichWayThePhoneTurnedIsRefused) {
  // The frame's shape cannot say which way it turned. A centre off the middle lands somewhere else
  // for each way, and so does tangential distortion, so such a lens has no reading for a turned
  // frame. Each term alone, so that none stands in for another.
  Intrinsics offCentre = Phone();
  offCentre.cx += 3;
  EXPECT_FALSE(IsUsableLens(LensForFrame(offCentre, offCentre.height, offCentre.width)));
  EXPECT_TRUE(IsUsableLens(LensForFrame(offCentre, offCentre.width, offCentre.height)));
  Intrinsics down = Phone();
  down.cy += 3;
  EXPECT_FALSE(IsUsableLens(LensForFrame(down, down.height, down.width)));
  for (const bool first : {true, false}) {
    Intrinsics tangential = RadialPhone();
    (first ? tangential.p1 : tangential.p2) = 0.001;
    EXPECT_FALSE(IsUsableLens(LensForFrame(tangential, tangential.height, tangential.width)))
        << (first ? "p1" : "p2");
  }
  // A rolling shutter too: the turned frame reads out along what the lens calls its columns.
  Intrinsics rolling = Phone();
  rolling.rollingShutterLineTimeNs = 10000;
  EXPECT_FALSE(IsUsableLens(LensForFrame(rolling, rolling.height, rolling.width)));
}

TEST(LensForFrame, ACentreTheArithmeticLeftAnUlpFromTheMiddleStillTurns) {
  // A centre worked out for another size of frame can land a rounding away from the middle: from
  // 1280 by 960, 1288 by 966 gives 483.00000000000006. Refusing that would refuse every turned
  // frame under it.
  Intrinsics lens = LensFromFieldOfView(66.0, 52.2, 1288, 966);
  lens.cy = std::nextafter(lens.cy, kInf);
  ASSERT_NE(lens.cy, 483.0) << "the premise: the centre is not the exact middle";
  EXPECT_TRUE(IsUsableLens(LensForFrame(lens, 966, 1288)));
  // And no further: a hundredth of a pixel off reads differently turned each way.
  lens.cy = 483.01;
  EXPECT_FALSE(IsUsableLens(LensForFrame(lens, 966, 1288)));
}

TEST(LensForFrame, AnUnusableLensHasNoFrame) {
  Intrinsics lens = Phone();
  lens.fx = kNaN;
  EXPECT_FALSE(IsUsableLens(LensForFrame(lens, lens.width, lens.height)));
}

}  // namespace
}  // namespace sphanorama
