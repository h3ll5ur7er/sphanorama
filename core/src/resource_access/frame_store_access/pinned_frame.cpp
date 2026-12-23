#include "resource_access/frame_store_access/pinned_frame.h"

#include "utilities/pixel_format.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "PinnedFrame";

bool IsPlanar(PixelFormat format) {
  return format == PixelFormat::NV12 || format == PixelFormat::I420;
}

// What makes these no rows of `held` bytes, or null.
const char* Misfit(const FrameRef& frame, int64_t rowBytes, int64_t held) {
  // By division, since the product of the largest claims wraps. A frame may end at its last pixel, so
  // the last row owes no padding.
  const int64_t rowsBeforeLast = static_cast<int64_t>(frame.height) - 1;
  if (rowBytes > held ||
      (rowsBeforeLast > 0 && frame.stride > (held - rowBytes) / rowsBeforeLast)) {
    return "this frame claims more pixels than the store is holding for it";
  }
  // Chroma follows the picture, so rows that fit the bytes can still run past it.
  if (IsPlanar(frame.format) && FrameByteSize(frame.width, frame.height, frame.format) > held) {
    return "this frame claims more rows of picture than the store is holding for it; the bytes "
           "past "
           "them are chroma";
  }
  return nullptr;
}

}  // namespace

Result<PinnedFrame> PinnedFrame::Open(IFrameStoreAccess& store, const FrameRef& frame) {
  const int64_t pixelBytes = IsPlanar(frame.format) ? 1 : BytesPerPixel(frame.format);
  if (pixelBytes <= 0) {
    return Err<PinnedFrame>(StatusCode::Unsupported, kComponent,
                            "this frame has no rows of pixels to read; an encoded frame needs "
                            "decoding first");
  }
  if (frame.width <= 0 || frame.height <= 0) {
    return Err<PinnedFrame>(StatusCode::InvalidArgument, kComponent, "a frame with no pixels");
  }
  const int64_t rowBytes = frame.width * pixelBytes;
  if (frame.stride < rowBytes) {
    // In bounds, but rows that overlap are not a frame anybody allocated.
    return Err<PinnedFrame>(StatusCode::InvalidArgument, kComponent,
                            "this frame's stride is narrower than one row of it");
  }
  if (IsPlanar(frame.format) && frame.stride != rowBytes) {
    // A frame's whole size is counted in packed rows, so a narrower width would buy room for rows of
    // chroma to pass as picture. No store pads planar rows.
    return Err<PinnedFrame>(StatusCode::InvalidArgument, kComponent,
                            "a planar frame's rows must be packed; this one claims a stride wider "
                            "than its width");
  }

  Result<std::span<uint8_t>> bytes = store.Pin(frame);
  if (!bytes.ok()) return bytes.status;
  // From here on it is this one's to let go.
  PinnedFrame pinned(store, frame, bytes.value);
  if (const char* misfit = Misfit(frame, rowBytes, static_cast<int64_t>(bytes.value.size()))) {
    return Err<PinnedFrame>(StatusCode::InvalidArgument, kComponent, misfit);
  }
  return Ok(std::move(pinned));
}

Status PinnedFrame::Release() {
  if (store_ == nullptr) return Status::Ok();
  return std::exchange(store_, nullptr)->Release(frame_);
}

}  // namespace sphanorama
