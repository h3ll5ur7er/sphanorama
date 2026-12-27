#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include "sphanorama/types.h"

namespace sphanorama {

// How bright and which colour a frame is, block by block: a few thousand numbers for a million pixels.
// Which exposure a frame is painted with depends on every frame beside it, and only one frame at a time
// fits in memory, so this is what stands for the others.
struct FrameGlance {
  struct Block {
    // The natural logarithm of the light that the block's mean level stands for, red, green and blue.
    // In a logarithm another exposure is the same step wherever it was bright or dark.
    float light[3] = {};
    // The share of the block that is not burnt out. A pixel that is says only that there was more.
    float trust = 0;
    // The brightest pixel of those that are not, in its brightest colour. A logarithm too.
    float brightest = 0;
  };
  FrameId frame;
  int32_t columns = 0;
  int32_t rows = 0;
  std::vector<Block> blocks;  // row by row
};

// How the frames of a preview are evened out.
struct FrameExposures {
  // The logarithms of what each frame's light is multiplied by, red, green and blue, three to a frame,
  // so that where two of them look the same way they show the same.
  std::vector<double> gains;
  // How much of them the picture takes back about where each frame looks. Three to a frame again.
  std::vector<double> givenBack;
  // How much light the lens that they share loses towards the corners, as the logarithm of it there.
  double falloff = 0;
  // The brightest light that the picture has to show, as a logarithm: zero is what white was, and above
  // it all frames give up some of their white alike.
  double brightest = 0;
};

// A preview part of the way to being painted, which its caller keeps between two calls, since an
// engine holds no state (ADR 0016). Empty, it is one not begun. The caller reads `preview` and
// `finished`, and the rest is what the engine goes on from.
struct PreviewDraft {
  // The caller's to `Forget` from the call that first names it, whatever that call or a later one
  // answers, and to release first if a refused call left it pinned. A picture only once `finished`.
  FrameRef preview;
  bool finished = false;

  // Of every frame that `Glance` was asked about, in that order.
  std::vector<FrameGlance> glances;

  // The rest is worked out from geometry and the glances before the first frame is painted.
  FrameExposures exposures;
  // Which frame the detail comes from, at each corner of a mesh over the picture.
  std::vector<uint16_t> owners;
  // The rows of the mesh in which a frame has something to paint, none where the last is before the
  // first.
  struct Rows {
    int32_t first = 0;
    int32_t last = -1;
  };
  std::vector<Rows> coloured;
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

  // Takes down how bright a frame is, for a preview not begun. Asked of every frame that may be in the
  // preview, before the first `PaintPreview`. A call of its own, so that the caller can ask it while the
  // frame is in memory for something else, and the disk is not read again for it (ADR 0111).
  //
  //   Unsupported  a frame that is not `RGBA8`
  //
  // Otherwise as `PaintPreview`.
  virtual Status Glance(const FrameRef& frame, PreviewDraft& draft) = 0;

  // One more piece of the whole sphere as an equirectangular `RGBA8` picture, twice as wide as high
  // and no wider than `maxWidth`, in the convention of `utilities/equirect.h`. Alpha is 0 where no
  // frame looks. The frames are evened out in brightness and colour, and fade into each other
  // (ADR 0111).
  //
  // Called again, everything the same, until the draft is `finished`. The first call works out what
  // each frame gives to the picture, and each one after it paints one frame, so a frame is read once
  // (ADR 0098). Between two calls nothing is pinned, and every frame is in the tier it was found in.
  //
  //   InvalidArgument  frames, a lens or a draft that do not fit the solution, or a frame that was
  //                    not glanced at
  //   Unsupported      a frame that is not `RGBA8`
  //
  // Otherwise the store's own status, for one where a frame is gone since the last call. After a
  // refusal the frame being read may still be pinned, or out of its tier: that is the caller's to
  // put right.
  virtual Status PaintPreview(const GlobalSolution&, std::span<const FrameRef> frames,
                              int32_t maxWidth, PreviewDraft& draft) = 0;
};

}  // namespace sphanorama
