#pragma once

#include <cstdint>
#include <vector>

#include "sphanorama/types/ids.h"

namespace sphanorama {

struct GainMap { std::vector<double> perFrameGain; std::vector<FrameId> frames; };

}  // namespace sphanorama
