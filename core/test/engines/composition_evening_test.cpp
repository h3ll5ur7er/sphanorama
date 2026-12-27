// What a preview makes of photos that differ only in how the camera exposed them: the world they are
// photographed of is known as light, so what should come out is too.
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <span>
#include <vector>

#include "engines/composition_engine/exposures.h"
#include "engines/composition_engine/frame_view.h"
#include "engines/composition_engine/nearest_centre_composition_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/scene.h"
#include "support/whole_preview.h"
#include "utilities/camera_model.h"
#include "utilities/equirect.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr int32_t kWidth = 128;
constexpr int32_t kHeight = 96;
constexpr int32_t kPreview = 512;
constexpr int kRing = 10;

// The light from one direction, 1 what an exposure of one stores as white.
using World = std::function<double(const Vec3& way)>;

double Azimuth(const Vec3& way) {
  return std::atan2(way.x, -way.z);
}

// Changing slowly enough that nothing in it is finer than a pixel.
double Hills(const Vec3& way) {
  return 0.25 + 0.1 * std::sin(3 * Azimuth(way)) + 0.05 * std::cos(7 * Azimuth(way) + 9 * way.y);
}

class Evening : public ::testing::Test {
 protected:
  void SetUp() override { solution.intrinsics = lens; }

  struct Taken {
    std::array<double, 3> exposure{1, 1, 1};
    double lostInCorners = 0;
  };

  void Photograph(const World& world, const Quat& rotation, const Taken& taken) {
    const FrameRef frame = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8).value;
    const std::span<uint8_t> bytes = store.Pin(frame).value;
    const double corner = lens.cx * lens.cx + lens.cy * lens.cy;
    for (int32_t y = 0; y < kHeight; ++y) {
      for (int32_t x = 0; x < kWidth; ++x) {
        const double across = x + 0.5 - lens.cx, down = y + 0.5 - lens.cy;
        const Vec3 way = Normalize(Rotate(rotation, Vec3{across / lens.fx, -down / lens.fy, -1.0}));
        const double kept = 1 - taken.lostInCorners * (across * across + down * down) / corner;
        uint8_t* pixel = bytes.data() + static_cast<size_t>(y) * frame.stride + x * 4;
        for (size_t c = 0; c < 3; ++c) {
          const double light = world(way) * taken.exposure[c] * kept;
          pixel[c] = static_cast<uint8_t>(std::lround(test::LevelOf(std::min(light, 1.0))));
        }
        pixel[3] = 255;
      }
    }
    EXPECT_TRUE(store.Release(frame).ok());
    frames.push_back(frame);
    solution.frames.push_back(frame.id);
    solution.rotations.push_back(rotation);
  }

  // The horizon, each photo overlapping the next by two fifths.
  void PhotographRing(const World& world, const std::function<Taken(int)>& taken) {
    for (int i = 0; i < kRing; ++i) {
      Photograph(world, FromAzimuthElevation(360.0 / kRing * i, 0.0), taken(i));
    }
  }

  void StartAgain() {
    frames.clear();
    solution.frames.clear();
    solution.rotations.clear();
  }

  // Four bytes a pixel, row by row.
  std::vector<uint8_t> Painted() {
    const Result<FrameRef> preview = WholePreview(engine, store, solution, frames, kPreview);
    EXPECT_TRUE(preview.ok()) << preview.status.detail;
    if (!preview.ok()) return std::vector<uint8_t>(size_t{kPreview} * kPreview * 2);
    const std::span<uint8_t> bytes = store.Pin(preview.value).value;
    std::vector<uint8_t> copy(bytes.begin(), bytes.end());
    EXPECT_TRUE(store.Release(preview.value).ok() && store.Forget(preview.value).ok());
    return copy;
  }

  // How the photos are evened out.
  FrameExposures Exposures() {
    PreviewDraft draft;
    std::vector<FrameView> views;
    std::vector<const FrameGlance*> glances;
    for (const FrameRef& frame : frames) EXPECT_TRUE(engine.Glance(frame, draft).ok());
    for (size_t i = 0; i < frames.size(); ++i) {
      views.emplace_back(solution.rotations[i], lens);
      glances.push_back(&draft.glances[i]);
    }
    return EvenedOut(views, glances);
  }

  static void ForEachPixel(const std::vector<uint8_t>& painted,
                           const std::function<void(const uint8_t*, const Vec3&)>& visit) {
    const EquirectGrid grid{kPreview, kPreview / 2};
    int seen = 0;
    for (int32_t y = 0; y < kPreview / 2; ++y) {
      for (int32_t x = 0; x < kPreview; ++x) {
        const uint8_t* pixel = painted.data() + (static_cast<size_t>(y) * kPreview + x) * 4;
        if (pixel[3] == 0) continue;
        visit(pixel, grid.At(x, y));
        ++seen;
      }
    }
    EXPECT_GT(seen, 1000) << "the premise: there is a picture";
  }

  // The red of the picture along a row, at every degree from `from` to `to`, of azimuth.
  static std::vector<int> Along(const std::vector<uint8_t>& painted, double elevation, int from,
                                int to) {
    const auto row = static_cast<size_t>((90 - elevation) / 180 * (kPreview / 2));
    std::vector<int> levels;
    for (int azimuth = from; azimuth <= to; ++azimuth) {
      const auto column = static_cast<size_t>((azimuth + 180) / 360.0 * kPreview);
      levels.push_back(painted[(row * kPreview + column) * 4]);
    }
    return levels;
  }

  // The most that two pictures differ by, in levels.
  static int Differ(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    int most = 0;
    for (size_t i = 0; i < a.size(); ++i) most = std::max(most, std::abs(a[i] - b[i]));
    return most;
  }

  const Intrinsics lens = LensFromFieldOfView(60.0, 46.8, kWidth, kHeight);
  MemoryFrameStoreAccess store{1 << 26};
  NearestCentreCompositionEngine engine{store};
  GlobalSolution solution;
  std::vector<FrameRef> frames;
};

