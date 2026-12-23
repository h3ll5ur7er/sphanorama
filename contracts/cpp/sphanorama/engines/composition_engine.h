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

  // The whole sphere, small and at once, for a person to look at while the tiles are made — and
  // for a test to look at, since a rotation a degree out shows here as a step where two frames
  // meet.
  //
  // An equirectangular `RGBA8` frame twice as wide as it is high, the largest such no wider than
  // `maxWidth`, in the convention `utilities/equirect.h` states. Alpha is coverage: 255 where some
  // frame sees the direction and 0, with black, where none does — a gap in a capture is not a
  // colour. **It belongs to the caller**, who must `Forget` it.
  //
  // `gains` may be empty, meaning none; otherwise it names the solution's frames in the solution's
  // order, each gain finite and above zero, and multiplies that frame's colour.
  //
  // Each frame is read on its own and put back in the tier it was found in, so the preview of a
  // sphere larger than the heap can still be made: what it holds at once is one frame and the
  // answer. A frame that colours none of the preview is not read at all, so nothing below that is
  // learnt by reading — its tier, its pin, its bytes — is asked of it.
  //
  // `InvalidArgument` for frames that are not the solution's in its order, a frame another size
  // than the solution's lens and than that lens turned a quarter, or turned under a lens that
  // cannot turn (`LensForFrame`, ADR 0082), a handle naming the id the answer is then given — one
  // the store had not issued when the call began, which would otherwise be read as the answer — a
  // handle whose stride is shorter than its row or whose rows run past what the store holds for
  // it, a lens that cannot project when there is a frame to project, a rotation that is not one,
  // gains that do not name the frames or are not figures, 65,536 frames or more, and a `maxWidth`
  // under 2;
  // `Unsupported` for a frame that is not `RGBA8`; `Internal` for an answer the store describes as
  // another format or shape than was asked; the store's own status when it cannot say a frame's
  // tier, pin it, release it or put it back, or allocate the answer — which for any other id the
  // store does not hold is its `NotFound`, where that frame is read.
  //
  // A refusal gives the answer back, and its value names no frame. When the store will not take
  // the answer back, the refusal says so and its value is the answer, for the caller to release if
  // `ResidencyOf` says it is still `HeapPinned`, and then to forget — nothing else can name it to
  // the store. So a caller that returns a refusal's status without looking at its value leaks it.
  // A frame handed in that the store would not release is left pinned by this call, and out of its
  // tier unless it was found pinned. The refusal's detail names the frame, by its place in the
  // solution and its id, and the tier to put it back in — for a person reading it, since a detail
  // is never parsed. A caller that means to recover by program asks each frame's tier before the
  // call and holds no pins of its own on them during it. After a refusal, a frame whose tier has
  // changed is out of place — one the store would not release reads `HeapPinned`, one it would
  // not put back reads the tier it was faulted into — and is released if it reads `HeapPinned`,
  // then put back in the tier it had.
  virtual Result<FrameRef> RenderPreview(const GlobalSolution&, std::span<const FrameRef> frames,
                                         const GainMap&, int32_t maxWidth) = 0;
};

}  // namespace sphanorama
