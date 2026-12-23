#include "managers/panorama_build_manager/panorama_build_manager.h"

#include <algorithm>
#include <map>
#include <numbers>
#include <string>

#include "resource_access/frame_store_access/pinned_frame.h"
#include "utilities/camera_model.h"
#include "utilities/quaternion.h"
#include "utilities/saved_capture.h"
#include "utilities/session_document.h"

namespace sphanorama {
namespace {
constexpr const char* kComponent = "PanoramaBuildManager";

// The widest preview a build draws, whatever the spec's output: 2048 by 1024 is 8 MB of RGBA, which
// a phone's store holds beside a frame being read, and wider than a phone's screen.
constexpr int32_t kWidestPreview = 2048;

// How many steps it takes to settle which frame colours each pixel of it. One of them is then no longer
// than painting from a frame that fills its share of the sphere.
constexpr int32_t kSettlingSteps = 8;

std::string Named(const char* what, uint64_t id) {
  return std::string(what) + " " + std::to_string(id);
}

bool Ended(BuildStage stage) {
  return stage == BuildStage::Complete || stage == BuildStage::Failed;
}
}  // namespace

PanoramaBuildManager::PanoramaBuildManager(IRegistrationEngine& registration,
                                           ICompositionEngine& composition,
                                           ICoveragePlannerEngine& planner,
                                           IFrameStoreAccess& frames,
                                           IProjectStoreAccess& projects)
    : registration_(registration), composition_(composition), planner_(planner), frames_(frames),
      projects_(projects) {}

Result<BuildId> PanoramaBuildManager::Start(ProjectId project, const BuildSpec& spec) {
  if (spec.projection != Projection::Equirectangular) {
    return Err<BuildId>(StatusCode::Unsupported, kComponent, "only an equirectangular panorama");
  }
  if (spec.tier != QualityTier::Preview || spec.ghostAware) {
    return Err<BuildId>(StatusCode::Unsupported, kComponent,
                        "only a preview can be built, with whatever moved left in it");
  }
  if (spec.outputWidth < 2) {
    return Err<BuildId>(StatusCode::InvalidArgument, kComponent,
                        "a panorama narrower than two pixels has no pixel to draw");
  }
  if (build_ && !Ended(build_->progress.stage)) {
    return Err<BuildId>(StatusCode::Busy, kComponent, "a build is already running; cancel it first");
  }

  if (Status exists =
          ProjectExists(project, projects_.ReadDocument(project, kTitleKey), kComponent);
      !exists.ok()) {
    return exists;
  }
  SPH_TRY(const SessionDocument document,
          ReadCapture(project, projects_.ReadDocument(project, kSessionDocumentKey), kComponent));

  // Cells in node order, each with its candidates in the order the document lists them, which is
  // best first.
  std::map<uint64_t, std::vector<const Candidate*>> cells;
  for (const Candidate& candidate : document.candidates) {
    cells[candidate.node.value].push_back(&candidate);
  }
  if (cells.empty()) {
    return Err<BuildId>(StatusCode::InsufficientCoverage, kComponent, "nothing has been captured");
  }

  Build build;
  for (const auto& [node, candidates] : cells) {
    // By rank, the best frame whose pose was measured, since one that was not is paired with
    // nothing and the solve drops it. A cell with no measured frame gives its best all the same,
    // and loses it. The review strip marks the same frame
    // (`shell/src/clients/review/candidates.ts`), and the two move together.
    const auto measured = std::find_if(candidates.begin(), candidates.end(),
                                       [](const Candidate* c) { return c->pose.confidence > 0.0; });
    const Candidate* chosen = measured != candidates.end() ? *measured : candidates.front();
    auto pick = projects_.ReadDocument(project, SelectionDocumentKey(NodeId{node}));
    if (pick.ok()) {
      const std::optional<CandidateId> named = ParseSelectionDocument(pick.value);
      if (!named) {
        return Err<BuildId>(StatusCode::Internal, kComponent,
                            "the pick recorded for " + Named("cell", node)
                                + " is not a candidate identity");
      }
      // A pick the cell no longer holds gives way to the ranking, since a retake took it. Not one
      // at or past the counter the document recorded: that names a frame the document never knew,
      // and the ranking would build from another than the pick names and the strip shows.
      if (named->value >= document.nextCandidate) {
        return Err<BuildId>(StatusCode::FailedPrecondition, kComponent,
                            "the pick recorded for " + Named("cell", node)
                                + " is newer than this capture's document");
      }
      const auto found = std::find_if(candidates.begin(), candidates.end(),
                                      [&](const Candidate* c) { return c->id == *named; });
      if (found != candidates.end()) chosen = *found;
    } else if (pick.status.code != StatusCode::NotFound) {
      return pick.status;
    }
    build.frames.push_back(chosen->frame);
    build.poses.push_back(chosen->pose);
  }

  // The solve cannot face a panorama nothing anchored, and would say so only at the end.
  if (std::none_of(build.poses.begin(), build.poses.end(),
                   [](const PoseSample& pose) { return pose.confidence > 0.0; })) {
    return Err<BuildId>(StatusCode::FailedPrecondition, kComponent,
                        "no frame of this capture was taken at a measured pose");
  }

  // The angles are the lens's, so the wider belongs to the longer edge however the phone was held.
  // The lens is kept long edge across, so it is one lens for every capture of a device, and a frame
  // held the other way is read through it turned a quarter (ADR 0082).
  const int32_t longEdge = std::max(build.frames.front().width, build.frames.front().height);
  const int32_t shortEdge = std::min(build.frames.front().width, build.frames.front().height);
  const double across = document.spec.horizontalFovDeg;
  const double up = document.spec.verticalFovDeg;
  const double wide = across >= up ? across : up;
  const double narrow = across >= up ? up : across;
  build.lens = LensFromFieldOfView(wide, narrow, longEdge, shortEdge);
  if (!IsUsableLens(build.lens)) {
    return Err<BuildId>(StatusCode::FailedPrecondition, kComponent,
                        "this capture's field of view is not a lens");
  }
  for (const FrameRef& frame : build.frames) {
    if (!IsUsableLens(LensForFrame(build.lens, frame.width, frame.height))) {
      return Err<BuildId>(StatusCode::FailedPrecondition, kComponent,
                          "this capture's frames are not all one size, either way round");
    }
    // Asked rather than assumed: a tab reloaded without resuming has a store that never held them.
    if (auto residency = frames_.ResidencyOf(frame); !residency.ok()) {
      // A store that cannot answer has not said the frame is gone.
      if (residency.status.code != StatusCode::NotFound) return residency.status;
      return Err<BuildId>(StatusCode::FailedPrecondition, kComponent,
                          "the store does not hold " + Named("frame", frame.id.value)
                              + " of this capture: " + residency.status.detail);
    }
  }

  // Cells overlap where their frames look within the narrower field of view of each other. By the
  // direction each looked, so that a rolled frame still pairs with its neighbour, and only of
  // measured poses, since the direction `Normalize` would invent for another is straight ahead.
  const double reach = std::min(document.spec.horizontalFovDeg, document.spec.verticalFovDeg)
                       * std::numbers::pi / 180.0;
  for (size_t a = 0; a < build.frames.size(); ++a) {
    if (build.poses[a].confidence <= 0.0) continue;
    for (size_t b = a + 1; b < build.frames.size(); ++b) {
      if (build.poses[b].confidence <= 0.0) continue;
      const double apart = AngleBetweenDirections(Direction(build.poses[a].orientation),
                                                  Direction(build.poses[b].orientation));
      if (apart < reach) build.pairs.emplace_back(a, b);
    }
  }
  build.previewWidth = std::min(spec.outputWidth, kWidestPreview);
  build.steps = StepsFor(build);

  // For the step after the solve, which judges the gaps against them, and replans there where there
  // are no cells.
  build.plan = CapturePlan{document.nodes, document.spec};
  build.candidates = document.candidates;
  build.judged.project = project;
  build.judged.session = SessionId{document.session};
  build.judged.nextCandidate = document.nextCandidate;

  // Last, since everything above can refuse and the finished build stands until this succeeds.
  if (build_) {
    if (Status released = Release(*build_); !released.ok()) return released;
    build_.reset();
  }
  build.progress.id = BuildId{next_build_++};
  build.progress.stage = BuildStage::Queued;
  build_ = std::move(build);
  return Ok(build_->progress.id);
}

std::vector<PanoramaBuildManager::Step> PanoramaBuildManager::StepsFor(const Build& build) {
  using Self = PanoramaBuildManager;
  const struct {
    BuildStage stage;
    decltype(Step::run) run;
    size_t steps;
  } stages[] = {
      {BuildStage::Features, &Self::ExtractFeatures, build.frames.size()},
      {BuildStage::PairwiseMatching, &Self::EstimatePair, build.pairs.size()},
      {BuildStage::GlobalSolve, &Self::Solve, 1},
      {BuildStage::CoverageCheck, &Self::JudgeGaps, 1},
      {BuildStage::Projecting, &Self::Paint, kSettlingSteps + build.frames.size()},
  };
  std::vector<Step> steps;
  for (const auto& [stage, run, count] : stages) {
    for (size_t index = 0; index < count; ++index) steps.push_back({stage, run, index});
  }
  return steps;
}

Result<BuildProgress> PanoramaBuildManager::Poll(BuildId id) {
  SPH_TRY(Build* const build, Find(id));
  if (Ended(build->progress.stage)) return Ok(build->progress);
  const Step& step = build->steps[build->done];
  if (Status stepped = (this->*step.run)(*build, step.index); !stepped.ok()) {
    Abandon(*build, std::move(stepped));
  } else {
    ++build->done;
    Report(*build);
  }
  return Ok(build->progress);
}

Status PanoramaBuildManager::ExtractFeatures(Build& build, size_t index) {
  const FrameRef& frame = build.frames[index];
  SPH_TRY(const Residency found, frames_.ResidencyOf(frame));
  auto features = registration_.ExtractFeatures(frame);
  if (features.ok()) build.features.push_back(features.value);
  // Extraction faults the frame in, and a sphere of those is what cooling exists to avoid
  // (ADR 0023). On a refusal too, which often is a want of room.
  Status restored = PutBackOrKeep(build, frame, found);
  if (!features.ok()) {
    if (!restored.ok()) features.status.detail += "; and " + restored.detail;
    return features.status;
  }
  return restored;
}

Status PanoramaBuildManager::PutBack(Misplaced& misplaced) {
  // `NotFound` is a store opened for another capture (ADR 0097), with nowhere left to put anything
  // back.
  auto now = frames_.ResidencyOf(misplaced.frame);
  if (now.status.code == StatusCode::NotFound) return Status::Ok();
  if (!now.ok()) return now.status;
  if (misplaced.pinOwed && now.value == Residency::HeapPinned) {
    // A call that could not release it left it pinned (`PaintPreview`). Nothing in the core holds a
    // pin across calls, so this one is the engine's.
    if (Status released = frames_.Release(misplaced.frame); !released.ok()) return released;
    misplaced.pinOwed = false;
    // Asked again rather than assumed: pins are counted, and a holder's keeps the frame pinned.
    SPH_TRY(now.value, frames_.ResidencyOf(misplaced.frame));
  }
  misplaced.pinOwed = false;
  // The build only faults frames in, and leaves them unpinned in the heap. One found anywhere else
  // is where it was, or where something else has put it since. One that was in the heap to begin
  // with has no colder tier to go back to.
  const bool foundInHeap =
      misplaced.found == Residency::HeapUnpinned || misplaced.found == Residency::HeapPinned;
  if (now.value != Residency::HeapUnpinned || foundInHeap) return Status::Ok();
  return frames_.Demote(misplaced.frame, misplaced.found);
}

Status PanoramaBuildManager::PutBackOrKeep(Build& build, const FrameRef& frame, Residency found) {
  // A frame found pinned has no pin the build could owe: every pin on it is somebody else's.
  Misplaced misplaced{frame, found, found != Residency::HeapPinned};
  Status restored = PutBack(misplaced);
  // Kept for `Cancel` and the next `Start` to retry: no other capture opens while a frame is pinned.
  if (!restored.ok()) build.misplaced.push_back(misplaced);
  return restored;
}

Status PanoramaBuildManager::EstimatePair(Build& build, size_t index) {
  const auto [a, b] = build.pairs[index];
  const FeatureSet& first = build.features[a];
  const FeatureSet& second = build.features[b];
  // A frame with nothing to match is placed by its prior; asking would be refused as malformed.
  if (first.count > 0 && second.count > 0) {
    const Quat prior = Normalize(Multiply(Conjugate(build.poses[b].orientation),
                                          build.poses[a].orientation));
    auto pair = registration_.EstimatePairwise(first, second, prior, build.lens);
    if (pair.ok()) {
      build.estimated.push_back(std::move(pair.value));
    } else if (pair.status.code != StatusCode::RegistrationFailed) {
      // A declined edge is an answer about the pixels; anything else is the build going wrong.
      return pair.status;
    }
  }
  if (index + 1 == build.pairs.size()) return ForgetFeatures(build);
  return Status::Ok();
}

Status PanoramaBuildManager::Solve(Build& build, size_t) {
  // With no pairs at all the features were never needed past their extraction.
  if (build.pairs.empty()) {
    if (Status forgotten = ForgetFeatures(build); !forgotten.ok()) return forgotten;
  }
  std::vector<FramePrior> priors;
  priors.reserve(build.frames.size());
  for (size_t i = 0; i < build.frames.size(); ++i) {
    priors.push_back(FramePrior{build.frames[i].id, build.poses[i], build.frames[i].width,
                                build.frames[i].height});
  }
  auto solved = registration_.Refine(build.estimated, priors, build.lens);
  if (!solved.ok()) return solved.status;
  build.solution = std::move(solved.value);
  build.estimated.clear();
  build.progress.framesTotal = static_cast<int32_t>(build.frames.size());
  build.progress.framesPlacedBySensor =
      static_cast<int32_t>(build.solution.priorOnlyFrames.size());
  build.progress.pieces = build.solution.pieces;
  return Status::Ok();
}

Result<std::vector<FrameRef>> PanoramaBuildManager::Placed(const Build& build) const {
  std::vector<FrameRef> frames;
  frames.reserve(build.solution.frames.size());
  for (const FrameId id : build.solution.frames) {
    const auto found = std::find_if(build.frames.begin(), build.frames.end(),
                                    [id](const FrameRef& frame) { return frame.id == id; });
    if (found == build.frames.end()) {
      return Err<std::vector<FrameRef>>(StatusCode::Internal, kComponent,
                                        "the solve placed " + Named("frame", id.value)
                                            + ", which the build never read");
    }
    frames.push_back(*found);
  }
  // Read in step with `frames` by every caller, and `PaintPreview`'s refusal of a mismatch is too
  // late for the gaps, which are asked first.
  if (build.solution.rotations.size() != frames.size()) {
    return Err<std::vector<FrameRef>>(StatusCode::Internal, kComponent,
                                      "the solve placed " + std::to_string(frames.size())
                                          + " frames and gave "
                                          + std::to_string(build.solution.rotations.size())
                                          + " rotations");
  }
  return Ok(std::move(frames));
}

Status PanoramaBuildManager::JudgeGaps(Build& build, size_t) {
  SPH_TRY(const std::vector<FrameRef> frames, Placed(build));
  // The plan is judged only where `Resume` would take it as this capture's, by the same rules: a
  // fill appends to it and writes it down, so gaps in a plan no resume could read are gaps nothing
  // can act on. A refusal does not fail the build, whose panorama does not depend on it, and is
  // what `Gaps` gives.
  const auto refuse = [&build](const std::string& why) {
    build.gaps = Err<std::vector<CoverageGap>>(StatusCode::Unsupported, kComponent, why);
    return Status::Ok();
  };
  if (auto defect = SpecDefect(build.plan.spec)) {
    return refuse("this capture's document carries " + *defect);
  }
  // The cells the capture wrote down are its plan (ADR 0077). A document without any is replanned,
  // as `Resume` does.
  const bool replanning = build.plan.nodes.empty();
  if (replanning) {
    Result<CapturePlan> replanned = planner_.Plan(build.plan.spec);
    if (!replanned.ok()) {
      return refuse("this build's planner cannot plan this capture: " + replanned.status.detail);
    }
    if (auto defect = PlanDefect(replanned.value.nodes, build.plan.spec)) {
      return refuse("this build's planner laid a plan no resume could read: " + *defect);
    }
    build.plan.nodes = std::move(replanned.value.nodes);
  }
  // A later planner lays a different tessellation, and a stored plan the decoder took can still
  // leave out a cell a candidate is filed under.
  if (!FilesEveryCandidate(build.plan.nodes, build.candidates)) {
    return refuse(replanning
                      ? "this build's planner does not lay the cells this capture was taken in"
                      : "this capture's document names a cell its plan does not have");
  }
  // Each frame through the solve's lens as it was held, and the fill frames through it too: it is what
  // the preview is drawn through, so a gap found under it is a gap in the picture.
  std::vector<PlacedFrame> placed;
  placed.reserve(frames.size());
  for (size_t i = 0; i < frames.size(); ++i) {
    placed.push_back(PlacedFrame{
        build.solution.rotations[i],
        LensForFrame(build.solution.intrinsics, frames[i].width, frames[i].height)});
  }
  build.gaps = planner_.FindGaps(build.plan, placed, build.solution.intrinsics);
  return Status::Ok();
}

Status PanoramaBuildManager::Paint(Build& build, size_t) {
  SPH_TRY(const std::vector<FrameRef> frames, Placed(build));
  // Asked before the call, so that a refused one can be put right (`PaintPreview`): the frames are
  // the capture's. If a tier cannot be asked, the call is not made.
  std::vector<Residency> tiers;
  tiers.reserve(frames.size());
  for (const FrameRef& frame : frames) {
    SPH_TRY(const Residency tier, frames_.ResidencyOf(frame));
    tiers.push_back(tier);
  }
  const int32_t rows = (build.previewWidth / 2 + kSettlingSteps - 1) / kSettlingSteps;
  Status painted =
      composition_.PaintPreview(build.solution, frames, build.previewWidth, rows, build.draft);
  if (!painted.ok()) {
    for (size_t i = 0; i < frames.size(); ++i) {
      if (Status restored = PutBackOrKeep(build, frames[i], tiers[i]); !restored.ok()) {
        painted.detail += "; and " + restored.detail;
      }
    }
    return painted;
  }
  // A frame that the solve dropped, or that colours nothing, is a step the picture did not need.
  if (build.draft.finished) build.steps.resize(build.done + 1);
  if (build.done + 1 == build.steps.size() && !build.draft.finished) {
    return Fail(StatusCode::Internal, kComponent, "the preview took more steps than it was given");
  }
  return Status::Ok();
}

Status PanoramaBuildManager::ForgetFeatures(Build& build) {
  Status first;
  std::vector<FeatureSet> kept;
  for (const FeatureSet& set : build.features) {
    // A count of zero allocated nothing, and one with no identity was forgotten by an earlier pass.
    if (set.count == 0) continue;
    const auto discard = [this](const FrameRef& frame) {
      return frame.id.valid() ? Discard(frame) : Status::Ok();
    };
    Status descriptors = discard(set.descriptors);
    Status keypoints = discard(set.keypoints);
    if (!descriptors.ok() || !keypoints.ok()) {
      FeatureSet left = set;
      if (descriptors.ok()) left.descriptors = FrameRef{};
      if (keypoints.ok()) left.keypoints = FrameRef{};
      kept.push_back(left);
      if (first.ok()) first = descriptors.ok() ? keypoints : descriptors;
    }
  }
  build.features = std::move(kept);
  return first;
}

Status PanoramaBuildManager::GiveBackPreview(Build& build) {
  if (!build.draft.preview.id.valid()) return Status::Ok();
  if (Status discarded = Discard(build.draft.preview); !discarded.ok()) return discarded;
  build.draft = PreviewDraft{};
  return Status::Ok();
}

Status PanoramaBuildManager::Discard(const FrameRef& frame) {
  // `NotFound` is a store opened for another capture (ADR 0097), where nothing is left to forget.
  auto residency = frames_.ResidencyOf(frame);
  if (residency.status.code == StatusCode::NotFound) return Status::Ok();
  if (!residency.ok()) return residency.status;
  // The build's frames have handles nothing else was given, so every pin on one was taken for the
  // build and could not be let go. A feature frame is borrowed by every pair it is in, so there can
  // be several. Each release takes one, so this ends.
  while (residency.value == Residency::HeapPinned) {
    if (Status released = frames_.Release(frame); !released.ok()) return released;
    SPH_TRY(residency.value, frames_.ResidencyOf(frame));
  }
  return frames_.Forget(frame);
}

Status PanoramaBuildManager::Release(Build& build) {
  Status first = ForgetFeatures(build);
  if (Status given = GiveBackPreview(build); !given.ok() && first.ok()) first = given;
  std::vector<Misplaced> still;
  for (Misplaced& misplaced : build.misplaced) {
    if (Status restored = PutBack(misplaced); !restored.ok()) {
      still.push_back(misplaced);
      if (first.ok()) first = restored;
    }
  }
  build.misplaced = std::move(still);
  return first;
}

void PanoramaBuildManager::Abandon(Build& build, Status why) {
  // Given back on the way out, so a failed build holds nothing a caller has to cancel to recover.
  // What the store refused stays named here, and a `Cancel` retries it.
  (void)ForgetFeatures(build);
  (void)GiveBackPreview(build);
  build.progress.stage = BuildStage::Failed;
  build.progress.failure = std::move(why);
}

void PanoramaBuildManager::Report(Build& build) {
  // Named for the step the next `Poll` does.
  const size_t total = build.steps.size();
  build.progress.stage = build.done < total ? build.steps[build.done].stage : BuildStage::Complete;
  build.progress.fraction = static_cast<double>(build.done) / static_cast<double>(total);
}

Result<PanoramaBuildManager::Build*> PanoramaBuildManager::Find(BuildId id) {
  if (!build_ || build_->progress.id != id) {
    return Err<Build*>(StatusCode::NotFound, kComponent, "no such build");
  }
  return Ok(&*build_);
}

Result<PanoramaRef> PanoramaBuildManager::Panorama(BuildId id) {
  SPH_TRY(Build* const build, Find(id));
  if (build->progress.stage != BuildStage::Complete) {
    return Err<PanoramaRef>(StatusCode::FailedPrecondition, kComponent,
                            "this build has not completed");
  }
  // Asked, because opening another capture empties the store. Only `NotFound` says that the
  // panorama is gone.
  if (auto residency = frames_.ResidencyOf(build->draft.preview); !residency.ok()) {
    if (residency.status.code != StatusCode::NotFound) return residency.status;
    return Err<PanoramaRef>(StatusCode::FailedPrecondition, kComponent,
                            "the store no longer holds this build's panorama; build again");
  }
  PanoramaRef panorama;
  panorama.build = id;
  panorama.projection = Projection::Equirectangular;
  panorama.width = build->draft.preview.width;
  panorama.height = build->draft.preview.height;
  panorama.preview = build->draft.preview;
  return Ok(panorama);
}

Result<FramePreview> PanoramaBuildManager::PanoramaPreview(BuildId id) {
  SPH_TRY(const PanoramaRef panorama, Panorama(id));
  const FrameRef& frame = panorama.preview;
  SPH_TRY(PinnedFrame pixels, PinnedFrame::Open(frames_, frame));
  // Row by row, since a frame's rows are `stride` apart and the page wants them packed.
  const size_t row = static_cast<size_t>(frame.width) * 4;
  FramePreview preview;
  preview.frame = frame.id;
  preview.width = frame.width;
  preview.height = frame.height;
  preview.format = PixelFormat::RGBA8;
  preview.pixels.resize(row * static_cast<size_t>(frame.height));
  for (int32_t y = 0; y < frame.height; ++y) {
    std::copy_n(pixels.Row(y), row, preview.pixels.data() + row * static_cast<size_t>(y));
  }
  if (Status released = pixels.Release(); !released.ok()) return released;
  return Ok(std::move(preview));
}

Result<FoundGaps> PanoramaBuildManager::Gaps(BuildId id) {
  SPH_TRY(Build* const build, Find(id));
  if (build->progress.stage != BuildStage::Complete) {
    return Err<FoundGaps>(StatusCode::FailedPrecondition, kComponent,
                          "the build has not completed");
  }
  SPH_TRY(std::vector<CoverageGap> gaps, build->gaps);
  return Ok(FoundGaps{std::move(gaps), build->judged});
}

Status PanoramaBuildManager::Cancel(BuildId id) {
  SPH_TRY(Build* const build, Find(id));
  if (Status released = Release(*build); !released.ok()) {
    if (!Ended(build->progress.stage)) {
      build->progress.stage = BuildStage::Failed;
      build->progress.failure = Fail(StatusCode::Cancelled, kComponent, "cancelled");
    }
    return released;
  }
  build_.reset();
  return Status::Ok();
}

}  // namespace sphanorama
