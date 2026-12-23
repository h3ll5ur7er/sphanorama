#include "managers/capture_session_manager/capture_rig.h"

#include <span>
#include <string>
#include <vector>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, BeginOnAProjectThatDoesNotExistIsRefused) {
  // End writes a session document through the project store, and the store creates storage on
  // demand — so a session begun against an arbitrary id leaves a project behind with no title,
  // which then shows up in the user's list as a blank row nobody made.
  FakeProjectStoreAccess empty;
  CaptureSessionManager orphan(planner, pose, quality, preview, *camera, *sensor, *store, empty,
                               clock);
  auto begun = orphan.Begin(ProjectId{404}, Spec());
  EXPECT_EQ(begun.status.code, StatusCode::NotFound);
  // Refused before the camera is touched: a permission prompt for a session that cannot start is
  // the worst possible order to do these in.
  EXPECT_FALSE(camera->IsOpen());
}

TEST_F(CaptureSession, ABeginWithNoMotionSensorIsRefusedWithoutTouchingTheCamera) {
  // ADR 0044. The device that ADR 0042 made a supported configuration is now refused, and this
  // is the test that used to assert the opposite — it was called
  // `APhoneWithNoMotionSensorCanStillArmEveryCell`, and everything it proved was true. What
  // changed is not the mechanism but what such a capture is worth: cells fill in coverage order
  // with whatever the user happened to be pointing at, and nothing anywhere verifies the two
  // agree. A folder of pictures with a plan's worth of guessed labels is worse than a sentence
  // saying what is missing.
  //
  // Before the camera, and that is half the point — but only the manager's half. `ICameraAccess`
  // is where a native or bench runtime opens a lens, so this pins the order the manager asks its
  // two ports in. It does not pin what a *browser* user experiences: there the page opens the
  // camera itself and this port only reports what it got, so the prompt happens several awaits
  // before `Begin` is reached. That ordering is the page's to keep and is asserted in the browser
  // suite, by counting `getUserMedia` calls (ADR 0044).
  //
  // `Opens()` rather than `IsOpen()`: a path that opened and then closed on its way out has
  // already done both.
  FakeMotionSensorAccess blind(MotionCapability::None);
  CaptureSessionManager manager(planner, pose, quality, preview, *camera, blind, *store,
                                *projects, clock);

  auto begun = manager.Begin(kProject, Spec());
  EXPECT_EQ(begun.status.code, StatusCode::SensorUnavailable);
  EXPECT_EQ(camera->Opens(), 0) << "the camera was asked for on behalf of a session that could "
                                   "not start";
}

// A sensor that cannot answer at all, which is not the same port state as one answering `None`.
// The browser adapter produces it when the capability probe itself throws.
class SpeechlessMotionSensorAccess final : public IMotionSensorAccess {
 public:
  Result<MotionCapability> Capabilities() override {
    return Err<MotionCapability>(StatusCode::Internal, "test", "cannot say");
  }
  Status Start(int32_t) override { return Status::Ok(); }
  Result<int32_t> Drain(std::span<ImuSample>) override { return Ok(0); }
  Status Stop() override { return Status::Ok(); }
};

TEST_F(CaptureSession, ASensorThatCannotSayWhatItHasIsNotGoodEnoughToBeginOn) {
  // Two different failures, one answer. `Begin` used to read a failed probe as `None` and carry
  // on into a vision-only session, which was defensible while `None` was a configuration it could
  // serve; now that `None` is a refusal, treating a probe failure as anything softer would let a
  // capture start on a device nobody established has a sensor at all.
  //
  // The detail is asserted, not just the code, and that is the whole test. A first draft checked
  // the code alone and could not fail: a failed `Result` carries a value-initialised value, which
  // for this enum is `None`, so deleting this branch entirely left the *next* one refusing with
  // the same code. Two different facts about the device — it says it has none, and it could not
  // say — reaching a log as one sentence is the failure this exists to stop.
  SpeechlessMotionSensorAccess speechless;
  CaptureSessionManager manager(planner, pose, quality, preview, *camera, speechless, *store,
                                *projects, clock);

  auto begun = manager.Begin(kProject, Spec());
  EXPECT_EQ(begun.status.code, StatusCode::SensorUnavailable);
  EXPECT_NE(begun.status.detail.find("could not say"), std::string::npos)
      << "a sensor that could not answer was reported as one answering 'none': "
      << begun.status.detail;
  EXPECT_NE(begun.status.detail.find("cannot say"), std::string::npos)
      << "the port's own reason was dropped: " << begun.status.detail;
  EXPECT_EQ(camera->Opens(), 0);
}

