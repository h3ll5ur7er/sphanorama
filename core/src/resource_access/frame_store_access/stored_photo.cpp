#include "resource_access/frame_store_access/stored_photo.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <vector>

#include "utilities/pixel_format.h"

namespace sphanorama {
namespace {

// A core with SIMD works on sixteen bits at a time, and only while every product fits them, so JPEG's
// weights are in 256ths. Each row of them adds up to 256 or to 0, which is what keeps a grey exact.
uint8_t Brightness(uint8_t r, uint8_t g, uint8_t b) {
  return static_cast<uint8_t>((77 * r + 150 * g + 29 * b + 128) >> 8);
}
// Rounded with 127, because the bluest blue would round up past 255 with 128.
uint8_t BlueDifference(int r, int g, int b) {
  return static_cast<uint8_t>(((-43 * r - 85 * g + 128 * b + 127) >> 8) + 128);
}
uint8_t RedDifference(int r, int g, int b) {
  return static_cast<uint8_t>(((128 * r - 107 * g - 21 * b + 127) >> 8) + 128);
}

uint8_t PackBrightness(const uint8_t* rgba, size_t width, uint8_t* brightness) {
  uint8_t opaque = 255;
  for (size_t x = 0; x < width; ++x) {
    brightness[x] = Brightness(rgba[4 * x], rgba[4 * x + 1], rgba[4 * x + 2]);
    opaque &= rgba[4 * x + 3];
  }
  return opaque;
}

// One row, a channel at a time.
struct Channels {
  explicit Channels(size_t width) : r(width + 1), g(width + 1), b(width + 1) {}
  std::vector<int16_t> r, g, b;
};

// The two rows are added up first, into `sum`: from the pixels straight to a square takes twice as
// long in WebAssembly.
void PackColour(const uint8_t* upper, const uint8_t* lower, size_t width, Channels& sum,
                uint8_t* colour) {
  for (size_t x = 0; x < width; ++x) {
    sum.r[x] = static_cast<int16_t>(upper[4 * x] + lower[4 * x]);
    sum.g[x] = static_cast<int16_t>(upper[4 * x + 1] + lower[4 * x + 1]);
    sum.b[x] = static_cast<int16_t>(upper[4 * x + 2] + lower[4 * x + 2]);
  }
  // The last column of an odd photo is its own neighbour.
  if (width % 2 != 0) {
    for (auto* channel : {&sum.r, &sum.g, &sum.b}) (*channel)[width] = (*channel)[width - 1];
  }
  for (size_t x = 0; x < width; x += 2) {
    const int r = (sum.r[x] + sum.r[x + 1] + 2) >> 2;
    const int g = (sum.g[x] + sum.g[x + 1] + 2) >> 2;
    const int b = (sum.b[x] + sum.b[x + 1] + 2) >> 2;
    colour[x] = BlueDifference(r, g, b);
    colour[x + 1] = RedDifference(r, g, b);
  }
}

// `tint` is what the colour of each pixel adds to its brightness, the same for both rows of a pair.
void UnpackColour(const uint8_t* colour, size_t width, Channels& tint) {
  for (size_t x = 0; x < width; x += 2) {
    const int blue = colour[x] - 128;
    const int red = colour[x + 1] - 128;
    const auto rounded = [](int in65536ths) {
      return static_cast<int16_t>((in65536ths + 32768) >> 16);
    };
    tint.r[x] = tint.r[x + 1] = rounded(91881 * red);
    tint.g[x] = tint.g[x + 1] = rounded(-22554 * blue - 46802 * red);
    tint.b[x] = tint.b[x + 1] = rounded(116130 * blue);
  }
}

void UnpackRow(const uint8_t* brightness, const Channels& tint, size_t width, uint8_t* rgba) {
  static_assert(std::endian::native == std::endian::little);
  const auto level = [](int value) { return static_cast<uint32_t>(std::clamp(value, 0, 255)); };
  for (size_t x = 0; x < width; ++x) {
    // Written as one word: four single bytes take more than twice as long in WebAssembly.
    const uint32_t pixel = level(brightness[x] + tint.r[x]) |
                           level(brightness[x] + tint.g[x]) << 8 |
                           level(brightness[x] + tint.b[x]) << 16 | 0xFF000000u;
    std::memcpy(rgba + 4 * x, &pixel, sizeof(pixel));
  }
}

}  // namespace

int64_t PackedPhotoBytes(int32_t width, int32_t height) {
  return FrameByteSize(width, height, PixelFormat::NV12);
}

bool PackPhoto(std::span<const uint8_t> rgba, int32_t width, int32_t height,
               std::span<uint8_t> packed) {
  const auto across = static_cast<size_t>(width);
  const auto rows = static_cast<size_t>(height);
  uint8_t* colour = packed.data() + across * rows;
  Channels sum(across);
  uint8_t opaque = 255;
  for (size_t y = 0; y < rows; ++y) {
    const uint8_t* row = rgba.data() + 4 * across * y;
    opaque &= PackBrightness(row, across, packed.data() + across * y);
    if (y % 2 != 0) continue;
    PackColour(row, y + 1 < rows ? row + 4 * across : row, across, sum, colour);
    colour += across + across % 2;
  }
  return opaque == 255;
}

void UnpackPhoto(std::span<const uint8_t> packed, int32_t width, int32_t height,
                 std::span<uint8_t> rgba) {
  const auto across = static_cast<size_t>(width);
  const auto rows = static_cast<size_t>(height);
  const uint8_t* colour = packed.data() + across * rows;
  Channels tint(across);
  for (size_t y = 0; y < rows; ++y) {
    if (y % 2 == 0) {
      UnpackColour(colour, across, tint);
      colour += across + across % 2;
    }
    UnpackRow(packed.data() + across * y, tint, across, rgba.data() + 4 * across * y);
  }
}

}  // namespace sphanorama
