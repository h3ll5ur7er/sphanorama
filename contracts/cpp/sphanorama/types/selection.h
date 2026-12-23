#pragma once

#include <span>

#include "sphanorama/types/candidates.h"
#include "sphanorama/types/geometry.h"

namespace sphanorama {

struct SelectionPolicy {
  double weightSharpness = 1.0;
  double weightMotionBlur = 1.0;
  double weightExposure = 0.5;
  double weightAlignment = 0.75;
  double weightMover = 1.5;
  bool preferPoseAccuracy = true;
};

struct NodeContext {
  Quat targetOrientation;
  std::span<const Candidate> siblings;      // the rest of this cell's burst
  std::span<const Candidate> neighbours;    // selected candidates of adjacent cells
};

}  // namespace sphanorama
