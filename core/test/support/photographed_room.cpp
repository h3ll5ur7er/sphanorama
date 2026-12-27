#include "support/photographed_room.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <random>
#include <span>

#include "engines/coverage_planner_engine/rings_coverage_planner_engine.h"
#include "utilities/camera_model.h"
#include "utilities/quaternion.h"

namespace sphanorama::test {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;
constexpr double kAcrossDeg = 51.9455;
constexpr double kUpDeg = 66.0;

Vec3 LookingAt(double column, double row, int32_t width) {
  const double longitude = (column / width - 0.5) * 2 * std::numbers::pi;
  const double latitude = (0.5 - row / (width / 2)) * std::numbers::pi;
  return {std::cos(latitude) * std::sin(longitude), std::sin(latitude),
          -std::cos(latitude) * std::cos(longitude)};
}

// One photo as it is placed. A pinhole worked out here, so that a mistake in the core's cannot cancel
// itself (ADR 0050).
class Placed {
 public:
  Placed(std::span<const uint8_t> bytes, const FrameRef& frame, const Quat& rotation,
         const Intrinsics& lens)
      : bytes_(bytes),
        frame_(frame),
        lens_(lens),
        right_(Rotate(rotation, Vec3{1, 0, 0})),
        up_(Rotate(rotation, Vec3{0, 1, 0})),
        ahead_(Rotate(rotation, Vec3{0, 0, -1})) {}

  double Facing(const Vec3& way) const { return Dot(ahead_, way); }

  // The photo's pixel there, red, green and blue, or nothing where it does not look.
  const uint8_t* At(const Vec3& way) const {
    const double facing = Facing(way);
    if (facing <= 0) return nullptr;
    const double across = lens_.cx + lens_.fx * Dot(right_, way) / facing;
    const double down = lens_.cy - lens_.fy * Dot(up_, way) / facing;
    if (across < 0 || across >= lens_.width || down < 0 || down >= lens_.height) return nullptr;
    return bytes_.data() + static_cast<size_t>(down) * frame_.stride +
           static_cast<size_t>(across) * 4;
  }

 private:
  std::span<const uint8_t> bytes_;
  FrameRef frame_;
  Intrinsics lens_;
  Vec3 right_, up_, ahead_;
};

// The photo that looks at each pixel most squarely, counted from one, and 0 where none does: where
// one has to end and the next begin, however the picture was painted.
std::vector<size_t> SquarestOf(const std::vector<Placed>& photos, int32_t width) {
  std::vector<size_t> owners;
  owners.reserve(static_cast<size_t>(width) * (width / 2));
  for (int32_t y = 0; y < width / 2; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      const Vec3 way = LookingAt(x + 0.5, y + 0.5, width);
      double squarest = 0;
      size_t owner = 0;
      for (size_t i = 0; i < photos.size(); ++i) {
        const double facing = photos[i].Facing(way);
        if (facing <= squarest || photos[i].At(way) == nullptr) continue;
        squarest = facing;
        owner = i + 1;
      }
      owners.push_back(owner);
    }
  }
  return owners;
}

// Light as a logarithm, with something added so that black is not infinitely far from nearly black.
double Stops(double level) {
  return std::log(LightOf(level) + 0.01);
}

// What is on either side of a border: the four pixels from the fourth on, beyond the few that detail
// may take to change over in.
constexpr int32_t kFrom = 4, kTo = 7;

// How many levels a pixel may be from what a photo shows there and still be of that photo.
constexpr int kStrange = 15;
// White, and what is safely not.
constexpr int kWhite = 250, kHeld = 230;

double Middle(std::vector<double> values) {
  if (values.empty()) return 0;
  const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
  std::nth_element(values.begin(), middle, values.end());
  return *middle;
}

}  // namespace