TEST_F(Evening, PhotosThatAgreeComeOutAsTheyAre) {
  PhotographRing(Hills, [](int) { return Taken{}; });
  ForEachPixel(Painted(), [](const uint8_t* pixel, const Vec3& way) {
    ASSERT_NEAR(pixel[0], test::LevelOf(Hills(way)), 1.6) << Azimuth(way) << " " << way.y;
  });
}

// Every other photo twice as bright and redder, the ones between them half as bright and bluer.
TEST_F(Evening, WhatTheCameraDidToEachPhotoCancels) {
  PhotographRing(Hills, [](int i) {
    return i % 2 == 0 ? Taken{{2.2, 2.0, 1.8}} : Taken{{1 / 2.2, 1 / 2.0, 1 / 1.8}};
  });
  ForEachPixel(Painted(), [](const uint8_t* pixel, const Vec3& way) {
    for (int c = 0; c < 3; ++c) {
      ASSERT_NEAR(pixel[c], test::LevelOf(Hills(way)), 4) << Azimuth(way) << " " << way.y;
    }
  });
}

TEST_F(Evening, WhatTheLensLosesInTheCornersComesBack) {
  const auto plain = [](const Vec3&) { return 0.3; };
  PhotographRing(plain, [](int) { return Taken{{1, 1, 1}, 0.4}; });
  // In a photo its corner is 38 levels darker than its middle.
  int least = 255, most = 0;
  ForEachPixel(Painted(), [&](const uint8_t* pixel, const Vec3&) {
    least = std::min<int>(least, pixel[0]);
    most = std::max<int>(most, pixel[0]);
  });
  EXPECT_LT(most - least, 8);
}

TEST_F(Evening, TheOrderOfThePhotosDoesNotMatter) {
  const auto taken = [](int i) { return Taken{{1 + 0.1 * i, 1.0, 1.5 - 0.1 * i}, 0.2}; };
  PhotographRing(Hills, taken);
  const std::vector<uint8_t> forwards = Painted();
  std::ranges::reverse(frames);
  std::ranges::reverse(solution.frames);
  std::ranges::reverse(solution.rotations);
  EXPECT_LE(Differ(forwards, Painted()), 2);
}

