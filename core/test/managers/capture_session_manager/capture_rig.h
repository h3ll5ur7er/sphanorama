// What the capture session's tests share: the fixtures, a pose engine a test can aim, and the
// engines that refuse or misbehave on purpose.
//
// What those tests ask is *when* the manager calls each collaborator (docs/03 UC-1), never what a
// collaborator answers — the answers belong to engines behind contracts. Driving it with fakes is
// cheap because the camera and the sensors are resource accesses rather than browser calls.
#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "engines/coverage_planner_engine/rings_coverage_planner_engine.h"
#include "engines/frame_preview_engine/box_frame_preview_engine.h"
#include "engines/frame_quality_engine/sharpness_frame_quality_engine.h"
#include "engines/pose_engine/orientation_pose_engine.h"
#include "managers/capture_session_manager/capture_session_manager.h"
#include "managers/project_manager/project_manager.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/fake_camera_access.h"
#include "support/fake_export_access.h"
#include "support/fake_image_codec_access.h"
#include "support/fake_motion_sensor_access.h"
#include "support/fake_project_store_access.h"
#include "support/fake_spill_sink.h"
#include "support/manual_clock.h"
#include "support/recording_frame_store_access.h"
#include "utilities/quaternion.h"
#include "utilities/session_document.h"

namespace sphanorama {


inline constexpr ProjectId kProject{1};

// What the capture loop does: arm a cell, then keep ticking until the burst is full and what it took
// is on disk. A burst takes one frame a tick and no faster than its interval (ADR 0018), so the clock
// has to move. Bounded, so a burst that never ends fails a test rather than hanging it.
inline Status FireBurstOn(ICaptureSessionManager& manager, ManualClock& clock, NodeId node,
                   const BurstSpec& burst) {
  if (auto armed = manager.ArmBurst(node, burst); !armed.ok()) return armed;
  // The first frame waits for the camera to converge on the locks this call just applied
  // (ADR 0032), so the clock has to cross the settle before any of the intervals below matter.
  clock.AdvanceMs(burst.settleMs);
  for (int32_t tick = 0; tick < burst.frameCount * 4 + 8; ++tick) {
    auto guidance = manager.OnMotion();
    if (!guidance.ok()) return guidance.status;
    if (guidance.value.action == GuidanceAction::CellDone) {
      for (int saving = 0; saving < 32 && guidance.value.saveState == SaveState::Saving; ++saving) {
        guidance = manager.OnMotion();
        if (!guidance.ok()) return guidance.status;
      }
      return Status::Ok();
    }
    clock.AdvanceMs(burst.intervalMs);
  }
  return Fail(StatusCode::Internal, "test", "the burst never finished");
}

// One cell straight ahead whatever the lens, so a test fills its whole plan with one burst and
// need not aim. Everything asked of that plan is answered by the real planner.
class OneCellCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  Result<CapturePlan> Plan(const CapturePlanSpec& spec) override {
    CapturePlan plan;
    plan.spec = spec;
    CoverageNode node;
    node.id = NodeId{1};
    node.acceptanceConeDeg = spec.acceptanceConeDeg;
    plan.nodes.push_back(node);
    return Ok(std::move(plan));
  }
  Result<CaptureGuidance> Locate(const PoseSample& current, const CapturePlan& plan,
                                 const CoverageState& coverage) override {
    return rings_.Locate(current, plan, coverage);
  }
  Result<CoverageState> Evaluate(const CapturePlan& plan,
                                 std::span<const Candidate> candidates) override {
    return rings_.Evaluate(plan, candidates);
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan& plan,
                                            std::span<const PlacedFrame> frames,
                                            const Intrinsics& fillLens) override {
    return rings_.FindGaps(plan, frames, fillLens);
  }

 private:
  RingsCoveragePlannerEngine rings_;
};

