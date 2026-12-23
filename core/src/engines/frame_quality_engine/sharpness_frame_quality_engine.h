#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "sphanorama/engines/frame_quality_engine.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// V6 — judges a burst by its pixels.
//
// Sharpness is the variance of a Laplacian over a downscaled luma plane, the standard focus
// measure. It grows with the exposure too, so `Rank` divides it by the brightness: a camera may not
// hold its exposure.
//
// A smear is not measured in pixels, which needs an exposure time that the camera port does not
// report. `Rank` reads how fast the phone turned from the pose instead.
class SharpnessFrameQualityEngine final : public IFrameQualityEngine {
 public:
  explicit SharpnessFrameQualityEngine(IFrameStoreAccess& frames) : frames_(frames) {}

  Result<QualityScore> Score(const FrameRef& frame) override;
  Result<std::vector<CandidateId>> Rank(std::span<const Candidate> candidates,
                                        const SelectionPolicy& policy) override;

 private:
  IFrameStoreAccess& frames_;
};

}  // namespace sphanorama
