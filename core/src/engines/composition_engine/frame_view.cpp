#include "engines/composition_engine/frame_view.h"

#include <algorithm>
#include <cmath>

namespace sphanorama {
namespace {

// More than the cosines' rounding, so that a way that lands on the very corner is asked about.
constexpr double kRounding = 1e-9;

}  // namespace

FrameView::FrameView(const Quat& rotation, const Intrinsics& lens)
    : lens_(lens),
      right_(Rotate(rotation, Vec3{1.0, 0.0, 0.0})),
      up_(Rotate(rotation, Vec3{0.0, 1.0, 0.0})),
      forward_(Rotate(rotation, Vec3{0.0, 0.0, -1.0})),
      leastFacing_(std::cos(WidestAngleRad(lens)) - kRounding) {}

double FrameView::Inside(const Pixel& at) const {
  return std::min(std::min(at.x, lens_.width - at.x), std::min(at.y, lens_.height - at.y));
}

double FrameView::Middling(const Pixel& at) const {
  const double across = 1.0 - std::abs(2.0 * at.x / lens_.width - 1.0);
  const double down = 1.0 - std::abs(2.0 * at.y / lens_.height - 1.0);
  return std::max(across, 0.0) * std::max(down, 0.0);
}

double FrameView::Outward(const Pixel& at) const {
  const double width = lens_.width;
  const double height = lens_.height;
  const double across = 2.0 * at.x - width;
  const double down = 2.0 * at.y - height;
  return std::min((across * across + down * down) / (width * width + height * height), 1.0);
}

}  // namespace sphanorama