// A pose engine a test can aim: a phone whose sensor works, looking wherever it is told to.
class AimablePoseEngine final : public IPoseEngine {
 public:
  void LookAt(const Quat& orientation) { looking_ = orientation; }
  // What the engine says of its own reading, which a broken engine can misstate.
  void Claim(double confidence) { confidence_ = confidence; }

  Result<PoseState> Initial(PoseMode mode, MotionCapability capability) override {
    PoseState state;
    state.mode = mode;
    state.capability = capability;
    Aim(state);
    return Ok(state);
  }
  Result<PoseState> Integrate(const PoseState& prior,
                              std::span<const ImuSample> samples) override {
    PoseState state = prior;
    if (!samples.empty()) {
      state.pose.timestampNs = samples.back().timestampNs;
      state.pose.angularVelocity = samples.back().angularVelocity;
    }
    Aim(state);
    return Ok(state);
  }
  Result<double> Stability(std::span<const ImuSample>) override {
    return Err<double>(StatusCode::Unsupported, "test", "judges no stability");
  }

 private:
  // Every field, because they are one claim: a state that is confident and not anchored is one the
  // real engine cannot produce (ADR 0042). From `Initial` onwards, because a phone with an absolute
  // orientation sensor has a reading before the first tick.
  void Aim(PoseState& state) const {
    state.pose.orientation = looking_;
    state.pose.confidence = confidence_;
    state.observed = true;
    state.anchored = true;
    state.absolute = true;
  }

  Quat looking_{};
  double confidence_ = 1.0;
};

// Scores every frame alike and ranks a burst in the order it was taken, for the tests whose
// subject is not which frame is best.
class CaptureOrderQualityEngine final : public IFrameQualityEngine {
 public:
  Result<QualityScore> Score(const FrameRef&, const PoseSample&, const NodeContext&) override {
    return Ok(QualityScore{});
  }
  Result<std::vector<CandidateId>> Rank(std::span<const Candidate> candidates,
                                        const SelectionPolicy&) override {
    std::vector<CandidateId> ranked;
    ranked.reserve(candidates.size());
    for (const Candidate& candidate : candidates) ranked.push_back(candidate.id);
    return Ok(std::move(ranked));
  }
};

// Turns the camera to face a cell, and makes the manager notice: the pose is only re-integrated
// when a reading arrives, so `LookAt` alone changes nothing the manager can see.
inline void TurnTo(ICaptureSessionManager& manager, FakeMotionSensorAccess& sensor,
                   AimablePoseEngine& aiming, const Quat& orientation) {
  aiming.LookAt(orientation);
  sensor.Enqueue(ImuSample{});
  auto guidance = manager.OnMotion();
  EXPECT_TRUE(guidance.ok()) << guidance.status.detail;
}

// The cell the camera is looking at, which since the aim rule is the only one a burst may be armed
// against. Asked rather than assumed: `plan.nodes.front()` is the first cell of the first ring and
// has no reason to be the one under the camera, so a test whose subject is not aim takes whichever
// cell guidance names.
inline NodeId AimedNode(ICaptureSessionManager& manager) {
  auto guidance = manager.OnMotion();
  if (!guidance.ok()) {
    ADD_FAILURE() << "there is no aimed cell, guidance was refused: " << guidance.status.detail;
    return NodeId{};
  }
  // Inside a cone, not merely nearest. `Seek` names the closest cell that is still missing while
  // the camera is aimed at none of them, and a burst armed at that one would be refused — so a
  // helper that promises an armable cell has to say so here rather than 900 lines away in whatever
  // test happened to ask.
  EXPECT_NE(guidance.value.action, GuidanceAction::Seek) << "the camera is aimed at no cell";
  return guidance.value.targetNode;
}

