#pragma once

#include <cstdint>
#include <vector>

#include "sphanorama/types/ids.h"

namespace sphanorama {

enum class PixelFormat : uint8_t { Unknown, RGBA8, BGRA8, NV12, I420, Gray8, EncodedJpeg };
enum class Residency  : uint8_t { HeapPinned, HeapEncoded, GpuTexture, Spilled };

// A handle, not a buffer. Pixel bytes never cross the boundary as a value.
//
// Deliberately carries no residency field: residency is store state, not frame identity. A copy
// of this handle taken before a spill would otherwise claim the bytes are still in the heap.
// Ask IFrameStoreAccess::ResidencyOf instead.
struct FrameRef {
  FrameId id;
  BufferId buffer;
  PixelFormat format = PixelFormat::Unknown;
  int32_t width = 0, height = 0, stride = 0;
  int64_t timestampNs = 0;
  // Build-graph fingerprinting — and **nothing populates it yet**, which is worth knowing before
  // anything is built on it. `Allocate` leaves it 0 and no other writer exists outside the generated
  // wire decoder, so a session serialised and restored carries 0 for every frame. The store's own
  // `ContentHash` answers a real hash for a resident or spilled frame (it computes one when a frame
  // is demoted). An *adopted* frame answers 0 — but only while it is still cold: `ContentHash`
  // returns the carried value for a spilled frame and hashes the bytes for a resident one, so the
  // first `Pin` faults the frame in and the answer silently becomes a real hash. A reviewer
  // measured that pair too: 0 adopted-and-cold, 11223140263402054339 after a pin, with no write in
  // between. `IFrameStoreAccess::ContentHash` carries the other half of this note.
  //
  // A reviewer measured the pair: 10201025586445714307 before a reload, 0 after. Nothing consumes it
  // today — the incremental build graph is Phase 3 — which is why this is a note rather than a fix.
  // But that graph's central invariant is "an incremental rebuild equals a full rebuild", and it is
  // going to be written against a field that is 0 for exactly the frames a retake is about.
  //
  // Two closures suggest themselves and **only one of them works**, which a reviewer had to say
  // after this note first offered them as equivalent. Populating the field — at `Allocate`, or
  // wherever the bytes first exist — closes it. Having `Adopt` refuse a 0, the way it already
  // refuses a 0 `id`, does not: `ContentHash` branches on *residency*, so a cold frame and a
  // faulted-in one still answer differently whatever value was carried. That residency branch is
  // the third shape the decision has, and it is named on `IFrameStoreAccess::ContentHash`.
  uint64_t contentHash = 0;
};

// A frame reduced to something a screen can take — and the one place pixel bytes are a value in
// a contract rather than a handle.
//
// The rule they are an exception to is a rule about cost. A `FrameRef` exists so that a
// 1280x960 RGBA frame — 4.9 MB, and eight of them in a cell — is never serialised by value; a
// review strip handed the frames themselves would move 39 MB across the boundary and hold it in
// the page, against a browser heap ceiling of 128 MB (ADR 0023). The reduction is what pays that
// bill: at a long edge of 128 this is 48 KB, three orders of magnitude down, and the reason for
// the handle no longer applies. What a handle *cannot* do is the thing needed here — the page has
// no frame store to resolve one against, and `IFrameStoreAccess::Pin` reaches no further than the
// core (ADR 0038).
//
// Always `RGBA8` and tightly packed, so the stride is `width * 4` and there is nothing to decode:
// a browser can hand these straight to `ImageData` and a canvas.
struct FramePreview {
  FrameId frame;
  int32_t width = 0, height = 0;
  PixelFormat format = PixelFormat::RGBA8;
  std::vector<uint8_t> pixels;
};

}  // namespace sphanorama