// With nothing to compare them by, whatever they differ in may be how the world is.
TEST_F(Evening, PhotosThatOverlapNothingKeepTheirExposures) {
  const auto plain = [](const Vec3&) { return 0.25; };
  Photograph(plain, Quat{}, Taken{{2, 2, 2}});
  Photograph(plain, FromAzimuthElevation(180.0, 0.0), Taken{{0.5, 0.5, 0.5}});
  ForEachPixel(Painted(), [](const uint8_t* pixel, const Vec3& way) {
    ASSERT_EQ(pixel[0], std::lround(test::LevelOf(way.z < 0 ? 0.5 : 0.125))) << Azimuth(way);
  });
}

// Its photo is darkened to match the one beside it, and grey is not what a window looks like.
TEST_F(Evening, AWindowThatWasBurntOutStaysWhite) {
  const auto window = [](const Vec3& way) {
    return std::abs(Azimuth(way) + 0.35) < 0.12 && std::abs(way.y) < 0.15;
  };
  const auto wall = [&](const Vec3& way) { return window(way) ? 5.0 : 0.15; };
  Photograph(wall, FromAzimuthElevation(18.0, 0.0), Taken{{3, 3, 3}});
  Photograph(wall, FromAzimuthElevation(-18.0, 0.0), Taken{{0.75, 0.75, 0.75}});
  const double darkened = test::LevelOf(0.15 * 3) - 25;
  ForEachPixel(Painted(), [&](const uint8_t* pixel, const Vec3& way) {
    const bool within = std::abs(Azimuth(way) + 0.35) < 0.08 && std::abs(way.y) < 0.11;
    const bool beside = std::abs(Azimuth(way) + 0.35) > 0.16 || std::abs(way.y) > 0.19;
    if (within) {
      ASSERT_GE(pixel[0], 250) << Azimuth(way) << " " << way.y;
    }
    if (beside) {
      ASSERT_LT(pixel[0], darkened) << Azimuth(way) << " " << way.y;
    }
  });
}

// A phone brightens each photo here and there as it sees fit, which no exposure undoes. One photo is
// brighter towards its top here and the other towards its bottom. What is left fades over all of the
// overlap, and is not a step.
TEST_F(Evening, WhatNoExposureExplainsFades) {
  const auto light = [](double up) { return 0.25 * std::exp(up); };
  Photograph([&](const Vec3& way) { return light(way.y / 2); }, FromAzimuthElevation(18.0, 0.0),
             Taken{});
  Photograph([&](const Vec3& way) { return light(-way.y / 2); }, FromAzimuthElevation(-18.0, 0.0),
             Taken{});
  const std::vector<uint8_t> painted = Painted();
  // Along a row over the horizon, across the border straight ahead.
  constexpr int32_t kRow = kPreview / 4 - 20;
  const EquirectGrid grid{kPreview, kPreview / 2};
  const double up = grid.At(0, kRow).y;
  const double hard = test::LevelOf(light(up / 2)) - test::LevelOf(light(-up / 2));
  ASSERT_GT(hard, 12) << "the premise: the photos differ that much where they meet";
  int steepest = 0;
  for (int32_t x = kPreview / 2 - 20; x < kPreview / 2 + 20; ++x) {
    const uint8_t* pixel = painted.data() + (size_t{kRow} * kPreview + static_cast<size_t>(x)) * 4;
    steepest = std::max(steepest, std::abs(pixel[4 * 4] - pixel[0]));
  }
  EXPECT_LT(steepest, hard / 3);
}

