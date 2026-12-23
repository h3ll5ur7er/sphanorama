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

// A frame where a solve placed it, which is what coverage is judged from once a capture is built:
// the sensor's pose and the page's lens are the two things a gap comes from, and registration is
// what sees past both (ADR 0084).
struct PlacedFrame {
  Quat rotation;     // camera to world, as `GlobalSolution::rotations`
  Intrinsics lens;   // as the frame was held, `LensForFrame` of the solve's lens
};

// Part of the sphere no placed frame covers with a margin to spare, and where to aim to fill it:
// a seam where two frames overlap by less than about 2.5 degrees is a gap too, though imaged
// (ADR 0084). A gap wider than one frame is answered as several, each one a frame aimed anywhere
// in the plan's cone around `target` covers.
struct CoverageGap {
  // Looking at the gap, level: nothing about a gap says which way up to hold the phone.
  Quat target;
  // Of the whole sphere. Zero for a gap of directions on a line, which is no share of it: a band of
  // only its horizon ring answers for the horizon alone, and the horizon is a line. A gap's
  // existence is the target, not its share.
  double solidAngleFraction = 0;
};

// Which state of a capture something was judged against, as its session document said: the
// project, the session within it — sessions are counted per core, so another tab's can share one
// — and how far its candidate counter had gone. Every frame a capture takes steps the counter, so
// two equal ones have taken no frame since; a replace-retake lets frames go without stepping it,
// and a cell it empties is unshot. A fill may step it past a pick, and its cells are unshot until
// a frame does. A build's gaps are fillable only while the capture is still the one it read
// (ADR 0086). An offered frame steps it too but is never written down, which is why a fill does
// not count a cell it alone covers as shot.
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

enum class NodeState : uint8_t { Pending, Capturing, Captured, Satisfied, Flagged, Retaking };

}  // namespace sphanorama
