#pragma once

#include <cstdint>

#include "sphanorama/types/frames.h"
#include "sphanorama/types/ids.h"
#include "sphanorama/types/motion.h"

namespace sphanorama {

// What was measured of one frame. None of it is the order a burst comes out in, which only
// `IFrameQualityEngine::Rank` knows, because it sees the whole set.
struct QualityScore {
  double sharpness = 0;   // higher is better at one exposure; grows with the brightness
  double meanLuma = 0;    // mean brightness, 0 to 255. 0 is also "not measured"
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
  // How long the camera is given to settle after the locks go on, before the first frame is taken.
  // A guess from one phone in one scene: a Pixel's first frame, 16 ms after arming, was a hundred
  // times less sharp than the others, and the second, at 96 ms, was not (ADR 0032).
  int32_t settleMs = 150;
  bool lockExposure = true;
  bool lockWhiteBalance = true;
  bool lockFocus = true;
};

}  // namespace sphanorama
