#include "managers/capture_session_manager/capture_rig.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, ArmingACellTheCameraIsNotAimedAtIsRefused) {
  // A burst records whatever the camera looks at. Armed on another cell, it would file good photos
  // in the wrong place, which nothing after it can detect. With the rings planner, because every
  // direction is inside the one cell of the fixture's.
  constexpr double kRadToDeg = 180.0 / std::numbers::pi;
  RingsCoveragePlannerEngine rings;
  // A measured pose, since the rule applies only to one.
  AimablePoseEngine aiming;
  CaptureSessionManager aimed = Manager({.planner = &rings, .pose = &aiming});
  CapturePlanSpec spec;
  spec.horizontalFovDeg = 66.0;
  spec.verticalFovDeg = 50.0;
  spec.overlapTarget = 0.30;
  spec.acceptanceConeDeg = 5.0;
  spec.coverPoles = true;
  ASSERT_TRUE(aimed.Begin(kProject, spec).ok());
  auto plan = aimed.GetPlan();
  ASSERT_TRUE(plan.ok());

  // Nothing has been integrated, so the camera looks straight ahead.
  const CoverageNode* here = nullptr;
  const CoverageNode* elsewhere = nullptr;
  for (const auto& node : plan.value.nodes) {
    const double offBy =
        AngleBetweenDirections(Direction(Quat{}), Direction(node.targetOrientation)) * kRadToDeg;
    if (offBy <= node.acceptanceConeDeg && here == nullptr) here = &node;
    if (offBy > node.acceptanceConeDeg + 30.0 && elsewhere == nullptr) elsewhere = &node;
  }
  ASSERT_NE(here, nullptr) << "the fixture expects a cell straight ahead";
  ASSERT_NE(elsewhere, nullptr) << "the fixture expects a cell well off to one side";

  BurstSpec burst;
  burst.frameCount = 2;
  burst.intervalMs = 10;
  EXPECT_EQ(aimed.ArmBurst(elsewhere->id, burst).code, StatusCode::NotAimed);
  // The rule is about aim: the cell it is aimed at still arms.
  EXPECT_TRUE(aimed.ArmBurst(here->id, burst).ok());
}

TEST_F(CaptureSession, TheCellAtTheUnmeasuredIdentityIsRefusedToo) {
  // With no reading the orientation is the identity it was born with, so the cell there is 0.0
  // degrees off and inside its cone. The cone alone would accept it and file photos under a cell
  // nobody aimed at (ADR 0044). So something has to have measured the pose first.
  RingsCoveragePlannerEngine rings;
  OrientationPoseEngine tracking;
  CaptureSessionManager manager = Manager({.planner = &rings, .pose = &tracking});
  CapturePlanSpec spec;
  spec.horizontalFovDeg = 66.0;
  spec.verticalFovDeg = 50.0;
  spec.overlapTarget = 0.30;
  spec.acceptanceConeDeg = 5.0;
  spec.coverPoles = true;
  ASSERT_TRUE(manager.Begin(kProject, spec).ok());
  auto plan = manager.GetPlan();
  ASSERT_TRUE(plan.ok());

  constexpr double kRadToDeg = 180.0 / std::numbers::pi;
  const CoverageNode* atIdentity = nullptr;
  double closest = 0.0;
  for (const auto& node : plan.value.nodes) {
    const double offBy =
        AngleBetweenDirections(Direction(Quat{}), Direction(node.targetOrientation)) * kRadToDeg;
    if (atIdentity == nullptr || offBy < closest) {
      closest = offBy;
      atIdentity = &node;
    }
  }
  ASSERT_NE(atIdentity, nullptr);
  ASSERT_LE(closest, atIdentity->acceptanceConeDeg)
      << "the fixture expects a cell inside its own cone of the identity, which is what makes "
         "this test about anything";

  BurstSpec burst;
  burst.frameCount = 2;
  burst.intervalMs = 10;
  EXPECT_EQ(manager.ArmBurst(atIdentity->id, burst).code, StatusCode::NotAimed)
      << "the cell sitting at an orientation nobody measured was armed, " << closest
      << " degrees from an identity nothing chose";

  // Once a reading anchors the pose there, the cell arms.
  ImuSample reading;
  reading.timestampNs = 1'000'000;
  reading.hasOrientation = true;
  reading.orientation = atIdentity->targetOrientation;
  sensor->Enqueue(reading);
  ASSERT_TRUE(manager.OnMotion().ok());
  EXPECT_TRUE(manager.ArmBurst(atIdentity->id, burst).ok());
}

// Hands back a starting state and then refuses to integrate, so a tick fails on the pose and not on
// the planner.
class UnintegrablePoseEngine final : public IPoseEngine {
 public:
  Result<PoseState> Initial(PoseMode mode, MotionCapability capability) override {
    return inner_.Initial(mode, capability);
  }
  Result<PoseState> Integrate(const PoseState&, std::span<const ImuSample>) override {
    return Err<PoseState>(StatusCode::Cancelled, "test", "cannot integrate");
  }
  Result<double> Stability(std::span<const ImuSample> samples) override {
    return inner_.Stability(samples);
  }

 private:
  AimablePoseEngine inner_;
};

// Plans and then refuses to locate, so `OnMotion` fails before the burst is advanced. A planner
// that refuses to plan too would let no session begin.
class UnlocatablePlannerEngine final : public ICoveragePlannerEngine {
 public:
  Result<CapturePlan> Plan(const CapturePlanSpec& spec) override {
    return inner_.Plan(spec);
  }
  Result<CaptureGuidance> Locate(const PoseSample&, const CapturePlan&,
                                 const CoverageState&) override {
    return Err<CaptureGuidance>(StatusCode::Unsupported, "test", "cannot locate");
  }
  Result<CoverageState> Evaluate(const CapturePlan& plan,
                                 std::span<const Candidate> candidates) override {
    return inner_.Evaluate(plan, candidates);
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan& plan,
                                            std::span<const PlacedFrame> frames,
                                            const Intrinsics& fillLens) override {
    return inner_.FindGaps(plan, frames, fillLens);
  }

 private:
  OneCellCoveragePlannerEngine inner_;
};

// Scores and cannot rank.
class UnrankableFrameQualityEngine final : public IFrameQualityEngine {
 public:
  Result<QualityScore> Score(const FrameRef&) override {
    return Ok(QualityScore{});
  }
  Result<std::vector<CandidateId>> Rank(std::span<const Candidate>,
                                        const SelectionPolicy&) override {
    return Err<std::vector<CandidateId>>(StatusCode::Cancelled, "test", "cannot rank");
  }
};

