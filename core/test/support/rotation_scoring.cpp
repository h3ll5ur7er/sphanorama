#include "support/rotation_scoring.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "utilities/quaternion.h"
#include "utilities/quaternion_average.h"

namespace sphanorama::test {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;

// The rotation that carries `from` onto `to`. Left-multiplied, because `Quat` is device to world
// and the gauge is in the world.
Quat Residual(const Quat& from, const Quat& to) {
  return Normalize(Multiply(Normalize(to), Conjugate(from)));
}

bool EveryOneIsARotation(const std::vector<Quat>& frames) {
  return std::all_of(frames.begin(), frames.end(),
                     [](const Quat& q) { return IsUsableRotation(q); });
}

}  // namespace

GaugeAlignment BestGaugeAlignment(const std::vector<Quat>& estimated,
                                  const std::vector<Quat>& truth) {
  GaugeAlignment out;
  if (estimated.empty() || estimated.size() != truth.size()) return out;
  if (!EveryOneIsARotation(estimated) || !EveryOneIsARotation(truth)) return out;

  // The alignment that maximises the summed squared dot products is the average of the residuals
  // (Markley). Unweighted: every frame's disagreement with the truth counts the same.
  std::vector<Quat> residuals;
  residuals.reserve(estimated.size());
  for (size_t i = 0; i < estimated.size(); ++i) {
    residuals.push_back(Residual(estimated[i], truth[i]));
  }

  const QuaternionAverage average = AverageQuaternions(residuals, {});

  out.rotation = average.rotation;
  out.isUnique = average.isUnique;
  out.valid = average.valid;
  return out;
}

RotationScore ScoreRotations(const std::vector<Quat>& estimated, const std::vector<Quat>& truth) {
  RotationScore out;
  const GaugeAlignment gauge = BestGaugeAlignment(estimated, truth);
  if (!gauge.valid) return out;

  out.alignment = gauge.rotation;
  out.alignmentIsUnique = gauge.isUnique;
  out.perFrameDeg.reserve(estimated.size());
  double sum = 0;
  for (size_t i = 0; i < estimated.size(); ++i) {
    // Normalised first: at the largest norm `IsUsableRotation` admits, the squares of the product
    // can overflow, and `Normalize` would make that the identity.
    const Quat aligned = Normalize(Multiply(gauge.rotation, Normalize(estimated[i])));
    const double deg = AngleBetween(aligned, truth[i]) * kDegPerRad;
    out.perFrameDeg.push_back(deg);
    sum += deg;
    out.maxDeg = std::max(out.maxDeg, deg);
  }
  out.meanDeg = sum / static_cast<double>(out.perFrameDeg.size());

  std::vector<double> sorted = out.perFrameDeg;
  std::sort(sorted.begin(), sorted.end());
  const size_t half = sorted.size() / 2;
  out.medianDeg = (sorted.size() % 2 == 1) ? sorted[half] : (sorted[half - 1] + sorted[half]) * 0.5;

  out.valid = true;
  return out;
}

}  // namespace sphanorama::test
