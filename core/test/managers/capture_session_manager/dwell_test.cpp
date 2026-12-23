#include "managers/capture_session_manager/capture_rig.h"

#include <algorithm>
#include <memory>
#include <span>
#include <vector>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, TheHeldFractionIsTheManagersAnswerRatherThanWhateverThePlannerLeftThere) {
  // `guidance` is `Locate`'s return value, copied whole, and the dwell used to write this field
  // only on ticks where a cell was actually being held. On every other tick — `Seek`, `Firing`,
  // `CellDone`, `AlreadyCaptured`, `SphereDone`, which is most ticks of a capture — whatever the
  // engine had put there was encoded and shipped.
  //
  // The contract calls it the manager's own: "the ring the user watches and the trigger that fires
  // are the same number in the same message". A planner writing it would break that quietly, and
  // the page would draw an arc from a number nothing in the core decided. `aimKnown` is re-derived
  // unconditionally a few lines above for the same reason and says so in a comment.
  CarelessCoveragePlannerEngine careless(5.0);
  CaptureSessionManager manager(careless, pose, quality, preview, *camera, *sensor, *store,
                                *projects, clock);
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());

  ImuSample sample;
  sample.hasOrientation = true;
  sample.timestampNs = clock.MonotonicNs();
  auto guided = manager.OnMotion(std::span<const ImuSample>(&sample, 1));
  ASSERT_TRUE(guided.ok()) << guided.status.detail;
  ASSERT_EQ(guided.value.action, GuidanceAction::Seek) << "the fake reports Seek on every tick";
  EXPECT_DOUBLE_EQ(guided.value.heldFraction, 0.0)
      << "the planner's 7.0 reached the client, so the ring is drawn from a number the manager "
         "never decided";
  ASSERT_TRUE(manager.End().ok());
}

TEST_F(CaptureSession, ARateOnlyStreamNeverMaturesADwell) {
  // The one path by which a session with a real sensor still spends its life at zero confidence,
  // and the reason the unaimed branch in `Locate` survives ADR 0044 rather than being deleted
  // with the rest of the second path. A stream carrying angular velocity and no attitude anchors
  // nothing: the pose dead-reckons away from the identity it was born with, so it *moves* while
  // remaining a direction nobody measured.
  //
  // If guidance read that as an aim, `HoldStill` would arrive, the dwell would mature two seconds
  // later, and a burst would fire into whichever cell the arbitrary origin happened to drift
  // through — the failure ADR 0041 exists to stop, reached from the other end. This pins the
  // guard rather than driving it: it passes before ADR 0044 and after, which is the point.
  RingsCoveragePlannerEngine rings;
  OrientationPoseEngine tracking;
  CaptureSessionManager manager(rings, tracking, quality, preview, *camera, *sensor, *store,
                                *projects, clock);
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());

  // Fed a few samples per tick rather than all at once, and this is the arrangement rather than a
  // detail. `OnMotion` drains up to 64 samples in one go and the dwell only advances on a tick a
  // sample arrived on — so three hundred samples enqueued up front are gone in five ticks, and
  // the dwell has about fifty milliseconds to work with against a two-second threshold. Under
  // that arrangement the `Fire` assertion below could not have failed however broken the guard
  // was, which is exactly what a reviewer found. Here the samples last as long as the clock does.
  //
  // Timestamps written out rather than taken from `EnqueueSpin`, which restarts at zero on every
  // call: a stream that goes backwards is not integrated at all, and the pose would sit still for
  // a reason that has nothing to do with what this is about.
  constexpr int64_t kStepNs = 10'000'000;
  constexpr int kTicks = 240;          // 2.4 s of clock, comfortably past the two-second dwell
  int64_t stamp = 0;
  for (int tick = 0; tick < kTicks; ++tick) {
    for (int i = 0; i < 4; ++i) {
      ImuSample sample;
      stamp += kStepNs;
      sample.timestampNs = stamp;
      // A measured rate of zero: a phone held still, with a gyroscope saying so. That is the
      // dangerous shape rather than a turning one — a spin drifts out of whichever cone it
      // started in and ends the dwell for a reason that has nothing to do with this rule, while
      // a still phone sits in one indefinitely. Zero is a real rate, which is why
      // `hasAngularVelocity` exists (ADR 0025); what it never does is say where the phone is
      // pointing, so nothing here anchors the orientation.
      sample.angularVelocity = Vec3{0.0, 0.0, 0.0};
      sample.hasAngularVelocity = true;
      sensor->Enqueue(sample);
    }
    auto guidance = manager.OnMotion({});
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
  std::vector<ImuSample> samples(4);
  auto guidance = manager->OnMotion(samples);
  ASSERT_TRUE(guidance.ok()) << guidance.status.detail;
  EXPECT_TRUE(guidance.value.targetNode.valid());
  EXPECT_GE(guidance.value.angularErrorDeg, 0.0);
}