TEST_F(CaptureSession, ABurstThatCannotBeRankedIsRolledBackToo) {
  // Picking the best frame is what a burst is for, so one that cannot be ranked is no capture.
  UnrankableFrameQualityEngine unrankable;
  CaptureSessionManager manager = Manager({.quality = &unrankable});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(manager);

  const int64_t before = store->Budget().value.heapUsedBytes;
  BurstSpec burst;
  burst.frameCount = 3;
  EXPECT_EQ(FireBurstOn(manager, clock, node, burst).code, StatusCode::Cancelled);
  EXPECT_TRUE(manager.Candidates(node).value.empty());
  EXPECT_EQ(store->Budget().value.heapUsedBytes, before);
}

TEST_F(CaptureSession, ARetakeThatRollsBackLeavesTheFramesTheCellAlreadyHad) {
  ReversedQualityEngine ranking;
  CaptureSessionManager manager = Manager({.quality = &ranking});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(manager);
  BurstSpec burst;
  burst.frameCount = 2;
  ASSERT_TRUE(FireBurstOn(manager, clock, node, burst).ok());
  const std::vector<Candidate> before = manager.Candidates(node).value;
  ASSERT_EQ(before.size(), 2u);

  ranking.FailRanking(true);
  EXPECT_FALSE(FireBurstOn(manager, clock, node, burst).ok());
  const std::vector<Candidate> after = manager.Candidates(node).value;
  ASSERT_EQ(after.size(), before.size());
  for (size_t i = 0; i < after.size(); ++i) {
    EXPECT_EQ(after[i].id.value, before[i].id.value);
    EXPECT_TRUE(store->ResidencyOf(after[i].frame).ok());
  }
}

TEST_F(CaptureSession, AFailedScoreDoesNotBecomeACandidateWithAZeroScore) {
  // A zero score is what a terrible frame gets. Used for "the scorer broke", it would count the
  // cell as covered by frames nothing judged.
  RefusingFrameQualityEngine refusing;
  CaptureSessionManager manager = Manager({.quality = &refusing});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(manager);

  BurstSpec burst;
  burst.frameCount = 3;
  EXPECT_EQ(FireBurstOn(manager, clock, node, burst).code, StatusCode::Cancelled);

  // The cell is as it was.
  auto candidates = manager.Candidates(node);
  ASSERT_TRUE(candidates.ok());
  EXPECT_TRUE(candidates.value.empty());
}

TEST_F(CaptureSession, AFailedBurstReleasesTheFramesItAlreadyTook) {
  // The burst owns the frames it allocated. Left behind, they would be pinned with nobody holding
  // their handles.
  RefusingFrameQualityEngine refusing;
  CaptureSessionManager manager = Manager({.quality = &refusing});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(manager);

  const int64_t before = store->Budget().value.heapUsedBytes;
  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_FALSE(FireBurstOn(manager, clock, node, burst).ok());
  EXPECT_EQ(store->Budget().value.heapUsedBytes, before);
}

TEST_F(CaptureSession, APoseTheSolveWouldRefuseIsNoAim) {
  // Guidance and `ArmBurst` read one condition. A zero quaternion faces the identity: guidance
  // would hold still over the cell there, fire, be refused, and start again for as long as the
  // engine is broken.
  //
  // Ticked with a reading, and with none while the broken pose still stands, since a check made
  // only when readings arrive would pass the first and not the second.
  Begin();
  const struct {
    Quat orientation;
    double confidence;
  } broken[] = {{Quat{0, 0, 0, 0}, 1.0},
                {Quat{}, 1.5},
                {Quat{}, std::numeric_limits<double>::quiet_NaN()}};
  const ImuSample sample{};
  for (const auto& [orientation, confidence] : broken) {
    pose.LookAt(orientation);
    pose.Claim(confidence);
    for (int tick = 0; tick < 50; ++tick) {  // five seconds, two dwells' worth
      if (tick % 3 != 2) sensor->Enqueue(sample);
      const Result<CaptureGuidance> guidance = manager->OnMotion();
      ASSERT_TRUE(guidance.ok()) << guidance.status.detail;
      EXPECT_FALSE(guidance.value.aimKnown) << confidence << ", tick " << tick;
      EXPECT_NE(guidance.value.action, GuidanceAction::HoldStill)
          << confidence << ", tick " << tick;
      EXPECT_NE(guidance.value.action, GuidanceAction::Fire) << confidence << ", tick " << tick;
      clock.AdvanceMs(100);
    }
  }
}

TEST_F(CaptureSession, APoseTheSolveWouldRefuseNeitherArmsNorKeepsABurst) {
  // An engine that reports such a pose is a defect, so the refusal is `Internal`: no turn of the
  // phone would help. Guidance holds no cell on it, so the arm is asked at the cell the phone faced
  // a tick earlier, as when the pose breaks between a `Fire` and its arm. Two cases face away from
  // the cell as well, since the pose has to be asked before the cone.
  Begin();
  TurnTo(*manager, *sensor, pose, Quat{});
  const NodeId node = AimedNode(*manager);
  const Quat away = FromAzimuthElevation(90.0, 0.0);
  const struct {
    Quat orientation;
    double confidence;
  } broken[] = {{Quat{0, 0, 0, 0}, 1.0},
                {Quat{}, 1.5},
                {Quat{}, std::numeric_limits<double>::quiet_NaN()},
                {away, 1.5},
                {away, std::numeric_limits<double>::quiet_NaN()}};
  for (const auto& [orientation, confidence] : broken) {
    pose.Claim(confidence);
    TurnTo(*manager, *sensor, pose, orientation);
    const Status armed = manager->ArmBurst(node, BurstSpec{});
    EXPECT_EQ(armed.code, StatusCode::Internal) << confidence << ": " << armed.detail;
    EXPECT_NE(armed.detail.find("pose engine"), std::string::npos) << armed.detail;
    EXPECT_FALSE(camera->ExposureLocked()) << "refused before the locks";
  }
  pose.Claim(1.0);

  // Broken mid-burst: the burst is abandoned and nothing it took is kept, the good frame included.
  // Each kind of defect again, since nothing before this point reads the confidence.
  const BurstSpec burst{};
  const ImuSample sample{};
  for (const auto& [orientation, confidence] : broken) {
    TurnTo(*manager, *sensor, pose, Quat{});
    const NodeId facing = AimedNode(*manager);
    const int64_t before = store->Budget().value.heapUsedBytes;
    ASSERT_TRUE(manager->ArmBurst(facing, burst).ok());
    clock.AdvanceMs(burst.settleMs);
    const Result<CaptureGuidance> first = manager->OnMotion();
    ASSERT_TRUE(first.ok()) << first.status.detail;
    ASSERT_EQ(first.value.action, GuidanceAction::Firing) << "one frame taken, the burst open";
    ASSERT_GT(store->Budget().value.heapUsedBytes, before) << "the frame is in the store";
    clock.AdvanceMs(burst.intervalMs);
    // `LookAt` rather than `TurnTo`, so the tick that integrates the broken pose is the one
    // asserted on.
    pose.LookAt(orientation);
    pose.Claim(confidence);
    sensor->Enqueue(sample);
    const Result<CaptureGuidance> tick = manager->OnMotion();
    EXPECT_EQ(tick.status.code, StatusCode::Internal)
        << confidence << ": " << tick.status.detail;
    EXPECT_FALSE(camera->ExposureLocked());
    EXPECT_TRUE(manager->Candidates(facing).value.empty());
    EXPECT_EQ(store->Budget().value.heapUsedBytes, before) << confidence;
    pose.Claim(1.0);
  }

  // The cell fires once the engine reports a rotation again.
  TurnTo(*manager, *sensor, pose, Quat{});
  EXPECT_TRUE(FireBurstOn(*manager, clock, AimedNode(*manager), BurstSpec{}).ok());
}

