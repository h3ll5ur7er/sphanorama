#include "managers/capture_session_manager/capture_rig.h"

#include <span>
#include <string>
#include <vector>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, BeginOnAProjectThatDoesNotExistIsRefused) {
  // The store creates a project on demand, so the document `End` writes would leave one behind with
  // no title: a blank row in the user's list that nobody made.
  FakeProjectStoreAccess empty;
  CaptureSessionManager orphan = Manager({.projects = &empty});
  auto begun = orphan.Begin(ProjectId{404}, Spec());
  EXPECT_EQ(begun.status.code, StatusCode::NotFound);
  // Refused before the camera is opened, because no session is worth a permission prompt that
  // cannot start.
  EXPECT_FALSE(camera->IsOpen());
}

TEST_F(CaptureSession, ABeginWithNoMotionSensorIsRefusedWithoutTouchingTheCamera) {
  // A capture with no motion sensor would fill its cells in coverage order with whatever the phone
  // happened to point at, and nothing could check that the two agree (ADR 0044).
  //
  // This is the order the manager asks its two ports in. In a browser the page opens the camera
  // itself, before `Begin`, so there the order is the page's to keep and the browser tests check
  // it.
  //
  // `Opens()` and not `IsOpen()`, because a path that opened and then closed again has already
  // prompted the user.
  FakeMotionSensorAccess blind(MotionCapability::None);
  CaptureSessionManager manager = Manager({.sensor = &blind});

  auto begun = manager.Begin(kProject, Spec());
  EXPECT_EQ(begun.status.code, StatusCode::SensorUnavailable);
  EXPECT_EQ(camera->Opens(), 0) << "the camera was asked for on behalf of a session that could "
                                   "not start";
}

// A sensor that cannot answer at all, which is not the same as one that answers `None`.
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
  // A device nobody established has a sensor is not one to begin on. The detail is checked too: a
  // failed `Result` holds a value-initialised value, which for this enum is `None`, so without this
  // check the next one would refuse with the same code and the wrong reason.
  SpeechlessMotionSensorAccess speechless;
  CaptureSessionManager manager = Manager({.sensor = &speechless});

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
  // `Begin` asks the sensor first (ADR 0044). With a working sensor and a camera another app is
  // holding, the camera's own answer has to come back.
  camera->FailOpen(true);

  auto begun = manager->Begin(kProject, Spec());
  EXPECT_EQ(begun.status.code, StatusCode::CameraUnavailable);
  EXPECT_EQ(camera->Opens(), 1) << "the camera was never asked, so this proves nothing about it";
}

TEST_F(CaptureSession, ASensorThatWillNotStartIsWhatBeginReports) {
  // Without readings nothing can be aimed, and the page would go on asking for the phone to be
  // moved.
  sensor->RefuseStart(StatusCode::SensorPermissionDenied);
  EXPECT_EQ(manager->Begin(kProject, Spec()).status.code, StatusCode::SensorPermissionDenied);
  EXPECT_FALSE(camera->IsOpen());
  EXPECT_FALSE(manager->GetPlan().ok());

  sensor->RefuseStart(StatusCode::Ok);
  EXPECT_TRUE(manager->Begin(kProject, Spec()).ok()) << "asked again once it is allowed";
}

TEST_F(CaptureSession, APreviewThatWillNotStartIsWhatBeginReports) {
  // Every burst would be dropped on its first frame.
  camera->FailPreview(true);
  EXPECT_EQ(manager->Begin(kProject, Spec()).status.code, StatusCode::CameraUnavailable);
  EXPECT_FALSE(camera->IsOpen());
  EXPECT_FALSE(sensor->Running());
}

TEST_F(CaptureSession, AProjectThatCouldNotBeReadIsNotReportedAsMissing) {
  projects->RefuseReadsOf("title", StatusCode::StorageQuotaExceeded);
  EXPECT_EQ(manager->Begin(kProject, Spec()).status.code, StatusCode::StorageQuotaExceeded);
  EXPECT_EQ(camera->Opens(), 0);
}

