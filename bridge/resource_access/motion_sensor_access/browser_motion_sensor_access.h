#pragma once

#include "sphanorama/resource_access/motion_sensor_access.h"

namespace sphanorama::bridge {

// IMotionSensorAccess over the sensor the page started. The worker's host keeps the samples as they
// arrive, and `Drain` copies them out (ADR 0014).
class BrowserMotionSensorAccess final : public IMotionSensorAccess {
 public:
  Result<MotionCapability> Capabilities() override;
  Status Start(int32_t requestedHz) override;
  Result<int32_t> Drain(std::span<ImuSample> out) override;
  Status Stop() override;

 private:
  // The page's sensor reports whether or not a session is on, so whether `Drain` may answer is kept
  // here.
  bool running_ = false;
};

}  // namespace sphanorama::bridge