TEST_F(CaptureSession, EveryCandidateCarriesItsCellAnIdentityAndAFrame) {
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = FirstNode();
  ASSERT_TRUE(FireBurst(node, burst).ok());
  auto candidates = manager->Candidates(node);
  ASSERT_TRUE(candidates.ok());
  for (const auto& candidate : candidates.value) {
    EXPECT_EQ(candidate.node.value, node.value);
    EXPECT_TRUE(candidate.id.valid());
    EXPECT_TRUE(candidate.frame.id.valid());
  }
}

TEST_F(CaptureSession, LocksExposureWhileABurstIsInFlightAndReleasesItAfter) {
  // Frames of one burst must share an exposure, or selection compares brightness. The burst spans
  // ticks and so does the lock (ADR 0018). Not given back, it leaves the viewfinder pinned.
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  burst.lockExposure = true;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_TRUE(camera->ExposureLocked()) << "held from the moment the burst is armed";

  // The settle is inside the lock: the camera converges on locks it already has (ADR 0032).
  clock.AdvanceMs(burst.settleMs);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_TRUE(camera->ExposureLocked()) << "held across the ticks the burst spans";

  clock.AdvanceMs(burst.intervalMs);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_FALSE(camera->ExposureLocked()) << "and given back when the burst completes";
}

TEST_F(CaptureSession, ABurstTakesTheLocksItsSpecNamesAndGivesEveryOneBack) {
  using Locks = FakeCameraAccess::Locks;
  Begin();
  for (const Locks& wanted : {Locks{true, false, false}, Locks{false, true, false},
                              Locks{false, false, true}, Locks{true, true, true}}) {
    BurstSpec burst;
    burst.frameCount = 1;
    burst.lockExposure = wanted.exposure;
    burst.lockWhiteBalance = wanted.whiteBalance;
    burst.lockFocus = wanted.focus;
    ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());
    EXPECT_EQ(camera->Held(), wanted);

    clock.AdvanceMs(burst.settleMs);
    auto filled = manager->OnMotion();
    ASSERT_TRUE(filled.ok()) << filled.status.detail;
    ASSERT_EQ(filled.value.action, GuidanceAction::CellDone);
    EXPECT_EQ(camera->Held(), Locks{});
  }
}

TEST_F(CaptureSession, ALockTheCameraWillNotTakeRefusesTheBurst) {
  // Fired anyway, the burst would compare its frames on whatever the camera changed between them.
  using Locks = FakeCameraAccess::Locks;
  Begin();
  for (const Locks& refused : {Locks{true, false, false}, Locks{false, true, false},
                               Locks{false, false, true}}) {
    camera->RefuseLocks(refused);
    EXPECT_EQ(manager->ArmBurst(FirstNode(), BurstSpec{}).code, StatusCode::FailedPrecondition);

    clock.AdvanceMs(1000);
    auto after = manager->OnMotion();
    ASSERT_TRUE(after.ok()) << after.status.detail;
    EXPECT_NE(after.value.action, GuidanceAction::Firing) << "a refused arm left a burst running";
  }
  EXPECT_EQ(camera->FramesTaken(), 0);
  camera->RefuseLocks({});
  EXPECT_TRUE(FireBurst(FirstNode(), BurstSpec{}).ok());
}

TEST_F(CaptureSession, ABurstWhoseSensorGoesSilentIsDropped) {
  // The pose stays where the last reading put it, so the camera looks held on the cell wherever the
  // phone has gone.
  Begin();
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, BurstSpec{}).ok());
  clock.AdvanceMs(BurstSpec{}.settleMs);
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 1);

  sensor->Stream(false);
  GuidanceAction action = GuidanceAction::Firing;
  for (int tick = 0; tick < 30 && action == GuidanceAction::Firing; ++tick) {
    clock.AdvanceMs(16);
    auto guided = manager->OnMotion();
    ASSERT_TRUE(guided.ok()) << guided.status.detail;
    action = guided.value.action;
  }
  EXPECT_EQ(action, GuidanceAction::SensorSilent) << "a phone that lay still is not told that it moved";
  EXPECT_TRUE(manager->Candidates(node).value.empty());
  EXPECT_EQ(store->Budget().value.heapUsedBytes, 0) << "the frames it took are still held";
  EXPECT_EQ(camera->Held(), FakeCameraAccess::Locks{});
}

TEST_F(CaptureSession, ABurstOutlastsAGapBetweenReadings) {
  // A main thread that stalls for a few frames is not a sensor that died.
  Begin();
  sensor->Stream(false);
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), BurstSpec{}).ok());
  GuidanceAction action = GuidanceAction::Firing;
  for (int ms = 0; ms < 1000 && action == GuidanceAction::Firing; ms += 10) {
    if (ms % 200 == 0) sensor->Enqueue(ImuSample{});
    auto guided = manager->OnMotion();
    ASSERT_TRUE(guided.ok()) << guided.status.detail;
    action = guided.value.action;
    clock.AdvanceMs(10);
  }
  EXPECT_EQ(action, GuidanceAction::CellDone);
}

