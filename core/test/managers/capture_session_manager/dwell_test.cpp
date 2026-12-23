#include "managers/capture_session_manager/capture_rig.h"

#include <algorithm>
#include <memory>
#include <span>
#include <vector>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, TheHeldFractionIsTheManagersAnswerRatherThanWhateverThePlannerLeftThere) {
  // `guidance` is `Locate`'s return value, so what a planner writes into this field would be
  // shipped on every tick that holds no cell. The ring the user watches and the trigger that fires
  // have to be the same number, and that is the manager's.
  CarelessCoveragePlannerEngine careless(5.0);
  CaptureSessionManager manager = Manager({.planner = &careless});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());

  ImuSample sample;
  sample.hasOrientation = true;
  sample.timestampNs = clock.MonotonicNs();
  sensor->Enqueue(sample);
  auto guided = manager.OnMotion();
  ASSERT_TRUE(guided.ok()) << guided.status.detail;
  ASSERT_EQ(guided.value.action, GuidanceAction::Seek) << "the fake reports Seek on every tick";
  EXPECT_DOUBLE_EQ(guided.value.heldFraction, 0.0)
      << "the planner's 7.0 reached the client, so the ring is drawn from a number the manager "
         "never decided";
  ASSERT_TRUE(manager.End().ok());
}

TEST_F(CaptureSession, ARateOnlyStreamNeverMaturesADwell) {
  // Angular velocity with no attitude anchors nothing: the pose moves away from the identity and is
  // still a direction nobody measured. Read as an aim, it would mature a dwell and fire into
  // whichever cell it drifted through (ADR 0041).
  RingsCoveragePlannerEngine rings;
  OrientationPoseEngine tracking;
  CaptureSessionManager manager = Manager({.planner = &rings, .pose = &tracking});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());

  // A few samples a tick, because the dwell advances only on a tick a sample arrived on. All at
  // once, they would be drained in a few ticks and the dwell would have no time to mature. The
  // timestamps go on from one tick to the next, because a stream that goes backwards is not
  // integrated.
  constexpr int64_t kStepNs = 10'000'000;
  constexpr int kTicks = 240;          // 2.4 s, past the two-second dwell
  int64_t stamp = 0;
  for (int tick = 0; tick < kTicks; ++tick) {
    for (int i = 0; i < 4; ++i) {
      ImuSample sample;
      stamp += kStepNs;
      sample.timestampNs = stamp;
      // A phone held still, with a gyroscope saying so. A turning one would drift out of the cone
      // and end the dwell for another reason. Zero is a measured rate (ADR 0025), and it does not
      // say where the phone is pointing.
      sample.angularVelocity = Vec3{0.0, 0.0, 0.0};
      sample.hasAngularVelocity = true;
      sensor->Enqueue(sample);
    }
    auto guidance = manager.OnMotion();
    ASSERT_TRUE(guidance.ok()) << guidance.status.detail;
    EXPECT_NE(guidance.value.action, GuidanceAction::HoldStill)
        << "a stream that anchored nothing was read as an aim on tick " << tick;
    EXPECT_NE(guidance.value.action, GuidanceAction::Fire)
        << "a dwell matured on a pose nothing had measured, on tick " << tick;
    EXPECT_FALSE(guidance.value.aimKnown);
    clock.AdvanceMs(10);
  }
}

TEST_F(CaptureSession, OnMotionReturnsGuidanceForACell) {
  Begin();
  sensor->EnqueueSpin(4, 10'000'000, 0.5);
  auto guidance = manager->OnMotion();
  ASSERT_TRUE(guidance.ok()) << guidance.status.detail;
  EXPECT_TRUE(guidance.value.targetNode.valid());
  EXPECT_GE(guidance.value.angularErrorDeg, 0.0);
}

// A planner that gets `aimKnown` wrong.
class BlindClaimingPlannerEngine final : public ICoveragePlannerEngine {
 public:
  Result<CapturePlan> Plan(const CapturePlanSpec& spec) override {
    return inner_.Plan(spec);
  }
  Result<CaptureGuidance> Locate(const PoseSample& current, const CapturePlan& plan,
                                 const CoverageState& coverage) override {
    auto guidance = inner_.Locate(current, plan, coverage);
    if (guidance.ok()) guidance.value.aimKnown = false;
    return guidance;
  }
  Result<CoverageState> Evaluate(const CapturePlan& plan,
                                 std::span<const Candidate> taken) override {
    return inner_.Evaluate(plan, taken);
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan& plan,
                                            std::span<const PlacedFrame> frames,
                                            const Intrinsics& fillLens) override {
    return inner_.FindGaps(plan, frames, fillLens);
  }

