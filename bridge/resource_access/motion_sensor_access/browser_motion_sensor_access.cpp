#include "resource_access/motion_sensor_access/browser_motion_sensor_access.h"

#include <emscripten/emscripten.h>

#include <algorithm>
#include <vector>

#include "resource_access/motion_sensor_access/motion_sample_layout.h"

namespace sphanorama::bridge {
namespace {

constexpr const char* kComponent = "BrowserMotionSensorAccess";

// clang-format off: JavaScript, in which `===` would come out as `== =`
// An index into MotionCapability, in the order the contract has. `None` from a page that writes
// another layout or names none, so that `Begin` refuses in the words a missing sensor has
// (ADR 0044) rather than start a capture whose motion never arrives.
EM_JS(int32_t, host_motion_capability, (int32_t layout), {
  const host = Module.sphHost;
  if (!host || host.motionSampleLayout !== layout) return 0;
  const order = ['None', 'OrientationOnly', 'GyroAccel', 'GyroAccelMag'];
  const index = order.indexOf(host.motionCapability(layout));
  return index < 0 ? 0 : index;
});

EM_JS(int32_t, host_motion_drain,
      (double* out, int32_t maxSamples, int32_t stride, int32_t layout), {
  const host = Module.sphHost;
  if (!host || !host.motionDrain) return 0;
  // The host answers none to a core that reads another layout.
  const flat = host.motionDrain(maxSamples, layout);
  // More than there is room for would be written past the end.
  const room = maxSamples * stride;
  if (flat.length > room) return 0;
  // HEAPF64 is read fresh, since Emscripten replaces the view when memory grows.
  Module.HEAPF64.set(flat, out >> 3);
  return flat.length / stride;
});

EM_JS(void, host_motion_reset, (), {
  const host = Module.sphHost;
  if (host && host.resetMotion) host.resetMotion();
});
// clang-format on

}  // namespace

Result<MotionCapability> BrowserMotionSensorAccess::Capabilities() {
  return Ok(static_cast<MotionCapability>(host_motion_capability(kMotionSampleLayout)));
}

Status BrowserMotionSensorAccess::Start(int32_t requestedHz) {
  if (requestedHz <= 0) {
    return Fail(StatusCode::InvalidArgument, kComponent, "sample rate must be positive");
  }
  // The page started the sensor before it began a session.
  if (host_motion_capability(kMotionSampleLayout) == 0) {
    return Fail(StatusCode::SensorUnavailable, kComponent, "the page reports no motion sensors");
  }
  running_ = true;
  return Status::Ok();
}

Result<int32_t> BrowserMotionSensorAccess::Drain(std::span<ImuSample> out) {
  if (!running_) {
    return Err<int32_t>(StatusCode::FailedPrecondition, kComponent, "sensor is not running");
  }
  if (out.empty()) return Ok(0);

  // One call a drain and not one a field: eighteen a sample at 60 Hz would cost more than the
  // samples are worth.
  std::vector<double> flat(out.size() * kDoublesPerSample);
  const int32_t count =
      host_motion_drain(flat.data(), static_cast<int32_t>(out.size()),
                        static_cast<int32_t>(kDoublesPerSample), kMotionSampleLayout);
  if (count <= 0) return Ok(0);

  const auto taken = std::min(static_cast<size_t>(count), out.size());
  return Ok(static_cast<int32_t>(
      DecodeImuSamples(std::span<const double>(flat.data(), taken * kDoublesPerSample), out)));
}

Status BrowserMotionSensorAccess::Stop() {
  running_ = false;
  // What is left describes a pose nobody asked for, and would start the next session looking the
  // wrong way.
  host_motion_reset();
  return Status::Ok();
}

}  // namespace sphanorama::bridge