TEST_F(CaptureSession, ABurstDoesNotOutliveABreakInTheReadings) {
  // The page went out of sight with a burst armed, turned the camera and the sensor off, and is
  // back on the same session. The phone faces the cell again, and the burst does not know that its
  // locks are gone. With the real engine, whose readings carry the time that passed.
  RingsCoveragePlannerEngine rings;
  OrientationPoseEngine attitude;
  CaptureSessionManager real = Manager({.planner = &rings, .pose = &attitude});
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  const CoverageNode home = real.GetPlan().value.nodes.front();
  sensor->Stream(false);
  const auto read = [&] {
    ImuSample reading;
    reading.timestampNs = clock.MonotonicNs();
    reading.hasOrientation = true;
    reading.orientation = home.targetOrientation;
    sensor->Enqueue(reading);
    return real.OnMotion();
  };
  for (const bool readingFirst : {true, false}) {
    clock.AdvanceMs(100);
    ASSERT_TRUE(read().ok());
    ASSERT_TRUE(real.ArmBurst(home.id, BurstSpec{}).ok());
    clock.AdvanceMs(BurstSpec{}.settleMs);
    ASSERT_EQ(read().value.action, GuidanceAction::Firing);

    clock.AdvanceMs(120'000);
    const auto back = readingFirst ? read() : real.OnMotion();
    ASSERT_TRUE(back.ok()) << back.status.detail;
    EXPECT_EQ(back.value.action, GuidanceAction::SensorSilent);
    EXPECT_EQ(camera->Held(), FakeCameraAccess::Locks{});
    EXPECT_TRUE(real.Candidates(home.id).value.empty());
    EXPECT_EQ(store->Budget().value.heapUsedBytes, 0);
  }

  // The session goes on: an ordinary tick, a dwell, and a burst.
  clock.AdvanceMs(120'000);
  EXPECT_EQ(read().value.action, GuidanceAction::HoldStill);
  clock.AdvanceMs(16);
  EXPECT_EQ(read().value.action, GuidanceAction::HoldStill);
  EXPECT_TRUE(real.ArmBurst(home.id, BurstSpec{}).ok());
}

TEST_F(CaptureSession, ABreakBehindAReadingThatWasStillWaitingEndsTheBurstToo) {
  RingsCoveragePlannerEngine rings;
  OrientationPoseEngine attitude;
  CaptureSessionManager real = Manager({.planner = &rings, .pose = &attitude});
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  const CoverageNode home = real.GetPlan().value.nodes.front();
  sensor->Stream(false);
  const auto queue = [&] {
    ImuSample reading;
    reading.timestampNs = clock.MonotonicNs();
    reading.hasOrientation = true;
    reading.orientation = home.targetOrientation;
    sensor->Enqueue(reading);
  };
  clock.AdvanceMs(100);
  queue();
  ASSERT_TRUE(real.OnMotion().ok());
  ASSERT_TRUE(real.ArmBurst(home.id, BurstSpec{}).ok());
  clock.AdvanceMs(16);
  queue();
  clock.AdvanceMs(120'000);
  queue();
  clock.AdvanceMs(16);
  queue();
  EXPECT_EQ(real.OnMotion().value.action, GuidanceAction::SensorSilent);
  EXPECT_EQ(camera->Held(), FakeCameraAccess::Locks{});
}

// `degrees` off `from`, turned about the camera's own vertical axis.
Quat TurnedBy(const Quat& from, double degrees) {
  return Multiply(from, FromAxisAngle(Vec3{0.0, 1.0, 0.0}, degrees * std::numbers::pi / 180.0));
}

TEST_F(CaptureSession, EveryReadingOfAStallIsReadBeforeAPhotoIsTaken) {
  // The core was busy for two seconds, and the phone turned away soon after they began.
  RingsCoveragePlannerEngine rings;
  OrientationPoseEngine attitude;
  CaptureSessionManager real = Manager({.planner = &rings, .pose = &attitude});
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  const CoverageNode home = real.GetPlan().value.nodes.front();
  sensor->Stream(false);
  const auto readFor = [&](int64_t ms, const Quat& facing) {
    for (int64_t passed = 0; passed < ms; passed += 16) {
      clock.AdvanceMs(16);
      ImuSample reading;
      reading.timestampNs = clock.MonotonicNs();
      reading.hasOrientation = true;
      reading.orientation = facing;
      sensor->Enqueue(reading);
    }
  };
  readFor(16, home.targetOrientation);
  ASSERT_TRUE(real.OnMotion().ok());
  ASSERT_TRUE(real.ArmBurst(home.id, BurstSpec{}).ok());
  readFor(BurstSpec{}.settleMs, home.targetOrientation);
  ASSERT_EQ(real.OnMotion().value.action, GuidanceAction::Firing);

  readFor(1500, home.targetOrientation);
  readFor(500, TurnedBy(home.targetOrientation, 90.0));
  EXPECT_EQ(real.OnMotion().value.action, GuidanceAction::TooFast);
  EXPECT_TRUE(real.Candidates(home.id).value.empty());
  EXPECT_EQ(real.ArmBurst(home.id, BurstSpec{}).code, StatusCode::NotAimed);
}

TEST_F(CaptureSession, AReadingStampedEarlierIsNotABreak) {
  RingsCoveragePlannerEngine rings;
  OrientationPoseEngine attitude;
  CaptureSessionManager real = Manager({.planner = &rings, .pose = &attitude});
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  const CoverageNode home = real.GetPlan().value.nodes.front();
  sensor->Stream(false);
  clock.AdvanceMs(1000);
  const auto read = [&](int64_t earlierMs) {
    clock.AdvanceMs(16);
    ImuSample reading;
    reading.timestampNs = clock.MonotonicNs() - earlierMs * 1'000'000;
    reading.hasOrientation = true;
    reading.orientation = home.targetOrientation;
    sensor->Enqueue(reading);
  };
  read(0);
  ASSERT_TRUE(real.OnMotion().ok());
  ASSERT_TRUE(real.ArmBurst(home.id, BurstSpec{}).ok());
  read(300);
  read(0);
  EXPECT_EQ(real.OnMotion().value.action, GuidanceAction::Firing);
}

TEST_F(CaptureSession, NoBurstIsArmedOnReadingsWithNewerOnesStillWaiting) {
  // A port that does not run dry is not read for ever, and what the tick then knows may be old.
  Begin();
  sensor->Stream(false);
  clock.AdvanceMs(3000);
  for (int reading = 0; reading < 1100; ++reading) sensor->Enqueue(ImuSample{});
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(manager->ArmBurst(FirstNode(), BurstSpec{}).code, StatusCode::NotAimed);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_TRUE(manager->ArmBurst(FirstNode(), BurstSpec{}).ok());
}

TEST_F(CaptureSession, ASlowTickIsNotABreakInTheReadings) {
  // A phone can take longer over a tick than the bound, while the sensor goes on reading.
  RingsCoveragePlannerEngine rings;
  OrientationPoseEngine attitude;
  CaptureSessionManager real = Manager({.planner = &rings, .pose = &attitude});
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  const CoverageNode home = real.GetPlan().value.nodes.front();
  sensor->Stream(false);
  ImuSample reading;
  reading.hasOrientation = true;
  reading.orientation = home.targetOrientation;
  const auto readFor = [&](int64_t ms) {
    for (int64_t passed = 0; passed < ms; passed += 20) {
      clock.AdvanceMs(20);
      reading.timestampNs = clock.MonotonicNs();
      sensor->Enqueue(reading);
    }
    return real.OnMotion();
  };
  ASSERT_TRUE(readFor(20).ok());
  ASSERT_TRUE(real.ArmBurst(home.id, BurstSpec{}).ok());
  CaptureGuidance guided;
  for (int32_t taken = 1; taken <= BurstSpec{}.frameCount; ++taken) {
    guided = readFor(400).value;
    ASSERT_NE(guided.action, GuidanceAction::SensorSilent) << "frame " << taken;
  }
  EXPECT_EQ(guided.action, GuidanceAction::CellDone);
}

TEST_F(CaptureSession, APhotoIsFiledWithHowFastThePhoneTurned) {
  // The ranking puts a photo that a turn smeared below a still one, and reads the rate from here.
  RingsCoveragePlannerEngine rings;
  OrientationPoseEngine attitude;
  CaptureSessionManager real = Manager({.planner = &rings, .pose = &attitude});
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  const CoverageNode home = real.GetPlan().value.nodes.front();
  sensor->Stream(false);
  const auto read = [&] {
    ImuSample reading;
    reading.timestampNs = clock.MonotonicNs();
    reading.hasOrientation = true;
    reading.orientation = home.targetOrientation;
    reading.hasAngularVelocity = true;
    reading.angularVelocity = Vec3{0.0, 0.4, 0.0};
    sensor->Enqueue(reading);
    return real.OnMotion();
  };
  ASSERT_TRUE(read().ok());
  ASSERT_TRUE(real.ArmBurst(home.id, BurstSpec{}).ok());
  for (int ms = 0; ms < 1000 && real.Candidates(home.id).value.empty(); ms += 20) {
    clock.AdvanceMs(20);
    ASSERT_TRUE(read().ok());
  }
  const auto kept = real.Candidates(home.id).value;
  ASSERT_EQ(kept.size(), 5u);
  for (const Candidate& candidate : kept) {
    const Vec3& rate = candidate.pose.angularVelocity;
    EXPECT_DOUBLE_EQ(std::hypot(rate.x, rate.y, rate.z), 0.4);
  }
}

TEST_F(CaptureSession, NoBurstIsArmedOnASilentSensor) {
  Begin();
  ASSERT_TRUE(manager->OnMotion().ok());
  sensor->Stream(false);
  clock.AdvanceMs(1000);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(manager->ArmBurst(FirstNode(), BurstSpec{}).code, StatusCode::NotAimed);
  EXPECT_EQ(camera->Held(), FakeCameraAccess::Locks{});

  sensor->Enqueue(ImuSample{});
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_TRUE(manager->ArmBurst(FirstNode(), BurstSpec{}).ok());
}

TEST_F(CaptureSession, AFrameThatIsNotThereWhenItIsDueDropsTheBurstAndFreesTheCamera) {
  Begin();
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, BurstSpec{}).ok());
  clock.AdvanceMs(BurstSpec{}.settleMs);
  ASSERT_TRUE(manager->OnMotion().ok());

  camera->BeLateFor(1);
  clock.AdvanceMs(BurstSpec{}.intervalMs);
  EXPECT_EQ(manager->OnMotion().status.code, StatusCode::CameraUnavailable);
  EXPECT_EQ(camera->Held(), FakeCameraAccess::Locks{});
  EXPECT_TRUE(manager->Candidates(node).value.empty());
  EXPECT_TRUE(FireBurst(node, BurstSpec{}).ok()) << "the next burst finds the camera ready";
}

TEST_F(CaptureSession, RefusesASecondBurstWhileOneIsStillInFlight) {
  // One camera cannot serve two, and the second arm would strand the first one's locks.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  EXPECT_EQ(manager->ArmBurst(node, burst).code, StatusCode::Busy);

  // The refusal leaves the burst in flight alone.
  clock.AdvanceMs(burst.settleMs);
  for (int32_t i = 0; i < burst.frameCount; ++i) {
    ASSERT_TRUE(manager->OnMotion().ok());
    clock.AdvanceMs(burst.intervalMs);
  }
  EXPECT_EQ(manager->Candidates(node).value.size(), 3u);
}

TEST_F(CaptureSession, RefusesABurstOfNoFrames) {
  Begin();
  BurstSpec burst;
  burst.frameCount = 0;
  EXPECT_EQ(manager->ArmBurst(FirstNode(), burst).code, StatusCode::InvalidArgument);
}

// A rings-planned session, for the tests about where a burst's frames were aimed, with the cell the
// camera starts on. Every direction is inside the one cell of the fixture's planner.
struct AimedSession {
  RingsCoveragePlannerEngine rings;
  AimablePoseEngine aiming;
  std::unique_ptr<CaptureSessionManager> manager;
  CoverageNode home;
};

std::unique_ptr<AimedSession> BeginAimed(const ManagerParts& rest) {
  auto session = std::make_unique<AimedSession>();
  session->manager.reset(new CaptureSessionManager(
      BuildManager({.planner = &session->rings, .pose = &session->aiming}, rest)));
  CapturePlanSpec spec;
  spec.horizontalFovDeg = 66.0;
  spec.verticalFovDeg = 50.0;
  spec.overlapTarget = 0.30;
  spec.acceptanceConeDeg = 5.0;
  spec.coverPoles = true;
  const auto begun = session->manager->Begin(kProject, spec);
  EXPECT_TRUE(begun.ok()) << begun.status.detail;
  const NodeId start = AimedNode(*session->manager);
  for (const CoverageNode& node : session->manager->GetPlan().value.nodes) {
    if (node.id.value == start.value) session->home = node;
  }
  return session;
}

TEST_F(CaptureSession, APhotoIsFiledWithTheDirectionItWasTakenIn) {
  // Not with its cell's, which can be a whole cone off. A build starts from what is written here.
  const auto session = BeginAimed(Parts());
  const Quat held = TurnedBy(session->home.targetOrientation, 4.0);
  TurnTo(*session->manager, *sensor, session->aiming, held);
  ASSERT_TRUE(FireBurstOn(*session->manager, clock, session->home.id, BurstSpec{}).ok());
  const auto kept = session->manager->Candidates(session->home.id).value;
  ASSERT_EQ(kept.size(), 5u);
  for (const Candidate& candidate : kept) {
    EXPECT_LT(AngleBetween(candidate.pose.orientation, held) * 180.0 / std::numbers::pi, 0.01);
  }
}

TEST_F(CaptureSession, ABurstWhoseCameraLeavesTheCellIsDroppedRatherThanFiledThere) {
  // Every frame of a burst is filed under the armed cell, so each has to be taken inside it. A
  // phone that turns during the half second a burst takes would file what it turned to under the
  // cell it left, and leave a gap there (ADR 0075).
  const auto session = BeginAimed(Parts());
  CaptureSessionManager& real = *session->manager;
  const int64_t before = store->Budget().value.heapUsedBytes;

  BurstSpec burst;
  burst.frameCount = 3;
  burst.lockExposure = true;
  ASSERT_TRUE(real.ArmBurst(session->home.id, burst).ok());
  clock.AdvanceMs(burst.settleMs);
  const Result<CaptureGuidance> first = real.OnMotion();
  ASSERT_TRUE(first.ok()) << first.status.detail;
  ASSERT_EQ(first.value.action, GuidanceAction::Firing) << "one frame taken on the cell";
  ASSERT_EQ(camera->FramesTaken(), 1);

  // Just outside the cell's five-degree cone, on a tick no frame is due on, so the burst is still
  // open when the next one is.
  TurnTo(real, *sensor, session->aiming, TurnedBy(session->home.targetOrientation, 5.5));
  ASSERT_EQ(camera->FramesTaken(), 1);
  clock.AdvanceMs(burst.intervalMs);
  const Result<CaptureGuidance> left = real.OnMotion();

  // An answer and not a failure: the user can correct a phone that moved, and the page reads a
  // failed tick as guidance having stopped.
  ASSERT_TRUE(left.ok()) << left.status.detail;
  EXPECT_EQ(left.value.action, GuidanceAction::TooFast);
  EXPECT_EQ(left.value.targetNode.value, session->home.id.value) << "named for the cell it left";
  EXPECT_EQ(camera->FramesTaken(), 1) << "no frame is taken off the cell";
  // A burst is kept whole or not at all, so the frame taken on the cell goes too, and the locks
  // come back.
  EXPECT_TRUE(real.Candidates(session->home.id).value.empty());
  EXPECT_EQ(store->Budget().value.heapUsedBytes, before);
  EXPECT_FALSE(camera->ExposureLocked());

  // The next tick is guidance again, and the cell is still wanted.
  const Result<CaptureGuidance> after = real.OnMotion();
  ASSERT_TRUE(after.ok()) << after.status.detail;
  EXPECT_EQ(after.value.action, GuidanceAction::Seek);
  TurnTo(real, *sensor, session->aiming, session->home.targetOrientation);
  EXPECT_EQ(AimedNode(real).value, session->home.id.value);
  EXPECT_TRUE(FireBurstOn(real, clock, session->home.id, burst).ok());
  EXPECT_EQ(real.Candidates(session->home.id).value.size(), 3u);
}

TEST_F(CaptureSession, ADroppedBurstSaysTheCameraIsStillLockedBesideWhyItWasDropped) {
  const auto session = BeginAimed(Parts());
  CaptureSessionManager& real = *session->manager;
  const int64_t before = store->Budget().value.heapUsedBytes;
  BurstSpec burst;
  burst.frameCount = 3;
  burst.lockExposure = true;
  ASSERT_TRUE(real.ArmBurst(session->home.id, burst).ok());
  clock.AdvanceMs(burst.settleMs);
  ASSERT_EQ(real.OnMotion().value.action, GuidanceAction::Firing);

  TurnTo(real, *sensor, session->aiming, TurnedBy(session->home.targetOrientation, 6.0));
  camera->FailUnlock(true);
  clock.AdvanceMs(burst.intervalMs);
  const Result<CaptureGuidance> left = real.OnMotion();
  ASSERT_TRUE(left.ok()) << left.status.detail;
  EXPECT_EQ(left.value.action, GuidanceAction::TooFast);
  EXPECT_TRUE(left.value.cameraStillLocked);
  EXPECT_TRUE(real.Candidates(session->home.id).value.empty());
  EXPECT_EQ(store->Budget().value.heapUsedBytes, before);

  camera->FailUnlock(false);
  const Result<CaptureGuidance> after = real.OnMotion();
  ASSERT_TRUE(after.ok()) << after.status.detail;
  EXPECT_EQ(after.value.action, GuidanceAction::Seek);
  EXPECT_FALSE(after.value.cameraStillLocked);
}

TEST_F(CaptureSession, ABurstWhoseCameraWandersInsideTheCellIsKept) {
  // A hand holding a phone still is not still, and the cone is how far it may wander.
  const auto session = BeginAimed(Parts());
  CaptureSessionManager& real = *session->manager;
  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(real.ArmBurst(session->home.id, burst).ok());
  clock.AdvanceMs(burst.settleMs);
  // Turned on the tick that takes each frame, so every frame is taken where the test says.
  const ImuSample sample{};
  for (const double off : {0.0, 4.0, -4.0}) {
    session->aiming.LookAt(TurnedBy(session->home.targetOrientation, off));
    sensor->Enqueue(sample);
    const Result<CaptureGuidance> tick = real.OnMotion();
    ASSERT_TRUE(tick.ok()) << tick.status.detail;
    EXPECT_NE(tick.value.action, GuidanceAction::TooFast) << off;
    clock.AdvanceMs(burst.intervalMs);
  }
  EXPECT_EQ(camera->FramesTaken(), 3);
  EXPECT_EQ(real.Candidates(session->home.id).value.size(), 3u);
}

TEST_F(CaptureSession, ABurstWhoseCameraTurnsOntoAnotherCellIsDropped) {
  // The frame is filed under the armed cell. A turn onto a neighbour lands inside that one's cone,
  // which a check asking "is the camera in a cell" would accept.
  const auto session = BeginAimed(Parts());
  CaptureSessionManager& real = *session->manager;
  // Kept, because `neighbour` points into it.
  const CapturePlan plan = real.GetPlan().value;
  const CoverageNode* neighbour = nullptr;
  double nearest = 0.0;
  for (const CoverageNode& node : plan.nodes) {
    if (node.id.value == session->home.id.value) continue;
    const double apart = AngleBetweenDirections(Direction(node.targetOrientation),
                                                Direction(session->home.targetOrientation));
    if (neighbour == nullptr || apart < nearest) {
      neighbour = &node;
      nearest = apart;
    }
  }
  ASSERT_NE(neighbour, nullptr);
  // Outside home's cone. Guidance names the armed cell while a burst is in flight, so it cannot be
  // asked which cell the camera is in.
  ASSERT_GT(nearest * 180.0 / std::numbers::pi, session->home.acceptanceConeDeg);
  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(real.ArmBurst(session->home.id, burst).ok());
  TurnTo(real, *sensor, session->aiming, neighbour->targetOrientation);
  clock.AdvanceMs(burst.settleMs);
  const Result<CaptureGuidance> due = real.OnMotion();
  ASSERT_TRUE(due.ok()) << due.status.detail;
  EXPECT_EQ(due.value.action, GuidanceAction::TooFast);
  EXPECT_EQ(camera->FramesTaken(), 0);
}

TEST_F(CaptureSession, ABurstArmedOffTheCellsCentreIsJudgedFromTheCell) {
  // The cone is about the cell and not about where the arm found the camera: armed four degrees to
  // one side, a frame four degrees to the other is eight from the arm and four from the cell.
  const auto session = BeginAimed(Parts());
  CaptureSessionManager& real = *session->manager;
  TurnTo(real, *sensor, session->aiming, TurnedBy(session->home.targetOrientation, 4.0));
  BurstSpec burst;
  burst.frameCount = 2;
  ASSERT_TRUE(real.ArmBurst(session->home.id, burst).ok());
  TurnTo(real, *sensor, session->aiming, TurnedBy(session->home.targetOrientation, -4.0));
  ASSERT_EQ(camera->FramesTaken(), 0);
  clock.AdvanceMs(burst.settleMs);
  for (int32_t frame = 0; frame < burst.frameCount; ++frame) {
    const Result<CaptureGuidance> tick = real.OnMotion();
    ASSERT_TRUE(tick.ok()) << tick.status.detail;
    EXPECT_NE(tick.value.action, GuidanceAction::TooFast) << "on frame " << frame;
    clock.AdvanceMs(burst.intervalMs);
  }
  EXPECT_EQ(real.Candidates(session->home.id).value.size(), 2u);
}

TEST_F(CaptureSession, ABurstWhoseFirstFrameWouldBeOffTheCellTakesNone) {
  // A phone can turn away while the camera converges on its locks.
  const auto session = BeginAimed(Parts());
  CaptureSessionManager& real = *session->manager;
  BurstSpec burst;
  burst.frameCount = 2;
  ASSERT_TRUE(real.ArmBurst(session->home.id, burst).ok());
  TurnTo(real, *sensor, session->aiming, TurnedBy(session->home.targetOrientation, -12.0));
  clock.AdvanceMs(burst.settleMs);
  const Result<CaptureGuidance> due = real.OnMotion();
  ASSERT_TRUE(due.ok()) << due.status.detail;
  EXPECT_EQ(due.value.action, GuidanceAction::TooFast);
  EXPECT_EQ(camera->FramesTaken(), 0);
}

TEST_F(CaptureSession, EndingMidBurstRollsItBackRatherThanBankingAHalfBurst) {
  // A burst that never completed was never ranked. Kept, its frames would count toward coverage on
  // the next resume.
  Begin();
  BurstSpec burst;
  burst.frameCount = 5;
  const NodeId node = FirstNode();
  const int64_t before = store->Budget().value.heapUsedBytes;
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // past the settle, so the tick below takes a frame
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_GT(store->Budget().value.heapUsedBytes, before);

  ASSERT_TRUE(manager->End().ok());
  EXPECT_EQ(store->Budget().value.heapUsedBytes, before);
}

TEST_F(CaptureSession, ACellWhoseBurstIsStillInFlightIsNotCountedAsCovered) {
  // `Evaluate` counts a cell with any candidate as covered, and a burst in flight can still roll
  // back.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // past the settle, so the tick below takes a frame
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 1) << "the burst did not take a frame";

  auto midway = manager->Coverage();
  ASSERT_TRUE(midway.ok());
  EXPECT_EQ(midway.value.nodesSatisfied, 0);

  // Ticked to completion by hand, since a burst in flight cannot be armed again.
  for (int32_t remaining = 1; remaining < burst.frameCount; ++remaining) {
    clock.AdvanceMs(burst.intervalMs);
    ASSERT_TRUE(manager->OnMotion().ok());
  }
  ASSERT_EQ(manager->Candidates(node).value.size(), 3u) << "the burst never committed";

  auto after = manager->Coverage();
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value.nodesSatisfied, 1) << "and it is counted once the burst ranks";
}

