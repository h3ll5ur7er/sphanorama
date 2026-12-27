#pragma once

#include <cstdint>
#include <span>

#include "sphanorama/engines/composition_engine.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// A preview painted to its end. It is the caller's to forget. A refused one is forgotten here,
// released first where the refusal left it pinned.
inline Result<FrameRef> WholePreview(ICompositionEngine& engine, IFrameStoreAccess& store,
                                     const GlobalSolution& solution,
                                     std::span<const FrameRef> frames, int32_t maxWidth) {
  PreviewDraft draft;
  Status painted;
  for (const FrameRef& frame : frames) {
    if (painted.ok()) painted = engine.Glance(frame, draft);
  }
  while (painted.ok() && !draft.finished) {
    painted = engine.PaintPreview(solution, frames, maxWidth, draft);
  }
  if (painted.ok()) return Ok(draft.preview);
  if (draft.preview.id.valid()) {
    const Result<Residency> tier = store.ResidencyOf(draft.preview);
    if (tier.ok() && tier.value == Residency::HeapPinned) (void)store.Release(draft.preview);
    (void)store.Forget(draft.preview);
  }
  return painted;
}

}  // namespace sphanorama
