#include "engines/composition_engine/tone.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sphanorama {
namespace {

constexpr int32_t kLevels = 257;  // one past white, so that white has something after it
// A factor of 55 either way. Between two rows of the table a level is out by a tenth at most.
constexpr float kMostGain = 4.0F;
constexpr float kGainsPerRow = 8.0F;
constexpr int32_t kGains = 66;

// What is darker than this stays as it is, whatever has to be made room for.
constexpr double kKnee = 0.7;

double LevelOf(double light) {
  return light <= 0.0031308 ? light * 12.92 : 1.055 * std::pow(light, 1 / 2.4) - 0.055;
}

// Straight up to the knee, and from there on bent so that `most` is white.
double Bent(double level, double most) {
  if (level <= kKnee || most <= 1.0) return level;
  const double over = level - kKnee;
  return kKnee + over / (1.0 + over * (1.0 / (1.0 - kKnee) - 1.0 / (most - kKnee)));
}

}  // namespace

double LightOf(double level) {
  const double share = level / 255.0;
  return share <= 0.04045 ? share / 12.92 : std::pow((share + 0.055) / 1.055, 2.4);
}

ToneTable::ToneTable(double brightest) {
  const double most = LevelOf(std::exp(brightest));
  table_.reserve(static_cast<size_t>(kLevels * kGains));
  for (int32_t row = 0; row < kGains; ++row) {
    const double factor = std::exp(row / static_cast<double>(kGainsPerRow) - kMostGain);
    for (int32_t level = 0; level < kLevels; ++level) {
      const double light = LightOf(std::min(level, 255)) * factor;
      table_.push_back(static_cast<float>(255.0 * std::min(Bent(LevelOf(light), most), 1.0)));
    }
  }
}

float ToneTable::At(float level, float gain) const {
  const float row = (std::clamp(gain, -kMostGain, kMostGain) + kMostGain) * kGainsPerRow;
  const auto above = static_cast<int32_t>(row);
  const auto left = static_cast<int32_t>(level);
  const float down = row - static_cast<float>(above);
  const float along = level - static_cast<float>(left);
  const float* upper = table_.data() + above * kLevels + left;
  const float* lower = upper + kLevels;
  const float darker = upper[0] + (upper[1] - upper[0]) * along;
  const float brighter = lower[0] + (lower[1] - lower[0]) * along;
  return darker + (brighter - darker) * down;
}

std::array<float, 3> ToneTable::Lit(const std::array<float, 3>& level,
                                    const std::array<float, 3>& gain, float known) const {
  std::array<float, 3> lit;
  for (size_t c = 0; c < 3; ++c) lit[c] = At(level[c], gain[c]);
  // Only where all three are burnt out: one alone is a strong colour.
  constexpr float kNotYet = kBurntOut - 1;
  const float least = std::min(level[0], std::min(level[1], level[2]));
  if (least > kNotYet) {
    const float white = (least - kNotYet) / (255.0F - kNotYet) * (1.0F - known);
    for (size_t c = 0; c < 3; ++c) lit[c] += std::max(level[c] - lit[c], 0.0F) * white;
  }
  return lit;
}

}  // namespace sphanorama
