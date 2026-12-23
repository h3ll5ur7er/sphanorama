#pragma once

#include <numbers>

namespace sphanorama::test {

// How far apart two rotations may read and still be the same rotation: what the rotation solver stops
// at (`kSettledDeg`), since its answers cannot agree with anything more closely. A product of unit
// quaternions is not zero from itself either, by a rounding that differs between builds. What a
// broken solver gets wrong is measured in degrees.
inline constexpr double kSameRotationDeg = 1e-5;
inline constexpr double kSameRotationRad = kSameRotationDeg * std::numbers::pi / 180.0;

}  // namespace sphanorama::test