// A preview engine that refuses, for the manager tests that are not about previews.
//
// A real one wired to the fixture's store would be wrong wiring in every test that builds a store
// of its own — inert, because nothing asks it for a preview, and exactly the kind of thing that
// stops being inert the day somebody adds an assertion. Refusing says what is true: previews are
// not under test here.
class RefusingFramePreviewEngine final : public IFramePreviewEngine {
 public:
  Result<FramePreview> Reduce(const FrameRef&, int32_t) override {
    return Err<FramePreview>(StatusCode::Unsupported, "test", "no previews in this test");
  }
};

// Ranks backwards through capture order. What matters is only that it disagrees with the order
// frames arrived in, so a manager that hands back capture order cannot pass by accident.
class ReversedQualityEngine final : public IFrameQualityEngine {
 public:
  Result<QualityScore> Score(const FrameRef&, const PoseSample&, const NodeContext&) override {
    return Ok(QualityScore{});
  }

  Result<std::vector<CandidateId>> Rank(std::span<const Candidate> candidates,
                                        const SelectionPolicy&) override {
    if (fail_) {
      return Err<std::vector<CandidateId>>(StatusCode::Internal, "test", "no ranking today");
    }
    std::vector<CandidateId> ranked;
    ranked.reserve(candidates.size());
    for (auto it = candidates.rbegin(); it != candidates.rend(); ++it) ranked.push_back(it->id);
    // A misbehaving engine, on demand: naming the same candidate twice is as easy a mistake to
    // make as omitting one, and the manager already promises to survive the omission.
    if (repeat_ && !ranked.empty()) ranked.push_back(ranked.front());
    return Ok(std::move(ranked));
  }

  void FailRanking(bool fail) { fail_ = fail; }
  void RepeatTheBest(bool repeat) { repeat_ = repeat; }

 private:
  bool fail_ = false;
  bool repeat_ = false;
};

// What a manager is built from. A test names the parts it is about, and its fixture has the rest.
struct ManagerParts {
  ICoveragePlannerEngine* planner = nullptr;
  IPoseEngine* pose = nullptr;
  IFrameQualityEngine* quality = nullptr;
  IFramePreviewEngine* preview = nullptr;
  ICameraAccess* camera = nullptr;
  IMotionSensorAccess* sensor = nullptr;
  IFrameStoreAccess* frames = nullptr;
  IProjectStoreAccess* projects = nullptr;
  IClock* clock = nullptr;
};

inline CaptureSessionManager BuildManager(const ManagerParts& named, const ManagerParts& rest) {
  const auto either = [](auto* one, auto* other) -> auto& { return one ? *one : *other; };
  return CaptureSessionManager(either(named.planner, rest.planner), either(named.pose, rest.pose),
                               either(named.quality, rest.quality),
                               either(named.preview, rest.preview),
                               either(named.camera, rest.camera), either(named.sensor, rest.sensor),
                               either(named.frames, rest.frames),
                               either(named.projects, rest.projects),
                               either(named.clock, rest.clock));
}

class CaptureSession : public ::testing::Test {
 protected:
  void SetUp() override {
    store = std::make_shared<MemoryFrameStoreAccess>(1 << 22);
    camera = std::make_unique<FakeCameraAccess>(store);
    sensor = std::make_unique<FakeMotionSensorAccess>();
    sensor->Stream(true);
    projects = std::make_unique<FakeProjectStoreAccess>();
    // A session belongs to a project that already exists. Creating one here rather than letting
    // Begin conjure it is the point of the test below.
    (void)projects->WriteDocument(kProject, "title", "test project");

    manager.reset(new CaptureSessionManager(Manager()));
  }

  ManagerParts Parts() {
    return {&planner, &pose, &quality, &preview, camera.get(), sensor.get(),
            store.get(), projects.get(), &clock};
  }
  CaptureSessionManager Manager(const ManagerParts& named = {}) {
    return BuildManager(named, Parts());
  }

  Status FireBurst(NodeId node, const BurstSpec& burst) {
    return FireBurstOn(*manager, clock, node, burst);
  }

  CapturePlanSpec Spec() {
    CapturePlanSpec spec;
    spec.acceptanceConeDeg = 5.0;
    return spec;
  }

