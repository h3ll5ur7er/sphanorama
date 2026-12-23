#pragma once

#include "sphanorama/engines/composition_engine.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// V8's first real answer: the preview, with each direction of the sphere coloured by the frame
// whose optical axis is nearest it among the frames that see it (ADR 0068).
//
// Nearest centre rather than a blend, because a preview's job is to show the registration, and a
// blend hides it: a rotation a degree out shows here as a step at the boundary between two frames,
// where a feather would draw it as a soft double image that reads as blur. And because where the
// registration is right there is nothing to hide — two frames of one scene agree, so the one chosen
// is the same colour either way.
//
// A pixel takes the mean of what it covers of that frame, about three of its pixels each way on a
// phone, and not the one under its middle: the preview is also the picture that is exported.
//
// It reads pixels and allocates the picture, so it holds `IFrameStoreAccess`, the one resource
// access an engine may touch (docs/03 §3.3 rule 5).
class NearestCentreCompositionEngine final : public ICompositionEngine {
 public:
  explicit NearestCentreCompositionEngine(IFrameStoreAccess& frames) : frames_(frames) {}

  Status PaintPreview(const GlobalSolution& solution, std::span<const FrameRef> frames,
                      int32_t maxWidth, int32_t rows, PreviewDraft& draft) override;

 private:
  IFrameStoreAccess& frames_;
};

}  // namespace sphanorama
