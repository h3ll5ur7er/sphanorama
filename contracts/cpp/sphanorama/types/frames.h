#pragma once

#include <cstdint>
#include <vector>

#include "sphanorama/types/ids.h"

namespace sphanorama {

enum class PixelFormat : uint8_t { Unknown, RGBA8, BGRA8, NV12, I420, Gray8, EncodedJpeg };
enum class Residency  : uint8_t { HeapPinned, HeapUnpinned, GpuTexture, Spilled };

// A handle, not a buffer. Where the bytes are is asked of `IFrameStoreAccess::ResidencyOf`: a copy
// of a handle taken before a spill would go on saying that they are in memory.
struct FrameRef {
  FrameId id;
  BufferId buffer;
  PixelFormat format = PixelFormat::Unknown;
  int32_t width = 0, height = 0, stride = 0;
  int64_t timestampNs = 0;
};

// A frame reduced to what a screen can take, and the one place where a contract carries pixels and
// not a handle, because a page has no store to look a handle up in (ADR 0038). A cell's eight
// frames would be 39 MB whole; at a long edge of 128 they are under 400 KB.
//
// Always `RGBA8` with packed rows, as `ImageData` wants them.
struct FramePreview {
  FrameId frame;
  int32_t width = 0, height = 0;
  PixelFormat format = PixelFormat::RGBA8;
  std::vector<uint8_t> pixels;
};

}  // namespace sphanorama
