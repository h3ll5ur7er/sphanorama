#pragma once

#include "sphanorama/engines/pose_engine.h"

namespace sphanorama {

// V5 — the gyroscope says how the phone turned, and the platform's attitude says where it ended up.
// Where both arrive they are fused (ADR 0024). The attitude's tilt is trusted quickly, since it
// comes from gravity, and its heading slowly, since it comes from a compass that creeps indoors
// (ADR 0074). An attitude alone is taken as it stands, and rates alone are integrated, which
// drifts.
class OrientationPoseEngine final : public IPoseEngine {
 public:
  Result<PoseState> Initial(PoseMode mode, MotionCapability capability) override;
  Result<PoseState> Integrate(const PoseState& prior,
                              std::span<const ImuSample> samples) override;
  Result<double> Stability(std::span<const ImuSample> samples) override;
};

}  // namespace sphanorama
