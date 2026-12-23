#include "managers/capture_session_manager/capture_rig.h"

#include <cmath>
#include <limits>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, TakesNoMoreThanOneFramePerInterval) {
  // intervalMs is a floor rather than a cadence (ADR 0018), and a burst that ignored it would
  // take every frame on consecutive ticks — five frames 16ms apart, which is one motion-blurred
  // frame photographed five times rather than five chances at a sharp one.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 80;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // the burst's first frame waits for the camera (ADR 0032)

  // Counted at the camera rather than in the cell: an in-flight burst is deliberately invisible
  // through Candidates until it ranks, and what this test is about is how often the port is read.
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 1);
  // Four more ticks inside the same interval. The capture loop runs at animation rate, so this
  // is what actually happens between one burst frame and the next.
  for (int i = 0; i < 4; ++i) {
    clock.AdvanceMs(10);
    ASSERT_TRUE(manager->OnMotion().ok());
  }
  EXPECT_EQ(camera->FramesTaken(), 1) << "the interval was not honoured";

  clock.AdvanceMs(burst.intervalMs);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 2);
}

TEST_F(CaptureSession, FramesStayAnIntervalApartAfterALateTick) {
  // A phone that stalls for a quarter of a second owes three frames by then. Paid back at once
  // they are one exposure three times over.
  Begin();
  BurstSpec burst;
  burst.frameCount = 5;
  burst.intervalMs = 80;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());
  clock.AdvanceMs(burst.settleMs);
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 1);

  clock.AdvanceMs(burst.intervalMs * 3);
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 2);

  for (int ms = 16; ms < burst.intervalMs; ms += 16) {
    clock.AdvanceMs(16);
    ASSERT_TRUE(manager->OnMotion().ok());
    EXPECT_EQ(camera->FramesTaken(), 2) << ms << " ms after the late one";
  }
  clock.AdvanceMs(16);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 3);
}

TEST_F(CaptureSession, TakesNoFrameUntilTheCameraHasHadTimeToSettle) {
  // Arming applies the locks, and applying one is a thing the camera has to converge to: a focus
  // lock makes some of them re-focus. PeekPreviewFrame borrows the *latest* preview frame, so a
  // frame taken on the very next tick is either mid-refocus or older than the constraints.
  //
  // Measured on a Pixel that holds a focus lock: a five-frame burst scored 5.9, 1145, 720, 583,
  // 586 in capture order. The first frame, taken 16 ms after arming, was ~100x less sharp than
  // any of its siblings, and a fifth of every burst on that device was going in the bin.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 80;
  burst.settleMs = 150;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());

  // Nine ticks at animation rate — 144 ms, still inside the settle. This is exactly what the
  // capture loop does while the camera converges, and it is what used to take the bad frame.
  for (int tick = 0; tick < 9; ++tick) {
    ASSERT_TRUE(manager->OnMotion().ok());
    clock.AdvanceMs(16);
  }
  EXPECT_EQ(camera->FramesTaken(), 0) << "a frame was taken before the camera had settled";

  clock.AdvanceMs(16);   // 160 ms since arming
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 1) << "and none was taken once it had";
}

TEST_F(CaptureSession, TheSettleDelaysTheFirstFrameAndNotTheOnesAfterIt) {
  // Two different quantities: the settle is how long this camera takes to converge on the locks,
  // the interval is how far apart two frames have to be to be worth comparing. A burst that
  // paced every frame at the settle would take three times as long for the same evidence, and a
  // hold-still that long is one nobody manages.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 40;   // above the fake camera's 33.3 ms period, so the spec is in charge
  burst.settleMs = 200;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  clock.AdvanceMs(burst.settleMs);
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 1);

  // One interval later, not one settle later.
  clock.AdvanceMs(burst.intervalMs);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 2) << "the rest of the burst was paced by the settle";
}

TEST_F(CaptureSession, ASettleOfZeroStillWaitsOutOneOfTheCamerasOwnFrames) {
  // Zero says this camera needs no convergence time, and its own frame period is still a floor
  // under that — the same floor as the interval's, one step earlier and for a related reason.
  // PeekPreviewFrame borrows the latest preview frame, and inside one frame period the latest
  // frame is one the camera produced before the locks landed: the first frame of the burst would
  // be the last frame of the viewfinder before it.
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  burst.settleMs = 0;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // The fake reports 30 fps, so two ticks of a 60 Hz loop are still inside one of its frames.
  ASSERT_TRUE(manager->OnMotion().ok());
  clock.AdvanceMs(16);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 0) << "a frame the locks could not have reached yet";

  clock.AdvanceMs(20);   // 36 ms, past the camera's 33.3 ms frame period
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 1);
}

