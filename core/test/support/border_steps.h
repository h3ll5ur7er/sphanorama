#pragma once
#include <algorithm>
#include <cmath>
#include <functional>
#include <numbers>
#include <random>
#include <vector>

#include "sphanorama/types.h"
#include "utilities/quaternion.h"

namespace sphanorama::test {

// What a person sees of a wrong solve: how far the room jumps where one photo of the picture meets the
// next. Not how far each photo is from the truth. A phone on an arm takes its photos from different
// places, and then the true directions put the room's walls degrees apart, and other ones do not.

// How the photos of a capture were taken, and where the solve put them, frame by frame.
struct Placing {
  std::vector<Quat> truth;
  std::vector<Quat> solved;
  double focalScale = 1.0;
  double armMetres = 0.0;
  Vec3 room;  // the size of the box it was taken in, about its centre
  // What whoever paints the picture adds to a way before looking it up in a photo, if anything.
  std::function<Vec3(size_t photo, const Vec3& way)> shifted;
};

struct BorderSteps {
  double mostDeg = 0.0;   // nine in ten of the borders jump by less
  double worstDeg = 0.0;  // and all but one in a hundred by less than this
  double shareOver3Deg = 0.0;
};

// Where a look from `from` along `along` meets the box's walls.
inline Vec3 OnTheWall(const Vec3& from, const Vec3& along, const Vec3& room) {
  double way = 1e9;
  const auto reach = [&way](double at, double step, double half) {
    if (std::abs(step) > 1e-9) way = std::min(way, ((step > 0 ? half : -half) - at) / step);
  };
  reach(from.x, along.x, room.x / 2);
  reach(from.y, along.y, room.y / 2);
  reach(from.z, along.z, room.z / 2);
  return Vec3{from.x + along.x * way, from.y + along.y * way, from.z + along.z * way};
}

// Asked at places drawn evenly over the sphere, of the two photos that look there most squarely, wherever
// those are within a degree of looking there alike.
inline BorderSteps StepsAtTheBorders(const Placing& placing) {
  constexpr double kDegPerRad = 180.0 / std::numbers::pi;
  constexpr int kPlaces = 60'000;
  std::mt19937 draws(5);
  const auto uniform = [&draws] { return static_cast<double>(draws()) / 4294967296.0; };
  const auto shown = [&placing](size_t photo, const Vec3& way) {
    Vec3 looked = way;
    if (placing.shifted) {
      const Vec3 by = placing.shifted(photo, way);
      looked = Normalize(Vec3{way.x + by.x, way.y + by.y, way.z + by.z});
    }
    const Vec3 in = Rotate(Conjugate(placing.solved[photo]), looked);
    // A longer lens reads the same pixel nearer to where the camera looks.
    const Vec3 pixel = Normalize(Vec3{in.x * placing.focalScale, in.y * placing.focalScale, in.z});
    const Vec3 out = Direction(placing.truth[photo]);
    const Vec3 from{out.x * placing.armMetres, out.y * placing.armMetres,
                    out.z * placing.armMetres};
    return Normalize(OnTheWall(from, Rotate(placing.truth[photo], pixel), placing.room));
  };
  std::vector<double> steps;
  for (int i = 0; i < kPlaces; ++i) {
    const double y = 2 * uniform() - 1;
    const double turn = 2 * std::numbers::pi * uniform();
    const double level = std::sqrt(1 - y * y);
    const Vec3 way{level * std::sin(turn), y, -level * std::cos(turn)};
    size_t first = 0, second = 0;
    double nearest = 1e9, next = 1e9;
    for (size_t photo = 0; photo < placing.solved.size(); ++photo) {
      const double away = AngleBetweenDirections(Direction(placing.solved[photo]), way);
      if (away < nearest) {
        next = nearest;
        second = first;
        nearest = away;
        first = photo;
      } else if (away < next) {
        next = away;
        second = photo;
      }
    }
    if ((next - nearest) * kDegPerRad > 1.0) continue;
    steps.push_back(AngleBetweenDirections(shown(first, way), shown(second, way)) * kDegPerRad);
  }
  BorderSteps found;
  if (steps.empty()) return found;
  std::sort(steps.begin(), steps.end());
  found.mostDeg = steps[steps.size() * 9 / 10];
  found.worstDeg = steps[steps.size() * 99 / 100];
  found.shareOver3Deg =
      static_cast<double>(steps.end() - std::upper_bound(steps.begin(), steps.end(), 3.0)) /
      static_cast<double>(steps.size());
  return found;
}

}  // namespace sphanorama::test
