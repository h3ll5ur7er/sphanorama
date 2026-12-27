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

// How far off a thing that two frames share counts for a quarter of what one right there does. Less, and a
// single wrong match tears a hole; more, and a table in front of a wall moves with the wall.
constexpr double kReach = 5.0 * kRadPerDeg;
// What not shifting at all counts for beside one thing right there.
constexpr double kStaying = 0.5;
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
  // How much each frame says of where things are here.
  std::vector<double> says(views_.size(), 0.0);
  double whole = 0.0;
  for (size_t i = 0; i < views_.size(); ++i) {
    const double facing = views_[i].Facing(way);
    if (!views_[i].MightSee(facing, kBeside)) continue;
    point.shifts.push_back({i, Vec3{0, 0, 0}});
    if (const std::optional<Pixel> at = views_[i].Landing(way)) says[i] = views_[i].Middling(*at);
    whole += says[i];
  }
  if (!(whole > 0.0)) return point;
  const auto shiftOf = [&](size_t frame) {
    return std::ranges::find(point.shifts, frame, &Shift::frame);
  };
  for (const Pair& pair : pairs_) {
    const auto a = shiftOf(pair.a);
    const auto b = shiftOf(pair.b);
    if (a == point.shifts.end() || b == point.shifts.end()) continue;
    if (says[pair.a] + says[pair.b] <= 0.0) continue;
    Vec3 apart{0, 0, 0};
    double count = kStaying;
    for (const Pair::Thing& thing : pair.things) {
      const double off = 2.0 * (1.0 - Dot(way, thing.at)) / (kReach * kReach);  // squared
      const double weight = 1.0 / ((1.0 + off) * (1.0 + off));
      apart = Plus(apart, thing.apart, weight);
      count += weight;
    }
    a->by = Plus(a->by, apart, says[pair.b] / (whole * count));
    b->by = Plus(b->by, apart, -says[pair.a] / (whole * count));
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
