#pragma once

#include "sphanorama/resource_access/camera_access.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama::bridge {

// ICameraAccess backed by the camera the page already opened.
//
// Open, preview and locks are synchronous reads and writes of state the page established before
// the core was asked to begin (ADR 0014) — so the manager can plan against a real lens.
//
// There is no burst verb left to not fit: CaptureSessionManager paces a burst over
// PeekPreviewFrame, one frame per tick of the loop the page is already running (ADR 0018). What
// remains is a single frame, and the page keeps that resident like everything else here: it
// grabs one from the viewfinder and transfers the buffer to the worker, where this reads it
// (ADR 0021).
//
// It holds the frame store because a `FrameRef` is a handle into one and every implementation of
// this contract needs somewhere to put a frame — the native fake included. That is a port
// depending on a port, sanctioned narrowly in ADR 0021 rather than worked around.
class BrowserCameraAccess final : public ICameraAccess {
 public:
  explicit BrowserCameraAccess(IFrameStoreAccess& frames) : frames_(frames) {}

  Result<CameraCapabilities> Open(const CameraOpenSpec& spec) override;
  Result<CameraCapabilities> Capabilities() override;
  Status StartPreview() override;
  Status StopPreview() override;
  Result<FrameRef> PeekPreviewFrame() override;
  Status SetLocks(bool exposure, bool whiteBalance, bool focus) override;
  Status Close() override;

 private:
  // Whether the core has the camera, and the page still does.
  bool IsOpen() const;

  IFrameStoreAccess& frames_;
  // The page opens its camera and plays its viewfinder before the core asks for either, so what the
  // core asked for is remembered here. Without these the port would answer calls the contract refuses
  // until `Open` and `StartPreview`.
  bool opened_ = false;
  bool previewing_ = false;
};

}  // namespace sphanorama::bridge
