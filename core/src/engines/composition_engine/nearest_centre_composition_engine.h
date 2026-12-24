#pragma once

#include "sphanorama/engines/composition_engine.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// V8 — the preview, with each direction of the sphere coloured by the frame whose optical axis is
// nearest it among the frames that see it (ADR 0068). The nearest and not a blend, because a
// preview is there to show the registration: a rotation a degree out is a step between two frames
// here, and a blend would draw it as blur.
//
// A pixel takes the mean of what it covers of that frame, about three of its pixels each way on a
// phone, and not the one under its middle: the preview is also the picture that is exported.
class NearestCentreCompositionEngine final : public ICompositionEngine {
 public:
  explicit NearestCentreCompositionEngine(IFrameStoreAccess& frames) : frames_(frames) {}

  Status PaintPreview(const GlobalSolution& solution, std::span<const FrameRef> frames,
                      int32_t maxWidth, int32_t rows, PreviewDraft& draft) override;

 private:
  IFrameStoreAccess& frames_;
};

}  // namespace sphanorama
