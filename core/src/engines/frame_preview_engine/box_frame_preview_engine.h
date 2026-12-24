#pragma once

#include <cstdint>

#include "sphanorama/engines/frame_preview_engine.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// V16 — averages whole blocks of pixels. An average, because taking every tenth pixel turns a
// texture into moiré and makes two frames of one wall look different; whole blocks, because a strip
// needs a recognisable frame and interpolation is one more thing to get wrong.
//
// `NV12` and `I420` are refused. Their luma could be read, but a grey preview of a colour frame is
// a wrong answer that looks right, and their colour would need an upsample and a matrix invented
// here.
class BoxFramePreviewEngine final : public IFramePreviewEngine {
 public:
  explicit BoxFramePreviewEngine(IFrameStoreAccess& frames) : frames_(frames) {}

  Result<FramePreview> Reduce(const FrameRef& frame, int32_t maxEdge) override;

 private:
  IFrameStoreAccess& frames_;
};

}  // namespace sphanorama