TEST_F(CaptureSession, ACameraThatRefusesToOpenIsWhatBeginReports) {
  // The order the two refusals come in, from the other side. `Begin` establishes the sensor first
  // (ADR 0044), and a manager that stopped there would swallow every camera failure behind a
  // sentence about motion — so this arranges a device that has motion and no usable camera, which
  // is what another app holding it looks like, and asserts the camera's own answer comes back.
  //
  // It exists because ADR 0044 took this branch's only other coverage away: the facade suite used
  // to reach it, since the native runtime wires a null camera *and* a null motion port, and the
  // sensor check now answers first there.
  camera->FailOpen(true);

  auto begun = manager->Begin(kProject, Spec());
  EXPECT_EQ(begun.status.code, StatusCode::CameraUnavailable);
  EXPECT_EQ(camera->Opens(), 1) << "the camera was never asked, so this proves nothing about it";
}

TEST_F(CaptureSession, OnMotionPullsFromTheSensorWhenTheClientHasNothingToPush) {
  // Two ways in exist because two kinds of client exist: one that already holds samples (the
  // browser drains them in JavaScript) and one that does not (the bench replays a log through
  // the port). A manager that only accepted pushed samples would make IMotionSensorAccess::Drain
  // dead code on every platform, which is how a port stops being substitutable for its contract.
  Begin();
  sensor->EnqueueSpin(4, 10'000'000, 0.5);

  auto guidance = manager->OnMotion({});
  ASSERT_TRUE(guidance.ok()) << guidance.status.detail;
  // The samples were consumed, not left for the next call to read again.
  ImuSample scratch[8];
  auto remaining = sensor->Drain(std::span<ImuSample>(scratch, 8));
  ASSERT_TRUE(remaining.ok());
  EXPECT_EQ(remaining.value, 0);
}

TEST_F(CaptureSession, PushedSamplesAreNotTakenTwice) {
  // A client that pushes must not also get the port drained underneath it, or every sample would
  // be integrated once from each path and the pose would advance at double rate.
  Begin();
  sensor->EnqueueSpin(4, 10'000'000, 0.5);

  ImuSample pushed;
  pushed.timestampNs = 1'000'000;
  pushed.hasOrientation = true;
  ASSERT_TRUE(manager->OnMotion(std::span<const ImuSample>(&pushed, 1)).ok());

  ImuSample scratch[8];
  auto remaining = sensor->Drain(std::span<ImuSample>(scratch, 8));
  ASSERT_TRUE(remaining.ok());
  EXPECT_EQ(remaining.value, 4);
}

TEST_F(CaptureSession, ASecondBeginWithoutAnEndIsRefused) {
  // Silently replacing the session dropped the candidate map on the floor: those frames stayed
  // pinned in the store with nothing left holding their handles, so a full sphere of bursts
  // leaked on a double-tap of the enable button. It also restarted the camera and sensor
  // underneath a session the caller still believed in.
  const SessionId first = Begin();
  auto again = manager->Begin(kProject, Spec());
  EXPECT_EQ(again.status.code, StatusCode::FailedPrecondition);

  // And the first session is untouched, not half-replaced.
  auto plan = manager->GetPlan();
  ASSERT_TRUE(plan.ok());
  EXPECT_FALSE(plan.value.nodes.empty());
  ASSERT_TRUE(manager->End().ok());
  EXPECT_GT(first.value, 0u);
}

TEST_F(CaptureSession, BeginningAgainAfterEndIsFine) {
  Begin();
  ASSERT_TRUE(manager->End().ok());
  EXPECT_TRUE(manager->Begin(kProject, Spec()).ok());
}

TEST_F(CaptureSession, CandidatesForACellOutsideThePlanIsRefused) {
  // ArmBurst and RequestRetake both answer NotFound here. Returning an empty success instead
  // makes a typo'd cell indistinguishable from a real one nobody has captured yet.
  Begin();
  EXPECT_EQ(manager->Candidates(NodeId{9999}).status.code, StatusCode::NotFound);
}

TEST_F(CaptureSession, BeginProducesASessionAndAPlan) {
  const SessionId session = Begin();
  EXPECT_TRUE(session.valid());
  auto plan = manager->GetPlan();
  ASSERT_TRUE(plan.ok());
  EXPECT_FALSE(plan.value.nodes.empty());
}

TEST_F(CaptureSession, RejectsANonsensePlanSpecRatherThanStartingASession) {
  CapturePlanSpec spec;
  spec.acceptanceConeDeg = 0.0;
  EXPECT_EQ(manager->Begin(kProject, spec).status.code, StatusCode::InvalidArgument);
}

