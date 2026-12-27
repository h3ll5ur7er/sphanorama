#include "engines/composition_engine/shared_places.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <tuple>
#include <utility>

#include "utilities/camera_model.h"

namespace sphanorama {
namespace {

constexpr double kRadPerDeg = std::numbers::pi / 180.0;

// The shifts are worked out this many points apart round the sphere, four degrees, and between them read in
// proportion. What they are a mean over is wider.
constexpr int32_t kColumns = 90;
constexpr int32_t kRows = kColumns / 2;

// What two frames have further apart than this is not one thing. The solve can believe a pair that nothing
// contradicts, two cupboard doors that look alike, and bending those onto each other tears what is between
// them. Of a real room and drawn ones 99 things in 100 that are one lie nearer.
constexpr double kOneThing = 4.0 * kRadPerDeg;

// How far off a thing that two frames share counts for a quarter of what one right there does. Less, and a
// single wrong match tears a hole; more, and a table in front of a wall moves with the wall.
constexpr double kReach = 5.0 * kRadPerDeg;
// What not shifting at all counts for beside one thing right there. With less, frames that match in one corner
// are shifted all over, and the picture begins to fold.
constexpr double kStaying = 0.2;
// The least that a frame says, at its edge and beside it, where it goes along with the others.
constexpr double kLeastSay = 1e-3;
// How far beside a frame its shift is still worked out, for whoever reads between two points.
constexpr double kBeside = 6.0 * kRadPerDeg;

Vec3 Plus(const Vec3& a, const Vec3& b, double times) {
  return Vec3{a.x + times * b.x, a.y + times * b.y, a.z + times * b.z};
}

}  // namespace

SharedPlaces::SharedPlaces(const GlobalSolution& solution, std::span<const FrameView> views)
    : views_(views), grid_(static_cast<size_t>(kColumns) * static_cast<size_t>(kRows + 1)) {
  const auto indexOf = [&](const FrameId& frame) {
    return static_cast<size_t>(std::ranges::find(solution.frames, frame) - solution.frames.begin());
  };
  for (const MatchedFrames& matched : solution.matched) {
    Pair pair{indexOf(matched.a), indexOf(matched.b), {}};
    if (pair.a >= views.size() || pair.b >= views.size()) continue;
    const auto wayTo = [&](size_t frame, double x, double y) -> std::optional<Vec3> {
      const UnprojectedDirection seen = Unproject(views[frame].lens(), Pixel{x, y});
      if (!seen.valid) return std::nullopt;
      return Rotate(solution.rotations[frame], seen.direction);
    };
    for (const PixelMatch& match : matched.matches) {
      const std::optional<Vec3> a = wayTo(pair.a, match.ax, match.ay);
      const std::optional<Vec3> b = wayTo(pair.b, match.bx, match.by);
      if (!a || !b) continue;
      if (AngleBetweenDirections(*a, *b) > kOneThing) continue;
      pair.things.push_back({Normalize(Plus(*a, *b, 1.0)), Plus(*a, *b, -1.0)});
    }
    if (!pair.things.empty()) pairs_.push_back(std::move(pair));
  }
}

const SharedPlaces::Point& SharedPlaces::At(int32_t column, int32_t row) const {
  Point& point = grid_[static_cast<size_t>(row * kColumns + column)];
  if (point.known) return point;
  point.known = true;
  const Vec3 way = EquirectDirection(Pixel{static_cast<double>(column), static_cast<double>(row)},
                                     kColumns, kRows)
                       .value_or(Vec3{0, 1, 0});
  std::vector<double> says;  // how much each of them says of where things are here
  for (size_t i = 0; i < views_.size(); ++i) {
    if (!views_[i].MightSee(views_[i].Facing(way), kBeside)) continue;
    const std::optional<Pixel> at = views_[i].Landing(way);
    point.shifts.push_back({i, Vec3{0, 0, 0}});
    says.push_back(std::max(at ? views_[i].Middling(*at) : 0.0, kLeastSay));
  }

  // Every pair pulls its two frames to where they have a thing together, by how much both say of it and by
  // how many things near here tell. Every frame is held where it is by what it says itself.
  const size_t count = point.shifts.size();
  std::vector<double> held(count * count, 0.0);
  std::vector<Vec3> pull(count, Vec3{0, 0, 0});
  for (size_t i = 0; i < count; ++i) held[i * count + i] = kStaying * says[i];
  const auto placeOf = [&](size_t frame) {
    return static_cast<size_t>(std::ranges::find(point.shifts, frame, &Shift::frame) -
                               point.shifts.begin());
  };
  for (const Pair& pair : pairs_) {
    const size_t a = placeOf(pair.a);
    const size_t b = placeOf(pair.b);
    if (a == count || b == count) continue;
    Vec3 apart{0, 0, 0};
    double things = 0.0;
    for (const Pair::Thing& thing : pair.things) {
      const double off = 2.0 * (1.0 - Dot(way, thing.at)) / (kReach * kReach);  // squared
      const double weight = 1.0 / ((1.0 + off) * (1.0 + off));
      apart = Plus(apart, thing.apart, weight);
      things += weight;
    }
    const double both = says[a] * says[b] / (says[a] + says[b]);
    held[a * count + a] += both * things;
    held[b * count + b] += both * things;
    held[a * count + b] -= both * things;
    held[b * count + a] -= both * things;
    pull[a] = Plus(pull[a], apart, both);
    pull[b] = Plus(pull[b], apart, -both);
  }
  // By elimination. No pivot is near zero, since every frame is held.
  for (size_t i = 0; i < count; ++i) {
    for (size_t k = i + 1; k < count; ++k) {
      const double part = held[k * count + i] / held[i * count + i];
      if (part == 0.0) continue;
      for (size_t c = i; c < count; ++c) held[k * count + c] -= part * held[i * count + c];
      pull[k] = Plus(pull[k], pull[i], -part);
    }
  }
  for (size_t i = count; i-- > 0;) {
    Vec3 by = pull[i];
    for (size_t c = i + 1; c < count; ++c) by = Plus(by, point.shifts[c].by, -held[i * count + c]);
    const double own = held[i * count + i];
    point.shifts[i].by = Vec3{by.x / own, by.y / own, by.z / own};
  }
  return point;
}

Vec3 SharedPlaces::ShiftOf(size_t index, const Vec3& way) const {
  if (still()) return Vec3{0, 0, 0};
  // `EquirectDirection` the other way round.
  const double x = (std::atan2(way.x, -way.z) / (2.0 * std::numbers::pi) + 0.5) * kColumns;
  const double y = (0.5 - std::asin(std::clamp(way.y, -1.0, 1.0)) / std::numbers::pi) * kRows;
  const auto left = static_cast<int32_t>(x);
  const auto top = std::clamp(static_cast<int32_t>(y), 0, kRows - 1);
  Vec3 shift{0, 0, 0};
  for (const auto& [column, row, share] : {std::tuple{left, top, (left + 1 - x) * (top + 1 - y)},
                                           std::tuple{left + 1, top, (x - left) * (top + 1 - y)},
                                           std::tuple{left, top + 1, (left + 1 - x) * (y - top)},
                                           std::tuple{left + 1, top + 1, (x - left) * (y - top)}}) {
    const Point& point = At(column % kColumns, row);
    const auto found = std::ranges::find(point.shifts, index, &Shift::frame);
    if (found != point.shifts.end()) shift = Plus(shift, found->by, share);
  }
  return shift;
}

}  // namespace sphanorama
