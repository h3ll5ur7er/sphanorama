#pragma once
#include <cstdint>
#include "sphanorama/types.h"

namespace sphanorama {

// The longest edge a preview may be asked for. At four bytes a pixel a 4:3 one of 256 is 192 KB and
// a cell's eight are 1.5 MB, where a phone may give all frames 128 MB (ADR 0023). More is refused
// and not clamped, or a caller that wanted a full frame would not hear that it got less.
constexpr int32_t kFramePreviewMaxEdge = 256;

// V16 — how a frame the core holds is made small enough to look at: by what factor, through what
// filter and into what format. It varies with the screen and with what the crossing costs
// (ADR 0038).
class IFramePreviewEngine {
 public:
  virtual ~IFramePreviewEngine() = default;

  // A copy of `frame` in `RGBA8`, its shape kept and its long edge at most `maxEdge`. One already
  // inside that comes back at its own size, since this never enlarges.
  //
  // `InvalidArgument` for a `maxEdge` outside 1 to `kFramePreviewMaxEdge`, `Unsupported` for a
  // format whose colour it cannot read, and otherwise what the frame store answered. The frame is
  // let go on every path.
  virtual Result<FramePreview> Reduce(const FrameRef& frame, int32_t maxEdge) = 0;
};

}  // namespace sphanorama
