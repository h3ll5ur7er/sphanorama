#include "utilities/pixel_format.h"

#include <limits>

namespace sphanorama {

int32_t BytesPerPixel(PixelFormat format) {
  switch (format) {
    case PixelFormat::RGBA8:
    case PixelFormat::BGRA8:
      return 4;
    case PixelFormat::Gray8:
      return 1;
    case PixelFormat::NV12:
    case PixelFormat::I420:
    case PixelFormat::EncodedJpeg:
    case PixelFormat::Unknown:
      return 0;
  }
  return 0;
}

int64_t FrameByteSize(int32_t width, int32_t height, PixelFormat format) {
  if (width <= 0 || height <= 0) return 0;

  const int64_t pixels = static_cast<int64_t>(width) * height;
  switch (format) {
    case PixelFormat::NV12:
    case PixelFormat::I420: {
      // A luma plane, and a chroma plane at half the resolution each way. Each side rounds up on
      // its own, so "12 bits a pixel" is short for every odd frame.
      const int64_t chromaWidth = (static_cast<int64_t>(width) + 1) / 2;
      const int64_t chromaHeight = (static_cast<int64_t>(height) + 1) / 2;
      const int64_t chroma = chromaWidth * chromaHeight * 2;
      if (pixels > std::numeric_limits<int64_t>::max() - chroma) return 0;
      return pixels + chroma;
    }
    case PixelFormat::EncodedJpeg:
    case PixelFormat::Unknown:
      return 0;
    default: {
      const int64_t bytesPerPixel = BytesPerPixel(format);
      if (bytesPerPixel <= 0) return 0;
      // Checked before the multiplication, whose overflow is undefined.
      if (pixels > std::numeric_limits<int64_t>::max() / bytesPerPixel) return 0;
      return pixels * bytesPerPixel;
    }
  }
}

}  // namespace sphanorama
