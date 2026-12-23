#pragma once

#include <emscripten/emscripten.h>

#include <array>
#include <memory>

#include "resource_access/camera_access/browser_camera_access.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "resource_access/motion_sensor_access/browser_motion_sensor_access.h"
#include "resource_access/project_store_access/browser_project_store_access.h"

namespace sphanorama::platform {

// The browser's ports for the contract suites of core/test/resource_access, which include this as
// PLATFORM_PORTS. Each is made over a fresh page: `Module.page`, which bridge/test/ports.mjs makes out
// of the hosts the worker installs.

struct CameraAccessFactory {
  static std::unique_ptr<ICameraAccess> Create() {
    EM_ASM({ Module.page.openCamera(); });
    Store() = std::make_unique<MemoryFrameStoreAccess>(1 << 22);
    return std::make_unique<bridge::BrowserCameraAccess>(*Store());
  }
  static IFrameStoreAccess& Frames(ICameraAccess&) { return *Store(); }
  static void HoldsOnly(ICameraAccess&, bool exposure, bool whiteBalance, bool focus) {
    EM_ASM({ Module.page.holdLocks($0, $1, $2); }, exposure, whiteBalance, focus);
  }
  static void HasNoPicture(ICameraAccess&) {
    EM_ASM({ Module.page.dropPicture(); });
  }
  static void EndStream(ICameraAccess&) {
    EM_ASM({ Module.page.endStream(); });
  }

 private:
  // The port borrows its store, and the suite is handed the port alone.
  static std::unique_ptr<MemoryFrameStoreAccess>& Store() {
    static std::unique_ptr<MemoryFrameStoreAccess> store;
    return store;
  }
};

struct MotionSensorAccessFactory {
  static std::unique_ptr<IMotionSensorAccess> Create() {
    auto sensor = CreateWithoutSensor();
    EM_ASM({ Module.page.grantMotion(); });
    for (int i = 0; i < 8; ++i) {
      ImuSample sample;
      sample.timestampNs = i * 10'000'000;
      Feed(*sensor, sample);
    }
    return sensor;
  }
  static std::unique_ptr<IMotionSensorAccess> CreateWithoutSensor() {
    EM_ASM({ Module.page.openMotion(); });
    return std::make_unique<bridge::BrowserMotionSensorAccess>();
  }
  // Named one by one, so that the only order of these numbers under test is the one the page writes
  // and the port reads.
  static void Feed(IMotionSensorAccess&, const ImuSample& sample) {
    const auto vector = [](const Vec3& v) { return std::array<double, 3>{v.x, v.y, v.z}; };
    const auto rate = vector(sample.angularVelocity);
    const auto acceleration = vector(sample.acceleration);
    const auto field = vector(sample.magneticField);
    const std::array<double, 4> attitude{sample.orientation.w, sample.orientation.x,
                                         sample.orientation.y, sample.orientation.z};
    EM_ASM({
      const vector = (at) => ({ x: HEAPF64[at >> 3], y: HEAPF64[(at >> 3) + 1], z: HEAPF64[(at >> 3) + 2] });
      const orientation = Object.assign({ w: HEAPF64[$8 >> 3] }, vector($8 + 8));
      Module.page.feed({
        timestampNs: $0, screenAngleDeg: $1,
        hasAngularVelocity: !!$2, angularVelocity: vector($3),
        acceleration: vector($4),
        hasMagnetometer: !!$5, magneticField: vector($6),
        hasOrientation: !!$7, orientation: orientation,
      });
    }, static_cast<double>(sample.timestampNs), sample.screenAngleDeg, sample.hasAngularVelocity,
       rate.data(), acceleration.data(), sample.hasMagnetometer, field.data(),
       sample.hasOrientation, attitude.data());
  }
};

struct ProjectStoreAccessFactory {
  static std::unique_ptr<IProjectStoreAccess> Create() {
    EM_ASM({ Module.page.openDocuments(); });
    return std::make_unique<bridge::BrowserProjectStoreAccess>();
  }
  static void FailSaves(IProjectStoreAccess&) {
    EM_ASM({ Module.page.fillDisk(); });
  }
};

}  // namespace sphanorama::platform
