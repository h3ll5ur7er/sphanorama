#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sphanorama {

// A pixel is burnt out from here on: all that it says is that there was more light.
inline constexpr uint8_t kBurntOut = 250;

// The light that a stored level stands for, 1 at white. A level is sRGB, with a phone's own curve on
// top that nobody tells us.
double LightOf(double level);

// What a colour comes out as when its light is multiplied.
//
// On the light and not on the level, since that is what a longer exposure multiplies (ADR 0111). Where
// the picture has to show more light than white was, everything near white bends down to make room for it,
// for every frame alike: two of them that show one wall go on showing it alike.
class ToneTable {
 public:
  // The logarithm of the most light that has to be shown. Up to zero nothing bends.
  explicit ToneTable(double brightest);

  // `level` and the answer from 0 to 255, `gain` the logarithms of what the light is multiplied by.
  // `known` says how far it is known, from another frame, how much light there was where this one is
  // burnt out. Where nobody knows it is white, and not the grey that a darkened window would be.
  std::array<float, 3> Lit(const std::array<float, 3>& level, const std::array<float, 3>& gain,
                           float known) const;

 private:
  float At(float level, float gain) const;
  // One row of levels for each gain.
  std::vector<float> table_;
};

}  // namespace sphanorama
