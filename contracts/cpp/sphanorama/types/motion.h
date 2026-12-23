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

  // Platforms that report a fused absolute orientation rather than raw rates fill these.
  // MotionCapability::OrientationOnly promises exactly that, and without somewhere to put it the
  // contract described a device it had no way to carry data from — which is what the browser
  // turns out to be: DeviceOrientation gives an orientation, not a rate.
  bool hasOrientation = false;
  Quat orientation;

  // Whether `angularVelocity` is a measurement. It is the same distinction `hasOrientation` draws
  // and for the same reason: zero is a real rate, so a zeroed field cannot say whether the device
  // is still or the platform never looked. Reading "not measured" as "not moving" is how a phone
  // mid-swing was once reported as perfectly still (ADR 0025).
  //
  // A platform that reports a fused attitude and no gyroscope leaves this false, and so does one
  // whose DeviceMotionEvent fires with a null rotationRate — which some desktops do.
  bool hasAngularVelocity = false;

  // How far the page is turned under the device, in degrees: the angle the adapter converted this
  // sample's attitude and rate with — the attitude is the device's turned by minus this angle
  // about +Z, the axis out of the display and the one the camera looks along, and the rate is the
  // device's turned by plus it (ADR 0017 for the attitude, ADR 0025 for the rate). Both arrive
  // converted, so nothing applies the angle
  // again. What is used is its change: a page turn steps the frame both are reported in, and
  // whatever carries state from one sample to the next has to carry it into the new frame
  // (ADR 0074). A port with no screen leaves it at zero.
  double screenAngleDeg = 0.0;
};

struct PoseSample {
  int64_t timestampNs = 0;
  Quat orientation;
  Vec3 angularVelocity;
  // How much the orientation above is worth, in [0,1].
  //
  // **Zero means no reading has ever anchored it**, which is not the same as "nothing has moved
  // it": integrating a gyroscope's rates turns the orientation degrees away from where it started
  // and says nothing whatever about where that was. A stream of rates alone reports zero for its
  // whole life, however far it has turned — measured at 8.709° off the identity, still zero — and
  // that is the honest answer, because the direction it is 8.709° away from is one nobody chose.
  //
  // Callers act on the zero rather than on the number's size: `Locate` prefers the cell the camera
  // is inside only for an anchored pose, and names no cell as held otherwise (ADR 0041).
  // `ArmBurst` used to stand its cone check down on a zero and no longer does — there is nothing
  // to check against an identity nobody chose, so there is nothing to allow (ADR 0044). Above
  // zero, 1.0 is an absolute reading and 0.5 is dead reckoning
  // *from* one — drifting away from a direction somebody measured, which is worth aiming with and
  // an unanchored integration is not.
  //
  // The old gloss said zero meant nothing had moved the orientation. An engine written against it
  // reports 0.5 for a heading nobody measured, and every rule above then fires on it: zero of
  // thirty-two cells armable on the shipped tessellation, with the client in aimed mode so nothing
  // on screen says why. This sentence is what a second `IPoseEngine` is written against, so it is
  // the sentence that has to be right.
  double confidence = 0.0;
  bool visuallyCorrected = false;
};

enum class MotionCapability : uint8_t { None, OrientationOnly, GyroAccel, GyroAccelMag };

}  // namespace sphanorama
