#include "runtime.h"

#include "export.h"
#include "resource_access/frame_store_access/stored_photo.h"
#include "resource_access/motion_sensor_access/motion_sample_layout.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten/em_js.h>
#include <emscripten/heap.h>

#include <chrono>
#include <cmath>
#include <random>

#include "heap_budget.h"
#endif

namespace sphanorama::bridge {

#if defined(__EMSCRIPTEN__)
namespace {

// clang-format off: JavaScript, in which `===` would come out as `== =`
// The device's RAM in **gibibytes**, coarsely and at most 8, or 0 where the browser does not say.
// Chromium does.
//
// `navigator` is asked for and not assumed: whatever an EM_JS body throws ends the core (ADR 0091),
// and a hint is not worth a core that never boots.
EM_JS(double, host_device_memory_gib, (), {
  if (typeof navigator === 'undefined') return 0;
  const reported = navigator.deviceMemory;
  return typeof reported === 'number' && Number.isFinite(reported) && reported > 0 ? reported : 0;
});
// clang-format on

}  // namespace

int64_t Runtime::BrowserHeapCeilingBytes() {
  // Checked before the cast, which is undefined for what an int64_t cannot hold. The bound only has
  // to be far above what the browser can say.
  constexpr double kImplausibleGiB = 1024.0;
  const double gib = host_device_memory_gib();
  const bool usable = std::isfinite(gib) && gib > 0.0 && gib < kImplausibleGiB;
  const int64_t deviceMemory =
      usable ? static_cast<int64_t>(gib * static_cast<double>(1ll << 30)) : 0;
  return ChooseHeapCeiling(deviceMemory, static_cast<int64_t>(emscripten_get_heap_max()));
}

// The clock's seconds above twenty random bits, as project ids are drawn (ADR 0081): above every
// identity of an earlier page, which issues far fewer than a million a second, and apart from those of
// a tab opened in the same one. Below 2^52, where a store stops counting, until the year 2106.
uint64_t Runtime::FirstFrame() {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  const auto seconds =
      static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(now).count());
  constexpr uint64_t kDraw = uint64_t{1} << 20;
  return (seconds % (uint64_t{1} << 32)) * kDraw + std::random_device{}() % kDraw + 1;
}
#endif

Runtime& Runtime::Instance() {
  static Runtime runtime;
  return runtime;
}

}  // namespace sphanorama::bridge

// The motion layout this core reads, asked by the worker at boot, so that a page that writes
// another refuses before it opens the camera and not at `Begin` (ADR 0074). Here because only the
// composition root may name a port's layout.
extern "C" SPH_EXPORT int32_t sph_motion_sample_layout() {
  return sphanorama::bridge::kMotionSampleLayout;
}

// What a photo takes on the disk, so that the page can say before a capture whether there is room
// for one. Here for the same reason.
extern "C" SPH_EXPORT int32_t sph_photo_bytes_per_megapixel() {
  return static_cast<int32_t>(sphanorama::PackedPhotoBytes(1000, 1000));
}
