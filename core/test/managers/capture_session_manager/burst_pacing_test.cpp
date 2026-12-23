#include "managers/capture_session_manager/capture_rig.h"

#include <cmath>
#include <limits>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, TakesNoMoreThanOneFramePerInterval) {
  // `intervalMs` is a floor and not a cadence (ADR 0018). Frames taken on consecutive ticks are 16
  // ms apart, which is one blurred frame five times.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 80;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // the first frame waits for the camera (ADR 0032)

  // Counted at the camera, because a burst in flight does not show in `Candidates`.
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 1);
  // The capture loop runs at animation rate.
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
  // A phone that stalls for a quarter of a second owes three frames. Taken at once they are one
  // exposure three times.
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
  // Arming applies the locks, and the camera has to converge on them: a focus lock makes some
  // re-focus. On a Pixel, a frame taken 16 ms after arming is a hundred times less sharp than the
  // rest of its burst (ADR 0032).
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 80;
  burst.settleMs = 150;
  const NodeId node = FirstNode();
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());

  // Nine ticks at animation rate, 144 ms, still inside the settle.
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
  // The settle is how long the camera takes to converge, and the interval how far apart two frames
  // must be to be worth comparing. Paced by the settle throughout, a burst would take longer than
  // anyone holds still.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 40;   // above the fake camera's 33.3 ms period, so the spec is in charge
  burst.settleMs = 200;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  clock.AdvanceMs(burst.settleMs);
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_EQ(camera->FramesTaken(), 1);

  clock.AdvanceMs(burst.intervalMs);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 2) << "the rest of the burst was paced by the settle";
}

TEST_F(CaptureSession, ASettleOfZeroStillWaitsOutOneOfTheCamerasOwnFrames) {
  // `PeekPreviewFrame` borrows the latest preview frame, and within one frame period that is one
  // the camera made before the locks landed. So the camera's frame period is a floor under the
  // settle.
  Begin();
  BurstSpec burst;
  burst.frameCount = 2;
  burst.settleMs = 0;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // The fake reports 30 fps, so two ticks of a 60 Hz loop are inside one of its frames.
  ASSERT_TRUE(manager->OnMotion().ok());
  clock.AdvanceMs(16);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 0) << "a frame the locks could not have reached yet";

  clock.AdvanceMs(20);   // 36 ms, past the camera's 33.3 ms frame period
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 1);
}

TEST_F(CaptureSession, RefusesANegativeSettle) {
  // It would make the first frame overdue the moment the burst is armed.
  Begin();
  BurstSpec burst;
  burst.settleMs = -1;
  EXPECT_EQ(manager->ArmBurst(FirstNode(), burst).code, StatusCode::InvalidArgument);
  // Refused before the locks are taken, or the camera would stay pinned to the exposure of a cell
  // nobody is capturing.
  EXPECT_FALSE(camera->ExposureLocked());
}

TEST_F(CaptureSession, RefusesANegativeInterval) {
  // It would make every frame overdue, and the burst would capture on every tick. Refused before
  // the locks are taken.
  Begin();
  BurstSpec burst;
  burst.intervalMs = -1;
  EXPECT_EQ(manager->ArmBurst(FirstNode(), burst).code, StatusCode::InvalidArgument);
  EXPECT_FALSE(camera->ExposureLocked());
}

TEST_F(CaptureSession, ABurstTakesNoFramesFasterThanTheCameraCanMakeThem) {
  // `PeekPreviewFrame` borrows the latest frame, so ticking faster than the camera makes them takes
  // the same frame twice, and selection would rank an exposure against copies of itself.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 0;  // "as fast as you can", which the camera decides
  burst.settleMs = 0;    // no settle either, since the interval is under test
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // Past the settle, which has the camera's rate as its floor too (ADR 0032).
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
  // `maxBurstFps` is the platform's number, and the manager takes its reciprocal for a period in
  // nanoseconds. At 1e-10 fps that is 1e19, which does not fit in an `int64_t`, and converting it
  // is undefined.
  //
  // The period is capped at an hour: a camera slower than that cannot be burst from at all. A NaN
  // rate is no rate, so it sets no floor. A guard spelled `<= 0.0` would let it through.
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

    // A minute, which is inside the cap. The conversion usually yields `INT64_MIN`, a negative
    // period that sets no floor, so without the cap the burst fires at once.
    clock.AdvanceMs(60'000);
    ASSERT_TRUE(manager->OnMotion().ok());
    if (std::isnan(fps)) {
      // A rate that is not a number is not a slow camera.
      EXPECT_GT(camera->FramesTaken(), before)
          << "a NaN rate was treated as a real one, so a camera answering nonsense stalls every "
             "burst instead of leaving the tick rate in charge";
    } else {
      EXPECT_EQ(camera->FramesTaken(), before)
          << "a camera claiming " << fps << " fps produced a frame a minute after arming, so its "
             "frame period was not a representable number";
    }

    // Past the cap, so the burst does run in the end.
    clock.AdvanceMs(3'600'000);
    ASSERT_TRUE(manager->OnMotion().ok());
    EXPECT_GT(camera->FramesTaken(), before)
        << "a camera claiming " << fps << " fps stalled the burst past the cap as well";
    ASSERT_TRUE(manager->End().ok());
  }
}