TEST_F(CaptureSession, ATickThatFailsBeforeTheBurstStillGivesTheLocksBack) {
  // The burst is advanced at the end of `OnMotion`, and a planner that fails returns before it. The
  // client stops ticking after a failure, so nothing later would give the locks back.
  UnlocatablePlannerEngine unlocatable;
  CaptureSessionManager manager = Manager({.planner = &unlocatable});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  // Asked of the plan, because this planner refuses to locate. It has one cell, straight ahead, so
  // the camera is on it.
  const NodeId node = manager.GetPlan().value.nodes.front().id;

  BurstSpec burst;
  burst.frameCount = 3;
  burst.lockExposure = true;
  ASSERT_TRUE(manager.ArmBurst(node, burst).ok());
  ASSERT_TRUE(camera->ExposureLocked());

  EXPECT_EQ(manager.OnMotion().status.code, StatusCode::Unsupported);
  EXPECT_FALSE(camera->ExposureLocked()) << "the failing tick left the camera locked";
  // The burst is gone, so the cell can be tried again.
  EXPECT_TRUE(manager.ArmBurst(node, burst).ok());
}

TEST_F(CaptureSession, ATickWhosePoseFailsAlsoGivesTheLocksBack) {
  // The pose is the other way out of `OnMotion` before the burst is advanced.
  UnintegrablePoseEngine unintegrable;
  CaptureSessionManager manager = Manager({.pose = &unintegrable});
  sensor->Stream(false);   // it fails on the first reading, which each test sends when it is due
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(manager);

  BurstSpec burst;
  burst.frameCount = 3;
  burst.lockExposure = true;
  ASSERT_TRUE(manager.ArmBurst(node, burst).ok());
  ASSERT_TRUE(camera->ExposureLocked());

  // With a reading, or `Integrate` is never reached.
  sensor->Enqueue(ImuSample{});
  EXPECT_EQ(manager.OnMotion().status.code, StatusCode::Cancelled);
  EXPECT_FALSE(camera->ExposureLocked()) << "the failing tick left the camera locked";
  EXPECT_TRUE(manager.ArmBurst(node, burst).ok());
}

