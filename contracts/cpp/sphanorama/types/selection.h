#pragma once

#include <span>

#include "sphanorama/types/candidates.h"
#include "sphanorama/types/geometry.h"

namespace sphanorama {

// What each reading is worth when a cell's candidates are ranked. `IFrameQualityEngine::Rank` brings
// each to between 0 and 1 before it weighs them, so the weights compare.
struct SelectionPolicy {
  double weightSharpness = 1.0;
  double weightExposure = 0.5;     // for being as bright as the other candidates
  double weightStillness = 0.5;    // for how slowly the phone was turning
};

struct NodeContext {
  Quat targetOrientation;
  std::span<const Candidate> siblings;      // the rest of this cell's burst
  std::span<const Candidate> neighbours;    // selected candidates of adjacent cells
};

}  // namespace sphanorama
