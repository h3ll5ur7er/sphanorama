#include "engines/frame_preview_engine/box_frame_preview_engine.h"

#include <algorithm>
#include <array>

#include "resource_access/frame_store_access/pinned_frame.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "BoxFramePreviewEngine";

// Colour of the pixel `x` along a row as {r, g, b}, from the frame's own channel order.
std::array<uint32_t, 3> ColourAt(const uint8_t* row, PixelFormat format, int64_t x) {
  if (format == PixelFormat::Gray8) {
    // One channel into three. As red alone it would tint a grey frame crimson.
    return {row[x], row[x], row[x]};
  }
  const uint8_t* pixel = row + x * 4;
  const bool bgra = format == PixelFormat::BGRA8;
  return {pixel[bgra ? 2 : 0], pixel[1], pixel[bgra ? 0 : 2]};
}

bool HasReadableColour(PixelFormat format) {
  switch (format) {
    case PixelFormat::RGBA8:
    case PixelFormat::BGRA8:
    case PixelFormat::Gray8:
      return true;
    default:
      return false;
  }
}

}  // namespace

Result<FramePreview> BoxFramePreviewEngine::Reduce(const FrameRef& frame, int32_t maxEdge) {
  if (maxEdge <= 0 || maxEdge > kFramePreviewMaxEdge) {
    return Err<FramePreview>(StatusCode::InvalidArgument, kComponent,
                             "a preview's long edge has to be between 1 and " +
                                 std::to_string(kFramePreviewMaxEdge) + " pixels");
  }
  if (!HasReadableColour(frame.format)) {
    return Err<FramePreview>(StatusCode::Unsupported, kComponent,
                             "this frame's format has no colour this engine can read; a planar "
                             "or encoded frame needs a decoder it is not handed");
  }
  SPH_TRY(const PinnedFrame pixels, PinnedFrame::Open(frames_, frame));

  // The truncation costs at most `block - 1` pixels off the right and bottom edges.
  const int64_t longest = std::max(frame.width, frame.height);
  const int64_t block = std::max<int64_t>(1, (longest + maxEdge - 1) / maxEdge);
  const int64_t cols = std::max<int64_t>(1, frame.width / block);
  const int64_t rows = std::max<int64_t>(1, frame.height / block);

  // The block comes from the longest edge, so a wide, short frame gets one taller than itself, and
  // its one row would read past the end. The window is then the frame's own height.
  const int64_t windowX = std::min<int64_t>(block, frame.width);
  const int64_t windowY = std::min<int64_t>(block, frame.height);

  FramePreview preview;
  preview.frame = frame.id;
  preview.format = PixelFormat::RGBA8;
  preview.width = static_cast<int32_t>(cols);
  preview.height = static_cast<int32_t>(rows);
  preview.pixels.assign(static_cast<size_t>(cols * rows * 4), 0u);

  // Sixty-four bits: with `maxEdge` at 1 the block is the whole frame, and past about 4100 pixels a
  // side a channel's sum overflows 32.
  const uint64_t area = static_cast<uint64_t>(windowX) * static_cast<uint64_t>(windowY);
  for (int64_t row = 0; row < rows; ++row) {
    for (int64_t col = 0; col < cols; ++col) {
      std::array<uint64_t, 3> sum{0, 0, 0};
      for (int64_t dy = 0; dy < windowY; ++dy) {
        const uint8_t* from = pixels.Row(static_cast<int32_t>(row * block + dy));
        for (int64_t dx = 0; dx < windowX; ++dx) {
          const auto rgb = ColourAt(from, frame.format, col * block + dx);
          sum[0] += rgb[0];
          sum[1] += rgb[1];
          sum[2] += rgb[2];
        }
      }
      const size_t at = static_cast<size_t>(row * cols + col) * 4;
      preview.pixels[at] = static_cast<uint8_t>(sum[0] / area);
      preview.pixels[at + 1] = static_cast<uint8_t>(sum[1] / area);
      preview.pixels[at + 2] = static_cast<uint8_t>(sum[2] / area);
      // A canvas handed a zero alpha draws nothing at all.
      preview.pixels[at + 3] = 255u;
    }
  }
  return Ok(std::move(preview));
}

}  // namespace sphanorama
