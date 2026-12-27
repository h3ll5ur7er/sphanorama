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
  // `white` says how far a pixel that is nearly white stays so, whatever the gain: where the frame is burnt
  // out and nobody knows how much light there was, a darkened window would be grey. It sets in slowly, or
  // the light round a lamp would end in a rim.
  std::array<float, 3> Lit(const std::array<float, 3>& level, const std::array<float, 3>& gain,
                           float white) const;

 private:
  float At(float level, float gain) const;
  // One row of levels for each gain.
  std::vector<float> table_;
};

}  // namespace sphanorama
