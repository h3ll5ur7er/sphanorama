#pragma once

#include "sphanorama/engines/pose_engine.h"

namespace sphanorama {

// V5 — the gyroscope says how the phone turned, and the platform's attitude says where it ended up.
// Where both arrive they are fused (ADR 0024). The attitude's tilt is trusted quickly, since it
// comes from gravity, and so is a heading that the platform made from its gyroscope. A compass's is
// trusted slowly, since it creeps indoors (ADR 0074, ADR 0109). An attitude alone is taken as it
// stands, and rates alone are integrated, which drifts.
class OrientationPoseEngine final : public IPoseEngine {
 public:
  Result<PoseState> Initial() override;
  Result<PoseState> Integrate(const PoseState& prior, std::span<const ImuSample> samples) override;
};

}  // namespace sphanorama