// Nor in the dark, where what a phone lifts out of the shadows is many times the light and few levels.
TEST_F(Evening, WhatIsDarkFadesTooHoweverManyTimesTheLight) {
  for (const auto& [one, other] :
       {std::pair{10.0, 20.0}, std::pair{15.0, 28.0}, std::pair{25.0, 40.0}}) {
    StartAgain();
    // Both show the wall below alike, and so their gains are right.
    const auto lifted = [](double level) {
      return [level](const Vec3& way) { return way.y > 0 ? test::LightOf(level) : 0.3; };
    };
    Photograph(lifted(one), FromAzimuthElevation(18.0, 0.0), Taken{});
    Photograph(lifted(other), FromAzimuthElevation(-18.0, 0.0), Taken{});
    // Two degrees of azimuth are what the detail changes over within at this width.
    const std::vector<int> along = Along(Painted(), 12, -14, 14);
    int steepest = 0;
    for (size_t i = 2; i < along.size(); ++i) {
      steepest = std::max(steepest, std::abs(along[i] - along[i - 2]));
    }
    EXPECT_LE(steepest, (other - one) / 2) << one << " beside " << other;
  }
}

// Room is made for the view out of a window behind the camera, and everything near white bends. The light
// that a lamp throws on a wall runs into white by itself, and still does.
TEST_F(Evening, ALampsGlowHasNoRim) {
  const auto room = [](const Vec3& way) {
    const double off = std::acos(std::clamp(-way.z, -1.0, 1.0)) * 180 / std::numbers::pi;
    const bool window = off > 150 && std::abs(way.y) < 0.3;
    return window ? 3.2 : 0.2 + 1.2 * std::exp(-off * off / (2 * 20 * 20));
  };
  PhotographRing(room, [](int i) { return i == kRing / 2 ? Taken{{0.28, 0.28, 0.28}} : Taken{}; });
  ASSERT_GT(Exposures().brightest, 0.5) << "the premise: the window is brighter than white";
  const std::vector<int> along = Along(Painted(), 0, -30, 30);
  EXPECT_GE(along[30], 250) << "the lamp";
  int steepest = 0;
  for (size_t i = 1; i < along.size(); ++i) {
    steepest = std::max(steepest, std::abs(along[i] - along[i - 1]));
  }
  EXPECT_LE(steepest, 13);
}

// Nothing here is brighter than white, so nothing has to make room. One photo was balanced for something
// red, and holds less blue than there was, which is no more light than the others hold.
TEST_F(Evening, APhotoWithATintLeavesTheWhitesOfTheOthers) {
  const auto wall = [](const Vec3&) { return 0.8; };
  for (const double blue : {0.7, 0.5, 0.35}) {
    StartAgain();
    PhotographRing(wall, [&](int i) { return i == 0 ? Taken{{1.1, 1, blue}} : Taken{}; });
    for (const int level : Along(Painted(), 0, 60, 170)) {
      ASSERT_NEAR(level, test::LevelOf(0.8), 1.5) << blue;
    }
  }
}

// A lamp is past white in every photo, and nothing is won by making room for its edge. The phone exposes the
// photos that look at it darker.
TEST_F(Evening, ALampLeavesTheWhitesAsTheyAre) {
  for (const double degrees : {2.0, 4.0, 6.0}) {
    for (const double exposure : {0.5, 0.25}) {
      StartAgain();
      const auto room = [&](const Vec3& way) {
        // In the middle between two photos.
        const Vec3 at = Direction(FromAzimuthElevation(18, 0));
        const double off = std::acos(std::clamp(Dot(way, at), -1.0, 1.0)) * 180 / std::numbers::pi;
        const double lamp = std::clamp((degrees / 2 - off) / 0.6 + 0.5, 0.0, 1.0);
        return 0.8 + (6 - 0.8) * lamp;
      };
      PhotographRing(room, [&](int i) {
        const bool looksAtIt = i < 2;
        const double e = looksAtIt ? exposure : 1.0;
        return Taken{{e, e, e}};
      });
      for (const int level : Along(Painted(), 0, 80, 170)) {
        ASSERT_NEAR(level, test::LevelOf(0.8), 1.5) << degrees << " degrees, by " << exposure;
      }
    }
  }
}

