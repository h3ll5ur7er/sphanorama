#pragma once

#include <emscripten/emscripten.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "resource_access/camera_access/browser_camera_access.h"
#include "resource_access/export_access/browser_export_access.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "resource_access/frame_store_access/opfs_spill_sink.h"
#include "resource_access/motion_sensor_access/browser_motion_sensor_access.h"
#include "resource_access/project_store_access/browser_project_store_access.h"
#include "support/fake_export_access.h"

namespace sphanorama::platform {

// The browser's ports for the contract suites of core/test/resource_access, which include this as
// PLATFORM_PORTS. Each is made over a fresh page: `Module.page`, which bridge/test/page.mjs makes out of
// the hosts the worker installs.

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
  static bool IsOn(ICameraAccess&) {
    return EM_ASM_INT({ return Module.page.cameraIsOn(); }) != 0;
  }
  static bool IsLocked(ICameraAccess&) {
    return EM_ASM_INT({ return Module.page.cameraIsLocked(); }) != 0;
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
    // clang-format off: JavaScript, in which `=>` would come out as `= >`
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
    // clang-format on
  }
};

struct ExportAccessFactory {
  static std::unique_ptr<IExportAccess> Create(bool canShare) {
    EM_ASM({ Module.page.openExports(!!$0); }, canShare);
    return std::make_unique<bridge::BrowserExportAccess>();
  }
  static std::vector<FakeExportAccess::Artifact> Taken(IExportAccess&) {
    std::vector<FakeExportAccess::Artifact> taken(
        static_cast<size_t>(EM_ASM_INT({ return Module.page.files().length; })));
    for (size_t i = 0; i < taken.size(); ++i) {
      const auto text = [i](int32_t which) {
        const int32_t length = EM_ASM_INT({ return Module.page.textOf($0, $1).length; }, i, which);
        std::string value(static_cast<size_t>(length), '\0');
        EM_ASM({ HEAPU8.set(Module.page.textOf($0, $1), $2); }, i, which, value.data());
        return value;
      };
      taken[i].filename = text(0);
      taken[i].mimeType = text(1);
      taken[i].shared = EM_ASM_INT({ return Module.page.files()[$0].share; }, i) != 0;
      taken[i].bytes.resize(
          static_cast<size_t>(EM_ASM_INT({ return Module.page.files()[$0].bytes.length; }, i)));
      EM_ASM({ HEAPU8.set(Module.page.files()[$0].bytes, $1); }, i, taken[i].bytes.data());
    }
    return taken;
  }
};

struct ProjectStoreAccessFactory {
  static std::unique_ptr<IProjectStoreAccess> Create() {
    EM_ASM({ Module.page.openDocuments(); });
    return std::make_unique<bridge::BrowserProjectStoreAccess>();
  }
  static void FailSaves(IProjectStoreAccess&) {
    EM_ASM({ Module.page.fillDatabase(); });
  }
};

// The browser's sink over a disk of its own, and what a test asks of it beside: the same names as
// `FakeSpillSink`, answered from the disk rather than from what the page remembers. It has none for what
// this sink never does, which is to lose a photo with a refused write.
class SpillSink final : public ISpillSink {
 public:
  // Open on a project from the start, as the fake is.
  SpillSink() {
    EM_ASM({ Module.page.openFiles(); });
    (void)Open(ProjectId{1});
  }

  Status Write(uint64_t frame, std::span<const uint8_t> bytes, uint64_t hash) override {
    return port_.Write(frame, bytes, hash);
  }
  Result<uint64_t> Read(uint64_t frame, std::span<uint8_t> bytes) override {
    return port_.Read(frame, bytes);
  }
  Result<bool> Has(uint64_t frame, int64_t size) override { return port_.Has(frame, size); }
  Status Drop(uint64_t frame) override { return port_.Drop(frame); }
  Status Open(ProjectId project) override { return port_.Open(project); }
  Status Remove(ProjectId project) override { return port_.Remove(project); }
  Result<bool> HasPhotosOf(ProjectId project) override { return port_.HasPhotosOf(project); }

  // The page is gone and the next one starts, with the same project open.
  void Reload(ProjectId project) {
    EM_ASM({ Module.page.reload(); });
    (void)Open(project);
  }

  bool Holds(uint64_t frame) const { return SizeOf(frame) >= 0; }
  std::vector<uint8_t> Held(uint64_t frame) const {
    std::vector<uint8_t> bytes(static_cast<size_t>(SizeOf(frame)));
    EM_ASM({ HEAPU8.set(Module.page.photo($0), $1); }, static_cast<double>(frame), bytes.data());
    return bytes;
  }
  size_t HeldCount(ProjectId project) const {
    return static_cast<size_t>(
        EM_ASM_INT({ return Module.page.photosOf($0); }, static_cast<double>(project.value)));
  }
  int Writes() const {
    return EM_ASM_INT({ return Module.page.writes(); });
  }
  int Drops() const {
    return EM_ASM_INT({ return Module.page.drops(); });
  }

  void Damage(uint64_t frame) {
    EM_ASM({ Module.page.photo($0)[0] ^= 1; }, static_cast<double>(frame));
  }
  void ForgetHash(uint64_t frame) { (void)port_.Write(frame, Held(frame), 0); }
  void FailWrites(bool fail) {
    EM_ASM({ Module.page.fillDisk($0); }, fail);
  }
  void FailReads(bool fail) {
    EM_ASM({ Module.page.breakPhotos($0); }, fail);
  }
  void FailHas(bool fail) { FailReads(fail); }
  void FailDrops(bool fail) {
    EM_ASM({ Module.page.refuseNextChange($0); }, fail);
  }
  void FailOpens(bool fail) {
    EM_ASM({ Module.page.holdFilesElsewhere($0); }, fail);
  }
  // It looks once, when it starts, so this starts it again.
  void FailHasPhotos(bool fail) {
    EM_ASM(
        {
          Module.page.breakLooks($0);
          Module.page.reload();
        },
        fail);
  }
  // Another tab has the project open; or, for the one open here, the disk refuses.
  void FailRemoves(bool fail) {
    FailOpens(fail);
    FailDrops(fail);
  }

 private:
  static int SizeOf(uint64_t frame) {
    return EM_ASM_INT(
        {
          const photo = Module.page.photo($0);
          return photo ? photo.length : -1;
        },
        static_cast<double>(frame));
  }

  bridge::OpfsSpillSink port_;
};

struct FrameStoreAccessFactory {
  using Sink = SpillSink;
  // The ceiling that the native suite has, for the same reason.
  static std::unique_ptr<MemoryFrameStoreAccess> Create(Sink* sink) {
    return std::make_unique<MemoryFrameStoreAccess>(1 << 20, sink);
  }
};

}  // namespace sphanorama::platform
