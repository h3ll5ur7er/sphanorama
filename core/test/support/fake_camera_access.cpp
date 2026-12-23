#include "support/fake_camera_access.h"

#include <algorithm>

namespace sphanorama {
namespace {
constexpr const char* kComponent = "FakeCameraAccess";
constexpr int32_t kWidth = 32;
constexpr int32_t kHeight = 24;
}  // namespace

FakeCameraAccess::FakeCameraAccess(std::shared_ptr<IFrameStoreAccess> store)
    : store_(store ? std::move(store) : std::make_shared<MemoryFrameStoreAccess>(1 << 22)) {
  capabilities_.maxWidth = kWidth;
  capabilities_.maxHeight = kHeight;
  capabilities_.horizontalFovDeg = 66.0;
  capabilities_.verticalFovDeg = 50.0;
  capabilities_.supportsExposureLock = true;
  capabilities_.supportsFocusLock = true;
  capabilities_.maxBurstFps = 30.0;
}

Result<CameraCapabilities> FakeCameraAccess::Open(const CameraOpenSpec&) {
  // Counted before the refusal, because the count is about what was asked of the device rather
  // than what it gave back: a refused open has already raised the prompt.
  ++opens_;
  if (fail_open_) {
    return Err<CameraCapabilities>(StatusCode::CameraUnavailable, kComponent,
                                   "no usable camera");
  }
  open_ = true;
  return Ok(capabilities_);
}

Status FakeCameraAccess::StartPreview() {
  if (!open_) return Fail(StatusCode::FailedPrecondition, kComponent, "camera is not open");
  if (fail_preview_) {
    return Fail(StatusCode::CameraUnavailable, kComponent, "the preview would not start");
  }
  previewing_ = true;
  return Status::Ok();
}

Status FakeCameraAccess::StopPreview() {
  previewing_ = false;
  return Status::Ok();
}

Result<FrameRef> FakeCameraAccess::PeekPreviewFrame() {
  if (!previewing_) {
    return Err<FrameRef>(StatusCode::FailedPrecondition, kComponent, "preview is not running");
  }
  if (late_ > 0) {
    --late_;
    return Err<FrameRef>(StatusCode::CameraUnavailable, kComponent, "no frame grabbed yet");
  }
  auto allocated = store_->Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  if (!allocated.ok()) return allocated;

  // Distinct content per frame, so a selection test can tell which one survived.
  auto pinned = store_->Pin(allocated.value);
  if (!pinned.ok()) return pinned.status;
  std::fill(pinned.value.begin(), pinned.value.end(), next_fill_++);
  if (auto released = store_->Release(allocated.value); !released.ok()) return released;

  ++frames_taken_;
  return allocated;
}

Status FakeCameraAccess::SetLocks(bool exposure, bool whiteBalance, bool focus) {
  if (!open_) return Fail(StatusCode::FailedPrecondition, kComponent, "camera is not open");
  const Locks asked{exposure, whiteBalance, focus};
  // A refused write changes nothing, whichever way it went.
  if (asked == Locks{} && fail_unlock_) {
    return Fail(StatusCode::CameraUnavailable, kComponent, "the track refused to drop its locks");
  }
  if ((exposure && refused_.exposure) || (whiteBalance && refused_.whiteBalance) ||
      (focus && refused_.focus)) {
    return Fail(StatusCode::FailedPrecondition, kComponent, "the camera did not take these locks");
  }
  held_ = asked;
  return Status::Ok();
}

Status FakeCameraAccess::Close() {
  if (fail_close_) {
    return Fail(StatusCode::CameraUnavailable, kComponent, "the device would not release");
  }
  open_ = false;
  previewing_ = false;
  held_ = Locks{};
  return Status::Ok();
}

}  // namespace sphanorama
