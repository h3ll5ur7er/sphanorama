#include "resource_access/camera_access/browser_camera_access.h"

#include <emscripten/emscripten.h>

#include <cmath>
#include <string>

#include "sphanorama/wire.h"

namespace sphanorama::bridge {
namespace {

constexpr const char* kComponent = "BrowserCameraAccess";

// A metric that has to become a pixel count, or zero where it cannot: a cast of a double outside
// int32_t is undefined, and zero is how a browser that says nothing arrives too.
int32_t Pixels(double raw) {
  return wire::IsRepresentableInteger<int32_t>(raw) ? static_cast<int32_t>(raw) : 0;
}

// clang-format off: JavaScript, in which `===` would come out as `== =`
EM_JS(int32_t, host_camera_open, (), {
  return Module.sphHost && Module.sphHost.cameraOpen() ? 1 : 0;
});

// One number a call, rather than a second way to marshal a struct. Nothing checks that the two ends
// agree on an index: a field with no case here reads as zero, which is "the platform will not say".
EM_JS(double, host_camera_metric, (int32_t which), {
  const caps = Module.sphHost.cameraCapabilities();
  switch (which) {
    case 0: return caps.maxWidth;
    case 1: return caps.maxHeight;
    case 2: return caps.horizontalFovDeg;
    case 3: return caps.verticalFovDeg;
    case 4: return caps.supportsTorch ? 1 : 0;
    case 5: return caps.supportsExposureLock ? 1 : 0;
    case 6: return caps.supportsWhiteBalanceLock ? 1 : 0;
    case 7: return caps.supportsFocusLock ? 1 : 0;
    case 8: return caps.maxBurstFps;
    default: return 0;
  }
});

// Which locks the page confirmed are actually held, read back off the track (ADR 0022).
EM_JS(int32_t, host_camera_lock, (int32_t which), {
  const locks = Module.sphHost.cameraLocks();
  switch (which) {
    case 0: return locks.exposure ? 1 : 0;
    case 1: return locks.whiteBalance ? 1 : 0;
    case 2: return locks.focus ? 1 : 0;
    default: return 0;
  }
});

// Asks the page to put the locks back, and does not wait for it: a lock let go a little after its
// burst harms nothing (ADR 0022).
EM_JS(void, host_camera_release_locks, (), {
  const host = Module.sphHost;
  if (host && host.releaseCameraLocks) host.releaseCameraLocks();
});

EM_JS(void, host_camera_close, (), {
  const host = Module.sphHost;
  if (host && host.closeCamera) host.closeCamera();
});

// The shape of the picture sent for this tick, or zeroes where there is none. The first of these
// reads its pixels out of the browser's frame (ADR 0099).
EM_JS(int32_t, host_preview_metric, (int32_t which), {
  const frame = Module.sphHost.previewFrame();
  if (!frame) return 0;
  return which === 0 ? frame.width : frame.height;
});

// Copies the page's picture into the store's buffer, since the next picture replaces it while the
// manager still holds this one.
//
// Bounded by what the caller allocated: a picture swapped in since its shape was read would
// otherwise be written past the end.
EM_JS(int32_t, host_preview_copy, (uint8_t* into, int32_t expected), {
  const frame = Module.sphHost.previewFrame();
  if (!frame || frame.bytes.length !== expected) return 0;
  HEAPU8.set(frame.bytes, into);
  return 1;
});
// clang-format on

}  // namespace

namespace {

// One read for `Open` and `Capabilities`, so that they cannot answer differently (ADR 0045).
CameraCapabilities ReadCapabilities() {
  CameraCapabilities capabilities;
  capabilities.maxWidth = Pixels(host_camera_metric(0));
  capabilities.maxHeight = Pixels(host_camera_metric(1));
  // Both angles or neither, since they describe one lens. A property the page leaves out arrives as
  // NaN.
  const double horizontalFovDeg = host_camera_metric(2);
  const double verticalFovDeg = host_camera_metric(3);
  const bool angles = std::isfinite(horizontalFovDeg) && horizontalFovDeg > 0.0 &&
                      std::isfinite(verticalFovDeg) && verticalFovDeg > 0.0;
  capabilities.horizontalFovDeg = angles ? horizontalFovDeg : 0.0;
  capabilities.verticalFovDeg = angles ? verticalFovDeg : 0.0;
  capabilities.supportsTorch = host_camera_metric(4) != 0.0;
  // What the track says it can do. Most webcams have no manual exposure: the client then asks for
  // no lock, and the burst still fires.
  capabilities.supportsExposureLock = host_camera_metric(5) != 0.0;
  // Number 6 is a white-balance lock, which `CameraCapabilities` has no field for
  // (`docs/06-roadmap.md`).
  capabilities.supportsFocusLock = host_camera_metric(7) != 0.0;
  const double fps = host_camera_metric(8);
  capabilities.maxBurstFps = std::isfinite(fps) && fps > 0.0 ? fps : 0.0;
  return capabilities;
}

}  // namespace

bool BrowserCameraAccess::IsOpen() const {
  return opened_ && host_camera_open() != 0;
}

Result<CameraCapabilities> BrowserCameraAccess::Open(const CameraOpenSpec&) {
  // The page opens the camera, since a permission prompt cannot be waited for here.
  if (host_camera_open() == 0) {
    return Err<CameraCapabilities>(StatusCode::CameraUnavailable, kComponent,
                                   "the page has not opened a camera yet");
  }
  opened_ = true;
  return Ok(ReadCapabilities());
}

Result<CameraCapabilities> BrowserCameraAccess::Capabilities() {
  if (!IsOpen()) {
    return Err<CameraCapabilities>(StatusCode::FailedPrecondition, kComponent, "no camera open");
  }
  return Ok(ReadCapabilities());
}

Status BrowserCameraAccess::StartPreview() {
  if (!IsOpen()) {
    return Fail(StatusCode::FailedPrecondition, kComponent, "no camera open");
  }
  previewing_ = true;
  return Status::Ok();
}

Status BrowserCameraAccess::StopPreview() {
  previewing_ = false;
  return Status::Ok();
}

Result<FrameRef> BrowserCameraAccess::PeekPreviewFrame() {
  if (!IsOpen() || !previewing_) {
    return Err<FrameRef>(StatusCode::FailedPrecondition, kComponent, "preview is not running");
  }

  const int32_t width = host_preview_metric(0);
  const int32_t height = host_preview_metric(1);
  if (width <= 0 || height <= 0) {
    // Before the stream's first frame, or while a phone call has the camera. Nothing was called out
    // of order.
    return Err<FrameRef>(StatusCode::CameraUnavailable, kComponent,
                         "the page sent no picture for this tick");
  }

  // What a canvas gives back, so nothing is converted on the way (ADR 0021).
  auto allocated = frames_.Allocate(width, height, PixelFormat::RGBA8);
  if (!allocated.ok()) return allocated;

  auto pinned = frames_.Pin(allocated.value);
  if (!pinned.ok()) {
    (void)frames_.Forget(allocated.value);
    return pinned.status;
  }

  const bool copied =
      host_preview_copy(pinned.value.data(), static_cast<int32_t>(pinned.value.size())) != 0;
  const Status released = frames_.Release(allocated.value);

  if (!copied) {
    // The page changed the picture between the two reads. The zeroes allocated for it would be a
    // black frame that counts as a photo.
    (void)frames_.Forget(allocated.value);
    return Err<FrameRef>(StatusCode::CameraUnavailable, kComponent,
                         "the frame changed shape while it was being read");
  }
  if (!released.ok()) {
    (void)frames_.Forget(allocated.value);
    return released;
  }
  return allocated;
}

Status BrowserCameraAccess::SetLocks(bool exposure, bool whiteBalance, bool focus) {
  if (!IsOpen()) {
    return Fail(StatusCode::FailedPrecondition, kComponent, "camera is not open");
  }

  if (!exposure && !whiteBalance && !focus) {
    host_camera_release_locks();
    return Status::Ok();
  }

  // Taking a lock is not asked for here: the first frame of the burst is read soon after, and one
  // still being applied would have the photos differ by brightness. The page takes it before it
  // arms a burst, and this reads what it confirmed (ADR 0022).
  const bool haveExposure = host_camera_lock(0) != 0;
  const bool haveWhiteBalance = host_camera_lock(1) != 0;
  const bool haveFocus = host_camera_lock(2) != 0;

  if ((exposure && !haveExposure) || (whiteBalance && !haveWhiteBalance) || (focus && !haveFocus)) {
    // By name, since the caller may drop the missing one and fire without it.
    return Fail(StatusCode::FailedPrecondition, kComponent,
                std::string("the page has not confirmed these locks: ") +
                    (exposure && !haveExposure ? "exposure " : "") +
                    (whiteBalance && !haveWhiteBalance ? "whiteBalance " : "") +
                    (focus && !haveFocus ? "focus" : ""));
  }
  return Status::Ok();
}

Status BrowserCameraAccess::Close() {
  opened_ = false;
  previewing_ = false;
  // Stopping a track is synchronous. Without this the browser's indicator would say that the app is
  // still watching.
  host_camera_close();
  return Status::Ok();
}

}  // namespace sphanorama::bridge
