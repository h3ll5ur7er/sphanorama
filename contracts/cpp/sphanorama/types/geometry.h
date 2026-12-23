#pragma once

#include <cstdint>
#include <limits>

namespace sphanorama {

struct Vec3 { double x = 0, y = 0, z = 0; };
struct Quat { double w = 1, x = 0, y = 0, z = 0; };   // unit, device -> world

// A guess from a field of view until a build scales its focal length (`GlobalSolution::focalScale`),
// never configured by hand: phone lenses are unknown.
struct Intrinsics {
  double fx = 0, fy = 0, cx = 0, cy = 0;
  double k1 = 0, k2 = 0, k3 = 0, p1 = 0, p2 = 0;   // Brown-Conrady
  int32_t width = 0, height = 0;
  double rollingShutterLineTimeNs = 0;             // 0 == global shutter / unknown
  // Nothing sets or reads these two.
  bool estimated = false;
  double focalUncertainty = std::numeric_limits<double>::infinity();
};

}  // namespace sphanorama
