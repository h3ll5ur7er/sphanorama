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
  // A burst records whatever the camera is looking at. Arming one against a cell the camera is
  // *not* looking at therefore files this direction's pixels under that cell's name — not a bad
  // picture, a good picture in the wrong place, which nothing downstream can detect and the strip
  // will happily score. It came up on a phone: three presses without moving filled the cell in
  // front and two neighbours, and the neighbours held the first cell's frames.
  //
  // The rings planner rather than the fixture's, because that has a single cell at
  // identity and every direction is inside it — there is no elsewhere to aim at.
  constexpr double kRadToDeg = 180.0 / std::numbers::pi;
  RingsCoveragePlannerEngine rings;
  // A measured pose, because the rule under test only applies to one — see `AimablePoseEngine`.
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

  // Nothing has been integrated, so the camera looks straight ahead. Split the plan on that.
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
  // And the cell it *is* aimed at still arms, so this is a rule about aim rather than a manager
  // that stopped arming.
  EXPECT_TRUE(aimed.ArmBurst(here->id, burst).ok());
}

TEST_F(CaptureSession, TheCellAtTheUnmeasuredIdentityIsRefusedToo) {
  // The hole the test above cannot see, and it is the whole rule rather than an edge of it.
  //
  // `ArmingIsRefusedWhileNothingHasAnchoredThePose` arms the cell *furthest* from identity, so it
  // measures a 90-degree error against a five-degree cone — which a cone check passes or fails on
  // regardless of whether anything anchored the pose. The interesting cell is the other one: with
  // no reading, the orientation sits at the identity it was born with, and for whichever node
  // happens to sit there `offBy` is exactly 0.0. A cone check alone therefore *accepts* it, and a
  // burst files real pixels under a cell picked by an accident of initialisation — the failure
  // ADR 0044 is about, surviving inside the change that was supposed to remove it.
  //
  // So there are two conditions and the cone is only the second. First: something has to have
  // measured where the camera is pointing at all.
  //
  // This replaced `ArmingIsRefusedWhileNothingHasAnchoredThePose`, which armed the cell *furthest*
  // from identity and was written for the same rule. Once the confidence guard existed that test
  // could no longer fail on its own account: 90 degrees against a 5-degree cone is refused by the
  // cone alone, so it needed both guards broken at once to notice anything, and the cone half is
  // already covered by `ArmingACellTheCameraIsNotAimedAtIsRefused` against a pose that *was*
  // measured. Two tests that fail only together are one test with extra steps.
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

  // And it arms once a reading anchors the pose there, so this is a rule about measurement rather
  // than a manager that stopped arming its first cell.
  ImuSample reading;
  reading.timestampNs = 1'000'000;
  reading.hasOrientation = true;
  reading.orientation = atIdentity->targetOrientation;
  sensor->Enqueue(reading);
  ASSERT_TRUE(manager.OnMotion().ok());
  EXPECT_TRUE(manager.ArmBurst(atIdentity->id, burst).ok());
}

// Hands back a starting state and then refuses to integrate, so a tick can fail on the pose
// rather than on the planner. Both are early returns from OnMotion and they are separate lines;
// testing one and assuming the other is how the second stays broken.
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

// Plans fine and then refuses to locate, which is what makes an OnMotion that fails *before* the
// burst is advanced reachable. The refusing planner above cannot: it fails Plan too, so no session
// ever begins and no burst is ever armed.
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

// Scores fine, cannot rank. Ranking is what turns a burst into a choice, so a set nobody could
// rank is not a captured cell.
class UnrankableFrameQualityEngine final : public IFrameQualityEngine {
 public:
  Result<QualityScore> Score(const FrameRef&, const PoseSample&, const NodeContext&) override {
    return Ok(QualityScore{});
  }
  Result<std::vector<CandidateId>> Rank(std::span<const Candidate>,
                                        const SelectionPolicy&) override {
    return Err<std::vector<CandidateId>>(StatusCode::Cancelled, "test", "cannot rank");
  }
};