PhotographedRoom PhotographSphere(IFrameStoreAccess& store, const Scene& scene, int32_t longEdge,
                                  const Handheld& how) {
  CapturePlanSpec spec;
  spec.horizontalFovDeg = kAcrossDeg;
  spec.verticalFovDeg = kUpDeg;
  const Result<CapturePlan> plan = RingsCoveragePlannerEngine{}.Plan(spec);
  EXPECT_TRUE(plan.ok()) << plan.status.detail;
  PhotographedRoom room;
  room.solution.intrinsics = LensFromFieldOfView(kAcrossDeg, kUpDeg, longEdge * 3 / 4, longEdge);
  std::mt19937 draws(5);
  const auto uniform = [&] { return static_cast<double>(draws()) / 4294967296.0; };
  const auto turn = [&](double most) {
    const double around = uniform() * 2 * std::numbers::pi;
    return FromAxisAngle(Vec3{std::cos(around), std::sin(around), 0},
                         most * std::sqrt(uniform()) / kDegPerRad);
  };
  for (const CoverageNode& node : plan.value.nodes) {
    // Aimed anywhere in the cell's cone and rolled a few degrees, as a hand holds it.
    const Quat aimed = Multiply(node.targetOrientation, turn(spec.acceptanceConeDeg));
    const double roll = (uniform() - 0.5) * 6 / kDegPerRad;
    Shot shot;
    shot.orientation = Normalize(Multiply(aimed, FromAxisAngle(Vec3{0, 0, 1}, roll)));
    const Vec3 out = Direction(shot.orientation);
    shot.position = {out.x * how.armMetres, out.y * how.armMetres, out.z * how.armMetres};
    shot.seed = static_cast<uint32_t>(room.frames.size() + 1);
    if (how.automatic) {
      const auto tint = [&] { return std::exp((uniform() - 0.5) * 0.3); };
      const double red = tint();
      shot.camera = {.on = true,
                     .gain = {red, 1, tint()},
                     .lostInCorners = 0.35,
                     .liftsShadows = 0.3,
                     .contrast = 0.6 * uniform()};
      if (how.shadowsAtWill) shot.camera.liftsShadows = uniform();
    }
    // Of the level, which is a fifth of the light.
    if (static_cast<int32_t>(room.frames.size()) == how.darkPhoto) shot.exposure = 0.48;
    const Result<FrameRef> frame = Photograph(store, scene, room.solution.intrinsics, shot);
    EXPECT_TRUE(frame.ok()) << frame.status.detail;
    room.frames.push_back(frame.value);
    room.solution.frames.push_back(frame.value.id);
    room.solution.rotations.push_back(
        Normalize(Multiply(shot.orientation, turn(how.misplacedDeg))));
  }
  return room;
}

std::vector<double> TrueLight(const Scene& scene, int32_t width) {
  constexpr int kFiner = 3;
  std::vector<double> light;
  light.reserve(static_cast<size_t>(width) * (width / 2));
  for (int32_t y = 0; y < width / 2; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      double sum = 0;
      for (int j = 0; j < kFiner; ++j) {
        for (int i = 0; i < kFiner; ++i) {
          const Vec3 way = LookingAt(x + (i + 0.5) / kFiner, y + (j + 0.5) / kFiner, width);
          sum += LightOf(scene(Vec3{}, way));
        }
      }
      light.push_back(sum / (kFiner * kFiner));
    }
  }
  return light;
}

