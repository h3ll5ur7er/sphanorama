#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V10 — where motion data comes from.
//
// Not mirrored for the page: `Drain` fills a span of the core's own memory, which does not cross as
// a value. The page keeps the samples as they arrive, and the bridge copies them out (ADR 0014).
class IMotionSensorAccess {
 public:
  virtual ~IMotionSensorAccess() = default;

  // What motion data this session can get, which is not what the hardware has. `None` where the
  // user declined the permission and where there is no sensor alike, since the caller asks only
  // whether a capture can know which way the camera points. `ICaptureSessionManager::Begin` refuses
  // one on it (ADR 0044). Why there is none is for the page to say, which asked the platform
  // (ADR 0025).
  virtual Result<MotionCapability> Capabilities() = 0;
  virtual Status Start(int32_t requestedHz) = 0;

  // Takes the oldest samples out of the port's buffer, as many as fit, and answers how many that
  // is. `FailedPrecondition` while the sensor is not started.
  virtual Result<int32_t> Drain(std::span<ImuSample> out) = 0;

  virtual Status Stop() = 0;
};

}  // namespace sphanorama