TEST_F(CaptureSession, ABurstThatCannotBeRankedIsRolledBackToo) {
  // The scoring path rolls back; ranking was still discarded with a (void) cast, so a cell could
  // end up holding candidates the selection engine had failed on while the burst reported
  // success. Picking the best of a burst is the point; an unrankable burst is not a capture.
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
  // A zero QualityScore is what a genuinely terrible frame gets. Using it for "the scorer broke"
  // makes the two indistinguishable — and the cell then counts toward coverage, so the sphere
  // reports a cell complete that nothing ever judged. Selection would later pick a "best" frame
  // from a set where every score is a placeholder.
  RefusingFrameQualityEngine refusing;
  CaptureSessionManager manager = Manager({.quality = &refusing});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(manager);

  BurstSpec burst;
  burst.frameCount = 3;
  EXPECT_EQ(FireBurstOn(manager, clock, node, burst).code, StatusCode::Cancelled);

  // Nothing half-added: the cell is as it was.
  auto candidates = manager.Candidates(node);
  ASSERT_TRUE(candidates.ok());
  EXPECT_TRUE(candidates.value.empty());
}

TEST_F(CaptureSession, AFailedBurstReleasesTheFramesItAlreadyTook) {
  // The frames were allocated by this call, so this call owns them. Returning without releasing
  // leaves a burst pinned in the store with nothing holding the handles — and a full sphere of
  // those is the memory ceiling this whole design is arranged around.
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
  // Guidance and `ArmBurst` read one condition, and a pose `ArmBurst` refuses is no aim here
  // either. Located as it stands a zero quaternion faces the identity: guidance held still over
  // the cell there, the dwell matured, fired, was refused, and started again for as long as the
  // engine stayed broken — the loop the planner contract says two guards must not produce.
  //
  // A NaN confidence was no aim before this, since it is not above zero; it is here so that one
  // stays true.
  //
  // Ticked both ways a tick arrives: with a reading, and with none and the broken pose still
  // standing. A demotion keyed on the batch passes the first and not the second.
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
  // The burst is a door too, at both ends. The shipped pose engine keeps a rotation a rotation
  // without making one, and an engine that reports a zero orientation at full confidence is read
  // as facing the identity: armed on, it took the locks and was abandoned on its first frame, every
  // dwell, and one that recovered after the arm filed a burst under a cell the phone never faced.
  // `Internal`, since no turn of the phone would help.
  //
  // Guidance holds no cell on such a pose, so the arm is asked at the one the phone faced a tick
  // earlier — which is the page's own path when the pose breaks between a `Fire` and its arm. The
  // NaN is named as the defect it is rather than as a reading not yet taken, which is what the arm
  // said while it read the confidence before the predicate. Two cases face away from the cell as
  // well, so the pose is asked before the cone: a broken engine is not a phone to turn.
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

  // Armed on a rotation, a frame taken on it, then broken mid-burst: abandoned, and nothing it
  // took is kept — the good frame included, since a burst is kept whole or not at all, and neither
  // in the cell nor in the store. Each kind of defect, since nothing ahead of this door reads the
  // confidence.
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
    // `LookAt` rather than `TurnTo`: the tick that re-integrates the pose is the one that abandons.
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

  // And the cell fires once the engine reports a rotation again.
  TurnTo(*manager, *sensor, pose, Quat{});
  EXPECT_TRUE(FireBurstOn(*manager, clock, AimedNode(*manager), BurstSpec{}).ok());
}

