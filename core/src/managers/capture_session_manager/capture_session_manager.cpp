#include "managers/capture_session_manager/capture_session_manager.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <array>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "utilities/quaternion.h"
#include "utilities/saved_capture.h"
#include "utilities/session_document.h"

namespace sphanorama {
namespace {
constexpr const char* kComponent = "CaptureSessionManager";

// The first candidate identity from `next` on that no recorded pick names. A pick can outlive the
// counter it came from, and an identity issued twice would hand it to a frame nobody chose (ADR
// 0070). Only an absent pick is skipped: one that cannot be read may name the next identity.
Result<uint64_t> PastEveryPick(IProjectStoreAccess& projects, ProjectId project,
                               const CapturePlan& plan, uint64_t next) {
  for (const CoverageNode& node : plan.nodes) {
    auto pick = projects.ReadDocument(project, SelectionDocumentKey(node.id));
    if (!pick.ok()) {
      if (pick.status.code == StatusCode::NotFound) continue;
      return pick.status;
    }
    // One that does not parse steps past nothing, and a build refuses it.
    if (const auto named = ParseSelectionDocument(pick.value)) {
      next = std::max(next, named->value + 1);
    }
  }
  return Ok(next);
}

// Whether every counter these identities step stays inside what the decoder accepts. The candidate
// counter bounds the candidates too, since the decoder raises it past each of them.
bool LeavesHeadroom(const SessionDocument& stored) {
  if (!IdentityWithHeadroom(stored.session) || stored.nextCandidate > (uint64_t{1} << 52)) {
    return false;
  }
  return std::all_of(stored.candidates.begin(), stored.candidates.end(),
                     [](const Candidate& c) { return IdentityWithHeadroom(c.frame.id.value); });
}

// How long the camera is held on a cell before a burst fires by itself: long enough that swinging
// past one does not. A starting point, not a measurement (ADR 0043).
constexpr int64_t kDwellNs = 2'000'000'000;
// The most one tick adds to a dwell. A tab that was hidden comes back with one sample and an
// interval of however long it was away, which would fire a burst at once. The page ticks at least
// every 250 ms, so a running loop stays under this.
constexpr int64_t kMaxDwellCreditNs = 300'000'000;
// How long a burst goes on without a reading. A browser's sensor reports every 16 ms or so, and the
// pose engine calls the same gap a stall. It has to be shorter than a burst, about 470 ms, or it
// never acts. A starting point, to be checked on a phone (ADR 0093).
constexpr int64_t kLongestSilenceNs = 250'000'000;
constexpr double kRadToDeg = 180.0 / std::numbers::pi;

// How many candidates a cell keeps, which bounds what it takes on disk and shows in the strip, and
// would otherwise grow with every retake. With eight, a retake of five leaves the best three of what was
// there (ADR 0037, ADR 0106).
constexpr size_t kMostCandidatesPerCell = 8;

// Puts a cell best first, and answers how many of its candidates the ranking named. Those it left
// out follow, and a trim must not read their place as the engine's judgement. A ranking that
// repeats or omits one neither duplicates nor loses a frame.
size_t Reorder(std::vector<Candidate>& cell, const std::vector<CandidateId>& order) {
  std::vector<Candidate> ranked;
  ranked.reserve(cell.size());
  const auto alreadyPlaced = [&ranked](const CandidateId id) {
    return std::any_of(ranked.begin(), ranked.end(), [id](const Candidate& placed) {
      return placed.id.value == id.value;
    });
  };

  for (const CandidateId id : order) {
    if (alreadyPlaced(id)) continue;
    const auto found = std::find_if(cell.begin(), cell.end(), [id](const Candidate& candidate) {
      return candidate.id.value == id.value;
    });
    if (found != cell.end()) ranked.push_back(*found);
  }
  const size_t judged = ranked.size();
  for (const Candidate& candidate : cell) {
    if (!alreadyPlaced(candidate.id)) ranked.push_back(candidate);
  }
  cell = std::move(ranked);
  return judged;
}

// How long before a refused write is tried again. A frame is megabytes, too much to offer a full
// disk on every tick, and whoever frees some space should soon see it noticed.
constexpr int64_t kSaveRetryNs = 5'000'000'000;

// A frame's worth of samples at sensor rate, with room to spare.
constexpr size_t kDrainBatch = 64;
// Twice what the page keeps for a core that is busy, so only a port that never runs dry gets this far.
constexpr size_t kMostReadingsATick = 1024;

// A camera that is gone took its locks with it, and says that there is none to unlock.
Status Unlock(ICameraAccess& camera) {
  Status unlocked = camera.SetLocks(false, false, false);
  return unlocked.code == StatusCode::FailedPrecondition ? Status::Ok() : unlocked;
}

// Two failures in one status. The cause keeps its code, since that is what a caller acts on.
Status Also(Status cause, const Status& unlock) {
  if (unlock.ok()) return cause;
  if (!cause.detail.empty()) cause.detail += "; ";
  cause.detail += "and the camera is still locked: " + unlock.detail;
  return cause;
}
}

CaptureSessionManager::CaptureSessionManager(ICoveragePlannerEngine& planner, IPoseEngine& pose,
                                             IFrameQualityEngine& quality,
                                             IFramePreviewEngine& preview, ICameraAccess& camera,
                                             IMotionSensorAccess& sensor,
                                             IFrameStoreAccess& frames,
                                             IProjectStoreAccess& projects, IClock& clock)
    : planner_(planner), pose_(pose), quality_(quality), preview_(preview), camera_(camera),
      sensor_(sensor), frames_(frames), projects_(projects), clock_(clock) {}

Status CaptureSessionManager::Exists(ProjectId project) const {
  return ProjectExists(project, projects_.ReadDocument(project, kTitleKey), kComponent);
}

Status CaptureSessionManager::RequireSession() const {
  return session_ ? Status::Ok()
                 : Fail(StatusCode::FailedPrecondition, kComponent, "no session in progress");
}

bool CaptureSessionManager::HasNode(NodeId node) const {
  return FindNode(node) != nullptr;
}

const CoverageNode* CaptureSessionManager::FindNode(NodeId node) const {
  const auto found = std::find_if(session_->plan.nodes.begin(), session_->plan.nodes.end(),
                                  [&](const CoverageNode& n) { return n.id.value == node.value; });
  return found == session_->plan.nodes.end() ? nullptr : &*found;
}

std::vector<Candidate> CaptureSessionManager::AllCandidates() const {
  std::vector<Candidate> all;
  for (const auto& [node, candidates] : session_->candidates) {
    all.insert(all.end(), candidates.begin(), candidates.end());
  }
  return all;
}

Result<SessionId> CaptureSessionManager::Begin(ProjectId project, const CapturePlanSpec& spec) {
  if (session_) {
    // Replacing a live session would drop the only handles to its frames.
    return Err<SessionId>(StatusCode::FailedPrecondition, kComponent,
                          "a session is already in progress; end it first");
  }

  // Before the camera, and because a write creates storage on demand: a session on an id nobody
  // created would leave an untitled project in the user's list.
  if (Status exists = Exists(project); !exists.ok()) return exists;

  // Before the camera, which only a session that can be had should turn on (ADR 0044).
  SPH_TRY(const MotionCapability motion, RequireMotion());

  // Before the plan, which is sized from the camera's field of view.
  auto opened = camera_.Open(CameraOpenSpec{});
  if (!opened.ok()) return opened.status;

  CapturePlanSpec resolved = spec;
  if (resolved.horizontalFovDeg <= 0.0) resolved.horizontalFovDeg = opened.value.horizontalFovDeg;
  if (resolved.verticalFovDeg <= 0.0) resolved.verticalFovDeg = opened.value.verticalFovDeg;

  resolved.motion = motion;

  // Every refusal from here on closes the camera, or its light stays on for a session that never
  // was.
  auto plan = planner_.Plan(resolved);
  if (!plan.ok()) {
    (void)camera_.Close();
    return plan.status;
  }
  // The rules a resume holds a stored spec and its cells to, held here too: a planner looser than
  // they are would begin a capture nothing could resume (ADR 0077). The planner's own refusal comes
  // first, since it says more.
  if (auto defect = SpecDefect(resolved)) {
    (void)camera_.Close();
    return Err<SessionId>(StatusCode::InvalidArgument, kComponent,
                          std::string("this capture would be planned from ") + *defect);
  }
  // `Internal`, since the caller's spec has passed.
  if (auto defect = PlanDefect(plan.value.nodes, resolved)) {
    (void)camera_.Close();
    return Err<SessionId>(StatusCode::Internal, kComponent,
                          std::string("the planner laid a plan no resume could read: ") + *defect);
  }
  // From where the last capture in this tab left off: the page may still hold its identities.
  auto next = PastEveryPick(projects_, project, plan.value, next_candidate_);
  if (!next.ok()) {
    (void)camera_.Close();
    return next.status;
  }

  auto initialPose = StartTracking(resolved.motion);
  if (!initialPose.ok()) return initialPose.status;

  // Last, once nothing left can refuse, since a capture begun again on a project replaces the one it
  // had. No other project's photos are touched (ADR 0097).
  Status ready = frames_.Remove(project);
  if (ready.ok()) ready = frames_.Open(project);
  if (!ready.ok()) {
    (void)StopDevices();
    return ready;
  }

  // The spec asked for, since a planner may hand back another with its cells (ADR 0077).
  plan.value.spec = resolved;
  next_candidate_ = next.value;
  Session session;
  session.project = project;
  session.id = SessionId{next_session_++};
  session.plan = std::move(plan.value);
  session.pose = initialPose.value;
  session.lastSampleNs = clock_.MonotonicNs();
  session.camera = opened.value;
  session_ = std::move(session);
  // Now rather than only at `End`, which a reload never reaches. A refusal is guidance's to report.
  (void)Save();
  return Ok(session_->id);
}

Result<MotionCapability> CaptureSessionManager::RequireMotion() {
  // Without a sensor the pose stays the identity it was born with, and every cell fills with
  // whatever the phone was pointed at (ADR 0044). A probe that fails is refused alongside `None`:
  // neither has shown that this device can sense a direction.
  auto capability = sensor_.Capabilities();
  if (!capability.ok()) {
    return Err<MotionCapability>(StatusCode::SensorUnavailable, kComponent,
                                 "this device could not say whether it has motion sensors: "
                                     + capability.status.detail);
  }
  if (capability.value == MotionCapability::None) {
    return Err<MotionCapability>(StatusCode::SensorUnavailable, kComponent,
                                 "this device reports no motion sensors, and a capture cannot "
                                 "place its frames without one");
  }
  return capability;
}

Result<PoseState> CaptureSessionManager::StartTracking(MotionCapability motion) {
  // Always fused: `RequireMotion` has turned away every device with nothing to fuse.
  auto initial = pose_.Initial(PoseMode::Fused, motion);
  Status started = initial.status;
  if (started.ok()) started = sensor_.Start(60);
  if (started.ok()) started = camera_.StartPreview();
  if (!started.ok()) {
    (void)StopDevices();
    return started;
  }
  return initial;
}

Status CaptureSessionManager::StopDevices() {
  (void)sensor_.Stop();
  (void)camera_.StopPreview();
  return camera_.Close();
}

Result<SessionId> CaptureSessionManager::Resume(ProjectId project) {
  if (session_) {
    return Err<SessionId>(StatusCode::FailedPrecondition, kComponent,
                          "a session is already in progress; end it first");
  }

  // Everything that can refuse does so before the camera opens. A document this build cannot read is
  // kept: a later one may read it, and it is the only record of the capture.
  if (Status exists = Exists(project); !exists.ok()) return exists;
  SPH_TRY(const SessionDocument stored,
          ReadCapture(project, projects_.ReadDocument(project, kSessionDocumentKey), kComponent));
  // Each identity steps a counter, and one stepped past the bound would write a document this
  // decoder refuses. Only an edited document carries one.
  if (!LeavesHeadroom(stored)) {
    return Err<SessionId>(StatusCode::Unsupported, kComponent,
                          "this project's session document names an identity too near the top to "
                          "resume");
  }

  // The live capability: the document does not say what this device can sense today.
  SPH_TRY(const MotionCapability motion, RequireMotion());

  // With every photo gone there is nothing to come back to, which is the listing's answer too.
  if (!stored.candidates.empty()) {
    SPH_TRY(const bool has, frames_.HasPhotosOf(project));
    if (!has) {
      return Err<SessionId>(StatusCode::FailedPrecondition, kComponent,
                            "the photos of this capture are no longer on this device");
    }
  }

  // Every refusal of the document's own bytes is `Unsupported`, since a resume pressed again would
  // be refused again. The spec is held to the rule on either path: the page sizes its overlay from
  // it.
  if (auto defect = SpecDefect(stored.spec)) {
    return Err<SessionId>(StatusCode::Unsupported, kComponent,
                          std::string("this project's session document carries ") + *defect);
  }
  Result<CapturePlan> plan = Ok(CapturePlan{});
  // The stored cells, since a later planner may lay others under the same ids (ADR 0077). A
  // version-2 document has none and is replanned.
  if (stored.nodes.empty()) {
    plan = planner_.Plan(stored.spec);
    if (!plan.ok()) {
      return Err<SessionId>(StatusCode::Unsupported, kComponent,
                            "this build's planner cannot plan this project's session: "
                                + plan.status.detail);
    }
  } else {
    plan.value.nodes = stored.nodes;
  }
  plan.value.spec = stored.spec;
  // Only a replan can fail this; the decoder has held stored cells to it.
  if (auto defect = PlanDefect(plan.value.nodes, stored.spec)) {
    return Err<SessionId>(StatusCode::Unsupported, kComponent,
                          std::string("this build's planner laid a plan no resume could read: ")
                              + *defect);
  }

  if (!FilesEveryCandidate(plan.value.nodes, stored.candidates)) {
    return Err<SessionId>(StatusCode::Unsupported, kComponent,
                          "this project's session document names a cell this plan does not have");
  }

  SPH_TRY(const uint64_t next, PastEveryPick(projects_, project, plan.value, stored.nextCandidate));

  if (Status opened = frames_.Open(project); !opened.ok()) return opened;

  // Before the session, since a store that will not take a frame leaves a coverage map naming
  // pixels nothing can reach. A failure partway leaves the frames it took: forgetting one would
  // delete the user's photo, and `Adopt` takes it again on the next try.
  std::vector<Candidate> kept;
  std::vector<FrameRef> lost;
  for (const Candidate& candidate : stored.candidates) {
    const Status taken = frames_.Adopt(candidate.frame);
    // A damaged line costs its own photo. Nothing is forgotten for it: the store never took the
    // frame, and may issue its identity again.
    if (taken.code == StatusCode::InvalidArgument
        || taken.code == StatusCode::FrameStoreExhausted) {
      continue;
    }
    if (!taken.ok()) {
      return Err<SessionId>(taken.code, kComponent,
                            "a captured frame could not be taken back: " + taken.detail);
    }
    // A full disk, or a tab killed while it was writing, leaves a document naming photos that are
    // not there. Without them the cell is a hole again. A tier that cannot say has not said so.
    if (const auto held = frames_.Has(candidate.frame); held.ok() && !held.value) {
      lost.push_back(candidate.frame);
    } else {
      kept.push_back(candidate);
    }
  }
  const bool reopened = kept.size() != stored.candidates.size();

  // Last, once nothing left can refuse: the page has the camera open and this puts it to use.
  auto opened = camera_.Open(CameraOpenSpec{});
  if (!opened.ok()) return opened.status;

  auto initialPose = StartTracking(motion);
  if (!initialPose.ok()) return initialPose.status;

  Session session;
  session.project = project;
  session.id = SessionId{stored.session};
  session.plan = std::move(plan.value);
  session.pose = initialPose.value;
  session.lastSampleNs = clock_.MonotonicNs();
  session.camera = opened.value;
  for (const Candidate& candidate : kept) {
    session.candidates[candidate.node.value].push_back(candidate);
  }
  session.backlog.dropped = std::move(lost);
  session_ = std::move(session);
  // Past what the document used and past every pick, or the next burst would reissue a restored
  // candidate's identity.
  next_candidate_ = next;
  if (stored.session >= next_session_) next_session_ = stored.session + 1;
  // A build started now reads the document: it refuses a pick beyond its counter, and fails on a
  // frame that is gone.
  if (next != stored.nextCandidate || reopened) (void)Save();
  return Ok(session_->id);
}

Status CaptureSessionManager::WriteSessionDocument() const {
  // Asked at every write: a project deleted while it is captured stays deleted.
  if (Status exists = Exists(session_->project); !exists.ok()) return exists;

  SessionDocument stored;
  stored.session = session_->id.value;
  stored.nextCandidate = next_candidate_;
  stored.spec = session_->plan.spec;
  stored.nodes = session_->plan.nodes;
  stored.candidates = AllCandidates();
  const Backlog& backlog = session_->backlog;
  if (!backlog.refused.empty()) {
    stored.candidates.insert(stored.candidates.end(), backlog.displaced.begin(),
                             backlog.displaced.end());
  }
  for (const FrameRef& frame : backlog.refused) stored.unsaved.insert(frame.id.value);
  return projects_.WriteDocument(session_->project, kSessionDocumentKey,
                                 EncodeSessionDocument(stored));
}

Status CaptureSessionManager::Save() {
  Backlog& backlog = session_->backlog;
  while (!backlog.frames.empty()) SpillNext();

  const Status written = WriteSessionDocument();
  backlog.document = backlog.documentRefused = !written.ok();
  if (!written.ok()) {
    backlog.retryNs = clock_.MonotonicNs() + kSaveRetryNs;
    return written;
  }
  if (backlog.refused.empty()) {
    for (const Candidate& candidate : backlog.displaced) backlog.dropped.push_back(candidate.frame);
    backlog.displaced.clear();
  }
  for (const FrameRef& frame : std::exchange(backlog.dropped, {})) Forget(frame);
  return written;
}

void CaptureSessionManager::SaveSome() {
  Backlog& backlog = session_->backlog;
  if (!backlog.frames.empty()) return SpillNext();

  const bool retry = clock_.MonotonicNs() >= backlog.retryNs;
  if (backlog.document && (retry || !backlog.documentRefused)) {
    (void)Save();
  } else if (retry && !backlog.refused.empty()) {
    // The next one follows on the next tick for as long as the tier takes them. The document goes with each:
    // it says which photos a later tab will find.
    if (Spill(backlog.refused.front()).ok()) {
      backlog.refused.pop_front();
      (void)Save();
    } else {
      backlog.retryNs = clock_.MonotonicNs() + kSaveRetryNs;
    }
  }
}

void CaptureSessionManager::SpillNext() {
  Backlog& backlog = session_->backlog;
  const FrameRef frame = backlog.frames.front();
  backlog.frames.pop_front();
  if (Spill(frame).ok()) return;
  backlog.refused.push_back(frame);
  backlog.retryNs = clock_.MonotonicNs() + kSaveRetryNs;
}

Status CaptureSessionManager::SaveTheLast() {
  Backlog& backlog = session_->backlog;
  std::deque<FrameRef> offered = std::exchange(backlog.refused, {});
  offered.insert(offered.end(), backlog.frames.begin(), backlog.frames.end());
  backlog.frames.clear();
  std::vector<FrameRef> lost;
  Status refusal = Status::Ok();
  for (const FrameRef& frame : offered) {
    if (Status spilled = Spill(frame); !spilled.ok()) {
      refusal = std::move(spilled);
      lost.push_back(frame);
    }
  }
  for (auto& [node, cell] : session_->candidates) {
    const size_t gone = std::erase_if(cell, [&](const Candidate& candidate) {
      return std::any_of(lost.begin(), lost.end(),
                         [&](const FrameRef& frame) { return frame.id == candidate.frame.id; });
    });
    // What the lost ones displaced takes its place back.
    if (gone == 0) continue;
    std::erase_if(backlog.displaced, [&](const Candidate& candidate) {
      if (candidate.node.value != node) return false;
      cell.push_back(candidate);
      return true;
    });
  }
  const Status written = Save();
  // Whether that took or not: none of them ever reached the disk, so no document can lose them. Kept,
  // they would be charged for with nobody to free them, and a resume in this page would run into them.
  for (const FrameRef& frame : lost) Forget(frame);
  return written.ok() ? refusal : written;
}

Status CaptureSessionManager::Spill(const FrameRef& frame) {
  Status spilled = frames_.Demote(frame, Residency::Spilled);
  // A frame forgotten since it joined the line, or a device with nowhere to spill, which the page
  // says before the capture starts.
  if (spilled.code == StatusCode::NotFound || spilled.code == StatusCode::Unsupported) {
    return Status::Ok();
  }
  return spilled;
}

bool CaptureSessionManager::IsBehind() const {
  const Backlog& backlog = session_->backlog;
  return !backlog.frames.empty() || (backlog.document && !backlog.documentRefused);
}

void CaptureSessionManager::Forget(const FrameRef& frame) {
  // A refusal keeps the last handle to bytes the store still charges for. `NotFound` is none, since
  // there is nothing left to hold.
  const Status forgotten = frames_.Forget(frame);
  if (!forgotten.ok() && forgotten.code != StatusCode::NotFound) {
    session_->backlog.dropped.push_back(frame);
  }
}

Result<CapturePlan> CaptureSessionManager::GetPlan() const {
  if (auto status = RequireSession(); !status.ok()) return status;
  return Ok(session_->plan);
}

Result<CaptureGuidance> CaptureSessionManager::OnMotion() {
  if (auto status = RequireSession(); !status.ok()) return status;

  SaveSome();
  if (session_->cameraStillLocked) {
    session_->cameraStillLocked = !Unlock(camera_).ok();
  }

  // To the last one waiting: a tick after a stall finds hundreds, and with newer ones left behind the
  // pose would be an old one.
  std::vector<ImuSample> batch;
  bool caughtUp = false;
  while (!caughtUp && batch.size() < kMostReadingsATick) {
    std::array<ImuSample, kDrainBatch> pulled{};
    const auto drained = sensor_.Drain(std::span<ImuSample>(pulled));
    // A port that cannot be read has nothing new to say.
    if (!drained.ok()) break;
    // A count taken on faith would read past the array.
    const auto count = static_cast<size_t>(std::clamp<int64_t>(drained.value, 0, kDrainBatch));
    const auto fresh = std::span<const ImuSample>(pulled).first(count);
    batch.insert(batch.end(), fresh.begin(), fresh.end());
    caughtUp = count < kDrainBatch;
  }

  // Every failure from here on goes through `Abandon`: a client may stop ticking once calls fail,
  // and a burst left armed would hold the camera's locks for good.
  bool interrupted = false;
  if (!batch.empty()) {
    // By the readings' own clock, since a slow tick delivers late what was measured in time. All of
    // them, since a break can lie behind a reading that was still waiting when the ticks stopped.
    int64_t last = session_->pose.pose.timestampNs;
    for (const ImuSample& reading : batch) {
      interrupted = interrupted || reading.timestampNs - last > kLongestSilenceNs;
      last = std::max(last, reading.timestampNs);
    }
    auto advanced = pose_.Integrate(session_->pose, batch);
    if (!advanced.ok()) return Abandon(advanced.status);
    session_->pose = advanced.value;
    if (caughtUp) session_->lastSampleNs = clock_.MonotonicNs();
  }

  // Asked every tick rather than cached, so guidance cannot aim at a cell a burst has just
  // finished.
  auto covered = Coverage();
  if (!covered.ok()) return Abandon(covered.status);

  // A pose the solve would refuse is no measurement, whatever its confidence says. Left as it
  // stands it faces the identity, and the dwell fires into a cell `ArmBurst` refuses (ADR 0065).
  PoseSample aim = session_->pose.pose;
  if (PoseSampleDefect(aim)) aim.confidence = 0.0;
  auto located = planner_.Locate(aim, session_->plan, covered.value);
  if (located.ok() && located.value.action == GuidanceAction::Seek && !session_->retakes.empty()) {
    // Outside every cell, a cell asked for again comes before the ones that are merely open (ADR 0106).
    covered.value.holes.clear();
    for (const uint64_t asked : session_->retakes) covered.value.holes.push_back(NodeId{asked});
    located = planner_.Locate(aim, session_->plan, covered.value);
  }
  if (!located.ok()) return Abandon(located.status);
  CaptureGuidance guidance = located.value;

  // Derived here rather than taken from the planner, so the page parks its reticle on the same fact
  // that `ArmBurst` refuses on.
  guidance.aimKnown = aim.confidence > 0.0;

  // Advisory: an engine that cannot estimate it yet does not fail the tick.
  if (auto stability = pose_.Stability(batch); stability.ok()) {
    guidance.stability = stability.value;
  }

  // After the pose, so the frame is scored against the attitude this batch produced (ADR 0018).
  if (session_->burst) {
    // The armed cell, not the nearest: a burst that followed the user would mix two cells in one
    // set.
    guidance.targetNode = session_->burst->node;
    SPH_TRY(const BurstTick advanced, AdvanceBurst(interrupted));
    switch (advanced) {
      case BurstTick::Filling: guidance.action = GuidanceAction::Firing; break;
      case BurstTick::Filled: guidance.action = GuidanceAction::CellDone; break;
      case BurstTick::LeftTheCell: guidance.action = GuidanceAction::TooFast; break;
      case BurstTick::SensorSilent: guidance.action = GuidanceAction::SensorSilent; break;
    }
  }

  // The dwell, after the burst has had its say about the action (ADR 0043). It starts again when
  // the *cell* changes though the action does not: a slow pan holds `HoldStill` across several.
  Dwell& dwell = session_->dwell;
  const int64_t now = clock_.MonotonicNs();
  const bool held = guidance.action == GuidanceAction::HoldStill;
  const bool sameCell = dwell.node.has_value() && dwell.node->value == guidance.targetNode.value;
  if (!held || !sameCell) {
    dwell.heldNs = 0;
    dwell.node = held ? std::optional<NodeId>(guidance.targetNode) : std::nullopt;
  // Only a tick with a sample adds time, since a silent sensor may have left the cell. The clamp
  // also stops a clock that stepped back from taking away dwell the user held.
  } else if (!batch.empty()) {
    dwell.heldNs += std::clamp(now - dwell.markedNs, int64_t{0}, kMaxDwellCreditNs);
  }
  dwell.markedNs = now;
  // On every tick, since `Locate` may leave anything in it; capped, because one tick can pass the
  // end.
  guidance.heldFraction = held ? std::min(1.0, static_cast<double>(dwell.heldNs) / kDwellNs) : 0.0;
  if (held) {
    if (dwell.heldNs >= kDwellNs) {
      // An edge, and the dwell starts again: the client may be refused the arm, and nothing else
      // would ever fire. A client slower than a dwell sees a second one while the first arm is out,
      // which `ArmBurst` refuses and the page ignores.
      guidance.action = GuidanceAction::Fire;
      dwell.heldNs = 0;
    }
  }

  // Nothing is left to hold still for, and the phone may be put away: no tick may follow this one.
  if (guidance.action == GuidanceAction::SphereDone && IsBehind()) (void)Save();
  guidance.cameraStillLocked = session_->cameraStillLocked;
  const Backlog& backlog = session_->backlog;
  guidance.saveState = backlog.documentRefused || !backlog.refused.empty() ? SaveState::NotSaving
                       : IsBehind()                                        ? SaveState::Saving
                                                                           : SaveState::Saved;
  return Ok(guidance);
}

Status CaptureSessionManager::ArmBurst(NodeId node, const BurstSpec& burst) {
  if (auto status = RequireSession(); !status.ok()) return status;
  const CoverageNode* aimed = FindNode(node);
  if (aimed == nullptr) return Fail(StatusCode::NotFound, kComponent, "no such cell in the plan");
  if (burst.frameCount <= 0) {
    return Fail(StatusCode::InvalidArgument, kComponent, "a burst needs at least one frame");
  }
  // Below zero, either wait makes every frame overdue instead of failing.
  if (burst.intervalMs < 0) {
    return Fail(StatusCode::InvalidArgument, kComponent, "a burst interval cannot be negative");
  }
  if (burst.settleMs < 0) {
    return Fail(StatusCode::InvalidArgument, kComponent, "a burst settle cannot be negative");
  }
  // The burst in flight holds the locks and frames it has not committed.
  if (session_->burst) {
    return Fail(StatusCode::Busy, kComponent, "a burst is already in flight");
  }

  // A burst files whatever the camera sees under this cell, so the camera has to be on it: the
  // phone may have moved since the tick that said `Fire` (ADR 0041).
  //
  // First that anything has measured a direction. An unanchored pose sits at the identity, dead on
  // whichever cell is there (ADR 0044). A broken pose is asked about before that, since it is a
  // defect and not a reading still to come (ADR 0065).
  if (const std::optional<std::string_view> defect = PoseSampleDefect(session_->pose.pose)) {
    return Fail(StatusCode::Internal, kComponent,
                "the pose engine reported a pose with " + std::string(*defect));
  }
  if (!(session_->pose.pose.confidence > 0.0)) {
    return Fail(StatusCode::NotAimed, kComponent,
                "nothing has measured where the camera is pointing yet");
  }
  if (SensorIsSilent()) {
    return Fail(StatusCode::NotAimed, kComponent, "the motion sensor has stopped reporting");
  }

  const double offBy =
      AngleBetweenDirections(Direction(session_->pose.pose.orientation),
                             Direction(aimed->targetOrientation)) * kRadToDeg;

  // A plain comparison, since `PlanDefect` has held every cell of the plan to a usable cone and
  // target.
  if (offBy > aimed->acceptanceConeDeg) {
    return Fail(StatusCode::NotAimed, kComponent, "the camera is not aimed at that cell");
  }

  // One exposure for the whole burst, or selection compares brightness rather than sharpness.
  if (auto locked = camera_.SetLocks(burst.lockExposure, burst.lockWhiteBalance, burst.lockFocus);
      !locked.ok()) {
    return locked;
  }
  session_->cameraStillLocked = false;

  // Asked again, and after the locks: a camera whose exposure has just been pinned long is the one
  // that drops from 30 fps to 15, and a stale rate fills the burst with duplicates (ADR 0045). A
  // refusal keeps what the session had.
  if (auto refreshed = camera_.Capabilities(); refreshed.ok()) {
    // Zero is "the platform will not say", so it replaces nothing. The rate stands by itself; the
    // frame and its angles describe one shape and are kept or taken together.
    const CameraCapabilities kept = session_->camera;
    CameraCapabilities& now = session_->camera;
    now = refreshed.value;
    if (!(now.maxBurstFps > 0.0)) now.maxBurstFps = kept.maxBurstFps;
    const bool anglesDerived = std::isfinite(now.horizontalFovDeg) && now.horizontalFovDeg > 0.0 &&
                               std::isfinite(now.verticalFovDeg) && now.verticalFovDeg > 0.0;
    if (now.maxWidth <= 0 || now.maxHeight <= 0 || !anglesDerived) {
      now.maxWidth = kept.maxWidth;
      now.maxHeight = kept.maxHeight;
      now.horizontalFovDeg = kept.horizontalFovDeg;
      now.verticalFovDeg = kept.verticalFovDeg;
    }
  }

  session_->burst = Burst{node, aimed->targetOrientation, aimed->acceptanceConeDeg, burst, {}, 0};
  // The camera now has to converge on the locks, and the first frame waits for it (ADR 0032).
  session_->burst->nextFrameNs = clock_.MonotonicNs() + BurstSettleNs();
  return Status::Ok();
}

int64_t CaptureSessionManager::CameraFramePeriodNs() const {
  // Spelled so that a NaN rate is "will not say" too.
  if (!(session_->camera.maxBurstFps > 0.0)) return 0;

  // Capped before the conversion, since a double past int64's range converts to anything at all, a
  // negative period included. A camera slower than a frame an hour cannot be burst from.
  constexpr int64_t kSlowestUsefulFramePeriodNs = 3'600'000'000'000;
  const double period = 1000000000.0 / session_->camera.maxBurstFps;
  if (!(period < static_cast<double>(kSlowestUsefulFramePeriodNs))) {
    return kSlowestUsefulFramePeriodNs;
  }
  return static_cast<int64_t>(period);
}

int64_t CaptureSessionManager::BurstIntervalNs() const {
  int64_t interval = static_cast<int64_t>(session_->burst->spec.intervalMs) * 1000000;

  // `PeekPreviewFrame` hands back the *latest* frame, so asking faster than the camera makes them
  // fills the burst with duplicates of one exposure.
  const int64_t byCamera = CameraFramePeriodNs();
  if (byCamera > interval) interval = byCamera;
  return interval;
}

int64_t CaptureSessionManager::BurstSettleNs() const {
  int64_t settle = static_cast<int64_t>(session_->burst->spec.settleMs) * 1000000;

  // Within one frame period of arming, the latest frame is one from before the locks.
  const int64_t byCamera = CameraFramePeriodNs();
  if (byCamera > settle) settle = byCamera;
  return settle;
}

Status CaptureSessionManager::Disarm(bool rollBack) {
  if (!session_->burst) return Status::Ok();
  if (rollBack) {
    // Only this burst's frames, and they were never in the cell.
    for (const auto& candidate : session_->burst->pending) Forget(candidate.frame);
  }
  const NodeId node = session_->burst->node;
  session_->burst.reset();

  // What a filled burst added. After any other, the cell has nothing new to write out.
  Cool(session_->candidates[node.value]);

  // Once its frames are out, rather than only at `End`, which a tab that dies never reaches. A build
  // reads the document too (ADR 0070).
  session_->backlog.document = true;

  // Reported, since a viewfinder left locked is one the user cannot fix by pointing elsewhere.
  const Status unlocked = Unlock(camera_);
  session_->cameraStillLocked = !unlocked.ok();
  return unlocked;
}

Status CaptureSessionManager::Abandon(const Status& cause) {
  // A no-op when nothing is armed. The refused unlock is folded in, not dropped.
  const Status disarmed = Disarm(true);
  // Now, since no tick may follow a failing one.
  if (IsBehind()) (void)Save();
  return Also(cause, disarmed);
}

void CaptureSessionManager::Cool(const std::vector<Candidate>& candidates) {
  Backlog& backlog = session_->backlog;
  for (const auto& candidate : candidates) {
    // One already on disk would only take another's turn.
    if (const auto tier = frames_.ResidencyOf(candidate.frame);
        tier.ok() && tier.value == Residency::Spilled) {
      continue;
    }
    const bool refused = std::any_of(
        backlog.refused.begin(), backlog.refused.end(),
        [&](const FrameRef& waiting) { return waiting.id.value == candidate.frame.id.value; });
    if (!refused) backlog.frames.push_back(candidate.frame);
  }
}

void CaptureSessionManager::Trim(std::vector<Candidate>& cell, size_t judged) {
  // Only inside `judged` is a candidate this manager's to end: nobody called the ones behind it worst.
  if (judged <= kMostCandidatesPerCell) return;

  // One that cannot be read may name any of them, so nothing goes until it can.
  const auto pick = projects_.ReadDocument(session_->project, SelectionDocumentKey(session_->burst->node));
  if (!pick.ok() && pick.status.code != StatusCode::NotFound) return;
  const CandidateId picked =
      pick.ok() ? ParseSelectionDocument(pick.value).value_or(CandidateId{}) : CandidateId{};

  const std::vector<Candidate>& pending = session_->burst->pending;
  const auto isNew = [&](const Candidate& candidate) {
    return std::any_of(pending.begin(), pending.end(),
                       [&](const Candidate& taken) { return taken.id == candidate.id; });
  };

  // The worst go first, and none of the burst's own while an older one is left to go: whoever asked for
  // the cell again was not content with those, and the ranking cannot know why (ADR 0106).
  std::set<uint64_t> surplus;
  for (const bool own : {false, true}) {
    for (size_t at = judged; at-- > 0 && surplus.size() < judged - kMostCandidatesPerCell;) {
      if (isNew(cell[at]) == own && cell[at].id != picked) surplus.insert(cell[at].id.value);
    }
  }

  std::vector<Candidate> kept;
  kept.reserve(cell.size());
  for (const Candidate& candidate : cell) {
    if (!surplus.contains(candidate.id.value)) {
      kept.push_back(candidate);
      continue;
    }
    // Forgotten rather than cooled, or the cell would be bounded and the disk not. One from an
    // earlier burst is named by the document on disk, so it waits for the next, and one that is safe
    // there waits for what displaced it to be safe too.
    const auto same = [&](const FrameRef& frame) { return frame.id == candidate.frame.id; };
    Backlog& backlog = session_->backlog;
    if (isNew(candidate)) {
      Forget(candidate.frame);
    } else if (std::any_of(backlog.frames.begin(), backlog.frames.end(), same)
               || std::any_of(backlog.refused.begin(), backlog.refused.end(), same)) {
      backlog.dropped.push_back(candidate.frame);
    } else {
      backlog.displaced.push_back(candidate);
    }
  }
  cell.swap(kept);
}

Result<CaptureSessionManager::BurstTick> CaptureSessionManager::AdvanceBurst(bool interrupted) {
  Burst& burst = *session_->burst;
  const int64_t now = clock_.MonotonicNs();
  // One deadline for both waits: arming sets it a settle ahead, each frame an interval ahead. An
  // interruption is noticed on its own tick or not at all.
  if (now < burst.nextFrameNs && !interrupted) return Ok(BurstTick::Filling);

  // A pose that broke since the arm would file frames no `Refine` could use (ADR 0065).
  if (const std::optional<std::string_view> defect = PoseSampleDefect(session_->pose.pose)) {
    return Abandon(Fail(StatusCode::Internal, kComponent,
                        "the pose engine reported a pose with " + std::string(*defect)));
  }

  // The arm's conditions, asked of every frame (ADR 0075, ADR 0093). Answered rather than failed: a
  // failed tick reads on the page as guidance having stopped working. Readings that stopped and came
  // back end it too: the camera may have been off meanwhile, its locks gone and its last picture old.
  if (interrupted || SensorIsSilent()) {
    (void)Disarm(true);
    return Ok(BurstTick::SensorSilent);
  }
  if (!OnArmedCell()) {
    (void)Disarm(true);
    return Ok(BurstTick::LeftTheCell);
  }

  auto frame = camera_.PeekPreviewFrame();
  if (!frame.ok()) {
    // The preview was running when the burst was armed, so the camera has failed. Retrying would
    // hold the exposure lock for as long as it stayed so.
    return Abandon(frame.status);
  }
  burst.nextFrameNs = now + BurstIntervalNs();

  Candidate candidate;
  candidate.id = CandidateId{next_candidate_++};
  candidate.node = burst.node;
  candidate.frame = frame.value;
  candidate.pose = session_->pose.pose;

  auto scored = quality_.Score(frame.value);
  if (!scored.ok()) {
    // Not a default score: that is what a terrible frame gets, and the cell would then count as
    // covered by frames nothing judged.
    Forget(frame.value);
    return Abandon(scored.status);
  }
  candidate.quality = scored.value;
  burst.pending.push_back(candidate);

  if (static_cast<int32_t>(burst.pending.size()) < burst.spec.frameCount) {
    return Ok(BurstTick::Filling);
  }

  // Only now in the cell, so coverage never counts a burst that could still roll back.
  std::vector<Candidate>& cell = session_->candidates[burst.node.value];
  const size_t before = cell.size();
  cell.insert(cell.end(), burst.pending.begin(), burst.pending.end());

  auto ranked = quality_.Rank(cell, SelectionPolicy{});
  if (!ranked.ok()) {
    // Back to what was there before; `Abandon` forgets the pending frames.
    cell.resize(before);
    return Abandon(ranked.status);
  }
  const size_t judged = Reorder(cell, ranked.value);

  Trim(cell, judged);

  session_->retakes.erase(burst.node.value);
  // The cell is captured whether or not the camera unlocks, which guidance says beside it.
  (void)Disarm(false);
  return Ok(BurstTick::Filled);
}

bool CaptureSessionManager::SensorIsSilent() const {
  return clock_.MonotonicNs() - session_->lastSampleNs > kLongestSilenceNs;
}

bool CaptureSessionManager::OnArmedCell() const {
  const double offBy = AngleBetweenDirections(Direction(session_->pose.pose.orientation),
                                              Direction(session_->burst->aim)) * kRadToDeg;
  return !(offBy > session_->burst->coneDeg);
}

Result<CameraCapabilities> CaptureSessionManager::CameraInUse() const {
  if (auto status = RequireSession(); !status.ok()) return status;
  // What the bursts are paced by, not a fresh read (ADR 0045).
  return Ok(session_->camera);
}

Result<CoverageState> CaptureSessionManager::Coverage() const {
  if (auto status = RequireSession(); !status.ok()) return status;
  std::vector<Candidate> counted = AllCandidates();
  // A cell to be retaken is open, whatever it holds, or guidance would never lead back to it.
  std::erase_if(counted, [&](const Candidate& candidate) {
    return session_->retakes.contains(candidate.node.value);
  });
  return planner_.Evaluate(session_->plan, counted);
}

Result<std::vector<Candidate>> CaptureSessionManager::Candidates(NodeId node) const {
  if (auto status = RequireSession(); !status.ok()) return status;
  // Not an empty success: outside the plan and not yet captured are different answers.
  if (!HasNode(node)) {
    return Err<std::vector<Candidate>>(StatusCode::NotFound, kComponent,
                                       "no such cell in the plan");
  }
  const auto it = session_->candidates.find(node.value);
  return Ok(it == session_->candidates.end() ? std::vector<Candidate>{} : it->second);
}

Result<FramePreview> CaptureSessionManager::CandidatePreview(NodeId node, CandidateId candidate,
                                                            int32_t maxEdge) const {
  if (auto status = RequireSession(); !status.ok()) return status;
  if (!HasNode(node)) {
    return Err<FramePreview>(StatusCode::NotFound, kComponent, "no such cell in the plan");
  }
  const auto cell = session_->candidates.find(node.value);
  const Candidate* found = nullptr;
  if (cell != session_->candidates.end()) {
    for (const Candidate& held : cell->second) {
      if (held.id.value == candidate.value) {
        found = &held;
        break;
      }
    }
  }
  if (found == nullptr) {
    // Ordinary: a page can still show the strip from before a replacing retake.
    return Err<FramePreview>(StatusCode::NotFound, kComponent,
                             "this cell holds no such candidate");
  }

  // `Reduce` pins the frame, which brings a spilled one into the heap and leaves it there, so
  // browsing would fill it. Kept as a `Result`, since a refusal's value would read as a tier (ADR
  // 0038).
  const auto before = frames_.ResidencyOf(found->frame);
  auto reduced = preview_.Reduce(found->frame, maxEdge);
  // Pinned is somebody else's pin, and no tier a demotion may name. A refused demotion leaves the
  // frame in the heap, readable and accounted for.
  if (before.ok() && before.value != Residency::HeapPinned) {
    (void)frames_.Demote(found->frame, before.value);
  }
  return reduced;
}

Status CaptureSessionManager::RequestRetake(NodeId node, bool replace) {
  if (auto status = RequireSession(); !status.ok()) return status;
  if (!HasNode(node)) return Fail(StatusCode::NotFound, kComponent, "no such cell in the plan");

  if (session_->burst && session_->burst->node.value == node.value) {
    // Reported before the cell is touched: the user is about to aim again through a viewfinder that
    // cannot respond. The burst is gone, so asking again gets the retake.
    if (auto disarmed = Disarm(true); !disarmed.ok()) return disarmed;
  }

  if (!replace) {
    session_->retakes.insert(node.value);
    return Status::Ok();
  }
  // The document first: one that still named these frames after they were forgotten would bring the
  // cell back as captured, with nothing to build it from.
  auto cell = session_->candidates.extract(node.value);
  std::vector<Candidate>& displaced = session_->backlog.displaced;
  std::vector<FrameRef>& dropped = session_->backlog.dropped;
  const size_t before = dropped.size();
  const std::vector<Candidate> displacedBefore = displaced;
  if (cell) {
    for (const Candidate& candidate : cell.mapped()) dropped.push_back(candidate.frame);
  }
  std::erase_if(displaced, [&](const Candidate& candidate) {
    if (candidate.node.value != node.value) return false;
    dropped.push_back(candidate.frame);
    return true;
  });
  const Status written = Save();
  if (!written.ok()) {
    dropped.resize(before);
    displaced = displacedBefore;
    if (cell) session_->candidates.insert(std::move(cell));
  }
  return written;
}

Result<CapturePlan> CaptureSessionManager::FillGaps(const FoundGaps& found) {
  if (Status session = RequireSession(); !session.ok()) return session;
  // A burst's frames are judged against its cell and the ones around it.
  if (session_->burst) {
    return Err<CapturePlan>(StatusCode::Busy, kComponent,
                            "a burst is under way; fill once it is done");
  }
  uint64_t highest = 0;
  int32_t ring = 0;
  for (const CoverageNode& node : session_->plan.nodes) {
    highest = std::max(highest, node.id.value);
    ring = std::max(ring, node.ringIndex);
  }
  // Cells still to shoot are open in the build too, so filled now each would get a second cell
  // beside it. The fill's own cells count, which is what refuses a second press.
  SPH_TRY(const CoverageState coverage, Coverage());
  if (const int32_t unshot = coverage.nodesTotal - coverage.nodesSatisfied; unshot > 0) {
    return Err<CapturePlan>(StatusCode::FailedPrecondition, kComponent,
                            unshot == 1 ? "1 cell of the plan is still to shoot; fill once it is"
                                        : std::to_string(unshot)
                                              + " cells of the plan are still to shoot; fill "
                                                "once they are");
  }
  // The gaps describe the document the build read, and a cell shot since is open in it. Every frame
  // steps the counter, so it says whether any was. The document is caught up before the refusal:
  // with every cell shot no burst would do it, and the next build would be as stale.
  if (found.judged.project != session_->project || found.judged.session != session_->id
      || found.judged.nextCandidate != next_candidate_) {
    if (Status written = Save(); !written.ok()) return written;
    return Err<CapturePlan>(StatusCode::FailedPrecondition, kComponent,
                            "these gaps were found in another capture, or in this one before "
                            "its latest frames; build again, then fill");
  }
  const std::vector<CoverageGap>& gaps = found.gaps;
  if (gaps.empty()) return Ok(session_->plan);
  // Each new cell steps both, and a ring index stepped past its top is undefined behaviour.
  if (!IssuableIdentity(highest + std::min<uint64_t>(gaps.size(), kMostCellsAPlanHolds))
      || ring == std::numeric_limits<int32_t>::max()) {
    return Err<CapturePlan>(StatusCode::InvalidArgument, kComponent,
                            "this plan leaves no room for a cell past its own");
  }
  // A copy, held to the rule a stored plan is (ADR 0077), so a refusal changes nothing.
  CapturePlan filled = session_->plan;
  filled.nodes.reserve(filled.nodes.size() + std::min(gaps.size(), kMostCellsAPlanHolds + 1));
  for (const CoverageGap& gap : gaps) {
    if (filled.nodes.size() > kMostCellsAPlanHolds) break;
    // Before `Normalize`, which answers the identity for what is not a rotation.
    if (!IsUsableRotation(gap.target)) {
      return Err<CapturePlan>(StatusCode::InvalidArgument, kComponent,
                              "a gap whose target is not a rotation");
    }
    CoverageNode cell;
    cell.id = NodeId{++highest};
    cell.ringIndex = ring + 1;
    cell.targetOrientation = Normalize(gap.target);
    cell.acceptanceConeDeg = session_->plan.spec.acceptanceConeDeg;
    filled.nodes.push_back(cell);
  }
  if (auto defect = PlanDefect(filled.nodes, filled.spec)) {
    return Err<CapturePlan>(StatusCode::InvalidArgument, kComponent,
                            "these gaps make a plan no resume could read: " + *defect);
  }
  // A pick recorded under a fill cell's identity is an earlier capture's (ADR 0070).
  SPH_TRY(const uint64_t next,
          PastEveryPick(projects_, session_->project, filled, next_candidate_));
  // Written down before it is answered, since a resume is what makes the cells the capture's.
  CapturePlan before = std::exchange(session_->plan, std::move(filled));
  const uint64_t counter = std::exchange(next_candidate_, next);
  if (Status written = Save(); !written.ok()) {
    session_->plan = std::move(before);
    next_candidate_ = counter;
    return written;
  }
  return Ok(session_->plan);
}

Status CaptureSessionManager::End() {
  if (auto status = RequireSession(); !status.ok()) return status;

  // Half a burst is not evidence. Held rather than returned: the rest must happen whatever the
  // unlock did, or the sensor and the camera stay on with no way to end the session.
  const Status disarmed = Disarm(true);
  const Status saved = SaveTheLast();
  const Status closed = StopDevices();
  session_.reset();

  // A camera that closed took its locks with it, so a refused unlock matters only if it stayed
  // open.
  if (!closed.ok()) return Also(closed, disarmed);
  return saved;
}

}  // namespace sphanorama
