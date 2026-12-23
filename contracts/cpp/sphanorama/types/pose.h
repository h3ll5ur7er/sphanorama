#pragma once

#include <cstdint>

#include "sphanorama/types/geometry.h"
#include "sphanorama/types/motion.h"

namespace sphanorama {

enum class PoseMode : uint8_t { Fused, GyroOnly, VisionOnly };

// Everything a pose estimate carries from one batch of samples to the next.
//
// It exists so that IPoseEngine can be a pure function of it. An engine that kept this in members
// would be a stateful engine, which rule 4 in docs/03 §3.3 forbids for a reason worth more than
// the convenience: an estimate you cannot construct is an estimate you cannot replay against a
// recorded log, and replay is how a fusion filter is judged (ADR 0016).
//
// CaptureSessionManager owns one per session, which is where session state belongs.
struct PoseState {
  PoseMode mode = PoseMode::Fused;
  MotionCapability capability = MotionCapability::None;
  PoseSample pose;
  // Whether a sample that measured something — an attitude or a rate — has arrived. It is what the
  // elapsed time between samples is measured from, so the first such sample sets it whether or not
  // it moved anything — a rate has no orientation in it until there is an interval to integrate it
  // over. A sample that measured nothing sets neither this nor the clock (ADR 0074).
  //
  // It is *not* the answer to "is this orientation a measurement": that is `anchored` below, and
  // `PoseSample.confidence` is what callers should read. The two were one flag, and the first
  // rate-only sample of a stream then reported an integrated pose before anything was integrated.
  bool observed = false;
  // Whether this orientation descends from an absolute reading — not whether something moved it.
  //
  // Set the first time an attitude is folded in and never cleared, so it survives the stretches
  // where `absolute` goes false: dead reckoning after a reading is still an estimate *of a
  // direction somebody measured*, which is what confidence 0.5 means.
  //
  // The distinction is the whole of ADR 0042 and it is not the one this field was first written
  // with. It used to mean "something moved the orientation", which dead reckoning also does — so a
  // gyroscope-only stream integrating away from the identity it was born with reported confidence
  // 0.5 for a heading nobody had ever measured, and `ArmBurst` then enforced the acceptance cone
  // against it: zero of thirty-two cells armable on the shipped tessellation, which is ADR 0042's
  // own failure reached through the other door. A rate says how fast the device is turning and
  // nothing about where it started.
  //
  // Callers act on this through `PoseSample.confidence`, which is derived from it: `Locate`
  // prefers aim only for an anchored pose (ADR 0041). What that buys is no longer a sensorless
  // capture — that is refused (ADR 0044) — but a session whose first ticks, and whose rate-only
  // streams, cannot be mistaken for an aim and fire a burst at a cell nobody pointed at.
  bool anchored = false;
  // Whether the pose descends from an absolute reading with nothing unmeasured since, so that a
  // prediction from it is worth fusing a reading against. Dead reckoning clears it, and so does a
  // gap even where a still rate moved nothing (ADR 0074). Confidence is derived from this — 1.0
  // with it, 0.5 for an anchored pose without it — so it has to survive between calls.
  bool absolute = false;
  // The gyroscope's zero offset, in rad/s, as far as the engine has been able to observe it. A
  // gyroscope at rest does not read zero, and integrating that offset is how dead reckoning walks
  // away from the truth during the seconds when no absolute reading is arriving to correct it.
  //
  // It is here rather than inside the engine because it is session state, and an engine is
  // stateless per session (docs/03 §3.3 rule 4, ADR 0016). A bias kept in the engine would be
  // shared by every session in the process and would outlive the device being put down.
  //
  // In the frame the rates are reported in, which turns with the page: see `screenAngleDeg`.
  Vec3 gyroBias;
  // The `ImuSample::screenAngleDeg` the orientation and offset above are expressed with. A sample
  // reported with another finite angle carries both into its frame before it is used, unless the
  // difference is too large to turn by, when the angle is adopted and nothing turns; a non-finite
  // angle carries nothing (ADR 0074).
  double screenAngleDeg = 0.0;
};

}  // namespace sphanorama