TEST_F(CaptureSession, EveryCandidateCarriesItsCellAndAScore) {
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
  // Every frame in a burst must share an exposure, or selecting between them compares brightness
  // rather than sharpness — and the blend would band across the cell. Since the burst now spans
  // ticks the lock does too (ADR 0018), which makes releasing it the other half of the same
  // requirement: a burst that ends leaving the exposure pinned is a viewfinder the user cannot
  // fix by pointing somewhere else.
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  burst.lockExposure = true;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_TRUE(camera->ExposureLocked()) << "held from the moment the burst is armed";

  // The settle is inside the lock, not before it — the whole reason to wait is that the camera
  // is converging on locks it has already been given (ADR 0032).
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
  // The pose stays where the last reading put it, so the camera looks held on the cell for ever and
  // every frame would be filed there, wherever the phone has gone.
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
  // The page went out of sight with a burst armed, turned the camera and the sensor off, and is back
  // on the same session: the phone faces the cell again, and the burst still knows nothing of its
  // locks being gone. With the real engine, whose readings carry the time that passed.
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

  // And the session goes on: an ordinary tick, a dwell, and a burst.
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
  // A phone can take longer over a tick than the bound. The sensor went on reading meanwhile.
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
  // The ranking puts a photo that a turn smeared below a still one, and reads it from here.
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
  // Two at once is not something a single camera can honestly serve, and the second arm would
  // strand the first one's exposure lock and its rollback mark.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  EXPECT_EQ(manager->ArmBurst(node, burst).code, StatusCode::Busy);

  // The refusal left the burst already in flight alone rather than disarming it on the way out:
  // it still fills on the ticks that follow.
  clock.AdvanceMs(burst.settleMs);
  for (int32_t i = 0; i < burst.frameCount; ++i) {
    ASSERT_TRUE(manager->OnMotion().ok());
    clock.AdvanceMs(burst.intervalMs);
  }
  EXPECT_EQ(manager->Candidates(node).value.size(), 3u);
}

TEST_F(CaptureSession, RefusesABurstOfNoFrames) {
  // This used to be the camera's rule, back when a burst was one call into it. The camera has no
  // burst verb any more (ADR 0018), so the check belongs to whoever still counts frames.
  Begin();
  BurstSpec burst;
  burst.frameCount = 0;
  EXPECT_EQ(manager->ArmBurst(FirstNode(), burst).code, StatusCode::InvalidArgument);
}

// A rings-planned session for the tests about where a burst's frames were aimed, with the cell
// the camera starts on. The fixture's planner has one cell at identity that every direction
// is inside, so nothing can leave it.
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
  // Not with its cell's: it can be a whole cone off, and a build starts from what is written here.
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
  // `ArmBurst` refuses a cell the camera is not aimed at, because a burst records whatever the
  // camera sees and the cell is only a name to file it under (ADR 0041). The same is true of every
  // frame after the first, and nothing asked it of them: a phone that turned during the half
  // second a burst takes filed what it turned to under the cell it left, and the build placed those
  // frames where they really looked, which leaves the cell's own direction to whatever overlaps it.
  // A field capture had gaps, and turning during the burst widened them (ADR 0075).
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

  // Just outside the cell's five-degree cone, and the turn is seen on a tick no frame is due on, so
  // the burst is still open when the next frame falls due.
  TurnTo(real, *sensor, session->aiming, TurnedBy(session->home.targetOrientation, 5.5));
  ASSERT_EQ(camera->FramesTaken(), 1);
  clock.AdvanceMs(burst.intervalMs);
  const Result<CaptureGuidance> left = real.OnMotion();

  // Answered rather than failed: a phone that moved is the user's to correct, and a failed tick
  // reads on the page as guidance having stopped working.
  ASSERT_TRUE(left.ok()) << left.status.detail;
  EXPECT_EQ(left.value.action, GuidanceAction::TooFast);
  EXPECT_EQ(left.value.targetNode.value, session->home.id.value) << "named for the cell it left";
  EXPECT_EQ(camera->FramesTaken(), 1) << "no frame is taken off the cell";
  // Kept whole or not at all, as every other way a burst ends early: the frame taken on the cell
  // goes too, neither in the cell nor in the store, and the locks come back.
  EXPECT_TRUE(real.Candidates(session->home.id).value.empty());
  EXPECT_EQ(store->Budget().value.heapUsedBytes, before);
  EXPECT_FALSE(camera->ExposureLocked());

  // Over: the next tick is guidance again, and the cell is still wanted.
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
  // The other side of the rule, so it cannot be met by dropping every burst whose pose moved at
  // all: a hand holding a phone still is not still, and the cone is how far it may wander.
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
  // Inside a cell is not enough: the frame is filed under the armed one. A turn onto a neighbour
  // lands inside *its* cone, which a check asking "is the camera in a cell" would accept.
  const auto session = BeginAimed(Parts());
  CaptureSessionManager& real = *session->manager;
  // Kept, because `neighbour` points into it for the rest of the test.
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
  // Dead on the neighbour, so inside its cone, and outside home's: guidance names the armed cell
  // while a burst is in flight, so it cannot be asked which cell the camera is in.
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
  // The cone is about the cell, not about where the arm happened to find the camera: armed four
  // degrees to one side, a frame four degrees to the other is eight from the arm and four from the
  // cell, and it is the cell's.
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
  // The settle is part of the burst: a phone that turns away while the camera converges on its
  // locks is off the cell when the first frame falls due, and that frame is no more the cell's
  // than any later one.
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
  // A burst that never completed was never ranked, so its frames are not evidence: keeping them
  // would let a half-burst count toward coverage on the next resume.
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
  // Evaluate marks a node covered as soon as any candidate exists for it, so a burst that filled
  // the cell as it went would report the cell complete on its first frame — while still able to
  // roll back. A sphere could then read as finished and contain a cell nothing ever ranked.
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

  // Ticked to completion by hand: the burst already in flight cannot be armed a second time.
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
  // The burst is advanced at the end of OnMotion, so a pose or planner failure returns before it.
  // Left armed, the exposure stays locked — and the client stops ticking once a call fails, so
  // nothing would ever reach the cleanup. The lock would outlive the session.
  UnlocatablePlannerEngine unlocatable;
  CaptureSessionManager manager = Manager({.planner = &unlocatable});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  // Asked of the plan rather than of guidance, because this planner refuses to locate — there is
  // nothing to ask. Its plan is the fixture's, a single cell straight ahead, so the camera is on it.
  const NodeId node = manager.GetPlan().value.nodes.front().id;

  BurstSpec burst;
  burst.frameCount = 3;
  burst.lockExposure = true;
  ASSERT_TRUE(manager.ArmBurst(node, burst).ok());
  ASSERT_TRUE(camera->ExposureLocked());

  EXPECT_EQ(manager.OnMotion().status.code, StatusCode::Unsupported);
  EXPECT_FALSE(camera->ExposureLocked()) << "the failing tick left the camera locked";
  // And the burst is gone rather than half-armed, so the cell can be tried again.
  EXPECT_TRUE(manager.ArmBurst(node, burst).ok());
}

