#include "utilities/equirect.h"

#include <cmath>
#include <numbers>

namespace sphanorama {
namespace {

double Longitude(double x, int32_t width) {
  return (x / width - 0.5) * 2.0 * std::numbers::pi;
}
double Latitude(double y, int32_t height) {
  return (0.5 - y / height) * std::numbers::pi;
}

}  // namespace

std::optional<Vec3> EquirectDirection(const Pixel& at, int32_t width, int32_t height) {
  if (width <= 0 || height <= 0 || !std::isfinite(at.x) || !std::isfinite(at.y))
    return std::nullopt;
  if (at.y < 0.0 || at.y > static_cast<double>(height)) return std::nullopt;
  const double longitude = Longitude(at.x, width);
  const double latitude = Latitude(at.y, height);
  const double across = std::cos(latitude);
  return Vec3{across * std::sin(longitude), std::sin(latitude), -across * std::cos(longitude)};
}

EquirectGrid::EquirectGrid(int32_t width, int32_t height) {
  const auto turn = [](double radians) { return Turn{std::sin(radians), std::cos(radians)}; };
  columns_.reserve(static_cast<size_t>(width));
  rows_.reserve(static_cast<size_t>(height));
  for (int32_t x = 0; x < width; ++x) columns_.push_back(turn(Longitude(x + 0.5, width)));
  for (int32_t y = 0; y < height; ++y) rows_.push_back(turn(Latitude(y + 0.5, height)));
}

}  // namespace sphanorama