TEST_F(CaptureSession, RefusesANegativeSettle) {
  // The same arithmetic and the same reason as the negative interval below: a negative settle
  // makes the first frame overdue the moment the burst is armed, so rather than failing it would
  // quietly reinstate the behaviour the settle exists to remove.
  Begin();
  BurstSpec burst;
  burst.settleMs = -1;
  EXPECT_EQ(manager->ArmBurst(FirstNode(), burst).code, StatusCode::InvalidArgument);
  // Refused before the locks are taken. A burst that never starts must not leave the camera
  // pinned to the exposure of a cell nobody is capturing.
  EXPECT_FALSE(camera->ExposureLocked());
}

TEST_F(CaptureSession, RefusesANegativeInterval) {
  // The arithmetic that paces a burst makes a negative interval always overdue, so instead of
  // failing it would quietly capture on every tick at whatever rate the client runs at. Refused
  // before the locks are taken, so a rejected spec leaves the camera as it found it.
  Begin();
  BurstSpec burst;
  burst.intervalMs = -1;
  EXPECT_EQ(manager->ArmBurst(FirstNode(), burst).code, StatusCode::InvalidArgument);
  EXPECT_FALSE(camera->ExposureLocked());
}

TEST_F(CaptureSession, ABurstTakesNoFramesFasterThanTheCameraCanMakeThem) {
  // PeekPreviewFrame borrows the *latest* frame, so ticking faster than the camera produces them
  // does not capture faster — it captures the same frame twice. The fake reports 30 fps, so a
  // zero-interval burst in a 60 Hz loop would fill with duplicates and selection would rank one
  // exposure against copies of itself: worse than a slow burst, because it looks like a fast one.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 0;  // "as fast as you can", which is the camera's business to answer
  burst.settleMs = 0;    // and no convergence time either: what is under test is the interval
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // Past the settle, which the camera's rate floors for a different reason (ADR 0032) — from
  // here on every wait is the interval's.
  clock.AdvanceMs(34);
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 1);
  // Four ticks inside the camera's 33.3 ms period, at about the rate the capture loop runs.
  for (int i = 0; i < 4; ++i) {
    clock.AdvanceMs(8);
    ASSERT_TRUE(manager->OnMotion().ok());
  }
  EXPECT_EQ(camera->FramesTaken(), 1) << "the camera's own rate was ignored";

  clock.AdvanceMs(8);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 2);
}

TEST_F(CaptureSession, ACameraClaimingAnAbsurdlySlowRateDoesNotProduceAnUnrepresentablePeriod) {
  // `maxBurstFps` is a double arriving through a resource-access contract, and the manager turns
  // it into a nanosecond period by reciprocal. Nothing bounds the reciprocal: at 1e-10 fps the
  // period is 1e19 ns, which does not fit in an `int64_t`, and converting a floating value outside
  // a type's range is undefined rather than merely wrong. Measured under UBSan: "1e+19 is outside
  // the range of representable values of type 'long int'".
  //
  // Not reachable from the shipped browser adapter, which never sets the field — which is an
  // argument for the guard rather than against it. A camera port is a contract with more than one
  // implementation, and the number is the platform's rather than ours.
  //
  // The chosen answer is a cap rather than a refusal: a camera claiming less than one frame an
  // hour cannot be burst from at all, and there is no useful difference between waiting an hour
  // and waiting three hundred years. The cap keeps the value representable and lets the ordinary
  // "the camera's rate is the floor" arithmetic run on it.
  //
  // NaN is in the list for the other half of `!(max_burst_fps_ > 0.0)`, which the naive `<= 0.0`
  // spelling gets wrong in the direction that is harder to notice: a NaN rate would become a
  // one-hour floor rather than no floor at all, so a camera that answered nonsense would stall
  // every burst instead of falling back to the tick rate. Untested until a reviewer swapped the
  // spelling and the whole suite stayed green.
  for (const double fps : {1e-10, 1e-300, std::numeric_limits<double>::denorm_min(),
                           std::numeric_limits<double>::quiet_NaN()}) {
    CameraCapabilities absurd = camera->Configured();
    absurd.maxBurstFps = fps;
    camera->SetCapabilities(absurd);
    Begin();

    BurstSpec burst;
    burst.frameCount = 2;
    burst.intervalMs = 0;
    burst.settleMs = 0;
    const int before = camera->FramesTaken();
    ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok()) << "fps " << fps;

    // A minute, which is inside the cap. No frame yet: the camera says it cannot produce one for
    // an hour, and that floor is the whole point of the arithmetic.
    //
    // This is what makes the undefined conversion *observable* without a sanitizer. Out-of-range
    // `static_cast<int64_t>` of 1e19 yields `INT64_MIN` on the usual hardware — a hugely negative
    // period, which loses `byCamera > interval` and silently removes the floor. So the symptom is
    // not a crash or a wrong number in a log: it is a burst that fires immediately off a camera
    // that just said it cannot.
    clock.AdvanceMs(60'000);
    ASSERT_TRUE(manager->OnMotion().ok());
    if (std::isnan(fps)) {
      // "Will not say", not "one frame an hour". A rate that is not a number is not a slow camera.
      EXPECT_GT(camera->FramesTaken(), before)
          << "a NaN rate was treated as a real one, so a camera answering nonsense stalls every "
             "burst instead of leaving the tick rate in charge";
    } else {
      EXPECT_EQ(camera->FramesTaken(), before)
          << "a camera claiming " << fps << " fps produced a frame a minute after arming, so its "
             "frame period was not a representable number";
    }

    // Past the cap, so the burst does eventually run rather than hanging forever.
    clock.AdvanceMs(3'600'000);
    ASSERT_TRUE(manager->OnMotion().ok());
    EXPECT_GT(camera->FramesTaken(), before)
        << "a camera claiming " << fps << " fps stalled the burst past the cap as well";
    ASSERT_TRUE(manager->End().ok());
  }
}

