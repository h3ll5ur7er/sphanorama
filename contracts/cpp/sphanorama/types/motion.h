#pragma once

#include <cstdint>

#include "sphanorama/types/geometry.h"

namespace sphanorama {

struct ImuSample {
  int64_t timestampNs = 0;
  Vec3 angularVelocity;  // rad/s

  // What a platform that fuses its sensors itself reports, which is what a browser does.
  bool hasOrientation = false;
  Quat orientation;
  // Whether its heading is a compass's. Steel bends one by tens of degrees indoors, for seconds on end, so
  // it is gone after slowly. A heading that the platform made from its gyroscope is better than what the
  // core makes from the few rates it is handed, and is followed like the tilt (ADR 0109).
  bool headingFromCompass = false;

  // Whether `angularVelocity` is a measurement. Zero is a real rate, so an empty field cannot say
  // whether the device is still or nobody looked (ADR 0025).
  bool hasAngularVelocity = false;

  // How far the page is turned under the device, in degrees, which the attitude and the rate are
  // already converted by (ADR 0017, ADR 0025). Only its change is used: a page turn steps the frame
  // both are in, and what is carried between samples is carried into the new one (ADR 0074). Zero
  // for a port with no screen.
  double screenAngleDeg = 0.0;
};

struct PoseSample {
  int64_t timestampNs = 0;
  Quat orientation;
  Vec3 angularVelocity;
  // How much the orientation above is worth: 1.0 for an absolute reading, 0.5 for dead reckoning
  // from one, and zero while no reading has ever anchored it. Rates alone turn it away from a start
  // nobody chose, and leave it at zero however far they go, which keeps a burst from being armed on
  // it (ADR 0041, ADR 0044).
  double confidence = 0.0;
};

enum class MotionCapability : uint8_t { None, OrientationOnly, GyroAccel, GyroAccelMag };

}  // namespace sphanorama
