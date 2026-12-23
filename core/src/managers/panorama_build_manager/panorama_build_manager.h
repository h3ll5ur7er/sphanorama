#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "sphanorama/engines/composition_engine.h"
#include "sphanorama/engines/coverage_planner_engine.h"
#include "sphanorama/engines/registration_engine.h"
#include "sphanorama/managers/panorama_build_manager.h"
#include "sphanorama/resource_access/frame_store_access.h"
#include "sphanorama/resource_access/project_store_access.h"

namespace sphanorama {

// Owns a build: reads what a capture wrote down, and sequences registration and composition over
// it one step per `Poll` (ADR 0070).
class PanoramaBuildManager final : public IPanoramaBuildManager {
 public:
  PanoramaBuildManager(IRegistrationEngine& registration, ICompositionEngine& composition,
                       ICoveragePlannerEngine& planner, IFrameStoreAccess& frames,
                       IProjectStoreAccess& projects);

  Result<BuildId> Start(ProjectId project, const BuildSpec& spec) override;
  Result<BuildProgress> Poll(BuildId build) override;
  Result<PanoramaRef> Panorama(BuildId build) override;
  Result<FramePreview> PanoramaPreview(BuildId build) override;
  Result<GhostReport> Ghosts(BuildId build) override;
  Result<FoundGaps> Gaps(BuildId build) override;
  Status Invalidate(BuildId build, std::span<const NodeId> dirty) override;
  Status Cancel(BuildId build) override;

 private:
  // A capture frame the build handed to an engine and has not yet put back where it was found.
  struct Misplaced {
    FrameRef frame;
    Residency found = Residency::HeapEncoded;
    // Whether a pin the frame carries may be an engine's that could not release it, which the build
    // then owes. Once released, a pin is somebody else's — `Pin` promises them their mapping.
    bool pinOwed = true;
  };

  struct Build;

  // One `Poll`'s work: what the page is told is being done, what does it, and to which of the build's
  // frames or pairs, where the stage has one step for each.
  struct Step {
    BuildStage stage;
    Status (PanoramaBuildManager::*run)(Build& build, size_t index);
    size_t index;
  };

  struct Build {
    BuildProgress progress;
    // Everything the build does, in order, laid out once `Start` knows its frames and pairs.
    std::vector<Step> steps;
    Intrinsics lens;
    int32_t previewWidth = 0;
    // One per cell, in the order of their node ids, with the pose each was taken at.
    std::vector<FrameRef> frames;
    std::vector<PoseSample> poses;
    // Indices into `frames`.
    std::vector<std::pair<size_t, size_t>> pairs;
    // Filled one frame per step, and forgotten once the last pair is estimated.
    std::vector<FeatureSet> features;
    std::vector<PairwiseResult> estimated;
    GlobalSolution solution;
    // What the capture was planned with: its cells, empty in a document that predates them, and
    // the spec and lens to replan one from. And once the step after the solve has run, the gaps,
    // or why there are none to give (ADR 0085).
    CapturePlan plan;
    Intrinsics plannedLens;
    // Every candidate the capture wrote down, which the plan has to file to be this capture's.
    std::vector<Candidate> candidates;
    Result<std::vector<CoverageGap>> gaps;
    // The capture those gaps describe: the project, and the session and counter of the document
    // `Start` read.
    CaptureRevision judged;
    std::optional<FrameRef> preview;
    // Capture frames a refusal left out of their tier that the store would not put back yet.
    std::vector<Misplaced> misplaced;
    size_t done = 0;
  };

  static std::vector<Step> StepsFor(const Build& build);
  Status ExtractFeatures(Build& build, size_t frame);
  // Back to the tier it was found in, since reading it faulted it in. Records how far it got.
  Status PutBack(Misplaced& frame);
  Status PutBackOrKeep(Build& build, const FrameRef& frame, Residency found);
  Status EstimatePair(Build& build, size_t pair);
  Status Solve(Build& build, size_t);
  // The solve's frames as the build read them, in the solve's order; `Internal` for one it never
  // read, or a solve whose rotations are not one a frame.
  Result<std::vector<FrameRef>> Placed(const Build& build) const;
  Status JudgeGaps(Build& build, size_t);
  Status Compose(Build& build, size_t);
  // Everything the build holds, given back. Answers the first refusal and keeps what was refused.
  Status Release(Build& build);
  Status ForgetFeatures(Build& build);
  Status GiveBackPreview(Build& build);
  // Releases and forgets a frame the build made. Ok for one the store no longer holds.
  Status Discard(const FrameRef& frame);
  void Abandon(Build& build, Status why);
  void Report(Build& build);
  Result<Build*> Find(BuildId id);

  IRegistrationEngine& registration_;
  ICompositionEngine& composition_;
  ICoveragePlannerEngine& planner_;
  IFrameStoreAccess& frames_;
  IProjectStoreAccess& projects_;
  std::optional<Build> build_;
  uint64_t next_build_ = 1;
};

}  // namespace sphanorama
