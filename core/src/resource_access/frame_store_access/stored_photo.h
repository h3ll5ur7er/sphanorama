#pragma once

#include <cstdint>
#include <span>

namespace sphanorama {

// How a photo is kept on the disk: the brightness of every pixel and the colour of every four, which
// is `PixelFormat::NV12` with JPEG's levels (ADR 0103). A grey pixel comes back as it was.
//
// `rgba` is `RGBA8` with packed rows throughout, as the frame store allocates it.

// Always less than the photo itself takes, so that the length of a stored copy tells the two apart.
int64_t PackedPhotoBytes(int32_t width, int32_t height);

// Answers false for a photo with a pixel that is not opaque, whose alpha would be lost. `packed` then
// holds nothing of use.
bool PackPhoto(std::span<const uint8_t> rgba, int32_t width, int32_t height,
               std::span<uint8_t> packed);

void UnpackPhoto(std::span<const uint8_t> packed, int32_t width, int32_t height,
                 std::span<uint8_t> rgba);

}  // namespace sphanorama