 private:
  OneCellCoveragePlannerEngine inner_;
};

// One tick with a reading in it, which is what the dwell counts.
CaptureGuidance Tick(ICaptureSessionManager& manager, FakeMotionSensorAccess& sensor) {
  sensor.Enqueue(ImuSample{});
  auto guided = manager.OnMotion();
  EXPECT_TRUE(guided.ok()) << guided.status.detail;
  return guided.ok() ? guided.value : CaptureGuidance{};
}

// Ticks a stretch of time a frame at a time, as a running client does. One tick with the clock
// jumped to the end of it is what a suspended tab looks like, and the dwell does not count that.
CaptureGuidance Hold(ICaptureSessionManager& manager, FakeMotionSensorAccess& sensor,
                     ManualClock& clock, int64_t ms) {
  CaptureGuidance last{};
  for (int64_t served = 0; served < ms; served += 16) {
    clock.AdvanceMs(16);
    last = Tick(manager, sensor);
    // A client arms on `Fire`, and the dwell starts again under it. Ticking on would return what
    // had accumulated since.
    if (last.action == GuidanceAction::Fire) break;
  }
  return last;
}

TEST_F(CaptureSession, HoldingOnACellFiresABurstWithoutAnyonePressingAnything) {
  // The core counts the dwell and reports it, and the client arms, because the client's ticks pace
  // a burst (ADR 0018, ADR 0043).
  Begin();

  auto first = Tick(*manager, *sensor);
  ASSERT_EQ(first.action, GuidanceAction::HoldStill);
  EXPECT_DOUBLE_EQ(first.heldFraction, 0.0) << "the first tick has served no time yet";

  // Holding, and not long enough.
  auto part = Hold(*manager, *sensor, clock, 1'000);
  EXPECT_EQ(part.action, GuidanceAction::HoldStill);
  EXPECT_GT(part.heldFraction, 0.0);
  EXPECT_LT(part.heldFraction, 1.0);

  // Past it, a tick says `Fire`, with the ring full.
  auto fires = Hold(*manager, *sensor, clock, 1'500);
  EXPECT_EQ(fires.action, GuidanceAction::Fire);
  EXPECT_DOUBLE_EQ(fires.heldFraction, 1.0);

  // Once: a client that arms on `Fire` would otherwise arm again on the next frame, and be refused
  // with a burst in flight.
  clock.AdvanceMs(100);
  EXPECT_NE(Tick(*manager, *sensor).action, GuidanceAction::Fire);
}

TEST_F(CaptureSession, ADwellDoesNotBankTimeNobodyWasTicking) {
  // In a tab out of sight `OnMotion` is not called. The first tick after it comes back carries a
  // buffered sample and an interval as long as the user was away. Counted, that would fire a burst
  // at whatever the old pose was pointing at.
  Begin();
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  const auto tick = [&]() {
    sample.timestampNs = clock.MonotonicNs();
    sensor->Enqueue(sample);
    return manager->OnMotion();
  };

  auto first = tick();
  ASSERT_TRUE(first.ok()) << first.status.detail;
  ASSERT_EQ(first.value.action, GuidanceAction::HoldStill)
      << "the fixture expects the camera to be holding a cell, or this measures nothing";

  clock.AdvanceMs(30'000);

  auto back = tick();
  ASSERT_TRUE(back.ok()) << back.status.detail;
  EXPECT_NE(back.value.action, GuidanceAction::Fire)
      << "thirty seconds nobody was ticking through were banked as a dwell";
  EXPECT_LT(back.value.heldFraction, 0.5)
      << "the ring jumped most of the way round on the tick a suspended loop resumed";
}

TEST_F(CaptureSession, TheHeldFractionNeverLeavesTheRangeItPromises) {
  // `CaptureGuidance.heldFraction` promises [0, 1] and the page draws an arc from it. One tick can
  // credit up to 300 ms, so the tick that fires can hold up to 1.15 of a dwell.
  Begin();
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  const auto tick = [&]() {
    sample.timestampNs = clock.MonotonicNs();
    sensor->Enqueue(sample);
    auto guided = manager->OnMotion();
    EXPECT_TRUE(guided.ok()) << guided.status.detail;
    return guided.ok() ? guided.value : CaptureGuidance{};
  };

  // 290 ms does not divide the dwell, so the tick that fires goes past it and does not land on it.
  // The constants are the manager's, so the check below works that out from the published
  // fractions, and fails if they are ever changed so that it lands.
  ASSERT_EQ(tick().action, GuidanceAction::HoldStill) << "the fixture expects a held cell";
  bool fired = false;
  double previous = 0.0;
  double step = 0.0;
  double lastBeforeFire = 0.0;
  for (int i = 0; i < 20 && !fired; ++i) {
    clock.AdvanceMs(290);
    const CaptureGuidance guidance = tick();
    EXPECT_LE(guidance.heldFraction, 1.0)
        << "the ring was told to draw more than a full circle, on tick " << i;
    fired = guidance.action == GuidanceAction::Fire;
    if (!fired) {
      step = guidance.heldFraction - previous;
      lastBeforeFire = guidance.heldFraction;
      previous = guidance.heldFraction;
    }
  }
  EXPECT_GT(lastBeforeFire + step, 1.0 + 1e-9)
      << "these ticks divide the dwell exactly, so the firing tick lands on 1.0 and this test "
         "cannot tell a capped fraction from an uncapped one — retune the tick, or the dwell "
         "constants moved";
  EXPECT_TRUE(fired) << "the dwell never completed, so the overshoot was never reached";
}

// A clock that goes backwards, which `ManualClock` will not do.
class RewindingClock final : public IClock {
 public:
  int64_t MonotonicNs() override { return now_ns_; }
  void Set(int64_t ns) { now_ns_ = ns; }

 private:
  int64_t now_ns_ = 0;
};

TEST_F(CaptureSession, TimeRunningBackwardsDoesNotTakeBackDwellTheUserHeld) {
  // A negative interval would unwind a dwell the user did hold: the ring would empty under a phone
  // that never moved.
  RewindingClock rewinding;
  CaptureSessionManager manager = Manager({.clock = &rewinding});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  pose.LookAt(manager.GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  const auto tick = [&]() {
    sample.timestampNs = rewinding.MonotonicNs();
    sensor->Enqueue(sample);
    auto guided = manager.OnMotion();
    EXPECT_TRUE(guided.ok()) << guided.status.detail;
    return guided.ok() ? guided.value : CaptureGuidance{};
  };

  ASSERT_EQ(tick().action, GuidanceAction::HoldStill) << "the fixture expects a held cell";
  rewinding.Set(200'000'000);
  const double banked = tick().heldFraction;
  ASSERT_GT(banked, 0.0) << "the dwell never started, so there is nothing to take back";

  // Back to where it was. That tick banks nothing.
  rewinding.Set(0);
  const double afterRewind = tick().heldFraction;
  EXPECT_GE(afterRewind, banked) << "a clock that stepped back took away dwell the user held";
}

TEST_F(CaptureSession, ANewSessionDoesNotInheritTheLastOnesDwell) {
  // Node ids are indices into a tessellation, so a cell left over from the last session would match
  // the new one's, and its first tick would add all the time since.
  Begin();
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  sample.timestampNs = clock.MonotonicNs();
  sensor->Enqueue(sample);
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_TRUE(manager->End().ok());

  // The user put the phone down, then started a new sphere.
  clock.AdvanceMs(60'000);

  Begin();
  sample.timestampNs = clock.MonotonicNs();
  sensor->Enqueue(sample);
  auto opening = manager->OnMotion();
  ASSERT_TRUE(opening.ok()) << opening.status.detail;
  // The fraction and not the action, because one tick can never bank enough to fire.
  EXPECT_EQ(opening.value.heldFraction, 0.0)
      << "the new session opened with the last one's dwell already part-served";
}

TEST_F(CaptureSession, AFireNobodyActedOnComesRoundAgainWhileTheCellIsStillHeld) {
  // The client's arm can be refused: a lock write that timed out, or a camera busy for a moment.
  // There is no shutter to press, so the trigger has to try again (ADR 0044). After another full
  // dwell and not at once, or a client that is slow to answer would collect a second arm on top of
  // the first.
  Begin();
  const NodeId node = manager->GetPlan().value.nodes.front().id;
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  const auto tickPast = [&](int64_t ms) {
    ImuSample sample;
    sample.timestampNs = clock.MonotonicNs();
    sample.hasOrientation = true;
    sensor->Enqueue(sample);
    auto guidance = manager->OnMotion();
    clock.AdvanceMs(ms);
    return guidance;
  };

  bool firedOnce = false;
  for (int tick = 0; tick < 30 && !firedOnce; ++tick) {
    auto guidance = tickPast(100);
    ASSERT_TRUE(guidance.ok()) << guidance.status.detail;
    ASSERT_EQ(guidance.value.targetNode.value, node.value);
    firedOnce = guidance.value.action == GuidanceAction::Fire;
  }
  ASSERT_TRUE(firedOnce) << "the dwell never fired at all, so this proves nothing about a retry";

  // Nobody arms. The interval is asserted too, because a retry shorter than a round trip to the
  // worker would offer a second arm while the first is crossing.
  int64_t untilAgain = 0;
  bool firedAgain = false;
  for (int tick = 0; tick < 60 && !firedAgain; ++tick) {
    auto guidance = tickPast(100);
    ASSERT_TRUE(guidance.ok()) << guidance.status.detail;
    untilAgain += 100;
    firedAgain = guidance.value.action == GuidanceAction::Fire;
  }
  EXPECT_TRUE(firedAgain)
      << "a Fire nobody acted on was never offered again, so a refused arm strands the capture";
  EXPECT_GE(untilAgain, 1'900)
      << "the retry came round after " << untilAgain << "ms, inside the round trip an arm takes";
  // One dwell and not several: a phone held on a cell for six seconds with nothing happening looks
  // broken.
  EXPECT_LE(untilAgain, 2'600)
      << "the retry took " << untilAgain << "ms, which is more dwells than the contract promises";
}

TEST_F(CaptureSession, OneTickCannotBankMoreThanABoundedSliceOfADwell) {
  // 400 ms between ticks is a loaded phone and not a stall. It is past the most one tick may
  // credit, so it credits that and not the gap.
  Begin();
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  const auto tick = [&]() {
    sample.timestampNs = clock.MonotonicNs();
    sensor->Enqueue(sample);
    auto guided = manager->OnMotion();
    EXPECT_TRUE(guided.ok()) << guided.status.detail;
    return guided.ok() ? guided.value : CaptureGuidance{};
  };

  ASSERT_EQ(tick().action, GuidanceAction::HoldStill) << "the fixture expects a held cell";
  clock.AdvanceMs(400);
  const double credited = tick().heldFraction;

  // 300 ms of a two-second dwell. As a window, so this does not repeat the constant. The whole gap
  // would read 0.2.
  EXPECT_GT(credited, 0.1) << "a 400ms tick credited less than a plausible bound would";
  EXPECT_LT(credited, 0.19) << "a 400ms tick banked the whole gap, or a bound far too generous";
}

TEST_F(CaptureSession, ABurstInFlightDoesNotServeTheDwellThatFiredIt) {
  // While a burst is in flight the action is `Firing`, so no cell is being held. The burst is paced
  // to outlast a dwell, three seconds of flight, or a dwell going on underneath it would never get
  // to fire.
  Begin();
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);
  const NodeId node = manager->GetPlan().value.nodes.front().id;

  BurstSpec burst;
  burst.frameCount = 5;
  burst.intervalMs = 600;
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);

  bool done = false;
  for (int tick = 0; tick < 60 && !done; ++tick) {
    auto guidance = Tick(*manager, *sensor);
    EXPECT_NE(guidance.action, GuidanceAction::Fire)
        << "the dwell went on serving under a burst it had already fired, on tick " << tick;
    done = guidance.action == GuidanceAction::CellDone;
    clock.AdvanceMs(200);
  }
  EXPECT_TRUE(done) << "the burst never finished, so this measured nothing";
}

TEST_F(CaptureSession, TheDwellStartsAgainWhenTheCellChangesEvenIfTheActionDoesNot) {
  // A slow pan along a row holds `HoldStill` while the target changes under it. A dwell keyed on
  // the action alone would add up across three cells and fire into the last. With the rings
  // planner, because the fixture's plan has one cell.
  RingsCoveragePlannerEngine rings;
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

  auto opening = Tick(aimed, *sensor);
  ASSERT_EQ(opening.action, GuidanceAction::HoldStill) << "the camera starts on a cell";
  // Frame by frame, because the dwell does not count an interval no tick covered.
  auto nearly = Hold(aimed, *sensor, clock, 1'900);
  ASSERT_EQ(nearly.action, GuidanceAction::HoldStill);
  ASSERT_GT(nearly.heldFraction, 0.5) << "the fixture needs the dwell nearly served";

  // Inside another cell's cone, so guidance still says hold still.
  const CoverageNode* elsewhere = nullptr;
  for (const auto& node : plan.value.nodes) {
    if (node.id.value != nearly.targetNode.value) { elsewhere = &node; break; }
  }
  ASSERT_NE(elsewhere, nullptr) << "the fixture needs more than one cell";
  clock.AdvanceMs(16);
  TurnTo(aimed, *sensor, aiming, elsewhere->targetOrientation);
  auto moved = Tick(aimed, *sensor);
  ASSERT_NE(moved.targetNode.value, nearly.targetNode.value) << "the fixture needs a new cell";
  ASSERT_EQ(moved.action, GuidanceAction::HoldStill) << "and the action must not be what changed";
  EXPECT_LT(moved.heldFraction, nearly.heldFraction)
      << "time served on one cell is not time served on the next";

  // Carried over, 1.9 s and this 0.2 s would be past the dwell.
  clock.AdvanceMs(200);
  EXPECT_NE(Tick(aimed, *sensor).action, GuidanceAction::Fire);
}

TEST_F(CaptureSession, ADwellDoesNotRunOnATickNoPoseArrivedFor) {
  // A client counting elapsed time would go on when the sensor stops delivering, and fire into a
  // cell the phone may have left. Here the clock jumps with no sample behind it.
  Begin();
  sensor->Stream(false);
  Tick(*manager, *sensor);

  clock.AdvanceMs(10'000);
  auto stalled = manager->OnMotion();
  ASSERT_TRUE(stalled.ok()) << stalled.status.detail;
  EXPECT_NE(stalled.value.action, GuidanceAction::Fire)
      << "ten seconds of wall clock with no pose behind it is not ten seconds of aiming";
  EXPECT_DOUBLE_EQ(stalled.value.heldFraction, 0.0);

  // A reading does move it.
  sensor->Enqueue(ImuSample{});
  clock.AdvanceMs(500);
  auto moved = manager->OnMotion();
  ASSERT_TRUE(moved.ok()) << moved.status.detail;
  EXPECT_GT(moved.value.heldFraction, 0.0);
}

TEST_F(CaptureSession, WhetherThereIsAnAimIsTheManagersAnswerRatherThanTheEngines) {
  // The planner, `ArmBurst` and the page all need to know whether there is an aim, and they may not
  // disagree. Told that there is none, the page would offer a capture without waiting for
  // `HoldStill`, and `ArmBurst` would refuse it for being off the cell.
  BlindClaimingPlannerEngine lying;
  CaptureSessionManager manager = Manager({.planner = &lying});
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());

  auto guided = manager.OnMotion();
  ASSERT_TRUE(guided.ok()) << guided.status.detail;
  EXPECT_TRUE(guided.value.aimKnown)
      << "the pose engine reports a measured pose, so the published answer says so";
}

TEST_F(CaptureSession, GuidanceStopsAskingForACellOnceItIsCaptured) {
  // The engine decides what is still needed, but only if the manager hands it the coverage. The
  // fixture's plan has one cell, so filling it leaves nothing missing.
  Begin();
  const NodeId node = FirstNode();
  // Aimed at it already: the plan's one cell and the starting pose are both the identity.
  EXPECT_EQ(manager->OnMotion().value.action, GuidanceAction::HoldStill);

  ASSERT_TRUE(FireBurst(node, BurstSpec{}).ok());

  auto guidance = manager->OnMotion();
  ASSERT_TRUE(guidance.ok());
  EXPECT_EQ(guidance.value.action, GuidanceAction::SphereDone);
}

TEST_F(CaptureSession, GuidanceTargetsTheArmedCellWhileFiring) {
  // A drift drops the burst when its next frame falls due (ADR 0075). Until then the burst is the
  // armed cell's and guidance names it. With the real tessellation, because in a one-cell plan the
  // armed cell and the nearest are the same.
  RingsCoveragePlannerEngine rings;
  AimablePoseEngine aiming;
  CaptureSessionManager real = Manager({.planner = &rings, .pose = &aiming});
  CapturePlanSpec spec = Spec();
  spec.horizontalFovDeg = 66.0;
  spec.verticalFovDeg = 50.0;
  ASSERT_TRUE(real.Begin(kProject, spec).ok());
  const std::vector<CoverageNode> nodes = real.GetPlan().value.nodes;
  ASSERT_GT(nodes.size(), 8u);

  // Armed at the cell the camera is on, and then the phone drifts.
  auto aimed = real.OnMotion();
  ASSERT_TRUE(aimed.ok()) << aimed.status.detail;
  const NodeId armedAt = aimed.value.targetNode;
  const auto& home = *std::find_if(nodes.begin(), nodes.end(), [&](const CoverageNode& n) {
    return n.id.value == armedAt.value;
  });

  const auto& drifted = *std::find_if(nodes.begin(), nodes.end(), [&](const CoverageNode& n) {
    return n.id.value != armedAt.value;
  });

  // The same drift before the burst, to show that guidance does follow the camera. If it did not,
  // the last assertion could not fail.
  TurnTo(real, *sensor, aiming, drifted.targetOrientation);
  auto retargeted = real.OnMotion();
  ASSERT_TRUE(retargeted.ok()) << retargeted.status.detail;
  ASSERT_EQ(retargeted.value.targetNode.value, drifted.id.value)
      << "guidance does not follow the camera, so this test cannot see a drift";
  TurnTo(real, *sensor, aiming, home.targetOrientation);

  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(real.ArmBurst(armedAt, burst).ok());

  TurnTo(real, *sensor, aiming, drifted.targetOrientation);
  auto firing = real.OnMotion();
  ASSERT_TRUE(firing.ok()) << firing.status.detail;
  EXPECT_EQ(firing.value.targetNode.value, armedAt.value);
  EXPECT_EQ(firing.value.action, GuidanceAction::Firing);
}

TEST_F(CaptureSession, ACameraThatStopsProducingFramesAbandonsTheBurstRatherThanHoldingTheLock) {
  // Preview is running by the time a burst is armed, so a peek that fails has failed for real.
  // Retried on every tick, it would hold the exposure locked.
  Begin();
  BurstSpec burst;
  burst.frameCount = 4;
  burst.lockExposure = true;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // past the settle, so the tick below takes a frame
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 1);

  ASSERT_TRUE(camera->StopPreview().ok());
  clock.AdvanceMs(burst.intervalMs);
  EXPECT_EQ(manager->OnMotion().status.code, StatusCode::FailedPrecondition);

  EXPECT_FALSE(camera->ExposureLocked());
  EXPECT_TRUE(manager->Candidates(node).value.empty()) << "the half-burst was rolled back";
  // The session is usable again.
  ASSERT_TRUE(camera->StartPreview().ok());
  EXPECT_TRUE(manager->ArmBurst(node, burst).ok());
}

TEST_F(CaptureSession, ARetakeLeadsBackToItsCellUntilTheNewPhotosJoinTheOld) {
  Begin();
  const NodeId node = FirstNode();
  BurstSpec burst;
  burst.frameCount = 2;
  ASSERT_TRUE(FireBurst(node, burst).ok());
  ASSERT_EQ(Tick(*manager, *sensor).action, GuidanceAction::SphereDone);

  ASSERT_TRUE(manager->RequestRetake(node, /*replace=*/false).ok());
  EXPECT_EQ(manager->Coverage().value.nodesSatisfied, 0);
  EXPECT_EQ(Hold(*manager, *sensor, clock, 2'500).action, GuidanceAction::Fire);

  // A burst that came to nothing has not retaken it.
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  pose.LookAt(FromAzimuthElevation(90.0, 0.0));
  clock.AdvanceMs(burst.settleMs);
  ASSERT_EQ(Tick(*manager, *sensor).action, GuidanceAction::TooFast);
  EXPECT_EQ(manager->Coverage().value.nodesSatisfied, 0);
  EXPECT_EQ(manager->Candidates(node).value.size(), 2u);

  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);
  ASSERT_EQ(Tick(*manager, *sensor).action, GuidanceAction::HoldStill);
  ASSERT_TRUE(FireBurst(node, burst).ok());
  EXPECT_EQ(manager->Candidates(node).value.size(), 4u);
  EXPECT_EQ(manager->Coverage().value.nodesSatisfied, 1);
  EXPECT_EQ(Tick(*manager, *sensor).action, GuidanceAction::SphereDone);
}

}  // namespace
}  // namespace sphanorama