TEST_F(CaptureSession, ArmingReReadsTheCamerasRateRatherThanTrustingWhatOpenSaid) {
  // Locking the exposure (ADR 0022) can drop a camera from 30 fps to 15, so the rate read at
  // `Begin` may be too high by the time a burst is armed, and the burst would take one exposure
  // twice (ADR 0045). Here the camera changes its answer between the two.
  Begin();

  CameraCapabilities slowed = camera->Configured();
  slowed.maxBurstFps = 2.0;             // 500 ms a frame
  camera->SetCapabilities(slowed);

  BurstSpec burst;
  burst.frameCount = 2;
  burst.intervalMs = 0;                 // no floor of its own, so the camera's is the only one
  burst.settleMs = 0;
  const int before = camera->FramesTaken();
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // At the rate reported at `Begin` the first frame would be due by now.
  clock.AdvanceMs(100);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), before)
      << "the burst was paced by the rate the camera reported at Begin, not the one it reports now";

  // Past the rate it reports now, a frame arrives.
  clock.AdvanceMs(500);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_GT(camera->FramesTaken(), before);
}

TEST_F(CaptureSession, ARefreshThatSaysNothingDoesNotTakeAwayARateTheSessionHad) {
  // Zero means that the platform will not say (`types.h`), which is what a refused `Capabilities()`
  // says too, so both keep the rate the session had. The browser port answers `Ok` with zero when
  // `frameRate` is missing.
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

  // The camera reported 30 fps at `Begin`, so the floor is 33 ms.
  clock.AdvanceMs(10);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), before)
      << "a refresh that said \"I cannot say\" took away the floor the session already had";
}

TEST_F(CaptureSession, ACameraThatCannotSayWhatItIsDoingStillArms) {
  // The burst goes ahead on what the session had. Declining to capture because a number could not
  // be refreshed would cost a photo (ADR 0045).
  Begin();
  camera->FailCapabilities(true);

  ASSERT_FALSE(camera->Capabilities().ok())
      << "the fixture is not producing the refusal this test is about";

  BurstSpec burst;
  burst.frameCount = 2;
  EXPECT_TRUE(manager->ArmBurst(FirstNode(), burst).ok())
      << "a camera that would not report its capabilities refused the burst as well";
}

TEST_F(CaptureSession, TheRateIsReadAfterTheLocksLandRatherThanBefore) {
  // A lock write is what most often changes the rate, so it is asked for after `SetLocks` (ADR
  // 0045). This camera drops to 2 fps when its exposure is pinned.
  Begin();
  camera->SlowToOnLock(2.0);

  BurstSpec burst;
  burst.frameCount = 2;
  burst.intervalMs = 0;
  burst.settleMs = 0;
  burst.lockExposure = true;
  const int before = camera->FramesTaken();
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // Inside the 500 ms that 2 fps allows, and past the 33 ms that 30 fps does.
  clock.AdvanceMs(100);
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), before)
      << "the burst was paced by the rate the camera had before its exposure was pinned";
}

TEST_F(CaptureSession, ARateDroppedByALockComesBackWhenTheLockDoes) {
  // About the fake: the manager reads this port for the number it paces bursts by. A real camera
  // gives the rate back when the lock goes, so one reopened after a locked burst must not report
  // the slow one.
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

  // A refused unlock has not unlocked, so the lock still costs.
  ASSERT_TRUE(camera.SetLocks(true, true, true).ok());
  camera.FailUnlock(true);
  EXPECT_FALSE(camera.SetLocks(false, false, false).ok());
  EXPECT_TRUE(camera.ExposureLocked()) << "a refused unlock half-unlocked";
  EXPECT_DOUBLE_EQ(camera.Capabilities().value.maxBurstFps, 2.0)
      << "a camera still holding its exposure reported the rate it runs at without one";
}

