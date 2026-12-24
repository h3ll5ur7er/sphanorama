#pragma once

#include "sphanorama/resource_access/camera_access.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama::bridge {

// ICameraAccess over the camera the page opened before it asked the core to begin (ADR 0014). The
// page sends what the camera shows before each tick, and the worker's host reads the pixels when
// this asks (ADR 0099).
//
// It holds the frame store because the frame it answers is an allocation there (ADR 0021).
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