// One side of a room has 25 times the light of the other, and the phone exposed every photo to a middling
// grey. One exposure for all of them gives levels from 58 to 236.
TEST_F(Evening, BothSidesOfARoomStayVisible) {
  const auto room = [](const Vec3& way) { return 0.2 * std::exp(1.6 * -way.z); };
  PhotographRing(room, [&](int i) {
    const double exposure = 0.2 / room(Direction(FromAzimuthElevation(360.0 / kRing * i, 0.0)));
    return Taken{{exposure, exposure, exposure}};
  });
  const std::vector<uint8_t> painted = Painted();
  const uint8_t* horizon = painted.data() + size_t{kPreview} / 4 * kPreview * 4;
  const int behind = horizon[0], ahead = horizon[kPreview / 2 * 4];
  EXPECT_GT(behind, 80);
  EXPECT_LT(ahead, 200);
  EXPECT_GT(ahead - behind, 20) << "and it still shows on which side the window is";
  for (int32_t x = 0; x + 4 < kPreview; ++x) {
    ASSERT_LT(std::abs(horizon[(x + 4) * 4] - horizon[x * 4]), 6) << "a step at " << x;
  }
}

// Somebody stood there while one photo was taken. In that photo they are, and the wall beside them in the
// next one is the wall's own light: theirs is not mixed into it.
TEST_F(Evening, WhatOnlyOnePhotoSawIsNotSpreadOverTheOthers) {
  const auto wall = [](const Vec3&) { return 0.5; };
  // Wholly in the part of the picture that is the next photo's, and past where the two change over.
  const auto person = [&](const Vec3& way) {
    return std::abs(Azimuth(way) - 0.44) < 0.05 && way.y < 0.2 ? 0.015 : wall(way);
  };
  for (int i = 0; i < kRing; ++i) {
    Photograph(i == 0 ? World(person) : World(wall), FromAzimuthElevation(-36.0 * i, 0.0), Taken{});
  }
  ForEachPixel(Painted(), [&](const uint8_t* pixel, const Vec3& way) {
    ASSERT_NEAR(pixel[0], test::LevelOf(0.5), 9) << Azimuth(way) << " " << way.y;
  });
}

// A finger over the lens. Of a photo that is nearly black, and of one that is black, the others learn
// nothing, and they stay as they were.
TEST_F(Evening, ABlackPhotoLeavesTheOthersAlone) {
  const auto wall = [](const Vec3&) { return 0.3; };
  for (const double exposure : {0.0, 0.003, 0.01, 0.05}) {
    StartAgain();
    PhotographRing(wall,
                   [&](int i) { return i == 0 ? Taken{{exposure, exposure, exposure}} : Taken{}; });
    const std::vector<uint8_t> painted = Painted();
    for (const int from : {-60, 24}) {
      for (const int level : Along(painted, 0, from, from + 36)) {
        ASSERT_NEAR(level, test::LevelOf(0.3), 3) << "one of " << exposure << " beside it";
      }
    }
  }
}

// Not burnt out, and so not white: it has to be darkened with the rest of its photo, or it keeps a border
// to the one beside it.
TEST_F(Evening, AWallThatIsNearlyWhiteHasNoBorder) {
  for (const double level : {225.0, 235.0, 242.0, 248.0}) {
    StartAgain();
    const auto wall = [&](const Vec3&) { return test::LightOf(level); };
    Photograph(wall, FromAzimuthElevation(18.0, 0.0), Taken{});
    Photograph(wall, FromAzimuthElevation(-18.0, 0.0), Taken{{0.25, 0.25, 0.25}});
    const std::vector<int> across = Along(Painted(), 0, -40, 40);
    const auto [least, most] = std::ranges::minmax(across);
    EXPECT_LE(most - least, 3) << level;
  }
}

// The upper half of the wall is past white in one photo, which then has less light there than there was.
// The gains are what the lower half says, and the upper one is as the other photo shows it.
TEST_F(Evening, AWallBurntOutInOnePhotoIsWhatTheOtherShows) {
  const auto wall = [](const Vec3& way) { return way.y > 0.05 ? 1.6 : 0.3; };
  Photograph(wall, FromAzimuthElevation(18.0, 0.0), Taken{});
  Photograph(wall, FromAzimuthElevation(-18.0, 0.0), Taken{{0.25, 0.25, 0.25}});
  const std::vector<double> gains = Exposures().gains;
  EXPECT_NEAR(gains[3] - gains[0], std::log(4), 0.06);
  // Both see from 12 degrees to one side to 12 to the other.
  const std::vector<int> across = Along(Painted(), 12, -6, 6);
  const auto [least, most] = std::ranges::minmax(across);
  EXPECT_LE(most - least, 6);
}

