#pragma once

#include "sphanorama/resource_access/motion_sensor_access.h"

namespace sphanorama {

// For a core that no page holds. It answers `None`, which refuses a capture (ADR 0044), since
// nothing here can say which way a camera points. A session without a phone needs a port that
// replays orientation.
class NullMotionSensorAccess final : public IMotionSensorAccess {
 public:
  Result<MotionCapability> Capabilities() override;
  Status Start(int32_t requestedHz) override;
  Result<int32_t> Drain(std::span<ImuSample> out) override;
  Status Stop() override;
};

}  // namespace sphanorama