TEST_F(CaptureSession, ArmingReReadsTheCamerasRateRatherThanTrustingWhatOpenSaid) {
  // ADR 0045. `maxBurstFps` floors a burst's interval and settle, and the app changes the very
  // thing it depends on: `SetLocks` pins the exposure (ADR 0022), and a camera whose exposure has
  // just been pinned long is exactly the one that drops from 30 fps to 15. Read once at `Begin`,
  // the floor is stale in the direction that reintroduces the defect it exists to prevent —
  // duplicates of one exposure ranked against copies of itself — and only during a burst, which
  // is the only time it matters.
  //
  // The camera here changes its answer *between* `Begin` and `ArmBurst`, which is what a lock
  // write does in life. A manager holding the opening snapshot paces the burst at 30 fps; one
  // that re-asks paces it at 2.
  Begin();

  CameraCapabilities slowed = camera->Configured();
  slowed.maxBurstFps = 2.0;             // 500 ms a frame
  camera->SetCapabilities(slowed);

  BurstSpec burst;
  burst.frameCount = 2;
  burst.intervalMs = 0;                 // ask for no floor of our own, so the camera's is the only one
  burst.settleMs = 0;
  const int before = camera->FramesTaken();
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // A tick 100 ms in. At the rate the camera reports *now* there is no frame yet; at the rate it
  // reported when the session opened there would be three.
  clock.AdvanceMs(100);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), before)
      << "the burst was paced by the rate the camera reported at Begin, not the one it reports now";

  // And past the rate it actually reports, a frame arrives — so this is a floor being honoured
  // rather than a burst that stopped working.
  clock.AdvanceMs(500);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_GT(camera->FramesTaken(), before);
}

TEST_F(CaptureSession, ARefreshThatSaysNothingDoesNotTakeAwayARateTheSessionHad) {
  // Zero is the contract's word for "the platform will not say" — the same fact a refused
  // `Capabilities()` reports, spelled as an answer instead of a status. So the two have to be
  // treated alike, and they were not: a refusal kept the rate the session was given and an `Ok`
  // carrying zero discarded it, leaving the burst with no floor at all.
  //
  // The browser port is the most likely producer of the second, not the first: `ReadCapabilities`
  // maps a missing or non-finite `frameRate` to `0.0` and answers `Ok`.
  Begin();

  CameraCapabilities silent = camera->Configured();
  silent.maxBurstFps = 0.0;
  camera->SetCapabilities(silent);

  BurstSpec burst;
  burst.frameCount = 2;
  burst.intervalMs = 0;
  burst.settleMs = 0;
  const int before = camera->FramesTaken();
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // The fixture's camera reported 30 fps at `Begin`, so the floor is 33 ms. A tick 10 ms in must
  // not produce a frame — and would, if the refresh had thrown the rate away.
  clock.AdvanceMs(10);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), before)
      << "a refresh that said \"I cannot say\" took away the floor the session already had";
}

