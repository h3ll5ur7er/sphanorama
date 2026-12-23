#pragma once

#include <cstdint>
#include <limits>

namespace sphanorama {

struct Vec3 { double x = 0, y = 0, z = 0; };
struct Quat { double w = 1, x = 0, y = 0, z = 0; };   // unit, device -> world

// Estimated during a build, never configured by hand: phone lenses are unknown.
struct Intrinsics {
  double fx = 0, fy = 0, cx = 0, cy = 0;
  double k1 = 0, k2 = 0, k3 = 0, p1 = 0, p2 = 0;   // Brown-Conrady
  int32_t width = 0, height = 0;
  double rollingShutterLineTimeNs = 0;             // 0 == global shutter / unknown
  // Whether any field was estimated from frames rather than assumed — today only the focal length
  // can be (ADR 0066). It travels with the lens, so a lens a device kept from an earlier capture is
  // still an estimate; whether *this* call fitted it is `GlobalSolution::lensFitted`.
  bool estimated = false;
  // How far the focal length could be from the truth, as a standard deviation in its natural log —
  // about the fraction it could be out. Infinity, the default, is a guess, which is what a lens read
  // from a reported field of view is; zero is a lens known exactly. A fitted lens carries its fit's
  // `focalSpread` and `focalModelError` combined, and `Refine` takes a fit only where that is less
  // than the lens it was handed (ADR 0067). Not read by `IsUsableLens`: it says how well the lens is
  // known, not where a direction lands.
  double focalUncertainty = std::numeric_limits<double>::infinity();
};

}  // namespace sphanorama
