#pragma once

#include <cstdint>
#include <vector>

#include "sphanorama/types/frames.h"

namespace sphanorama {

// **Zero means "the platform will not say", on every measured field.** A guess is worse than
// silence, because a caller can act on a silence and cannot see a guess: `ArmBurst` keeps the last
// value where a new one is zero, and a guessed 30 frames a second would replace a measured 15
// (ADR 0045).
//
// Two exceptions. A `false` lock or torch means "no" and "did not say" alike. And the angles are
// derived from the shape of the frame: both or neither, and zero on either of them or on either
// side says nothing of all four.
struct CameraCapabilities {
  // The mode the camera settled on, not the largest it has. The coverage plan is sized from these,
  // so they have to describe the frames that will arrive.
  int32_t maxWidth = 0, maxHeight = 0;
  // Derived where the platform reports no angles, which is every browser, so these move with the
  // two above.
  double horizontalFovDeg = 0, verticalFovDeg = 0;
  bool supportsExposureLock = false;
  bool supportsFocusLock = false;
  bool supportsTorch = false;
  // Frames per second the camera settled on. A burst asks for them no faster, and waits at least
  // one of them before its first (ADR 0018, ADR 0032): asked for faster than the camera makes them,
  // frames are copies of one exposure.
  double maxBurstFps = 0;
};

struct CameraOpenSpec {
  int32_t preferredWidth = 0, preferredHeight = 0;
  bool preferRearCamera = true;
};

}  // namespace sphanorama