TEST_F(CaptureSession, ACellIsCapturedThoughTheCameraWillNotUnlock) {
  // Guidance says both: the cell is done, and the viewfinder is still held to its exposure.
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // past the settle, so the tick below takes a frame
  camera->FailUnlock(true);

  auto filling = manager->OnMotion();
  ASSERT_TRUE(filling.ok()) << filling.status.detail;
  EXPECT_FALSE(filling.value.cameraStillLocked) << "a burst in flight holds its locks on purpose";
  clock.AdvanceMs(burst.intervalMs);
  auto completing = manager->OnMotion();
  ASSERT_TRUE(completing.ok()) << completing.status.detail;
  EXPECT_EQ(completing.value.action, GuidanceAction::CellDone);
  EXPECT_TRUE(completing.value.cameraStillLocked);
  EXPECT_EQ(manager->Candidates(node).value.size(), 2u);

  // Said for as long as it lasts, and over on the first tick the camera lets go.
  EXPECT_TRUE(manager->OnMotion().value.cameraStillLocked);
  ASSERT_TRUE(camera->ExposureLocked());
  camera->FailUnlock(false);
  EXPECT_FALSE(manager->OnMotion().value.cameraStillLocked);
  EXPECT_EQ(camera->Held(), FakeCameraAccess::Locks{});
}