TEST_F(CaptureSession, WorkBeforeBeginIsRefused) {
  EXPECT_EQ(manager->GetPlan().status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(manager->OnMotion({}).status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(manager->Coverage().status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(manager->ArmBurst(NodeId{1}, BurstSpec{}).code, StatusCode::FailedPrecondition);
}

TEST_F(CaptureSession, OnMotionWithNoSamplesIsNotAnError) {
  // The capture loop calls this every frame whether or not the sensor produced anything, and a
  // failure on an empty batch would make the common case the error path.
  Begin();
  EXPECT_TRUE(manager->OnMotion({}).ok());
}

// Refuses to plan, so the manager's cleanup after a planning failure can be tested. The null
// planner always succeeds, which is why nothing reached this path.
class RefusingCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  Result<CapturePlan> Plan(const CapturePlanSpec&, const Intrinsics&) override {
    return Err<CapturePlan>(StatusCode::Unsupported, "test", "cannot plan");
  }
  Result<CaptureGuidance> Locate(const PoseSample&, const CapturePlan&,
                                 const CoverageState&) override {
    return Err<CaptureGuidance>(StatusCode::Unsupported, "test", "cannot locate");
  }
  Result<CoverageState> Evaluate(const CapturePlan&, std::span<const Candidate>) override {
    return Err<CoverageState>(StatusCode::Unsupported, "test", "cannot evaluate");
  }
  Result<std::vector<NodeId>> SuggestRetakes(const CapturePlan&, const CoverageState&,
                                             const GhostReport&) override {
    return Err<std::vector<NodeId>>(StatusCode::Unsupported, "test", "cannot suggest");
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan&, std::span<const PlacedFrame>,
                                            const Intrinsics&) override {
    return Err<std::vector<CoverageGap>>(StatusCode::Unsupported, "test", "judges no gaps");
  }
};

TEST_F(CaptureSession, AFailedPlanClosesTheCameraItOpened) {
  // The lens has to be read before the plan can be made, so a planning failure happens with the
  // camera already open — and returning without closing leaves the indicator lit for a session
  // that never started. Rejecting an unsupported strategy and a nonsense field of view, both
  // added recently, are exactly what make this reachable.
  RefusingCoveragePlannerEngine refusing;
  CaptureSessionManager manager(refusing, pose, quality, preview, *camera, *sensor, *store,
                                *projects, clock);

  EXPECT_EQ(manager.Begin(kProject, Spec()).status.code, StatusCode::Unsupported);
  EXPECT_FALSE(camera->IsOpen());
  // And it is left genuinely idle, not half-begun.
  EXPECT_EQ(manager.GetPlan().status.code, StatusCode::FailedPrecondition);
}

TEST_F(CaptureSession, CoverageReportsTheCellAsAHoleUntilItIsShot) {
  Begin();
  auto before = manager->Coverage();
  ASSERT_TRUE(before.ok());
  EXPECT_EQ(before.value.nodesSatisfied, 0);
  EXPECT_FALSE(before.value.holes.empty());

  BurstSpec burst;
  burst.frameCount = 1;
  ASSERT_TRUE(FireBurst(FirstNode(), burst).ok());

  auto after = manager->Coverage();
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value.nodesSatisfied, 1);
  EXPECT_TRUE(after.value.holes.empty());
}

TEST_F(CaptureSession, RetakingAnUnknownCellIsRefused) {
  Begin();
  EXPECT_EQ(manager->RequestRetake(NodeId{9999}, false).code, StatusCode::NotFound);
}

TEST_F(CaptureSession, EndClosesTheCameraSoTheIndicatorGoesOut) {
  // A session that leaves the camera running reads to the user as the app watching them.
  Begin();
  ASSERT_TRUE(manager->End().ok());
  EXPECT_EQ(camera->PeekPreviewFrame().status.code, StatusCode::FailedPrecondition);
}

TEST_F(CaptureSession, WorkAfterEndIsRefused) {
  Begin();
  ASSERT_TRUE(manager->End().ok());
  EXPECT_EQ(manager->OnMotion({}).status.code, StatusCode::FailedPrecondition);
}

TEST_F(CaptureSession, ASessionCanBeBegunAgainAfterEnding) {
  const SessionId first = Begin();
  ASSERT_TRUE(manager->End().ok());
  const SessionId second = Begin();
  EXPECT_NE(first.value, second.value);
  EXPECT_TRUE(manager->Candidates(FirstNode()).value.empty());
}

}  // namespace
}  // namespace sphanorama
