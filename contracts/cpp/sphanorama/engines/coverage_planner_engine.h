#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V4 — how the sphere is tessellated and coverage is judged. Stateless: every call carries the
// plan it operates on, so a session's state stays in the manager that owns the sequence.
class ICoveragePlannerEngine {
 public:
  virtual ~ICoveragePlannerEngine() = default;

  // Tessellates the sphere for this lens.
  //
  // `spec.acceptanceConeDeg` must be finite and above zero, or this refuses with
  // `InvalidArgument`: guidance and `ArmBurst` both decide "inside this cell" by it, and one that
  // is not a measurement would have them disagree. The capture session checks the cells handed
  // back before it keeps them (ADR 0077).
  virtual Result<CapturePlan> Plan(const CapturePlanSpec&, const Intrinsics& lens) = 0;

  // Which cell to go to from here, and how far off it is.
  //
  // Aim first: the cell whose cone the camera is inside, captured or not, so a target never moves
  // under a still phone (ADR 0041). Outside every cone, or with a pose of zero confidence, which
  // is no aim, the nearest cell coverage still misses, and failing that the nearest of any kind.
  // Coverage decides the action: `SphereDone` once no cell is missing, wherever the camera points;
  // before that, `HoldStill` inside a cell to shoot and `AlreadyCaptured` inside one that has its
  // frames. An empty state is no information, not a finished sphere.
  virtual Result<CaptureGuidance> Locate(const PoseSample& current, const CapturePlan&,
                                         const CoverageState&) = 0;

  // Which cells have a frame. The one place that decides what counts as covered.
  virtual Result<CoverageState> Evaluate(const CapturePlan&, std::span<const Candidate>) = 0;

  // Where frames placed by a solve leave the plan's sphere open, and where to aim to close it
  // (ADR 0084). A frame through `fillLens` aimed anywhere in the plan's cone of a target covers
  // that gap, so shooting every target closes the sphere. No frames is the whole sphere open.
  //
  // `InvalidArgument` for a plan with no cells or no usable cone, a frame that is not a placement,
  // or a fill lens too narrow for the cone.
  virtual Result<std::vector<CoverageGap>> FindGaps(const CapturePlan&,
                                                    std::span<const PlacedFrame> frames,
                                                    const Intrinsics& fillLens) = 0;
};

}  // namespace sphanorama