  SessionId Begin() {
    auto begun = manager->Begin(kProject, Spec());
    EXPECT_TRUE(begun.ok()) << begun.status.detail;
    return begun.value;
  }

  NodeId FirstNode() { return manager->GetPlan().value.nodes.front().id; }

  // What a build of the capture's document as it now stands hands a fill: the gaps, and the
  // session and counter that document says (ADR 0086).
  FoundGaps Found(std::vector<CoverageGap> gaps) {
    FoundGaps found;
    found.gaps = std::move(gaps);
    auto text = projects->ReadDocument(kProject, kSessionDocumentKey);
    SessionDocument stored;
    found.judged.project = kProject;
    if (text.ok() && DecodeSessionDocument(text.value, stored)) {
      found.judged.session = SessionId{stored.session};
      found.judged.nextCandidate = stored.nextCandidate;
    }
    return found;
  }

  OneCellCoveragePlannerEngine planner;
  // A phone that can say where it is pointing, looking straight ahead.
  AimablePoseEngine pose;
  CaptureOrderQualityEngine quality;
  RefusingFramePreviewEngine preview;
  std::shared_ptr<MemoryFrameStoreAccess> store;
  std::unique_ptr<FakeCameraAccess> camera;
  std::unique_ptr<FakeMotionSensorAccess> sensor;
  std::unique_ptr<FakeProjectStoreAccess> projects;
  ManualClock clock;
  std::unique_ptr<CaptureSessionManager> manager;
};

// A planner that hands out cells nothing can be measured against, which the shipped one refuses
// to produce. A manager does not get to assume every implementation of a contract validates its
// own output, so `Begin` is driven with one that does not.
class CarelessCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  explicit CarelessCoveragePlannerEngine(double cone) : cone_(cone) {}

  Result<CapturePlan> Plan(const CapturePlanSpec&) override {
    CapturePlan plan;
    CoverageNode node;
    node.id = id_;
    node.ringIndex = ring_;
    node.targetOrientation = target_;
    node.acceptanceConeDeg = cone_;
    plan.nodes.push_back(node);
    if (twice_) plan.nodes.push_back(node);
    return Ok(std::move(plan));
  }
  Result<CaptureGuidance> Locate(const PoseSample&, const CapturePlan& plan,
                                 const CoverageState&) override {
    CaptureGuidance guidance;
    guidance.targetNode = plan.nodes.front().id;
    guidance.action = GuidanceAction::Seek;
    // Not the engine's to fill in, so a manager that passed it through publishes this.
    guidance.heldFraction = 7.0;
    return Ok(guidance);
  }
  Result<CoverageState> Evaluate(const CapturePlan& plan,
                                 std::span<const Candidate>) override {
    CoverageState state;
    state.nodesTotal = static_cast<int32_t>(plan.nodes.size());
    if (shot_) state.nodesSatisfied = state.nodesTotal;
    return Ok(state);
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan&, std::span<const PlacedFrame>,
                                            const Intrinsics&) override {
    return Err<std::vector<CoverageGap>>(StatusCode::Unsupported, "test", "judges no gaps");
  }

  // A target the plan can be given as well as a cone, because the two fail the same way and only
  // one of them was reachable. `AngleBetweenDirections` answers a degenerate direction with `0.0`,
  // so a cell pointing nowhere is inside an ordinary cone from every direction.
  void PointNowhere(const Quat& target) { target_ = target; }
  // And the identity and ring, which a document needs as much as a cone and nothing else reads.
  void FileAs(NodeId id, int32_t ring) {
    id_ = id;
    ring_ = ring;
  }
  void LayTwice() { twice_ = true; }
  // Every cell counted as shot, which a fill waits for, without a burst to shoot it.
  void CountEveryCellShot() { shot_ = true; }

 private:
  double cone_;
  Quat target_{};
  NodeId id_{1};
  int32_t ring_ = 0;
  bool twice_ = false;
  bool shot_ = false;
};

