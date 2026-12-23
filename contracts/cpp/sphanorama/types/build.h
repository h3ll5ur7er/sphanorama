#pragma once

#include <cstdint>
#include <vector>

#include "sphanorama/types/ids.h"
#include "sphanorama/types/status.h"

namespace sphanorama {

enum class Projection : uint8_t { Equirectangular, Cubemap };
enum class QualityTier : uint8_t { Preview, Standard, Maximum };

// Only a preview that leaves movers alone can be built, so that is the default, and `Start` refuses
// the rest.
struct BuildSpec {
  QualityTier tier = QualityTier::Preview;
  Projection projection = Projection::Equirectangular;
  int32_t outputWidth = 8192;
  bool ghostAware = false;
};

enum class BuildStage : uint8_t {
  Queued, Features, PairwiseMatching, GlobalSolve, CoverageCheck, ExposureCompensation,
  GhostDetection, SeamFinding, Blending, Projecting, Complete, Failed
};

struct BuildProgress {
  BuildId id;
  BuildStage stage = BuildStage::Queued;
  double fraction = 0;
  int32_t tilesReady = 0, tilesTotal = 0;
  Status failure;
  // Known once the solve is done, and zero until then. A frame no pair reached is placed by what the
  // sensor said, which is degrees out, and frames that do not join up are separate pieces.
  int32_t framesTotal = 0, framesPlacedBySensor = 0, pieces = 0;
};

struct GhostRegion {
  NodeId node;
  double centerAzimuthDeg = 0, centerElevationDeg = 0, radiusDeg = 0;
  double confidence = 0;
};

struct GhostReport { std::vector<GhostRegion> regions; };

}  // namespace sphanorama