TEST_F(CaptureSession, TheNextBurstTakesOverLocksTheCameraWouldNotGiveBack) {
  Begin();
  BurstSpec burst;
  burst.frameCount = 1;
  camera->FailUnlock(true);
  ASSERT_TRUE(FireBurst(FirstNode(), burst).ok());
  ASSERT_TRUE(manager->OnMotion().value.cameraStillLocked);

  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());
  camera->FailUnlock(false);
  EXPECT_FALSE(manager->OnMotion().value.cameraStillLocked);
  EXPECT_TRUE(camera->ExposureLocked()) << "the last burst's release took this one's locks";
}

TEST_F(CaptureSession, ATickThatFailsWhileTheUnlockAlsoFailsReportsBothRatherThanOne) {
  // One `Status` has to say both. The cause keeps the code, because the caller acts on it, and the
  // unlock goes in the detail. The client stops ticking after a failure, so nothing else would say
  // that the camera is still locked.
  UnintegrablePoseEngine unintegrable;
  CaptureSessionManager manager = Manager({.pose = &unintegrable});
  sensor->Stream(false);   // it fails on the first reading, which each test sends when it is due
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(manager);

  BurstSpec burst;
  burst.frameCount = 3;
  burst.lockExposure = true;
  ASSERT_TRUE(manager.ArmBurst(node, burst).ok());
  camera->FailUnlock(true);

  // With a reading, or `Integrate` is never reached.
  sensor->Enqueue(ImuSample{});
  const Status failed = manager.OnMotion().status;
  EXPECT_EQ(failed.code, StatusCode::Cancelled) << "the cause was replaced, not kept";
  EXPECT_NE(failed.detail.find("still locked"), std::string::npos)
      << "the unlock failure was discarded: " << failed.detail;
}