TEST_F(CaptureSession, ACameraThatCannotSayWhatItIsDoingStillArms) {
  // The refusal case, and the direction it has to fail in. If `Capabilities()` answers with a
  // status, the burst goes ahead on what the session already had: declining to capture because a
  // number could not be refreshed trades a real capture for an accurate figure, which is
  // backwards (ADR 0045).
  Begin();
  camera->FailCapabilities(true);

  // The arrangement, asserted rather than assumed. This used to reach for `FailOpen`, which after
  // a successful `Begin` did not make `Capabilities()` refuse at all — so the test was asserting
  // that arming works, which it does, for reasons having nothing to do with its name. A reviewer
  // removed the refusal outright and 535 tests stayed green.
  ASSERT_FALSE(camera->Capabilities().ok())
      << "the fixture is not producing the refusal this test is about";

  BurstSpec burst;
  burst.frameCount = 2;
  EXPECT_TRUE(manager->ArmBurst(FirstNode(), burst).ok())
      << "a camera that would not report its capabilities refused the burst as well";
}

TEST_F(CaptureSession, TheRateIsReadAfterTheLocksLandRatherThanBefore) {
  // ADR 0045 argues the ordering and nothing held it: the re-ask sits below `SetLocks` because a
  // lock write is what most often changes the answer, and moving it above left every test green —
  // because nothing in the suite could make a lock write change anything.
  //
  // Now it can. The camera drops to 2 fps when its exposure is pinned, which is what a real one
  // does in dim light, so a refresh taken before the write reads 30 and one taken after reads 2.
  Begin();
  camera->SlowToOnLock(2.0);

  BurstSpec burst;
  burst.frameCount = 2;
  burst.intervalMs = 0;
  burst.settleMs = 0;
  burst.lockExposure = true;
  const int before = camera->FramesTaken();
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // 100 ms in. At the post-lock 2 fps there is no frame yet; at the pre-lock 30 fps there is one.
  //
  // One, not the three a reviewer found this comment claiming: `AdvanceBurst` takes at most one
  // frame per tick and this makes one tick, and `frameCount = 2` caps the burst anyway. The
  // 100 ms is still chosen rather than arbitrary — 2 fps floors the settle at 500 ms, so this tick
  // is inside it, and 100 ms is comfortably past the stale 33.33 ms, which is what makes the
  // assertion below a discriminator rather than a coincidence.
  clock.AdvanceMs(100);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), before)
      << "the burst was paced by the rate the camera had before its exposure was pinned";
}

TEST_F(CaptureSession, ARateDroppedByALockComesBackWhenTheLockDoes) {
  // The fake's own honesty, and it is worth a test because the manager reads this port for a
  // number it paces bursts by. The drop was one-way: `SlowToOnLock` pinned the rate on a lock
  // write and nothing put it back — not the unlock, not `Close()` — so a camera reopened after a
  // locked burst reported the slow rate with no lock held, and every arm after the first in a
  // session would have been paced by a camera state that had ended.
  //
  // A real camera does exactly this and back again: an exposure held long costs frame rate, and
  // releasing it returns the rate. A fake that models only the first half makes the second
  // untestable.
  FakeCameraAccess camera(store);
  camera.SlowToOnLock(2.0);
  ASSERT_TRUE(camera.Open(CameraOpenSpec{}).ok());
  ASSERT_DOUBLE_EQ(camera.Capabilities().value.maxBurstFps, 30.0);

  ASSERT_TRUE(camera.SetLocks(true, true, true).ok());
  EXPECT_DOUBLE_EQ(camera.Capabilities().value.maxBurstFps, 2.0)
      << "a pinned exposure did not cost the camera anything";

  ASSERT_TRUE(camera.SetLocks(false, false, false).ok());
  EXPECT_DOUBLE_EQ(camera.Capabilities().value.maxBurstFps, 30.0)
      << "the camera kept the slow rate after it stopped holding the exposure";

  // A refused unlock has not unlocked, so the cost of the lock is still being paid. This was the
  // half a stored rate got wrong: the write that applied the drop sat above `SetLocks`' own
  // refusal path, so a refused unlock reported a free-running camera that was still holding the
  // exposure. Deriving the rate from `exposure_locked_` makes the two agree by construction.
  ASSERT_TRUE(camera.SetLocks(true, true, true).ok());
  camera.FailUnlock(true);
  EXPECT_FALSE(camera.SetLocks(false, false, false).ok());
  EXPECT_TRUE(camera.ExposureLocked()) << "a refused unlock half-unlocked";
  EXPECT_DOUBLE_EQ(camera.Capabilities().value.maxBurstFps, 2.0)
      << "a camera still holding its exposure reported the rate it runs at without one";
}

