#pragma once
#include <span>
#include <vector>
#include "sphanorama/types.h"

namespace sphanorama {

// V13 — how images are encoded and tagged. It owns the GPano block, which is what makes an exported
// file open as a sphere and not as a wide photo.
//
// Not mirrored for the page: a browser's encoders answer later and a port answers within the call,
// so the codec is inside the core (ADR 0087).
class IImageCodecAccess {
 public:
  virtual ~IImageCodecAccess() = default;

  // The frame as the bytes of an image file, tagged as a sphere where `spec.attachGPanoXmp` asks.
  virtual Result<std::vector<uint8_t>> Encode(const FrameRef& frame, const EncodeSpec& spec) = 0;
};

}  // namespace sphanorama