TEST_F(CaptureSession, ACameraThatGoesMidBurstIsNotCalledLocked) {
  // It took its locks with it, so there is nothing to give back and nobody to tell.
  Begin();
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), BurstSpec{}).ok());
  camera->EndStream();
  clock.AdvanceMs(BurstSpec{}.settleMs);

  const Status failed = manager->OnMotion().status;
  ASSERT_FALSE(failed.ok()) << "the burst has to miss its frame";
  EXPECT_EQ(failed.detail.find("still locked"), std::string::npos) << failed.detail;
  EXPECT_FALSE(manager->OnMotion().value.cameraStillLocked);
}

TEST_F(CaptureSession, ALockThatWouldNotGoEndsWithItsCamera) {
  Begin();
  BurstSpec burst;
  burst.frameCount = 1;
  camera->FailUnlock(true);
  ASSERT_TRUE(FireBurst(FirstNode(), burst).ok());
  ASSERT_TRUE(manager->OnMotion().value.cameraStillLocked);

  camera->EndStream();
  EXPECT_FALSE(manager->OnMotion().value.cameraStillLocked);
}

TEST_F(CaptureSession, EndingMidBurstIsCleanWhenTheCameraClosesDespiteARefusedUnlock) {
  // `Close` stops the track, and a stopped track has no locks.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.lockExposure = true;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());
  camera->FailUnlock(true);

  EXPECT_TRUE(manager->End().ok());
  EXPECT_FALSE(camera->IsOpen());
}

TEST_F(CaptureSession, EndingMidBurstReportsTheRefusedUnlockWhenTheCameraStaysOpenToo) {
  // A close that failed leaves a camera that is open and still locked.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.lockExposure = true;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());
  camera->FailUnlock(true);
  camera->FailClose(true);

  const Status ended = manager->End();
  EXPECT_EQ(ended.code, StatusCode::CameraUnavailable);
  EXPECT_NE(ended.detail.find("still locked"), std::string::npos)
      << "only one of the two failures was reported: " << ended.detail;

  // The session ended all the same, so another can begin.
  camera->FailClose(false);
  EXPECT_TRUE(manager->Begin(kProject, Spec()).ok());
}

TEST_F(CaptureSession, CapturingAnUnknownCellIsRefused) {
  Begin();
  EXPECT_EQ(manager->ArmBurst(NodeId{9999}, BurstSpec{}).code, StatusCode::NotFound);
}

}  // namespace
}  // namespace sphanorama
