#pragma once

#include "sphanorama/engines/composition_engine.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// V8 — the preview. The detail of each direction comes from the frame whose optical axis is nearest it
// among the frames that see it well (ADR 0068), and two frames change over within a few pixels, so that
// what parallax moved is not seen twice. How bright a direction is, and which colour, comes from all of
// the frames that see it and changes slowly from one to the next (ADR 0111).
//
// A pixel takes the mean of what it covers of a frame, about three of its pixels each way on a phone,
// and not the one under its middle: the preview is also the picture that is exported (ADR 0101).
class NearestCentreCompositionEngine final : public ICompositionEngine {
 public:
  explicit NearestCentreCompositionEngine(IFrameStoreAccess& frames) : frames_(frames) {}

  Status Glance(const FrameRef& frame, PreviewDraft& draft) override;
  Status PaintPreview(const GlobalSolution& solution, std::span<const FrameRef> frames,
                      int32_t maxWidth, PreviewDraft& draft) override;

 private:
  IFrameStoreAccess& frames_;
};

}  // namespace sphanorama
