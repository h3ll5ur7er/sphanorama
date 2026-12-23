#pragma once

#include <deque>
#include <memory>
#include <vector>

#include "sphanorama/resource_access/motion_sensor_access.h"

namespace sphanorama {

// Replays a recorded IMU trace. Real capture sessions are driven by whatever the phone reports,
// so manager tests need a way to say "these exact samples, in this order" — otherwise a pose or
// coverage test is really a test of the device it happened to run on.
//
// Also models the outcome that is easy to forget: iOS requires a user gesture for motion access
// and the user may decline. Construct with MotionCapability::None to exercise that path.
class FakeMotionSensorAccess final : public IMotionSensorAccess {
 public:
  explicit FakeMotionSensorAccess(MotionCapability capability = MotionCapability::GyroAccel);

  Result<MotionCapability> Capabilities() override;
  Status Start(int32_t requestedHz) override;
  Result<int32_t> Drain(std::span<ImuSample> out) override;
  Status Stop() override;

  // Queue samples the session will observe. Timestamps are the caller's business.
  void Enqueue(const ImuSample& sample);
  void EnqueueSpin(int count, int64_t intervalNs, double radiansPerSecondYaw);
  // Whether a drain that finds nothing queued gets the last reading again, as a working sensor in a
  // hand that is not moving gives. Off, the sensor has gone silent.
  void Stream(bool on) { streaming_ = on; }

  // Makes `Start` refuse with this code, though the sensor says it is there. `Ok` lifts it.
  void RefuseStart(StatusCode code) { start_refusal_ = code; }

  int32_t RequestedHz() const { return requested_hz_; }
  bool Running() const { return running_; }

 private:
  MotionCapability capability_;
  std::deque<ImuSample> pending_;
  bool streaming_ = false;
  ImuSample last_;
  bool running_ = false;
  StatusCode start_refusal_ = StatusCode::Ok;
  int32_t requested_hz_ = 0;
};

// What the contract suite asks of any sensor, answered for this one.
struct FakeMotionSensorAccessFactory {
  static std::unique_ptr<IMotionSensorAccess> Create() {
    auto sensor = std::make_unique<FakeMotionSensorAccess>();
    sensor->EnqueueSpin(8, 10'000'000, 0.5);
    return sensor;
  }
  static std::unique_ptr<IMotionSensorAccess> CreateWithoutSensor() {
    return std::make_unique<FakeMotionSensorAccess>(MotionCapability::None);
  }
  static void Feed(IMotionSensorAccess& sensor, const ImuSample& sample) {
    static_cast<FakeMotionSensorAccess&>(sensor).Enqueue(sample);
  }
};

}  // namespace sphanorama
