#pragma once

#include <cstdint>
#include <limits>
#include <span>

#include "sphanorama/engines/composition_engine.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// A preview painted to its end, for the tests that ask about the picture and not about its pieces. The
// caller's to forget; a refused one is forgotten here, released first where the refusal left it pinned.
inline Result<FrameRef> WholePreview(ICompositionEngine& engine, IFrameStoreAccess& store,
                                     const GlobalSolution& solution,
                                     std::span<const FrameRef> frames, int32_t maxWidth,
                                     int32_t rows = std::numeric_limits<int32_t>::max()) {
  PreviewDraft draft;
  Status painted;
  while (painted.ok() && !draft.finished) {
    painted = engine.PaintPreview(solution, frames, maxWidth, rows, draft);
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
