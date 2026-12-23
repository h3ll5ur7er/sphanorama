#pragma once

#include <cstdint>

#include "sphanorama/types/geometry.h"

namespace sphanorama {

struct ImuSample {
  int64_t timestampNs = 0;
  Vec3 angularVelocity;    // rad/s
  Vec3 acceleration;       // m/s^2
  bool hasMagnetometer = false;
  Vec3 magneticField;

  // What a platform that fuses its sensors itself reports, which is what a browser does.
  bool hasOrientation = false;
  Quat orientation;

  // Whether `angularVelocity` is a measurement. Zero is a real rate, so an empty field cannot say
  // whether the device is still or nobody looked (ADR 0025).
  bool hasAngularVelocity = false;

  // How far the page is turned under the device, in degrees. The attitude and the rate arrive already
  // converted by it (ADR 0017, ADR 0025). What is used is its change: a page turn steps the frame both
  // are reported in, and whatever is carried from one sample to the next is carried into the new one
  // (ADR 0074). Zero for a port with no screen.
  double screenAngleDeg = 0.0;
};

struct PoseSample {
  int64_t timestampNs = 0;
  Quat orientation;
  Vec3 angularVelocity;
  // How much the orientation above is worth, in [0,1]: 1.0 for an absolute reading, 0.5 for dead
  // reckoning from one, and zero while no reading has ever anchored it.
  //
  // Zero is not "nothing has moved it". Rates alone turn the orientation away from a start nobody
  // chose, and it stays zero however far they turn it, which is what keeps a burst from being armed on
  // it (ADR 0041, ADR 0044).
  double confidence = 0.0;
  bool visuallyCorrected = false;
};

enum class MotionCapability : uint8_t { None, OrientationOnly, GyroAccel, GyroAccelMag };

}  // namespace sphanorama
