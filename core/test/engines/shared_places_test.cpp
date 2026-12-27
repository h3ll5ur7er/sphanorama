// Where a painter looks a frame up once what the frames show of each other is evened out.
#include "engines/composition_engine/shared_places.h"

#include <gtest/gtest.h>

#include <cmath>
#include <numbers>
#include <optional>
#include <vector>

#include "utilities/camera_model.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;

Quat Turn(const Vec3& axis, double degrees) {
  return FromAxisAngle(axis, degrees / kDegPerRad);
}

// Level, so many degrees to the right of ahead, and up.
Vec3 Towards(double right, double up) {
  const double azimuth = right / kDegPerRad, elevation = up / kDegPerRad;
  return Vec3{std::cos(elevation) * std::sin(azimuth), std::sin(elevation),
              -std::cos(elevation) * std::cos(azimuth)};
}

double Length(const Vec3& v) {
  return std::sqrt(Dot(v, v)) * kDegPerRad;
}

class SharedPlacesTest : public ::testing::Test {
 protected:
  void SetUp() override { solution_.intrinsics = LensFromFieldOfView(60.0, 60.0, 600, 600); }

  void Look(double right, double up = 0.0) {
    solution_.frames.push_back(FrameId{100 + solution_.frames.size()});
    solution_.rotations.push_back(
        Normalize(Multiply(Turn(Vec3{0, 1, 0}, -right), Turn(Vec3{1, 0, 0}, up))));
  }

  Pixel In(size_t frame, const Vec3& way) const {
    const Vec3 in = Rotate(Conjugate(solution_.rotations[frame]), way);
    const ProjectedPixel at = Project(solution_.intrinsics, in);
    EXPECT_TRUE(at.valid);
    return at.pixel;
  }

  // Has frames `a` and `b` both show a thing, each so many degrees off `way`, to either side of it.
  void Share(size_t a, size_t b, double right, double up, double apart) {
    const Pixel inA = In(a, Towards(right, up + apart / 2)),
                inB = In(b, Towards(right, up - apart / 2));
    if (solution_.matched.empty() || !(solution_.matched.back().b == solution_.frames[b]) ||
        !(solution_.matched.back().a == solution_.frames[a])) {
      solution_.matched.push_back(MatchedFrames{solution_.frames[a], solution_.frames[b], {}});
    }
    solution_.matched.back().matches.push_back(
        PixelMatch{static_cast<float>(inA.x), static_cast<float>(inA.y), static_cast<float>(inB.x),
                   static_cast<float>(inB.y)});
  }

  std::vector<FrameView> Views() const {
    std::vector<FrameView> views;
    for (const Quat& rotation : solution_.rotations) {
      views.emplace_back(rotation, solution_.intrinsics);
    }
    return views;
  }

  GlobalSolution solution_;
};

TEST_F(SharedPlacesTest, FramesThatShowNothingOfEachOtherStayWhereTheyAre) {
  Look(0);
  Look(30);
  const std::vector<FrameView> views = Views();
  const SharedPlaces places{solution_, views};
  EXPECT_TRUE(places.still());
  EXPECT_EQ(Length(places.ShiftOf(0, Towards(15, 0))), 0.0);
}

// Half way between two frames that have everything two degrees apart, one comes down by one and the other
// goes up by one.
TEST_F(SharedPlacesTest, BetweenTwoFramesBothShowAThingInOnePlace) {
  Look(0);
  Look(30);
  for (double right = 5; right <= 25; right += 2.5) {
    for (double up = -20; up <= 20; up += 2.5) Share(0, 1, right, up, 2.0);
  }
  const std::vector<FrameView> views = Views();
  const SharedPlaces places{solution_, views};
  const Vec3 way = Towards(15, 3);
  const Vec3 a = places.ShiftOf(0, way), b = places.ShiftOf(1, way);
  EXPECT_NEAR(a.y * kDegPerRad, 1.0, 0.1);
  EXPECT_NEAR(b.y * kDegPerRad, -1.0, 0.1);
  EXPECT_LT(std::abs(a.x) * kDegPerRad, 0.05);
}