Flaws Judge(IFrameStoreAccess& store, const FrameRef& picture, const PhotographedRoom& room,
            const std::vector<double>& light) {
  Flaws flaws;
  const int32_t width = picture.width;
  const int32_t height = picture.height;
  const size_t size = static_cast<size_t>(width) * height;
  EXPECT_EQ(light.size(), size);
  const Result<std::span<uint8_t>> pinned = store.Pin(picture);
  EXPECT_TRUE(pinned.ok()) << pinned.status.detail;
  if (!pinned.ok() || light.size() != size) return flaws;
  std::vector<Placed> photos;
  for (size_t i = 0; i < room.frames.size(); ++i) {
    photos.emplace_back(store.Pin(room.frames[i]).value, room.frames[i], room.solution.rotations[i],
                        room.solution.intrinsics);
  }
  const auto painted = [&](size_t at) {
    return pinned.value.data() + at / width * picture.stride + at % width * 4;
  };

  // The picture and the room at the exposure that fits it, the colours together.
  std::vector<double> drawn(size), wanted(size);
  size_t covered = 0;
  for (size_t at = 0; at < size; ++at) covered += painted(at)[3] == 255 ? 1 : 0;
  flaws.seen = static_cast<double>(covered) / static_cast<double>(size);
  for (int c = 0; c < 3; ++c) {
    std::vector<double> exposures;
    for (size_t at = 0; at < size; at += 7) {
      const int level = painted(at)[c];
      if (level > 20 && level < 235) exposures.push_back(LightOf(level) / light[at]);
    }
    const double exposure = Middle(std::move(exposures));
    for (size_t at = 0; at < size; ++at) {
      drawn[at] += painted(at)[c] / 3.0;
      wanted[at] += LevelOf(std::min(light[at] * exposure, 1.0)) / 3;
    }
  }

  const std::vector<size_t> owners = SquarestOf(photos, width);
  std::vector<double> steps;
  double gradientDrawn = 0, gradientWanted = 0;
  const auto cross = [&](int32_t x, int32_t y, int32_t dx, int32_t dy) {
    const auto at = [&](int32_t k) {
      return static_cast<size_t>(y + k * dy) * width + (x + k * dx + width) % width;
    };
    const size_t here = owners[at(0)], there = owners[at(1)];
    if (here == there || here == 0 || there == 0) return;
    for (int32_t k = -3; k < 4; ++k) {
      gradientDrawn += std::abs(drawn[at(k + 1)] - drawn[at(k)]);
      gradientWanted += std::abs(wanted[at(k + 1)] - wanted[at(k)]);
    }
    // In the picture, in the photo on this side, and in the one on the other.
    std::array<std::array<double, 3>, 3> changes{};
    for (int32_t k = kFrom; k <= kTo; ++k) {
      for (const int32_t place : {-k, 1 + k}) {
        const Vec3 way =
            LookingAt((x + place * dx + width) % width + 0.5, y + place * dy + 0.5, width);
        const uint8_t* shown[] = {painted(at(place)), photos[here - 1].At(way),
                                  photos[there - 1].At(way)};
        if (shown[1] == nullptr || shown[2] == nullptr) return;
        const double sign = (place > 0 ? 1.0 : -1.0) / (kTo - kFrom + 1);
        for (size_t c = 0; c < 3; ++c) {
          for (size_t i = 0; i < 3; ++i) changes[i][c] += sign * Stops(shown[i][c]);
        }
      }
    }
    double step = 0;
    for (size_t c = 0; c < 3; ++c) {
      const auto [least, most] = std::minmax(changes[1][c], changes[2][c]);
      step += std::max({least - changes[0][c], changes[0][c] - most, 0.0}) / 3;
    }
    steps.push_back(step);
  };
  // Not near the poles, where a row is all one spot.
  for (int32_t y = height / 8; y < height - height / 8; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      cross(x, y, 1, 0);
      cross(x, y, 0, 1);
    }
  }
  EXPECT_GT(steps.size(), 100u) << "the premise: there are borders";
  std::sort(steps.begin(), steps.end());
  for (const double step : steps) flaws.step += step / static_cast<double>(steps.size());
  if (!steps.empty()) flaws.worstStep = steps[steps.size() * 19 / 20];
  flaws.detail = gradientDrawn / gradientWanted;

  for (int32_t y = 0; y < height; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      const uint8_t* level = painted(static_cast<size_t>(y) * width + x);
      const auto shows = [&](const Placed& photo) {
        int least = 255, most = 0;
        for (const double down : {-1.0, 0.0, 1.0}) {
          for (const double across : {-1.0, 0.0, 1.0}) {
            const uint8_t* pixel = photo.At(LookingAt(x + 0.5 + across, y + 0.5 + down, width));
            if (pixel == nullptr) continue;
            least = std::min<int>(least, pixel[1]);
            most = std::max<int>(most, pixel[1]);
          }
        }
        return least - kStrange <= level[1] && level[1] <= most + kStrange;
      };
      if (std::ranges::none_of(photos, shows)) flaws.strange += 1 / static_cast<double>(size);

      const Vec3 way = LookingAt(x + 0.5, y + 0.5, width);
      const auto holds = [&](const Placed& photo) {
        const uint8_t* pixel = photo.At(way);
        return pixel != nullptr && std::max({pixel[0], pixel[1], pixel[2]}) < kHeld;
      };
      if (std::min({level[0], level[1], level[2]}) >= kWhite &&
          std::ranges::any_of(photos, holds)) {
        flaws.lost += 1 / static_cast<double>(size);
      }
    }
  }

  // Blocks of eight, which leave no detail and all of a photo's own brightness.
  constexpr int32_t kBlock = 8;
  for (int32_t top = 0; top < height; top += kBlock) {
    for (int32_t left = 0; left < width; left += kBlock) {
      double sum = 0;
      for (int32_t y = top; y < top + kBlock; ++y) {
        for (int32_t x = left; x < left + kBlock; ++x) {
          const size_t at = static_cast<size_t>(y) * width + x;
          sum += drawn[at] - wanted[at];
        }
      }
      flaws.uneven += std::abs(sum) / static_cast<double>(size);
    }
  }
  EXPECT_TRUE(store.Release(picture).ok());
  for (const FrameRef& frame : room.frames) EXPECT_TRUE(store.Release(frame).ok());
  return flaws;
}

}  // namespace sphanorama::test
