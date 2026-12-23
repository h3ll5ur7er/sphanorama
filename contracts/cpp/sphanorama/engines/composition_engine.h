#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include "sphanorama/types.h"

namespace sphanorama {

// A preview part of the way to being painted, which its caller keeps between two calls, since an
// engine holds no state (ADR 0016). Empty, it is one not begun. The caller reads `preview` and
// `finished`, and the rest is what the engine goes on from.
struct PreviewDraft {
  // The caller's to `Forget` from the call that first names it, whatever that call or a later one
  // answers, and to release first if a refused call left it pinned. A picture only once `finished`:
  // until then its bytes also say which frame colours what.
  FrameRef preview;
  bool finished = false;

  // The rows of the picture that have a pixel of one frame, none where the last is before the first.
  struct Rows {
    int32_t first = 0;
    int32_t last = -1;
  };
  std::vector<Rows> coloured;
  int32_t rowsSettled = 0;
  size_t framesPainted = 0;
};

// V8 — how pixels become one image.
//
// It is handed the frames, `frames[i]` being the frame of `solution.frames[i]`: a `GlobalSolution`
// names its frames by `FrameId`, and only the `FrameRef` the store gave out reaches a pixel
// (ADR 0068). The frames stay the caller's.
class ICompositionEngine {
 public:
  virtual ~ICompositionEngine() = default;

  // One more piece of the whole sphere as an equirectangular `RGBA8` picture, twice as wide as high
  // and no wider than `maxWidth`, in the convention of `utilities/equirect.h`. Alpha is 0 where no
  // frame looks.
  //
  // Called with an empty draft and then again, everything else the same, until the draft is
  // `finished`. Each call settles which frame colours the pixels of the next `rows` rows, and once
  // all are settled, paints one frame, so a frame is read once (ADR 0098). Between two calls
  // nothing is pinned, and every frame is in the tier it was found in.
  //
  //   InvalidArgument  frames, a lens or a draft that do not fit the solution
  //   Unsupported      a frame that is not `RGBA8`
  //
  // Otherwise the store's own status, for one where a frame is gone since the last call. After a
  // refusal the frame being read may still be pinned, or out of its tier: that is the caller's to
  // put right.
  virtual Status PaintPreview(const GlobalSolution&, std::span<const FrameRef> frames,
                              int32_t maxWidth, int32_t rows, PreviewDraft& draft) = 0;
};

}  // namespace sphanorama