TEST_F(CaptureSession, ARefreshThatSaysNothingKeepsEveryNumberTheSessionHad) {
  // Zero is the contract's word for "the platform will not say", so an `Ok` carrying zeros reports
  // the same fact a refusal does and has to leave the session in the same state. That was true of
  // `maxBurstFps` and of nothing else: the rule was stated generally in the comment beside it and
  // applied to one field, so a silent refresh replaced a real resolution and a real field of view
  // with zeros — which `CameraInUse()` then publishes as what the camera reports, and which
  // `deriveFieldOfView(0, 0)` on the way back in would size a tessellation from.
  //
  // The geometry and its angles move together, which is the half a reviewer found after the first
  // fix: the browser derives the field of view *from* width and height, so a refresh that says
  // nothing about the frame still carries a full pair — the 4:3 landscape fallback — and keeping
  // the four fields independently pairs a real portrait resolution with a landscape lens. A struct
  // describing no camera that ever existed, which is worse than either half being stale.
  //
  // The booleans are not in this, and not because they cannot be silent: through the browser they
  // can, and `describe()` renders an absent capability and a refused one alike. It is that
  // `CameraCapabilities` has nowhere to put the difference — the same asymmetry the roadmap
  // records for the white-balance lock.
  BurstSpec burst;
  burst.frameCount = 2;

  Begin();
  auto atBegin = manager->CameraInUse();
  ASSERT_TRUE(atBegin.ok()) << atBegin.status.detail;
  ASSERT_GT(atBegin.value.maxWidth, 0) << "nothing to lose, so this test is about nothing";
  ASSERT_GT(atBegin.value.horizontalFovDeg, 0.0);

  // Everything zero: a camera that has stopped saying anything measurable, while still answering.
  camera->SetCapabilities(CameraCapabilities{});
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  auto after = manager->CameraInUse();
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value.maxWidth, atBegin.value.maxWidth) << "maxWidth";
  EXPECT_EQ(after.value.maxHeight, atBegin.value.maxHeight) << "maxHeight";
  EXPECT_DOUBLE_EQ(after.value.maxBurstFps, atBegin.value.maxBurstFps) << "maxBurstFps";
  EXPECT_DOUBLE_EQ(after.value.horizontalFovDeg, atBegin.value.horizontalFovDeg) << "horizontal";
  EXPECT_DOUBLE_EQ(after.value.verticalFovDeg, atBegin.value.verticalFovDeg) << "vertical";
}

TEST_F(CaptureSession, AFieldOfViewIsKeptWithTheFrameItWasDerivedFrom) {
  // The browser never reports a field of view; the host derives it from the frame's own shape
  // against an assumed lens, and answers the 4:3 landscape fallback when there is no frame to
  // derive from. So a camera that has gone quiet about its resolution is *not* quiet about its
  // angles, and a guard that kept the five measured fields one at a time paired a real resolution
  // with the fallback lens.
  //
  // Modelled here the way the host produces it: geometry gone, angles still arriving.
  BurstSpec burst;
  burst.frameCount = 2;

  Begin();
  auto atBegin = manager->CameraInUse();
  ASSERT_TRUE(atBegin.ok());
  ASSERT_GT(atBegin.value.maxWidth, 0);

  CameraCapabilities quiet;
  quiet.maxBurstFps = 30.0;
  quiet.horizontalFovDeg = 66.0;      // what `deriveFieldOfView(0, 0)` answers
  quiet.verticalFovDeg = 51.9;
  camera->SetCapabilities(quiet);
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  auto after = manager->CameraInUse();
  ASSERT_TRUE(after.ok());
  ASSERT_EQ(after.value.maxWidth, atBegin.value.maxWidth);
  EXPECT_DOUBLE_EQ(after.value.horizontalFovDeg, atBegin.value.horizontalFovDeg)
      << "the frame the session has and the angles it reports came from different cameras";
  EXPECT_DOUBLE_EQ(after.value.verticalFovDeg, atBegin.value.verticalFovDeg);
}