// In the middle of a frame nothing else says where things are, and what little another says fades in from
// nothing.
TEST_F(SharedPlacesTest, TheMiddleOfAFrameStaysAndTheShiftComesInGently) {
  Look(0);
  Look(30);
  for (double right = 3; right <= 27; right += 2) {
    for (double up = -20; up <= 20; up += 4) Share(0, 1, right, up, 3.0);
  }
  const std::vector<FrameView> views = Views();
  const SharedPlaces places{solution_, views};
  EXPECT_LT(Length(places.ShiftOf(0, Towards(-5, 0))), 0.01);
  EXPECT_LT(Length(places.ShiftOf(0, Towards(1, 0))), 0.3);
  // A shift that changes by as much as one looks aside would fold the picture over.
  for (double right = -10; right < 29; right += 0.1) {
    const Vec3 here = places.ShiftOf(0, Towards(right, 2));
    const Vec3 next = places.ShiftOf(0, Towards(right + 0.1, 2));
    EXPECT_LT(Length(Vec3{next.x - here.x, next.y - here.y, next.z - here.z}), 0.04) << right;
  }
}

// Things that lie apart differently, a table's edge and the wall behind it, are each brought together. They are
// sixteen degrees from each other here, and the one that is right already hardly moves with the other.
TEST_F(SharedPlacesTest, EachPartOfAPictureMovesByWhatIsSeenThere) {
  Look(0);
  Look(30);
  for (double right = 10; right <= 20; right += 1) {
    for (double aside = 0; aside <= 6; aside += 2) {
      Share(0, 1, right, 8 + aside, 0.0);
      Share(0, 1, right, -8 - aside, 3.0);
    }
  }
  const std::vector<FrameView> views = Views();
  const SharedPlaces places{solution_, views};
  EXPECT_LT(Length(places.ShiftOf(0, Towards(15, 8))), 0.06);
  EXPECT_NEAR(places.ShiftOf(0, Towards(15, -8)).y * kDegPerRad, 1.5 * std::cos(8 / kDegPerRad),
              0.2);
}

// Round every corner of a cell three photos overlap. Where two of them meet, both show a thing in one place,
// whether the third has matched them, or has matched nothing and so has nothing to say of it.
TEST_F(SharedPlacesTest, AThirdFrameDoesNotKeepTwoApart) {
  for (const bool matched : {false, true}) {
    solution_.frames.clear();
    solution_.rotations.clear();
    solution_.matched.clear();
    Look(0);
    Look(36);
    Look(18, 25);
    const auto everywhere = [&](size_t a, size_t b, double apart) {
      for (double right = 4; right <= 32; right += 2) {
        for (double up = -4; up <= 24; up += 2) Share(a, b, right, up, apart);
      }
    };
    everywhere(0, 1, 2.0);
    if (matched) {
      everywhere(0, 2, 3.0);
      everywhere(2, 1, -1.0);
    }
    const std::vector<FrameView> views = Views();
    const SharedPlaces places{solution_, views};
    const auto left = [&](size_t a, size_t b, double up) {
      const Vec3 way = Towards(18, up);
      return (places.ShiftOf(a, way).y - places.ShiftOf(b, way).y) * kDegPerRad;
    };
    for (const double up : {0.0, 5.0, 10.0}) {
      const double level = std::cos(up / kDegPerRad);
      EXPECT_NEAR(left(0, 1, up), 2.0 * level, 0.1) << matched << " at " << up;
      if (!matched) continue;
      EXPECT_NEAR(left(0, 2, up), 3.0 * level, 0.15) << up;
      EXPECT_NEAR(left(2, 1, up), -1.0 * level, 0.15) << up;
    }
    if (!matched) {
      EXPECT_LT(Length(places.ShiftOf(2, Towards(18, 10))), 1e-9);
    }
  }
}

// Two frames that match in one corner say little of what lies far from it. With less to hold them there the
// whole of both would go along, and the picture fold over where the next frame does not.
TEST_F(SharedPlacesTest, FarFromWhatWasMatchedAFrameStays) {
  Look(0);
  Look(30);
  for (double right = 13; right <= 17; right += 1) {
    for (double up = 12; up <= 15; up += 1) Share(0, 1, right, up, 3.0);
  }
  const std::vector<FrameView> views = Views();
  const SharedPlaces places{solution_, views};
  EXPECT_GT(Length(places.ShiftOf(0, Towards(15, 13))), 1.3);
  EXPECT_LT(Length(places.ShiftOf(0, Towards(15, -12))), 0.5);
}

