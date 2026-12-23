#pragma once

#include "sphanorama/engines/coverage_planner_engine.h"

namespace sphanorama {

// V4, as horizontal rings, because the capture is performed by a person turning on the spot:
// sweeping a ring and then stepping up is a motion that can be followed. It costs a few more cells
// near the poles than an even spread over the sphere would.
//
// Every plan is checked before it is returned: it is laid tighter until, at the directions it
// samples, every direction lies inside some cell's frame wherever in its cone that frame is aimed
// (ADR 0076). So `Plan` also refuses a cone too wide for its lens, which no spacing could close.
class RingsCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  Result<CapturePlan> Plan(const CapturePlanSpec& spec) override;
  Result<CaptureGuidance> Locate(const PoseSample& current, const CapturePlan& plan,
                                 const CoverageState& coverage) override;
  Result<CoverageState> Evaluate(const CapturePlan& plan,
                                 std::span<const Candidate> candidates) override;
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan& plan,
                                            std::span<const PlacedFrame> frames,
                                            const Intrinsics& fillLens) override;
};

}  // namespace sphanorama
