#pragma once

#include <cstdint>
#include <vector>

#include "sphanorama/types/geometry.h"
#include "sphanorama/types/ids.h"
#include "sphanorama/types/motion.h"

namespace sphanorama {

enum class TessellationStrategy : uint8_t { Rings, Geodesic, Adaptive };

struct CapturePlanSpec {
  TessellationStrategy strategy = TessellationStrategy::Rings;
  double horizontalFovDeg = 0;      // 0 => probe the camera
  double verticalFovDeg = 0;
  double overlapTarget = 0.30;      // fraction
  double acceptanceConeDeg = 4.0;
  bool coverPoles = true;
  MotionCapability motion = MotionCapability::GyroAccel;
};

struct CoverageNode {
  NodeId id;
  Quat targetOrientation;
  double acceptanceConeDeg = 0;
  int32_t ringIndex = 0;
};

struct CapturePlan {
  std::vector<CoverageNode> nodes;
  CapturePlanSpec spec;
};

// A frame where a solve placed it, which is what coverage is judged from after a build (ADR 0084).
struct PlacedFrame {
  Quat rotation;     // camera to world, as `GlobalSolution::rotations`
  Intrinsics lens;   // as the frame was held, `LensForFrame` of the solve's lens
};

// Part of the sphere no placed frame covers with a margin of about 2.5 degrees to spare, and where to
// aim to fill it. A gap wider than one frame is answered as several, each of which a frame aimed
// anywhere in the plan's cone around `target` covers (ADR 0084).
struct CoverageGap {
  // Looking at the gap, level: nothing about a gap says which way up to hold the phone.
  Quat target;
  // Of the whole sphere. Zero for a gap that is a line, such as the horizon of a band of one ring, so
  // the existence of a gap is not to be read from it.
  double solidAngleFraction = 0;
};

// Which state of a capture something was judged against, as its session document said. Every frame
// taken steps the counter, so two equal ones have taken none since. A build's gaps can be filled only
// while the capture is still the one it read (ADR 0086). The project is here because sessions are
// counted per core, and another tab's can share a number.
struct CaptureRevision {
  ProjectId project;
  SessionId session;
  uint64_t nextCandidate = 0;
};

// What a build found open, and the capture it judged to find it.
struct FoundGaps {
  std::vector<CoverageGap> gaps;
  CaptureRevision judged;
};

}  // namespace sphanorama