// A planner that gets `aimKnown` wrong, which is the one thing the manager must not pass through.
class BlindClaimingPlannerEngine final : public ICoveragePlannerEngine {
 public:
  Result<CapturePlan> Plan(const CapturePlanSpec& spec, const Intrinsics& lens) override {
    return inner_.Plan(spec, lens);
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
  Result<std::vector<NodeId>> SuggestRetakes(const CapturePlan& plan, const CoverageState& coverage,
                                             const GhostReport& ghosts) override {
    return inner_.SuggestRetakes(plan, coverage, ghosts);
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan& plan,
                                            std::span<const PlacedFrame> frames,
                                            const Intrinsics& fillLens) override {
    return inner_.FindGaps(plan, frames, fillLens);
  }

 private:
  NullCoveragePlannerEngine inner_;
};

// One tick with a sample in it, which is what makes the manager re-integrate the pose and is
// therefore what the dwell counts. An empty batch is a tick on which nothing arrived.
CaptureGuidance Tick(ICaptureSessionManager& manager) {
  const ImuSample sample{};
  auto guided = manager.OnMotion(std::span<const ImuSample>(&sample, 1));
  EXPECT_TRUE(guided.ok()) << guided.status.detail;
  return guided.ok() ? guided.value : CaptureGuidance{};
}

// Ticks a stretch of held time the way a running client does: a frame at a time, rather than one
// tick with the clock jumped to the far end of it.
//
// The difference started mattering when the dwell stopped banking intervals no tick covered — a
// suspended tab used to come back and fire on its first frame, having banked however long the
// user was away. A test that advanced a second and ticked once was the same shape as that bug,
// and passed only because nothing distinguished them. This is what the phone actually does.
CaptureGuidance Hold(ICaptureSessionManager& manager, ManualClock& clock, int64_t ms) {
  CaptureGuidance last{};
  for (int64_t served = 0; served < ms; served += 16) {
    clock.AdvanceMs(16);
    last = Tick(manager);
    // Stops on `Fire`, because a client does: it arms, and the dwell's counter restarts under it.
    // Ticking past the edge and returning the last frame instead would report whatever had
    // accumulated *since* the fire, which is how the first version of this helper turned a served
    // dwell into a fraction of a quarter.
    if (last.action == GuidanceAction::Fire) break;
  }
  return last;
}

TEST_F(CaptureSession, HoldingOnACellFiresABurstWithoutAnyonePressingAnything) {
  // ADR 0043. The dwell is counted here, reported on the guidance the client already reads, and
  // acted on by the client — which is the only thing that can arm, because a burst is paced by the
  // client's ticks (ADR 0018).
  Begin();

  auto first = Tick(*manager);
  ASSERT_EQ(first.action, GuidanceAction::HoldStill);
  EXPECT_DOUBLE_EQ(first.heldFraction, 0.0) << "the first tick has served no time yet";

  // Holding, but not long enough: the fraction climbs and the action stays `HoldStill`.
  auto part = Hold(*manager, clock, 1'000);
  EXPECT_EQ(part.action, GuidanceAction::HoldStill);
  EXPECT_GT(part.heldFraction, 0.0);
  EXPECT_LT(part.heldFraction, 1.0);

  // And past it: a tick says `Fire`, with the ring full.
  auto fires = Hold(*manager, clock, 1'500);
  EXPECT_EQ(fires.action, GuidanceAction::Fire);
  EXPECT_DOUBLE_EQ(fires.heldFraction, 1.0);

  // Once, not on every tick after. `Fire` is an edge — a client that armed on it would otherwise
  // arm again on the next frame, and `ArmBurst` would refuse with a burst already in flight.
  clock.AdvanceNs(100'000'000);
  EXPECT_NE(Tick(*manager).action, GuidanceAction::Fire);
}

TEST_F(CaptureSession, ADwellDoesNotBankTimeNobodyWasTicking) {
  // A backgrounded tab, which is the arrangement a reviewer measured. The render loop suspends,
  // so `OnMotion` is not called at all; when the tab comes back the first tick carries a buffered
  // sample and an interval of however long the user was away. The dwell added the whole gap and
  // fired on that first frame — a burst at whatever the stale pose was pointing at, which is the
  // failure ADR 0041 exists to stop, reached without anybody holding anything.
  //
  // The existing guard is about the wrong thing by one step: `!batch.empty()` asks whether *this*
  // tick carried a sample, not whether the interval it is about to bank was covered by ticks. The
  // mark moves on every tick, so a stretch with no ticks at all is invisible to it.
  Begin();
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  const auto tick = [&]() {
    sample.timestampNs = clock.MonotonicNs();
    return manager->OnMotion(std::span<const ImuSample>(&sample, 1));
  };

  auto first = tick();
  ASSERT_TRUE(first.ok()) << first.status.detail;
  ASSERT_EQ(first.value.action, GuidanceAction::HoldStill)
      << "the fixture expects the camera to be holding a cell, or this measures nothing";

  // Away for half a minute, and nothing ticks while it is.
  clock.AdvanceMs(30'000);

  auto back = tick();
  ASSERT_TRUE(back.ok()) << back.status.detail;
  EXPECT_NE(back.value.action, GuidanceAction::Fire)
      << "thirty seconds nobody was ticking through were banked as a dwell";
  EXPECT_LT(back.value.heldFraction, 0.5)
      << "the ring jumped most of the way round on the tick a suspended loop resumed";
}

TEST_F(CaptureSession, TheHeldFractionNeverLeavesTheRangeItPromises) {
  // `CaptureGuidance.heldFraction` says `[0,1]` in three places and the page draws an arc from it,
  // so a value outside the range is a ring drawn past its own circumference. The upper end is
  // reachable in ordinary use rather than only in theory: a tick credits up to `kMaxDwellCreditNs`
  // and the dwell fires at `kDwellNs`, so the firing tick can hold up to 300 ms more than a full
  // dwell before the counter restarts — 1.15, not 1.0.
  //
  // A reviewer found both ends unasserted: replacing the clamp with the bare quotient left the
  // whole suite green, because the one test that reads the fraction lands exactly on the boundary
  // (`Hold` steps 16 ms and 2000 is 125 of them), which cannot tell a clamp from no clamp.
  Begin();
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  const auto tick = [&]() {
    sample.timestampNs = clock.MonotonicNs();
    auto guided = manager->OnMotion(std::span<const ImuSample>(&sample, 1));
    EXPECT_TRUE(guided.ok()) << guided.status.detail;
    return guided.ok() ? guided.value : CaptureGuidance{};
  };

  // Ticks of 290 ms: off the 16 ms grid the older tests use, and chosen so the dwell overshoots
  // its boundary rather than landing on it.
  //
  // Whether it *does* overshoot is a fact about `kDwellNs` and `kMaxDwellCreditNs`, which live in
  // the manager's translation unit and are not the test's to read — so the arrangement is checked
  // rather than assumed, below. A reviewer showed why: retuning the credit ceiling to 250 ms makes
  // 290 ms ticks credit 250 each, eight of them land on exactly 2000, and this test goes on
  // passing while measuring nothing at all — the cap could be deleted underneath it. The check
  // reconstructs the step from the published fractions and asks whether one more of them would
  // have crossed 1, which needs no constant and fails loudly the day the tuning changes.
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

// A clock that goes backwards, which `ManualClock` will not do — `AdvanceNs` drops a negative
// step, so nothing already in the tree can produce the delta the dwell's floor exists for.
//
// Writing one is the same move `CarelessCoveragePlannerEngine` makes for the acceptance cone: the
// manager holds a reference to a contract, and a test that only ever hands it well behaved
// implementations cannot say what happens when one misbehaves. `MonotonicNs`'s name is a promise
// and nothing enforces it.
class RewindingClock final : public IClock {
 public:
  int64_t MonotonicNs() override { return now_ns_; }
  int64_t WallMs() override { return now_ns_ / 1'000'000; }
  void Set(int64_t ns) { now_ns_ = ns; }

 private:
  int64_t now_ns_ = 0;
};

TEST(CaptureSessionClock, TimeRunningBackwardsDoesNotTakeBackDwellTheUserHeld) {
  // The dwell banks `now - dwell_marked_ns_`, both from the clock. A clock that stepped back would
  // bank a negative number, which does not merely publish a fraction below zero — it *unwinds* a
  // dwell the user really did hold, so the ring empties under a phone that never moved and the
  // burst that was about to fire does not. Nothing on screen would say why.
  auto store = std::make_shared<MemoryFrameStoreAccess>(1 << 22);
  FakeCameraAccess camera(store);
  FakeMotionSensorAccess sensor;
  FakeProjectStoreAccess projects;
  (void)projects.WriteDocument(kProject, "title", "test project");
  NullCoveragePlannerEngine planner;
  AimablePoseEngine pose;
  NullFrameQualityEngine quality;
  RefusingFramePreviewEngine preview;
  RewindingClock clock;
  CaptureSessionManager manager(planner, pose, quality, preview, camera, sensor, *store, projects,
                                clock);

  CapturePlanSpec spec;
  spec.acceptanceConeDeg = 5.0;
  ASSERT_TRUE(manager.Begin(kProject, spec).ok());
  pose.LookAt(manager.GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  const auto tick = [&]() {
    sample.timestampNs = clock.MonotonicNs();
    auto guided = manager.OnMotion(std::span<const ImuSample>(&sample, 1));
    EXPECT_TRUE(guided.ok()) << guided.status.detail;
    return guided.ok() ? guided.value : CaptureGuidance{};
  };

  ASSERT_EQ(tick().action, GuidanceAction::HoldStill) << "the fixture expects a held cell";
  clock.Set(200'000'000);
  const double banked = tick().heldFraction;
  ASSERT_GT(banked, 0.0) << "the dwell never started, so there is nothing to take back";

  // Back to where it was. Under the bare `std::min` this credits -200 ms and the ring returns to
  // empty; the floor makes it a tick that banked nothing, which is what a stalled stretch already
  // does.
  clock.Set(0);
  const double afterRewind = tick().heldFraction;
  EXPECT_GE(afterRewind, banked) << "a clock that stepped back took away dwell the user held";
}

TEST_F(CaptureSession, ANewSessionDoesNotInheritTheLastOnesDwell) {
  // Dwell state was never session-scoped, and until the latch went that was hidden: `Fire` set a
  // flag that was only cleared when the held cell changed, which happened to suppress a dwell
  // carried across a session boundary. Removing the latch — to let a refused arm try again —
  // removed that accident with it.
  //
  // Node ids are indices into a tessellation, so a stale `dwell_node_` matches the new session's
  // target by construction rather than by luck. What is left over is a cell and a timestamp, and
  // the first tick of the next capture adds every nanosecond since.
  Begin();
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  sample.timestampNs = clock.MonotonicNs();
  ASSERT_TRUE(manager->OnMotion(std::span<const ImuSample>(&sample, 1)).ok());
  ASSERT_TRUE(manager->End().ok());

  // A minute between captures: the user put the phone down, then started a new sphere.
  clock.AdvanceMs(60'000);

  Begin();
  sample.timestampNs = clock.MonotonicNs();
  auto opening = manager->OnMotion(std::span<const ImuSample>(&sample, 1));
  ASSERT_TRUE(opening.ok()) << opening.status.detail;
  // The fraction, not the action, and the difference is worth stating rather than asserting both
  // and calling it thorough. With the credit bound in place one tick can never bank more than a
  // seventh of a dwell, so `Fire` on the opening tick is unreachable whatever this session
  // inherited — the assertion naming the harm cannot report it any more, and a reviewer showed
  // that deleting `End`'s reset fails only the line below. What is left to measure is the
  // inheritance itself: a session that opens part-served has taken something that was not its.
  EXPECT_EQ(opening.value.heldFraction, 0.0)
      << "the new session opened with the last one's dwell already part-served";
}

TEST_F(CaptureSession, AFireNobodyActedOnComesRoundAgainWhileTheCellIsStillHeld) {
  // The dead end the capture button used to cover, found by a reviewer and reproduced in a real
  // browser: hold a cell, the dwell reports `Fire`, the client's arm is refused — a lock write
  // that timed out, a camera busy for a moment — and `Fire` never comes again. It is an edge, and
  // the latch that made it one had no expiry. Measured before this: twenty seconds of holding one
  // cell after a refused arm produced zero candidates, under a full progress ring and a line
  // still saying "hold still". Looking away and back was the only way out, and nobody would guess
  // it. Until ADR 0044 the shutter was the way out; there is no shutter now, so the trigger has
  // to be able to try again.
  //
  // A second full dwell rather than an immediate retry: a client that is simply slow to answer
  // must not collect a second arm on top of the one in flight, and two seconds is longer than any
  // round trip this app makes. Once a burst does start the action stops being `HoldStill` and the
  // dwell resets on its own, so nothing here can double-fire a burst that took.
  Begin();
  const NodeId node = manager->GetPlan().value.nodes.front().id;
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  const auto tickPast = [&](int64_t ms) {
    ImuSample sample;
    sample.timestampNs = clock.MonotonicNs();
    sample.hasOrientation = true;
    auto guidance = manager->OnMotion(std::span<const ImuSample>(&sample, 1));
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

  // Nobody arms. That is the whole arrangement: the client saw `Fire` and could not act on it.
  //
  // The interval is asserted as well as the fact, because "it comes round again" alone is
  // satisfied by any retry at all — a reviewer showed that a three-hundred-millisecond one passed
  // every test in the repo. A whole dwell is the claim the comment in `OnMotion` makes, and it is
  // the load-bearing half: a retry shorter than a worker round trip would offer a second arm
  // while the first is still crossing, and the client's own guard would then be the only thing
  // between the user and two bursts into one cell.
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
  // And the other side of it, which a reviewer found open: `>= 1900` alone is satisfied by a
  // retry taking three dwells, and the slow half is the one a user feels — a phone held on a cell
  // for six seconds with nothing happening is indistinguishable from the dead end this replaced.
  // The contract says "another full dwell", so the test says one dwell rather than at least one.
  EXPECT_LE(untilAgain, 2'600)
      << "the retry took " << untilAgain << "ms, which is more dwells than the contract promises";
}

TEST_F(CaptureSession, OneTickCannotBankMoreThanABoundedSliceOfADwell) {
  // `kMaxDwellCreditNs` itself, which nothing pinned: a reviewer swept it and found every value
  // from 70 ms to 999 ms passed the suite. The two helpers tick at 16 ms and at 100 ms, so no test
  // reached the bound from either side — and the direction that matters is the one the constant's
  // comment argues from, a loaded phone whose ticks are slower than usual.
  //
  // Four hundred milliseconds between ticks is past the bound and well inside a stall, which is
  // the case the number exists to separate: it must credit the bound and not the gap.
  Begin();
  pose.LookAt(manager->GetPlan().value.nodes.front().targetOrientation);

  ImuSample sample;
  sample.hasOrientation = true;
  const auto tick = [&]() {
    sample.timestampNs = clock.MonotonicNs();
    auto guided = manager->OnMotion(std::span<const ImuSample>(&sample, 1));
    EXPECT_TRUE(guided.ok()) << guided.status.detail;
    return guided.ok() ? guided.value : CaptureGuidance{};
  };

  ASSERT_EQ(tick().action, GuidanceAction::HoldStill) << "the fixture expects a held cell";
  clock.AdvanceMs(400);
  const double credited = tick().heldFraction;

  // 300 ms of a two-second dwell, and asserted as a window rather than a point so the test says
  // "the bound was applied" rather than restating the constant. A gap credited whole would read
  // 0.2; a bound anywhere below 200 ms or above 500 ms falls outside this.
  EXPECT_GT(credited, 0.1) << "a 400ms tick credited less than a plausible bound would";
  EXPECT_LT(credited, 0.19) << "a 400ms tick banked the whole gap, or a bound far too generous";
}

TEST_F(CaptureSession, ABurstInFlightDoesNotServeTheDwellThatFiredIt) {
  // The guard the browser suite claims to rest on and does not reach: while a burst is in flight
  // the action is `Firing`, so `held` is false and the dwell resets rather than continuing under
  // it. Widening `held` to include `Firing` leaves the whole browser suite green — a reviewer
  // measured it — because a burst there finishes in about 1.4 seconds and the restarted counter
  // needs two, so the second `Fire` never arrives before the cell is captured and the question
  // stops being asked.
  //
  // Here the burst is paced long enough to outlast a dwell, which is the arrangement that makes
  // the guard observable at all: five frames at 600 ms is three seconds of flight, and if the
  // dwell went on serving underneath it the manager would report `Fire` into a burst it is
  // already running.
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
    auto guidance = Tick(*manager);
    EXPECT_NE(guidance.action, GuidanceAction::Fire)
        << "the dwell went on serving under a burst it had already fired, on tick " << tick;
    done = guidance.action == GuidanceAction::CellDone;
    clock.AdvanceMs(200);
  }
  EXPECT_TRUE(done) << "the burst never finished, so this measured nothing";
}

TEST_F(CaptureSession, TheDwellStartsAgainWhenTheCellChangesEvenIfTheActionDoesNot) {
  // The reset condition a client counting elapsed time gets wrong. A slow pan along a row holds
  // `HoldStill` continuously while the target moves under it, so a dwell keyed on the action alone
  // accumulates across three cells and fires into whichever one it lands on — the shape of the bug
  // ADR 0041 exists to stop.
  //
  // The rings planner, because the fixture's null one has a single cell at identity and there is no
  // elsewhere to aim at.
  RingsCoveragePlannerEngine rings;
  AimablePoseEngine aiming;
  CaptureSessionManager aimed(rings, aiming, quality, preview, *camera, *sensor, *store, *projects,
                              clock);
  CapturePlanSpec spec;
  spec.horizontalFovDeg = 66.0;
  spec.verticalFovDeg = 50.0;
  spec.overlapTarget = 0.30;
  spec.acceptanceConeDeg = 5.0;
  spec.coverPoles = true;
  ASSERT_TRUE(aimed.Begin(kProject, spec).ok());
  auto plan = aimed.GetPlan();
  ASSERT_TRUE(plan.ok());

  auto opening = Tick(aimed);
  ASSERT_EQ(opening.action, GuidanceAction::HoldStill) << "the camera starts on a cell";
  // Held frame by frame rather than by jumping the clock, because the dwell stopped banking
  // intervals no tick covered — a single tick 1.9 seconds later is the shape of a suspended tab
  // and now counts as one, which is the point of that change.
  auto nearly = Hold(aimed, clock, 1'900);
  ASSERT_EQ(nearly.action, GuidanceAction::HoldStill);
  ASSERT_GT(nearly.heldFraction, 0.5) << "the fixture needs the dwell nearly served";

  // A different cell, and guidance still says hold still — it is inside a cone, just another one.
  const CoverageNode* elsewhere = nullptr;
  for (const auto& node : plan.value.nodes) {
    if (node.id.value != nearly.targetNode.value) { elsewhere = &node; break; }
  }
  ASSERT_NE(elsewhere, nullptr) << "the fixture needs more than one cell";
  clock.AdvanceMs(16);
  TurnTo(aimed, aiming, elsewhere->targetOrientation);
  auto moved = Tick(aimed);
  ASSERT_NE(moved.targetNode.value, nearly.targetNode.value) << "the fixture needs a new cell";
  ASSERT_EQ(moved.action, GuidanceAction::HoldStill) << "and the action must not be what changed";
  EXPECT_LT(moved.heldFraction, nearly.heldFraction)
      << "time served on one cell is not time served on the next";

  // And the total would have been past the dwell had it carried over: 1.9 s plus 0.2 s plus this
  // one. Nothing fires.
  clock.AdvanceNs(200'000'000);
  EXPECT_NE(Tick(aimed).action, GuidanceAction::Fire);
}

TEST_F(CaptureSession, ADwellDoesNotRunOnATickNoPoseArrivedFor) {
  // The reason this is the manager's and not the page's. `performance.now()` keeps moving when the
  // sensor stops delivering, so a client counting elapsed time matures its dwell on guidance about
  // a cell the phone may have left — and fires into it. Here the clock jumps a long way with no
  // sample behind it, and the dwell does not move.
  Begin();
  Tick(*manager);

  clock.AdvanceNs(10'000'000'000);
  auto stalled = manager->OnMotion({});
  ASSERT_TRUE(stalled.ok()) << stalled.status.detail;
  EXPECT_NE(stalled.value.action, GuidanceAction::Fire)
      << "ten seconds of wall clock with no pose behind it is not ten seconds of aiming";
  EXPECT_DOUBLE_EQ(stalled.value.heldFraction, 0.0);

  // And a *pulled* sample counts, which is the half every test in this file used to miss. A client
  // that pushes passes its samples; a client that pulls calls with nothing and the manager drains
  // the port — and the browser is the second kind. A dwell that asked the argument rather than the
  // batch was dead in the only client there is while every test here passed.
  sensor->Enqueue(ImuSample{});
  clock.AdvanceNs(500'000'000);
  auto pulled = manager->OnMotion({});
  ASSERT_TRUE(pulled.ok()) << pulled.status.detail;
  EXPECT_GT(pulled.value.heldFraction, 0.0) << "a drained sample is a sample";
}

TEST_F(CaptureSession, WhetherThereIsAnAimIsTheManagersAnswerRatherThanTheEngines) {
  // Three places derive "is there an aim" from `PoseSample.confidence`: each planner engine, to
  // choose between aiming and covering; `ArmBurst`, to decide whether to enforce an acceptance
  // cone; and the guidance the page reads, to decide whether to offer a capture at all. They have
  // one source and they must not be able to disagree about it.
  //
  // What an engine's wrong answer would do is not a cosmetic mismatch: `aimKnown` false puts the
  // page in the sensorless mode, where it offers a capture without waiting for `HoldStill` — and
  // `ArmBurst`, deriving the fact for itself, then enforces the cone and refuses. Every press
  // refused, for a reason the page has already concluded cannot apply.
  BlindClaimingPlannerEngine lying;
  CaptureSessionManager manager(lying, pose, quality, preview, *camera, *sensor, *store, *projects,
                                clock);
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());

  auto guided = manager.OnMotion({});
  ASSERT_TRUE(guided.ok()) << guided.status.detail;
  EXPECT_TRUE(guided.value.aimKnown)
      << "the pose engine reports a measured pose, so the published answer says so";
}

TEST_F(CaptureSession, GuidanceStopsAskingForACellOnceItIsCaptured) {
  // The engine decides what "still needed" means, but only if the manager actually hands it the
  // coverage — and a manager that passed a default-constructed state would look identical from
  // the engine's own tests. The null planner lays a single cell, so filling it leaves nothing
  // missing, and a sphere with nothing missing says so.
  Begin();
  const NodeId node = FirstNode();
  // Aimed at it already — the null plan's one cell sits at identity and so does the starting
  // pose — so the answer before capturing is to hold still, not to go looking.
  EXPECT_EQ(manager->OnMotion({}).value.action, GuidanceAction::HoldStill);

  auto frame = store->Allocate(4, 4, PixelFormat::RGBA8);
  ASSERT_TRUE(frame.ok());
  ASSERT_TRUE(manager->OfferFrame(node, frame.value, PoseSample{}).ok());

  auto guidance = manager->OnMotion({});
  ASSERT_TRUE(guidance.ok());
  EXPECT_EQ(guidance.value.action, GuidanceAction::SphereDone);
}

TEST_F(CaptureSession, GuidanceTargetsTheArmedCellWhileFiring) {
  // A burst that retargeted itself because the user drifted off the cell mid-flight would end up
  // with candidates from two cells in one set, which is a ghost nobody could explain later. A drift
  // drops the burst when its next frame falls due (ADR 0075); until then, which is every tick this
  // test makes, the burst is still the armed cell's and guidance names it.
  //
  // This one needs the real tessellation. The null planner makes a one-cell plan, where "the cell
  // being fired at" and "the nearest cell" are the same answer and the assertion cannot fail —
  // which it did not, until a deliberate sabotage of the line under test failed to turn it red.
  RingsCoveragePlannerEngine rings;
  AimablePoseEngine aiming;
  CaptureSessionManager real(rings, aiming, quality, preview, *camera, *sensor, *store, *projects,
                             clock);
  CapturePlanSpec spec = Spec();
  spec.horizontalFovDeg = 66.0;
  spec.verticalFovDeg = 50.0;
  ASSERT_TRUE(real.Begin(kProject, spec).ok());
  const std::vector<CoverageNode> nodes = real.GetPlan().value.nodes;
  ASSERT_GT(nodes.size(), 8u);

  // Armed at the cell the camera is on, because that is now the only cell it may be armed at, and
  // then the phone drifts. Drift after arming is the case this test was always about — arming
  // somewhere else was a way of staging it that the aim rule has since made impossible, and a
  // worse one, since no user can arm a cell they are not pointing at.
  auto aimed = real.OnMotion({});
  ASSERT_TRUE(aimed.ok()) << aimed.status.detail;
  const NodeId armedAt = aimed.value.targetNode;
  const auto& home = *std::find_if(nodes.begin(), nodes.end(), [&](const CoverageNode& n) {
    return n.id.value == armedAt.value;
  });

  const auto& drifted = *std::find_if(nodes.begin(), nodes.end(), [&](const CoverageNode& n) {
    return n.id.value != armedAt.value;
  });

  // The drift is staged before the burst as well as during it, and asserted, because that is the
  // only thing separating this test from one that cannot fail: `LookAt` alone changes nothing the
  // manager can see, so a version that aimed without ticking left the camera where it started and
  // "the armed cell" and "the nearest cell" were the same answer again — the exact degeneracy the
  // comment above records having already been fixed once. If this first assertion stops holding,
  // the one at the end is measuring nothing.
  TurnTo(real, aiming, drifted.targetOrientation);
  auto retargeted = real.OnMotion({});
  ASSERT_TRUE(retargeted.ok()) << retargeted.status.detail;
  ASSERT_EQ(retargeted.value.targetNode.value, drifted.id.value)
      << "guidance does not follow the camera, so this test cannot see a drift";
  TurnTo(real, aiming, home.targetOrientation);

  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(real.ArmBurst(armedAt, burst).ok());

  TurnTo(real, aiming, drifted.targetOrientation);
  auto firing = real.OnMotion({});
  ASSERT_TRUE(firing.ok()) << firing.status.detail;
  EXPECT_EQ(firing.value.targetNode.value, armedAt.value);
  EXPECT_EQ(firing.value.action, GuidanceAction::Firing);
}

TEST_F(CaptureSession, ACameraThatStopsProducingFramesAbandonsTheBurstRatherThanHoldingTheLock) {
  // Preview is running by the time a burst is armed, so a peek that fails has failed for real.
  // Retrying it every tick forever would hold the exposure locked while doing it.
  Begin();
  BurstSpec burst;
  burst.frameCount = 4;
  burst.lockExposure = true;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // past the settle, so the tick below takes a frame
  ASSERT_TRUE(manager->OnMotion({}).ok());
  ASSERT_EQ(camera->FramesTaken(), 1);

  ASSERT_TRUE(camera->StopPreview().ok());
  clock.AdvanceMs(burst.intervalMs);
  EXPECT_EQ(manager->OnMotion({}).status.code, StatusCode::FailedPrecondition);

  EXPECT_FALSE(camera->ExposureLocked());
  EXPECT_TRUE(manager->Candidates(node).value.empty()) << "the half-burst was rolled back";
  // And the session is usable again rather than stuck firing.
  ASSERT_TRUE(camera->StartPreview().ok());
  EXPECT_TRUE(manager->ArmBurst(node, burst).ok());
}

}  // namespace
}  // namespace sphanorama