TEST_F(CaptureSession, OnMotionTakesWhatTheSensorHolds) {
  Begin();
  sensor->Stream(false);
  sensor->EnqueueSpin(4, 10'000'000, 0.5);

  auto guidance = manager->OnMotion();
  ASSERT_TRUE(guidance.ok()) << guidance.status.detail;
  // Taken, and not left for the next call to read again.
  ImuSample scratch[8];
  auto remaining = sensor->Drain(std::span<ImuSample>(scratch, 8));
  ASSERT_TRUE(remaining.ok());
  EXPECT_EQ(remaining.value, 0);
}

TEST_F(CaptureSession, ASecondBeginWithoutAnEndIsRefused) {
  // Replacing the session would drop its candidates, with their frames still in the store and
  // nothing left holding the handles. It would also restart the camera and the sensor under a
  // session the caller still believes in.
  const SessionId first = Begin();
  auto again = manager->Begin(kProject, Spec());
  EXPECT_EQ(again.status.code, StatusCode::FailedPrecondition);

  // The first session is untouched.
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
  // `ArmBurst` and `RequestRetake` answer `NotFound` too. An empty success would make a mistyped
  // cell look like one nobody has captured yet.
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
  EXPECT_EQ(manager->OnMotion().status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(manager->Coverage().status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(manager->ArmBurst(NodeId{1}, BurstSpec{}).code, StatusCode::FailedPrecondition);
}

TEST_F(CaptureSession, OnMotionWithNoSamplesIsNotAnError) {
  // The capture loop calls this on every frame, whether or not the sensor produced anything.
  Begin();
  EXPECT_TRUE(manager->OnMotion().ok());
}

// Refuses to plan, with the camera already open.
class RefusingCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  Result<CapturePlan> Plan(const CapturePlanSpec&) override {
    return Err<CapturePlan>(StatusCode::Unsupported, "test", "cannot plan");
  }
  Result<CaptureGuidance> Locate(const PoseSample&, const CapturePlan&,
                                 const CoverageState&) override {
    return Err<CaptureGuidance>(StatusCode::Unsupported, "test", "cannot locate");
  }
  Result<CoverageState> Evaluate(const CapturePlan&, std::span<const Candidate>) override {
    return Err<CoverageState>(StatusCode::Unsupported, "test", "cannot evaluate");
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan&, std::span<const PlacedFrame>,
                                            const Intrinsics&) override {
    return Err<std::vector<CoverageGap>>(StatusCode::Unsupported, "test", "judges no gaps");
  }
};

TEST_F(CaptureSession, AFailedPlanClosesTheCameraItOpened) {
  // The lens has to be read before the plan can be made, so the camera is open by then. Left open,
  // its light would stay on for a session that never started.
  RefusingCoveragePlannerEngine refusing;
  CaptureSessionManager manager = Manager({.planner = &refusing});

  EXPECT_EQ(manager.Begin(kProject, Spec()).status.code, StatusCode::Unsupported);
  EXPECT_FALSE(camera->IsOpen());
  // Not half-begun either.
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
  // A camera left running looks to the user like an app that is watching them.
  Begin();
  ASSERT_TRUE(manager->End().ok());
  EXPECT_EQ(camera->PeekPreviewFrame().status.code, StatusCode::FailedPrecondition);
}

TEST_F(CaptureSession, EndStopsTheSensor) {
  // Left running, it costs battery and hands the next session readings from this one.
  Begin();
  ASSERT_TRUE(sensor->Running());
  ASSERT_TRUE(manager->End().ok());
  EXPECT_FALSE(sensor->Running());
}

TEST_F(CaptureSession, WorkAfterEndIsRefused) {
  Begin();
  ASSERT_TRUE(manager->End().ok());
  EXPECT_EQ(manager->OnMotion().status.code, StatusCode::FailedPrecondition);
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