// A quality engine that refuses, so the manager's handling of that refusal can be tested.
class RefusingFrameQualityEngine final : public IFrameQualityEngine {
 public:
  Result<QualityScore> Score(const FrameRef&, const PoseSample&, const NodeContext&) override {
    return Err<QualityScore>(StatusCode::Cancelled, "test", "cannot score");
  }
  Result<std::vector<CandidateId>> Rank(std::span<const Candidate>,
                                        const SelectionPolicy&) override {
    return Err<std::vector<CandidateId>>(StatusCode::Cancelled, "test", "cannot rank");
  }
};

// A sphere of bursts does not fit in a phone's frame store — that is the premise the whole spill
// tier exists for, and the fixture above cannot reach it: its ceiling holds a thousand of the
// fake camera's tiny frames and its store has nowhere to spill to. This one has a sink and a
// ceiling smaller than the capture it is asked to complete.

// The fake camera's preview frame, 32x24 RGBA. Stated rather than derived, because the ceiling
// has to be chosen before the camera is opened — and asserted below against what actually reaches
// the sink, so a change to the fake fails a test instead of quietly making these ceilings roomy.
inline constexpr int64_t kPreviewFrameBytes = 32 * 24 * 4;

class CaptureSessionUnderPressure : public ::testing::Test {
 protected:
  // Eight frames: enough for a burst, and nothing like enough for the sphere a test captures.
  static constexpr int64_t kCeilingBytes = kPreviewFrameBytes * 8;

  void SetUp() override {
    store = std::make_shared<MemoryFrameStoreAccess>(kCeilingBytes, &sink);
    camera = std::make_unique<FakeCameraAccess>(store);
    sensor = std::make_unique<FakeMotionSensorAccess>();
    sensor->Stream(true);
    projects = std::make_unique<FakeProjectStoreAccess>();
    (void)projects->WriteDocument(kProject, "title", "test project");
    manager.reset(new CaptureSessionManager(Manager()));
  }

  ManagerParts Parts() {
    return {&rings, &aiming, &quality, &preview, camera.get(), sensor.get(),
            store.get(), projects.get(), &clock};
  }
  CaptureSessionManager Manager(const ManagerParts& named = {}) {
    return BuildManager(named, Parts());
  }

  Status FireBurst(NodeId node, const BurstSpec& burst) {
    return FireBurstOn(*manager, clock, node, burst);
  }

  // A real tessellation, because one cell cannot overrun a ceiling that holds a burst.
  CapturePlanSpec Spec() {
    CapturePlanSpec spec;
    spec.acceptanceConeDeg = 5.0;
    spec.horizontalFovDeg = 66.0;
    spec.verticalFovDeg = 50.0;
    return spec;
  }

  void Begin() { ASSERT_TRUE(manager->Begin(kProject, Spec()).ok()); }

  // Declared before the store so it outlives the store that holds a pointer to it.
  FakeSpillSink sink;
  RingsCoveragePlannerEngine rings;
  AimablePoseEngine aiming;   // several cells to shoot, so the camera has to be able to turn
  CaptureOrderQualityEngine quality;
  RefusingFramePreviewEngine preview;
  std::shared_ptr<MemoryFrameStoreAccess> store;
  std::unique_ptr<FakeCameraAccess> camera;
  std::unique_ptr<FakeMotionSensorAccess> sensor;
  std::unique_ptr<FakeProjectStoreAccess> projects;
  ManualClock clock;
  std::unique_ptr<CaptureSessionManager> manager;
};