TEST_F(CaptureSession, ARefreshThatSaysNothingKeepsEveryNumberTheSessionHad) {
  // Zeros in an `Ok` say no more than a refusal does, so every number the session had stays. A zero
  // resolution would be published by `CameraInUse()`, and a field of view derived from it. The
  // booleans are not kept, because `CameraCapabilities` cannot say "unknown" for them.
  BurstSpec burst;
  burst.frameCount = 2;

  Begin();
  auto atBegin = manager->CameraInUse();
  ASSERT_TRUE(atBegin.ok()) << atBegin.status.detail;
  ASSERT_GT(atBegin.value.maxWidth, 0) << "nothing to lose, so this test is about nothing";
  ASSERT_GT(atBegin.value.horizontalFovDeg, 0.0);

  // A camera that still answers and says nothing measurable.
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
  // The page derives the field of view from the frame's shape, and answers a 4:3 landscape fallback
  // when it has none. So a camera that no longer reports its resolution still reports angles, and a
  // real resolution kept beside those would describe no camera that exists.
  BurstSpec burst;
  burst.frameCount = 2;

  Begin();
  auto atBegin = manager->CameraInUse();
  ASSERT_TRUE(atBegin.ok());
  ASSERT_GT(atBegin.value.maxWidth, 0);

  CameraCapabilities quiet;
  quiet.maxBurstFps = 30.0;
  quiet.horizontalFovDeg = 66.0;      // the page's answer without a frame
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
  // The other way round: the port zeroes both angles when either is not finite and positive, so a
  // resolution can arrive without them. The frame and its angles move together or not at all
  // (`types.h`).
  BurstSpec burst;
  burst.frameCount = 2;

  Begin();
  auto atBegin = manager->CameraInUse();
  ASSERT_TRUE(atBegin.ok());
  ASSERT_GT(atBegin.value.horizontalFovDeg, 0.0) << "nothing to lose, so this test is about nothing";

  CameraCapabilities derived;
  derived.maxWidth = 1920;            // a real frame, larger than the session had
  derived.maxHeight = 1080;
  derived.maxBurstFps = 30.0;
  derived.horizontalFovDeg = 0.0;     // as the port sends them when it cannot derive them
  derived.verticalFovDeg = 0.0;
  camera->SetCapabilities(derived);
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  auto after = manager->CameraInUse();
  ASSERT_TRUE(after.ok());
  EXPECT_DOUBLE_EQ(after.value.horizontalFovDeg, atBegin.value.horizontalFovDeg)
      << "a lens of zero degrees was published as what the camera reports";
  EXPECT_DOUBLE_EQ(after.value.verticalFovDeg, atBegin.value.verticalFovDeg);
  // The new geometry beside the old angles is the same mismatch.
  EXPECT_EQ(after.value.maxWidth, atBegin.value.maxWidth)
      << "a frame was kept that its angles were not derived from";
  EXPECT_EQ(after.value.maxHeight, atBegin.value.maxHeight);
}

TEST_F(CaptureSession, TheCameraInUseIsTheOneTheBurstIsPacedBy) {
  // It refuses without a session, and reports the refreshed copy and not the one `Open` gave.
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
  // `maxBurstFps` is 0 when the platform will not say, which means no floor here. A default would
  // slow every burst on those browsers.
  CameraCapabilities silent = camera->Configured();
  silent.maxBurstFps = 0;
  camera->SetCapabilities(silent);
  Begin();

  BurstSpec burst;
  burst.frameCount = 3;
  burst.intervalMs = 0;
  burst.settleMs = 0;
  ASSERT_TRUE(manager->ArmBurst(FirstNode(), burst).ok());

  // With the clock standing still, the tick rate is the only floor left, for the settle and for the
  // interval.
  ASSERT_TRUE(manager->OnMotion().ok());
  ASSERT_TRUE(manager->OnMotion().ok());
  EXPECT_EQ(camera->FramesTaken(), 2);
}

}  // namespace
}  // namespace sphanorama