TEST_F(CaptureSession, ATickWhosePoseFailsAlsoGivesTheLocksBack) {
  // The planner is not the only way out of OnMotion before the burst is advanced; the pose is the
  // other, and they are separate lines. A sabotage of the pose guard passed every test until this
  // one existed, which is the whole argument for writing it.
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

  // With a reading, or Integrate is never reached and the tick cannot fail there.
  sensor->Enqueue(ImuSample{});
  EXPECT_EQ(manager.OnMotion().status.code, StatusCode::Cancelled);
  EXPECT_FALSE(camera->ExposureLocked()) << "the failing tick left the camera locked";
  EXPECT_TRUE(manager.ArmBurst(node, burst).ok());
}

TEST_F(CaptureSession, ACellIsCapturedThoughTheCameraWillNotUnlock) {
  // Two facts, and guidance says both: the cell is done, and the viewfinder is still held to its
  // exposure. A failed tick could say only the second.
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
  // Two failures at once, one Status to say them in. The cause keeps the code because it is what
  // the caller has to act on; the unlock rides along in the detail. Returning the cause alone is
  // what this used to do — and the client stops ticking once a call fails, so the lock would
  // outlive the session with nothing anywhere holding the knowledge that it had been taken.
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

  // With a reading, or Integrate is never reached and the tick cannot fail there.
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
  // Close stops the track, and a stopped track has no locks: the unlock failure is moot rather
  // than hidden. Reporting it here would tell the caller a session that ended cleanly did not,
  // and there is nothing they could do about it either way.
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
  // The other half of the same rule. A close that failed leaves a camera that is both open and
  // still locked, and that is worth saying even though the session itself ended.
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

  // The session ended regardless: every field was cleared before that status was returned, so a
  // failure here is a report and not a half-ended session nothing can get out of.
  camera->FailClose(false);
  EXPECT_TRUE(manager->Begin(kProject, Spec()).ok());
}

TEST_F(CaptureSession, CapturingAnUnknownCellIsRefused) {
  Begin();
  EXPECT_EQ(manager->ArmBurst(NodeId{9999}, BurstSpec{}).code, StatusCode::NotFound);
}

}  // namespace
}  // namespace sphanorama