// A session that outlives the tab it was captured in. Everything below builds a second manager
// over a second store, because that is what a reload leaves standing: the project store's
// documents, and whatever the spill sink is holding. Nothing in the first manager's memory
// survives, so a test that reused it would be testing nothing.
class ResumedSession : public CaptureSession {
 protected:
  // A store with somewhere to spill, which the base fixture deliberately does not have: `Cool`
  // demotes a committed cell's frames (ADR 0023), and a store with no sink refuses that and keeps
  // them in a heap that is about to be destroyed.
  std::shared_ptr<MemoryFrameStoreAccess> NewStore() {
    return std::make_shared<MemoryFrameStoreAccess>(1 << 22, &sink);
  }

  FakeSpillSink sink;
};

// The real store, except that it can be told to take only so many frames back, or to refuse a
// removal, a forget, or the adoption of one frame.
class StubbornStore final : public IFrameStoreAccess {
 public:
  explicit StubbornStore(std::shared_ptr<IFrameStoreAccess> inner,
                         int adoptions = std::numeric_limits<int>::max())
      : inner_(std::move(inner)), adoptions_(adoptions) {}

  Result<FrameRef> Allocate(int32_t w, int32_t h, PixelFormat f) override {
    return inner_->Allocate(w, h, f);
  }
  Result<std::span<uint8_t>> Pin(const FrameRef& f) override { return inner_->Pin(f); }
  Status Release(const FrameRef& f) override { return inner_->Release(f); }
  Result<Residency> ResidencyOf(const FrameRef& f) override { return inner_->ResidencyOf(f); }
  Result<bool> Has(const FrameRef& f) override { return inner_->Has(f); }
  Status Demote(const FrameRef& f, Residency t) override {
    ++demotions_;
    return inner_->Demote(f, t);
  }
  Status Forget(const FrameRef& f) override {
    if (refuse_forget_) return Fail(StatusCode::Internal, "test", "not letting go");
    return inner_->Forget(f);
  }
  Status Open(ProjectId project) override { return inner_->Open(project); }
  Result<bool> HasPhotosOf(ProjectId project) override { return inner_->HasPhotosOf(project); }

  Status Adopt(const FrameRef& frame) override {
    if (frame.id == unadoptable_) return Fail(unadoptable_code_, "test", "not this one");
    if (adoptions_-- <= 0) return Fail(StatusCode::Internal, "test", "not taking any more");
    return inner_->Adopt(frame);
  }

  Status Remove(ProjectId project) override {
    ++removals_;
    if (refuse_removal_) return Fail(StatusCode::Internal, "test", "the photos will not go");
    return inner_->Remove(project);
  }

  void RefuseRemoval(bool refuse) { refuse_removal_ = refuse; }
  void RefuseForget(bool refuse) { refuse_forget_ = refuse; }
  void RefuseToAdopt(FrameId frame, StatusCode code) {
    unadoptable_ = frame;
    unadoptable_code_ = code;
  }
  int Removals() const { return removals_; }
  int Demotions() const { return demotions_; }

 private:
  std::shared_ptr<IFrameStoreAccess> inner_;
  int adoptions_;
  int demotions_ = 0;
  bool refuse_removal_ = false;
  bool refuse_forget_ = false;
  FrameId unadoptable_;
  StatusCode unadoptable_code_ = StatusCode::Ok;
  int removals_ = 0;
};

// Replaces the nth whitespace-separated field of the first line with this tag, so a test can
// corrupt one number in a session document and leave the rest of it exactly as written.
inline std::string SetField(const std::string& document, const std::string& tag, size_t field,
                     const std::string& value) {
  std::istringstream lines(document);
  std::string line;
  std::string out;
  bool done = false;
  while (std::getline(lines, line)) {
    if (!done && line.rfind(tag + " ", 0) == 0) {
      std::istringstream in(line);
      std::vector<std::string> fields;
      for (std::string token; in >> token;) fields.push_back(token);
      if (field < fields.size()) fields[field] = value;
      line.clear();
      for (size_t i = 0; i < fields.size(); ++i) line += (i == 0 ? "" : " ") + fields[i];
      done = true;
    }
    out += line + "\n";
  }
  return out;
}

}  // namespace sphanorama
