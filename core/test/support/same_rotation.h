#pragma once

#include <numbers>

namespace sphanorama::test {

// How far apart two rotations may read and still be the same: what the rotation solver stops at
// (`kSettledDeg`). Rounding differs between builds, so it cannot be zero. What a broken solver gets
// wrong is measured in degrees.
inline constexpr double kSameRotationDeg = 1e-5;
inline constexpr double kSameRotationRad = kSameRotationDeg * std::numbers::pi / 180.0;

}  // namespace sphanorama::test