// Most of what two photos share is nearly black in one of them, and says that it is less far apart than
// it is. The rest is right.
TEST_F(Evening, WhatIsNearlyBlackSaysNothingOfTheExposure) {
  const auto room = [](const Vec3& way) { return way.y > 0.15 ? 0.4 : 0.006; };
  Photograph(room, FromAzimuthElevation(18.0, 0.0), Taken{});
  Photograph(room, FromAzimuthElevation(-18.0, 0.0), Taken{{0.2, 0.2, 0.2}});
  const std::vector<double> gains = Exposures().gains;
  EXPECT_NEAR(gains[3] - gains[0], std::log(5), 0.08);
}

// Red, brown and orange things have next to no blue.
TEST_F(Evening, AWallWithoutBlueIsEvenedOutToo) {
  const auto wall = [](const Vec3&) { return 0.4; };
  PhotographRing(wall, [](int i) {
    const double exposure = i % 2 == 0 ? 1 : 0.25;
    return Taken{{exposure, exposure * 0.2, 0}};
  });
  const std::vector<int> horizon = Along(Painted(), 0, -170, 170);
  const auto [least, most] = std::ranges::minmax(horizon);
  EXPECT_LE(most - least, 4);
  // And their photos are not tinted for it, whatever else there is in them.
  const std::vector<double> gains = Exposures().gains;
  EXPECT_NEAR(gains[3 + 2], gains[3 + 0], 0.1) << "blue and red of a photo brought up by half";
}

// A window fills what two photos share, and is burnt out in one but for its frame. What little that leaves
// to compare is no reason to change either.
TEST_F(Evening, AnOverlapThatSaysNextToNothingMovesNothing) {
  const auto window = [](const Vec3& way) {
    return std::fmod(Azimuth(way) + 7, 0.05) < 0.0125 ? 0.1 : 3.0;
  };
  Photograph(window, FromAzimuthElevation(18.0, 0.0), Taken{});
  Photograph(window, FromAzimuthElevation(-18.0, 0.0), Taken{{0.05, 0.05, 0.05}});
  const std::vector<double> gains = Exposures().gains;
  EXPECT_LT(std::abs(gains[3] - gains[0]), 0.7);
}

// Two photos of near things, each of which moved outwards as the phone swung. It looks as if the lens lost
// light, or gained it, and two photos cannot tell.
TEST_F(Evening, TwoPhotosDoNotSayWhatTheLensLoses) {
  for (const double thing : {0.02, 0.9}) {
    StartAgain();
    const auto swung = [&](double by) {
      return [=](const Vec3& way) {
        return std::abs(Azimuth(way) - by) < 0.1 && std::abs(way.y) < 0.3 ? thing : 0.3;
      };
    };
    Photograph(swung(-0.08), FromAzimuthElevation(18.0, 0.0), Taken{});
    Photograph(swung(0.08), FromAzimuthElevation(-18.0, 0.0), Taken{});
    EXPECT_NEAR(Exposures().falloff, 0, 0.15) << thing;
  }
}

// It was taken where the light is, and is placed where it is dark, as one that was matched with the wrong
// photo is. The others agree with each other, and must not bend to it.
TEST_F(Evening, APhotoPlacedWrongDoesNotSpoilTheOthers) {
  const auto window = [](const Vec3& way) { return 0.03 + 0.6 * std::pow((1 - way.z) / 2, 4); };
  PhotographRing(window, [](int i) { return i % 2 == 0 ? Taken{{1.5, 1.5, 1.5}} : Taken{}; });
  const std::vector<double> right = Exposures().gains;
  solution.rotations[1] = FromAzimuthElevation(144.0, 0.0);
  const std::vector<double> misled = Exposures().gains;
  double most = 0;
  for (size_t a = 0; a < frames.size(); ++a) {
    for (size_t b = 0; b < frames.size(); ++b) {
      if (a == 1 || b == 1) continue;
      most =
          std::max(most, std::abs((misled[a * 3] - misled[b * 3]) - (right[a * 3] - right[b * 3])));
    }
  }
  EXPECT_LT(most, 0.2);
}

