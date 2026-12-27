#pragma once

#include <array>
#include <cstddef>
#include <vector>

namespace sphanorama {

// The light that a stored level stands for, 1 at white. A level is sRGB, with a phone's own curve on
// top that nobody tells us.
double LightOf(double level);

// What a colour comes out as when its light is multiplied.
//
// On the light and not on the level, since that is what a longer exposure multiplies (ADR 0111). And
// bent near white. What would be lifted past it keeps some of its detail, and what was burnt out to begin
// with stays white, where it would come out as a grey window.
class ToneTable {
 public:
  ToneTable();

  // `level` and the answer from 0 to 255, `gain` the logarithms of what the light is multiplied by.
  std::array<float, 3> Lit(const std::array<float, 3>& level,
                           const std::array<float, 3>& gain) const;

 private:
  float At(float level, float gain) const;
  // One row of levels for each gain.
  std::vector<float> table_;
};

}  // namespace sphanorama
