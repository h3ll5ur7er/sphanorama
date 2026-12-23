#pragma once

#include "sphanorama/resource_access/camera_access.h"

namespace sphanorama {

// For a core that no page holds, and so without a camera. It refuses, because blank frames would
// look like a capture that works.
class NullCameraAccess final : public ICameraAccess {
 public:
  Result<CameraCapabilities> Open(const CameraOpenSpec& spec) override;
  Result<CameraCapabilities> Capabilities() override;
  Status StartPreview() override;
  Status StopPreview() override;
  Result<FrameRef> PeekPreviewFrame() override;
  Status SetLocks(bool exposure, bool whiteBalance, bool focus) override;
  Status Close() override;
};

}  // namespace sphanorama
