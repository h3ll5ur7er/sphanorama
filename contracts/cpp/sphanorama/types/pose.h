#pragma once

#include <cstdint>

#include "sphanorama/types/geometry.h"
#include "sphanorama/types/motion.h"

namespace sphanorama {

enum class PoseMode : uint8_t { Fused, GyroOnly, VisionOnly };

// Everything a pose estimate carries from one batch of samples to the next, so that IPoseEngine can
// be a pure function of it, and an estimate can be built by hand and replayed against a recorded
// log (ADR 0016). CaptureSessionManager owns one a session.
struct PoseState {
  PoseMode mode = PoseMode::Fused;
  MotionCapability capability = MotionCapability::None;
  PoseSample pose;
  // Whether a sample that measured anything, an attitude or a rate, has arrived. The time between
  // samples is counted from there. It does not say that the orientation is measured: `anchored`
  // does.
  bool observed = false;
  // Whether the orientation descends from an attitude somebody measured. Set by the first and never
  // cleared, since dead reckoning from one is still an estimate of a measured direction.
  //
  // Rates alone never set it: they say how fast the phone turns and nothing of where it started.
  // Taken for an aim, such a pose would arm bursts on cells nobody pointed at (ADR 0041). Read it
  // as `PoseSample::confidence`.
  bool anchored = false;
  // Whether the pose descends from an attitude with nothing unmeasured since, so that a prediction
  // from it is worth fusing a reading with. Dead reckoning clears it, and so does a gap, even where
  // a still rate moved nothing (ADR 0074). Confidence is 1.0 with it, and 0.5 for an anchored pose
  // without it.
  bool absolute = false;
  // The gyroscope's zero offset in rad/s, as far as it has been learned: at rest a gyroscope does
  // not read zero, and dead reckoning integrates the difference. In the frame the rates are
  // reported in, which turns with the page.
  Vec3 gyroBias;
  // The `ImuSample::screenAngleDeg` that the orientation and the offset above are expressed with. A
  // sample with another finite angle carries both into its frame before it is used (ADR 0074).
  double screenAngleDeg = 0.0;
};

}  // namespace sphanorama
