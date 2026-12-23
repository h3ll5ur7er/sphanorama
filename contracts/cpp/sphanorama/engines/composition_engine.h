#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V8 — how pixels become one image.
//
// It is handed the frames, `frames[i]` being the frame of `solution.frames[i]`: a `GlobalSolution`
// names its frames by `FrameId`, and only the `FrameRef` the store gave out reaches a pixel
// (ADR 0068). The frames stay the caller's.
class ICompositionEngine {
 public:
  virtual ~ICompositionEngine() = default;

  // The whole sphere as one small equirectangular `RGBA8` frame, twice as wide as high and no wider
  // than `maxWidth`, in the convention of `utilities/equirect.h`. Alpha is 0 where no frame sees a
  // direction. The answer belongs to the caller, who must `Forget` it. `gains` is empty, or names
  // the solution's frames in its order. Frames are read one at a time and put back in the tier
  // they were found in.
  //
  // `InvalidArgument` for frames, lenses or gains that do not fit the solution, `Unsupported` for
  // a frame that is not `RGBA8`, else the store's own status. After a refusal the frame being read
  // may still be pinned, or out of its tier, where the store would not take it back: that is the
  // caller's to put right. A refusal whose value names a frame is an answer the store would not take
  // back either: the caller releases it if pinned, then forgets it.
  virtual Result<FrameRef> RenderPreview(const GlobalSolution&, std::span<const FrameRef> frames,
                                         const GainMap&, int32_t maxWidth) = 0;
};

}  // namespace sphanorama