// Down to the two pixels that `PaintPreview` promises. The corners of the mesh are then so far apart that
// some look sideways out of a photo, and land at no distance that is a number.
TEST_F(Evening, APreviewOfAnyWidthShowsTheWall) {
  const auto wall = [](const Vec3&) { return 0.3; };
  solution.intrinsics = LensFromFieldOfView(51.9455, 66.0, kWidth, kHeight);
  for (int i = 0; i < 5; ++i) {
    Photograph(wall, FromAzimuthElevation(36.0 * i, 0.0), Taken{{1, 1, 1}, 0.4});
  }
  for (int32_t width = 2; width <= 40; width += 2) {
    const Result<FrameRef> preview = WholePreview(engine, store, solution, frames, width);
    ASSERT_TRUE(preview.ok()) << preview.status.detail;
    const std::span<uint8_t> bytes = store.Pin(preview.value).value;
    for (size_t at = 0; at < bytes.size(); at += 4) {
      if (bytes[at + 3] == 0) continue;
      EXPECT_GT(bytes[at], 90) << width << " wide";
      EXPECT_LT(bytes[at], 200) << width << " wide";
    }
    EXPECT_TRUE(store.Release(preview.value).ok() && store.Forget(preview.value).ok());
  }
}

// Whatever way the photos look and however few of them there are, the picture is where one of them is
// and nowhere else.
TEST_F(Evening, ThePictureCoversWhatThePhotosSee) {
  std::mt19937 draws(1);
  const auto uniform = [&] { return static_cast<double>(draws()) / 4294967296.0; };
  for (int sphere = 0; sphere < 40; ++sphere) {
    StartAgain();
    const double across = 15 + 60 * uniform();
    solution.intrinsics = LensFromFieldOfView(across, across * 1.2, 24, 32);
    const auto photos = static_cast<int>(1 + 20 * uniform());
    for (int i = 0; i < photos; ++i) {
      const Result<FrameRef> frame = store.Allocate(24, 32, PixelFormat::RGBA8);
      ASSERT_TRUE(frame.ok());
      frames.push_back(frame.value);
      solution.frames.push_back(frame.value.id);
      const double w = uniform() - 0.5, x = uniform() - 0.5, y = uniform() - 0.5;
      solution.rotations.push_back(Normalize(Quat{w, x, y, uniform() - 0.5}));
    }
    const int32_t width = 2 * static_cast<int32_t>(32 + 100 * uniform());
    const Result<FrameRef> preview = WholePreview(engine, store, solution, frames, width);
    ASSERT_TRUE(preview.ok()) << preview.status.detail;
    const std::span<uint8_t> bytes = store.Pin(preview.value).value;
    const EquirectGrid grid{width, width / 2};
    int wrong = 0;
    for (int32_t y = 0; y < width / 2; ++y) {
      for (int32_t x = 0; x < width; ++x) {
        const bool seen = std::ranges::any_of(solution.rotations, [&](const Quat& rotation) {
          const ProjectedPixel at =
              Project(solution.intrinsics, Rotate(Conjugate(rotation), grid.At(x, y)));
          return at.valid && at.pixel.x >= 0 && at.pixel.x <= 24 && at.pixel.y >= 0 &&
                 at.pixel.y <= 32;
        });
        wrong += seen != (bytes[(static_cast<size_t>(y) * width + x) * 4 + 3] == 255) ? 1 : 0;
      }
    }
    EXPECT_EQ(wrong, 0) << "sphere " << sphere << ", " << photos << " photos, " << width << " wide";
    EXPECT_TRUE(store.Release(preview.value).ok() && store.Forget(preview.value).ok());
    for (const FrameRef& frame : frames) EXPECT_TRUE(store.Forget(frame).ok());
  }
}

}  // namespace
}  // namespace sphanorama