// Two cupboard doors that look alike can be matched, and nothing need say that they are two. Bending one onto
// the other would tear the kitchen.
TEST_F(SharedPlacesTest, WhatLiesFarApartIsTwoThings) {
  Look(0);
  Look(30);
  for (double right = 5; right <= 25; right += 2.5) Share(0, 1, right, 0, 12.0);
  const std::vector<FrameView> views = Views();
  EXPECT_TRUE((SharedPlaces{solution_, views}).still());
  for (double right = 5; right <= 25; right += 2.5) Share(0, 1, right, 0, 3.5);
  EXPECT_FALSE((SharedPlaces{solution_, views}).still());
}

// A shift can point out of the frame just inside its edge. There it is as it was, or the picture had a hole where
// no other frame sees.
TEST_F(SharedPlacesTest, AShiftOutOfTheFrameLeavesNoHole) {
  Look(0);
  const std::vector<FrameView> views = Views();
  const Vec3 inside = Towards(29.5, 0);
  const std::optional<Pixel> unshifted = views[0].Landing(inside);
  ASSERT_TRUE(unshifted);
  const Vec3 further = Towards(31, 0);
  const Vec3 out{further.x - inside.x, 0, further.z - inside.z};
  const std::optional<Pixel> at = SharedPlaces::Landing(views[0], inside, out);
  ASSERT_TRUE(at);
  EXPECT_EQ(at->x, unshifted->x);
  const Vec3 back = Towards(28, 0);
  const std::optional<Pixel> moved =
      SharedPlaces::Landing(views[0], inside, Vec3{back.x - inside.x, 0, back.z - inside.z});
  ASSERT_TRUE(moved);
  EXPECT_LT(moved->x, unshifted->x - 5);
}

// The picture closes on itself behind, and its ends are points.
TEST_F(SharedPlacesTest, NothingJumpsWhereThePictureClosesOrAtItsPoles) {
  Look(165);
  Look(195);
  Look(180, 60);
  for (double right = 168; right <= 192; right += 3) {
    for (double up = -20; up <= 20; up += 4) Share(0, 1, right, up, 3.0);
  }
  for (double right = 165; right <= 175; right += 3) {
    for (double up = 25; up <= 28; up += 1) Share(0, 2, right, up, 3.0);
  }
  const std::vector<FrameView> views = Views();
  const SharedPlaces places{solution_, views};
  for (const double up : {0.0, 10.0, 27.0, 84.0}) {
    for (const size_t frame : {0u, 1u, 2u}) {
      const Vec3 left = places.ShiftOf(frame, Towards(179.99, up));
      const Vec3 right = places.ShiftOf(frame, Towards(180.01, up));
      EXPECT_LT(Length(Vec3{right.x - left.x, right.y - left.y, right.z - left.z}), 0.02) << up;
    }
  }
  EXPECT_GT(Length(places.ShiftOf(0, Towards(180, 10))), 1.0)
      << "the premise: something moves there";
  for (const Vec3& pole : {Vec3{0, 1, 0}, Vec3{0, -1, 0}, Vec3{0, 1 + 1e-16, 0}}) {
    EXPECT_TRUE(std::isfinite(places.ShiftOf(2, pole).x));
  }
}

// The solve drops a frame that nothing places, and a lens can fold before a pixel. Neither is a thing two
// frames show.
TEST_F(SharedPlacesTest, WhatNamesNoFrameOrNoWayIsPassedOver) {
  Look(0);
  Look(30);
  Share(0, 1, 15, 0, 2.0);
  solution_.matched.back().b = FrameId{7};
  solution_.matched.push_back(MatchedFrames{
      solution_.frames[0], solution_.frames[1], {PixelMatch{}, PixelMatch{1e30F, 0, 1e30F, 0}}});
  const std::vector<FrameView> views = Views();
  const SharedPlaces places{solution_, views};
  EXPECT_TRUE(places.still());
}

}  // namespace
}  // namespace sphanorama
