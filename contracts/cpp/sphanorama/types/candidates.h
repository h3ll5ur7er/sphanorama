#pragma once

#include <cstdint>

#include "sphanorama/types/frames.h"
#include "sphanorama/types/ids.h"
#include "sphanorama/types/motion.h"

namespace sphanorama {

struct QualityScore {
  double sharpness = 0;        // higher is better
  double motionBlur = 0;       // estimated px of smear, lower is better
  double exposureAgreement = 0;
  double alignmentResidual = 0;   // px, vs the cell's other candidates
  double moverPenalty = 0;        // from intra-cell disagreement
  // A per-frame readout, **not** the number selection sorts on — which this line claimed until a
  // reviewer read it against the engine that fills it. `IFrameQualityEngine::Rank` normalises
  // sharpness across the candidate set before weighting it, and the set is the only place that
  // range can be known, so a value computed here from one frame is not on the same scale as the one
  // Rank orders by. `SharpnessFrameQualityEngine` says so in its own comment; the contract was
  // written before that tension was visible. Rank takes the policy and `Score` does not, so Rank is
  // the authority and this is a number to look at beside it.
  double aggregate = 0;
  double meanLuma = 0;            // mean brightness, 0 to 255
};

struct Candidate {
  CandidateId id;
  NodeId node;
  FrameRef frame;
  PoseSample pose;
  QualityScore quality;
};

struct BurstSpec {
  int32_t frameCount = 5;
  int32_t intervalMs = 80;
  // How long the camera is given to converge after the locks go on, before the first frame is
  // taken. It is a different quantity from the interval — that is how far apart two frames have
  // to be, this is how long one camera takes to settle — and a caller that knows its device
  // should be able to say so.
  //
  // The default is a guess, and it is worth saying so plainly: nobody has measured how long a
  // phone camera takes to converge after a lock. What is known is one device in one scene. A
  // Pixel that holds a focus lock scored its five-frame burst 5.9, 1145, 720, 583, 586 in capture
  // order — the first frame taken 16 ms after arming and roughly 100x less sharp than any of its
  // siblings, the second taken 96 ms after arming and normal. 150 ms is that datapoint with
  // margin. Measuring it per device class is what would replace it.
  int32_t settleMs = 150;
  bool lockExposure = true;
  bool lockWhiteBalance = true;
  bool lockFocus = true;
};

}  // namespace sphanorama
