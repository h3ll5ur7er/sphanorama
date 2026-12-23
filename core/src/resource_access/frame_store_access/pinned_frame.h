#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// A frame's pixels, for as long as somebody reads them: pinned once every row the handle names is known
// to be bytes the store holds, and let go when this goes, however that comes about.
//
// A `FrameRef` is its caller's account of a frame, which may come from a saved document, and the store
// finds a frame by its id alone. So the shape is judged here, for every engine, port and manager that
// reads one. Beside the store and not in the utilities, which may not reach a store (docs/03 §3.3).
//
// Of a planar frame the rows are its picture, one byte a pixel, and not the chroma after it.
class PinnedFrame {
 public:
  // `Unsupported` for a format that has no rows, `InvalidArgument` for a shape the store's bytes do not
  // have, and otherwise what the store answered. What the handle says of itself is asked first, so that
  // a lie does not fault a spilled frame in.
  static Result<PinnedFrame> Open(IFrameStoreAccess& store, const FrameRef& frame);

  PinnedFrame() = default;
  PinnedFrame(PinnedFrame&& other) noexcept
      : store_(std::exchange(other.store_, nullptr)), frame_(other.frame_), bytes_(other.bytes_) {}
  PinnedFrame& operator=(PinnedFrame&&) = delete;
  ~PinnedFrame() { (void)Release(); }

  // The first byte of row `y`, of a row that holds `width` pixels.
  uint8_t* Row(int32_t y) const {
    return bytes_.data() + static_cast<size_t>(y) * static_cast<size_t>(frame_.stride);
  }

  // Let go early, for a caller who has to say that the store refused. Asked once: a store that refuses
  // keeps the pin, and nothing here asks it again.
  Status Release();

 private:
  PinnedFrame(IFrameStoreAccess& store, const FrameRef& frame, std::span<uint8_t> bytes)
      : store_(&store), frame_(frame), bytes_(bytes) {}

  IFrameStoreAccess* store_ = nullptr;
  FrameRef frame_;
  std::span<uint8_t> bytes_;
};

}  // namespace sphanorama
