#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "sphanorama/types.h"
#include "utilities/camera_model.h"

namespace sphanorama {

// The direction a point of an equirectangular panorama looks in, in world space.
//
// `tools/synth_dataset.py`'s convention, which is the only other place it is written: longitude 0
// is -Z and increases toward +X, latitude +90 is +Y at row 0, and an integer coordinate is a pixel
// *edge*, so the centre of pixel (i, j) is (i + 0.5, j + 0.5). A compositor and the renderer its
// accuracy is measured against must agree on this without either being derived from the other, so
// each is pinned to the same hand-worked decimals (ADR 0050).
//
// Unit when answered. Nothing for a panorama with no area, a coordinate that is not finite, or a row
// outside [0, height]: past the top is off the sphere, not the pole. A column outside [0, width]
// wraps, because longitude does.
std::optional<Vec3> EquirectDirection(const Pixel& at, int32_t width, int32_t height);

// `EquirectDirection` at the centre of every pixel, to the bit, for a caller that asks about all of
// them: longitude belongs to the column and latitude to the row, so the sines and cosines are worked
// out once for each rather than once a pixel.
class EquirectGrid {
 public:
  // Both above zero.
  EquirectGrid(int32_t width, int32_t height);

  Vec3 At(int32_t x, int32_t y) const {
    const Turn& longitude = columns_[static_cast<size_t>(x)];
    const Turn& latitude = rows_[static_cast<size_t>(y)];
    return Vec3{latitude.cos * longitude.sin, latitude.sin, -latitude.cos * longitude.cos};
  }

 private:
  struct Turn {
    double sin = 0, cos = 0;
  };
  std::vector<Turn> columns_, rows_;
};

}  // namespace sphanorama
