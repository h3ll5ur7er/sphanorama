#pragma once

#include <cstdint>
#include <vector>

#include "sphanorama/types/ids.h"

namespace sphanorama {

struct GainMap { std::vector<double> perFrameGain; std::vector<FrameId> frames; };
struct SeamMap { BufferId labelBuffer; int32_t width = 0, height = 0; };

}  // namespace sphanorama
