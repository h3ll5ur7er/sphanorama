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
  // Nothing fills this in: every frame, and every saved capture, carries zero.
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
