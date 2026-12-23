#pragma once

#include <cstdint>
#include <vector>

#include "sphanorama/types/build.h"
#include "sphanorama/types/frames.h"
#include "sphanorama/types/ids.h"

namespace sphanorama {

enum class EncodeFormat : uint8_t { Jpeg, Avif, Png };

struct EncodeSpec {
  EncodeFormat format = EncodeFormat::Jpeg;
  int32_t quality = 92;
  bool attachGPanoXmp = false;
  // The sphere the frame is part of, for the GPano block: both zero for the frame as the whole of
  // one, otherwise one as wide as the frame, which is a band of it centred on its horizon. A frame
  // narrower than the sphere has no azimuth to be placed at, and is refused (ADR 0087).
  int32_t fullPanoWidth = 0, fullPanoHeight = 0;
};

struct PanoramaRef {
  BuildId build;
  Projection projection = Projection::Equirectangular;
  int32_t width = 0, height = 0, tileSize = 0;
  std::vector<FrameRef> tiles;
  FrameRef preview;
};

}  // namespace sphanorama