TEST_F(CaptureSession, AFrameIsKeptWithTheAnglesItCouldNotBeDerivedInto) {
  // The mirror of the test above, and the half the guard did not have. That one covers "geometry
  // gone, angles arriving"; this one is "geometry arriving, angles gone" — and until now it walked
  // straight past, because the keep tested `maxWidth <= 0 || maxHeight <= 0` and nothing else.
  //
  // It is reachable through the port this branch added the guard to. `ReadCapabilities` zeroes the
  // angle pair when either angle is not finite and positive, deliberately and as one pair — so a
  // host that reports a resolution and a broken derivation produces exactly this struct. The
  // session then keeps a real 1920x1080 beside a 0-degree lens, which is the same "camera that
  // never existed" the sibling test names, arriving from the other side.
  //
  // `types.h` states the rule the two tests share: a silence about the frame is a silence about
  // its angles, and they move together or not at all. Together means both ways round.
  BurstSpec burst;
  burst.frameCount = 2;

  Begin();
  auto atBegin = manager->CameraInUse();
  ASSERT_TRUE(atBegin.ok());
  ASSERT_GT(atBegin.value.horizontalFovDeg, 0.0) << "nothing to lose, so this test is about nothing";

  CameraCapabilities derived;
  derived.maxWidth = 1920;            // a real frame, and a bigger one than the session had
  derived.maxHeight = 1080;
  derived.maxBurstFps = 30.0;
  derived.horizontalFovDeg = 0.0;     // the pair the port zeroes when it cannot derive one
  derived.verticalFovDeg = 0.0;
  camera->SetCapabilities(derived);
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  auto after = manager->CameraInUse();
  ASSERT_TRUE(after.ok());
  EXPECT_DOUBLE_EQ(after.value.horizontalFovDeg, atBegin.value.horizontalFovDeg)
      << "a lens of zero degrees was published as what the camera reports";
  EXPECT_DOUBLE_EQ(after.value.verticalFovDeg, atBegin.value.verticalFovDeg);
  // And the frame comes back with them, because taking the new geometry beside the old angles is
  // the pairing this rule exists to prevent.
  EXPECT_EQ(after.value.maxWidth, atBegin.value.maxWidth)
      << "a frame was kept that its angles were not derived from";
  EXPECT_EQ(after.value.maxHeight, atBegin.value.maxHeight);
}

TEST_F(CaptureSession, TheCameraInUseIsTheOneTheBurstIsPacedBy) {
  // `CameraInUse()` had no native test of any kind: deleting its session guard and returning a
  // default-constructed struct was invisible to the whole suite. Two claims in its header, both
  // asserted here — that it refuses without a session, and that it reports the *refreshed* copy
  // rather than the one `Open` gave.
  BurstSpec burst;
  burst.frameCount = 2;
  burst.lockExposure = true;

  EXPECT_EQ(manager->CameraInUse().status.code, StatusCode::FailedPrecondition)
      << "a camera was described with no session open to describe one for";

  Begin();
  auto atBegin = manager->CameraInUse();
  ASSERT_TRUE(atBegin.ok()) << atBegin.status.detail;
  EXPECT_DOUBLE_EQ(atBegin.value.maxBurstFps, camera->Capabilities().value.maxBurstFps);

  camera->SlowToOnLock(2.0);
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  auto afterArm = manager->CameraInUse();
  ASSERT_TRUE(afterArm.ok());
  EXPECT_DOUBLE_EQ(afterArm.value.maxBurstFps, 2.0)
      << "the reported camera is the one Open described, not the one the burst is paced by";

  ASSERT_TRUE(manager->End().ok());
  EXPECT_EQ(manager->CameraInUse().status.code, StatusCode::FailedPrecondition)
      << "the camera outlived the session it belonged to";
}

TEST_F(CaptureSession, ACameraThatWillNotSayItsRateLeavesTheSpecInCharge) {
  // maxBurstFps is 0 when the platform will not report one, and 0 has to mean "no floor here"
  // rather than a guess. A default invented in the manager would slow every burst on the browsers
  // that decline to answer, which is most of them.
  CameraCapabilities silent = camera->Configured();
  silent.maxBurstFps = 0;
  camera->SetCapabilities(silent);
  Begin();

  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 0;
  burst.settleMs = 0;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // Two ticks with the clock standing still. The tick rate is the only floor left — for the
  // settle before the first frame as much as for the interval after it.
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 2);
}

}  // namespace
}  // namespace sphanorama
