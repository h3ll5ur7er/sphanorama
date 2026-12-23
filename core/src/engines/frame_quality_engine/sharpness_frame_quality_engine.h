#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "sphanorama/engines/frame_quality_engine.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// V6 — judges a burst by its pixels.
//
// Sharpness is the variance of a Laplacian over a downscaled luma plane, the standard focus measure.
// It answers to edges and to the exposure, so a frame's own number does not say how sharp it is:
// `Rank` divides it by the brightness, and a camera that would not hold an exposure is why it has to.
//
// `motionBlur` stays zero, because a smear in pixels needs the exposure time and the camera port does
// not report one. Which frame was turning least needs only the rate in its pose, and `Rank` reads
// that. `alignmentResidual` and `moverPenalty` need the candidates registered with each other.
class SharpnessFrameQualityEngine final : public IFrameQualityEngine {
 public:
  explicit SharpnessFrameQualityEngine(IFrameStoreAccess& frames) : frames_(frames) {}

  Result<QualityScore> Score(const FrameRef& frame, const PoseSample& pose,
                             const NodeContext& context) override;
  Result<std::vector<CandidateId>> Rank(std::span<const Candidate> candidates,
                                        const SelectionPolicy& policy) override;

 private:
  // Both from one downscale, so a frame is read once.
  struct Measured {
    double sharpness = 0;
    double meanLuma = 0;
  };
  Result<Measured> Measure(const FrameRef& frame);

  IFrameStoreAccess& frames_;
};

}  // namespace sphanorama
