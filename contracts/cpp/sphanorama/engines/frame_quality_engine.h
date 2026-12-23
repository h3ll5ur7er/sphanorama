#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V6 — what makes a frame the best of its burst. Expected to be the most-tuned component in the
// system, which is why selection policy is a parameter rather than a compiled-in weighting.
class IFrameQualityEngine {
 public:
  virtual ~IFrameQualityEngine() = default;

  // Measures one frame. No other frame is read: siblings are compared by the scores they carry.
  virtual Result<QualityScore> Score(const FrameRef&, const PoseSample&, const NodeContext&) = 0;

  // Best first, judged as a set: what makes a frame sharp or odd in its exposure is known only
  // beside the others, so the order they were taken in changes nothing (ADR 0096). Ties break
  // deterministically so that the same candidates always produce the same build.
  virtual Result<std::vector<CandidateId>> Rank(std::span<const Candidate>,
                                                const SelectionPolicy&) = 0;
};

}  // namespace sphanorama
