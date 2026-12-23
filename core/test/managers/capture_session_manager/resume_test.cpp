#include "managers/capture_session_manager/capture_rig.h"

#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace sphanorama {
namespace {

TEST_F(ResumedSession, AResumeOnADeviceWithNoMotionSensorIsRefusedWithoutTouchingTheCamera) {
  // ADR 0044 applies to a resume too. What the device senses is asked of the device and not of the
  // document, so a session begun on a phone with a sensor can come back on one without, or after
  // the user declined the permission. Refused before `Open`, as in `Begin`.
  auto store_with_sink = NewStore();
  FakeCameraAccess first_camera(store_with_sink);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = store_with_sink.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  FakeMotionSensorAccess blind(MotionCapability::None);
  FakeCameraAccess second_camera(store_with_sink);
  CaptureSessionManager second = Manager({.camera = &second_camera, .sensor = &blind,
                                          .frames = store_with_sink.get()});

  EXPECT_EQ(second.Resume(kProject).status.code, StatusCode::SensorUnavailable);
  EXPECT_EQ(second_camera.Opens(), 0);

  // The capture is still there to be resumed on a device that can.
  FakeCameraAccess third_camera(store_with_sink);
  CaptureSessionManager third = Manager({.camera = &third_camera, .frames = store_with_sink.get()});
  EXPECT_TRUE(third.Resume(kProject).ok());
}

TEST_F(ResumedSession, ARetakeNobodyMadeIsForgottenWithItsSession) {
  auto store_with_sink = NewStore();
  FakeCameraAccess first_camera(store_with_sink);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = store_with_sink.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  ASSERT_TRUE(first.RequestRetake(node, /*replace=*/false).ok());
  ASSERT_EQ(first.Coverage().value.nodesSatisfied, 0);
  ASSERT_TRUE(first.End().ok());

  FakeCameraAccess second_camera(store_with_sink);
  CaptureSessionManager second = Manager({.camera = &second_camera,
                                          .frames = store_with_sink.get()});
  ASSERT_TRUE(second.Resume(kProject).ok());
  EXPECT_EQ(second.Coverage().value.nodesSatisfied, 1);
}

TEST_F(ResumedSession, AResumeCheckpointsTheSpecItWasPlannedFromRatherThanTheDeviceItCameBackOn) {
  // `CapturePlanSpec.motion` is what the capture was begun with, and not a record of this phone. A
  // version-2 document is replanned from the stored spec, so a field that followed the device would
  // let the tessellation follow it too, and the candidates would be filed under other cells (ADR
  // 0077).
  //
  // No planner reads `motion`, so only the document can show it.
  auto store_with_sink = NewStore();
  FakeCameraAccess first_camera(store_with_sink);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = store_with_sink.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  const auto storedMotion = [&]() -> int {
    auto document = projects->ReadDocument(kProject, "session");
    EXPECT_TRUE(document.ok()) << document.status.detail;
    if (!document.ok()) return -1;
    // The `spec` line's last field is the capability.
    std::istringstream lines(document.value);
    for (std::string line; std::getline(lines, line);) {
      if (line.rfind("spec ", 0) != 0) continue;
      std::istringstream fields(line);
      std::string word, last;
      while (fields >> word) last = word;
      return std::stoi(last);
    }
    ADD_FAILURE() << "the session document has no spec line";
    return -1;
  };
  const int begun = storedMotion();
  ASSERT_EQ(begun, static_cast<int>(MotionCapability::GyroAccel))
      << "the fixture expects the capability its sensor reports";

  // Back on a device that senses more, and it captures another cell, so the document is written
  // again from the plan's spec.
  FakeMotionSensorAccess richer(MotionCapability::GyroAccelMag);
  richer.Stream(true);
  FakeCameraAccess second_camera(store_with_sink);
  CaptureSessionManager second = Manager({.camera = &second_camera, .sensor = &richer,
                                          .frames = store_with_sink.get()});
  ASSERT_TRUE(second.Resume(kProject).ok());
  ASSERT_TRUE(
      FireBurstOn(second, clock, second.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(second.End().ok());

  EXPECT_EQ(storedMotion(), begun)
      << "the document now records the phone that resumed the capture rather than the sphere that "
         "was planned";

  // From a version-2 document too, which is replanned and written back as version 3. After that
  // nothing replans it, so a device that leaked in here would stay.
  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  std::istringstream lines(written.value);
  std::string older;
  for (std::string line; std::getline(lines, line);) {
    if (line.rfind("cell ", 0) != 0) older += line + "\n";
  }
  const std::string stamp = "sphanorama-session 3";
  ASSERT_EQ(older.rfind(stamp, 0), 0u);
  older.replace(0, stamp.size(), "sphanorama-session 2");
  ASSERT_TRUE(projects->WriteDocument(kProject, kSessionDocumentKey, older).ok());
  FakeCameraAccess third_camera(store_with_sink);
  CaptureSessionManager third = Manager({.camera = &third_camera, .sensor = &richer,
                                         .frames = store_with_sink.get()});
  ASSERT_TRUE(third.Resume(kProject).ok());
  ASSERT_TRUE(third.End().ok());
  auto upgraded = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(upgraded.ok());
  ASSERT_EQ(upgraded.value.rfind(stamp, 0), 0u) << "the version-2 document was not written back";
  EXPECT_EQ(storedMotion(), begun) << "replanned from a version-2 document";
}

TEST_F(ResumedSession, ASessionWorthResumingIsVisibleInTheProjectListing) {
  // This manager writes the session document, and `ProjectManager::List` tells the page that there
  // is one without opening a camera (ADR 0036). They agree only on a key in a store they share. A
  // checkpoint under a name the listing does not look for would leave a captured sphere unoffered,
  // with both managers' own tests green.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
  FakeImageCodecAccess codec(first_store);
  FakeExportAccess exporter;
  ProjectManager listing(*projects, *first_store, codec, exporter);

  auto untouched = listing.Create("never captured");
  ASSERT_TRUE(untouched.ok());
  for (const ProjectSummary& summary : listing.List().value) {
    EXPECT_FALSE(summary.hasSession) << "project " << summary.id.value << " before any capture";
  }

  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());

  auto listed = listing.List();
  ASSERT_TRUE(listed.ok());
  for (const ProjectSummary& summary : listed.value) {
    EXPECT_EQ(summary.hasSession, summary.id.value == kProject.value)
        << "project " << summary.id.value << " after a cell was captured";
    EXPECT_FALSE(summary.photosMissing) << "project " << summary.id.value;
  }
}

TEST_F(ResumedSession, ACaptureBegunAgainReplacesItsProjectsPhotos) {
  // Nothing names them any more, and nothing else would take them off the disk.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  ASSERT_GT(sink.HeldCount(), 0u) << "the arrangement never spilled anything to empty";

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second = Manager({.camera = &second_camera, .frames = second_store.get()});
  ASSERT_TRUE(second.Begin(kProject, Spec()).ok());

  EXPECT_EQ(sink.HeldCount(), 0u);
}

TEST_F(ResumedSession, ResumingRemovesNothing) {
  // Checked by the call and not only its effect, because a removal that found nothing looks the
  // same.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  const size_t askedByTheCapture = sink.Asked().size();
  const size_t heldAfterCapture = sink.HeldCount();
  ASSERT_GT(heldAfterCapture, 0u);

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second = Manager({.camera = &second_camera, .frames = second_store.get()});
  ASSERT_TRUE(second.Resume(kProject).ok());

  ASSERT_EQ(sink.Asked().size(), askedByTheCapture + 1);
  EXPECT_EQ(sink.Asked().back(), "open " + std::to_string(kProject.value));
  EXPECT_EQ(sink.HeldCount(), heldAfterCapture);
}

TEST_F(ResumedSession, AnAbandonedSphereCannotBeHalfResumed) {
  // Starting over on a project takes both the old capture's photos and the document that named
  // them.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second = Manager({.camera = &second_camera, .frames = second_store.get()});
  ASSERT_TRUE(second.Begin(kProject, Spec()).ok());
  const NodeId node = second.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(second.End().ok());

  auto third_store = NewStore();
  FakeCameraAccess third_camera(third_store);
  CaptureSessionManager third = Manager({.camera = &third_camera, .frames = third_store.get()});
  ASSERT_TRUE(third.Resume(kProject).ok());

  // What comes back is the capture that started over. The abandoned one's candidates would point at
  // pixels `Begin` threw away.
  auto restored = third.Candidates(node);
  ASSERT_TRUE(restored.ok()) << restored.status.detail;
  EXPECT_TRUE(restored.value.empty()) << "the abandoned sphere came back without its pixels";

  EXPECT_EQ(sink.HeldCount(), 0u) << "the abandoned sphere's frames are still on the disk";
}

TEST_F(ResumedSession, BringsBackTheCandidatesAndTheBytesBehindThem) {
  // The tab is evicted during a capture. Coming back has to find the captured cells and the pixels
  // behind them, because a map that says done, over frames nothing can build from, is worse than
  // starting over.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});

  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  auto before = first.Candidates(node);
  ASSERT_TRUE(before.ok()) << before.status.detail;
  ASSERT_FALSE(before.value.empty());
  ASSERT_TRUE(first.End().ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second = Manager({.camera = &second_camera, .frames = second_store.get()});

  auto resumed = second.Resume(kProject);
  ASSERT_TRUE(resumed.ok()) << resumed.status.detail;

  auto after = second.Candidates(node);
  ASSERT_TRUE(after.ok()) << after.status.detail;
  ASSERT_EQ(after.value.size(), before.value.size());
  EXPECT_EQ(after.value.front().id.value, before.value.front().id.value);
  EXPECT_EQ(after.value.front().frame.id.value, before.value.front().frame.id.value);
  // Best first, as `Candidates` promises, and not in the document's own order.
  for (size_t i = 0; i < after.value.size(); ++i) {
    EXPECT_EQ(after.value[i].id.value, before.value[i].id.value) << "candidate " << i;
  }

  // The bytes too. The store that allocated this frame is gone, so the pin has to read it from the
  // sink under the identity the document carried.
  const FrameRef& frame = after.value.front().frame;
  auto pinned = second_store->Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  EXPECT_EQ(pinned.value.size(), static_cast<size_t>(frame.stride) * frame.height);
  EXPECT_TRUE(second_store->Release(frame).ok());
}

TEST_F(ResumedSession, AResumedCaptureIsSavedWithEveryCandidateItCameBackWith) {
  // A resume that restores everything can still write a document that names none of it, and the
  // photos are lost at the resume after that one. So this resumes twice.
  struct Kept {
    uint64_t node, candidate, frame;
    std::vector<uint8_t> bytes;
    bool operator==(const Kept&) const = default;
  };
  const auto everything = [](CaptureSessionManager& manager, IFrameStoreAccess& store) {
    std::vector<Kept> kept;
    for (const CoverageNode& node : manager.GetPlan().value.nodes) {
      for (const Candidate& candidate : manager.Candidates(node.id).value) {
        auto pinned = store.Pin(candidate.frame);
        EXPECT_TRUE(pinned.ok()) << candidate.id.value << ": " << pinned.status.detail;
        kept.push_back({candidate.node.value, candidate.id.value, candidate.frame.id.value,
                        {pinned.value.begin(), pinned.value.end()}});
        EXPECT_TRUE(store.Release(candidate.frame).ok());
      }
    }
    return kept;
  };

  std::vector<Kept> captured;
  {
    auto first_store = NewStore();
    FakeCameraAccess first_camera(first_store);
    CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
    ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
    ASSERT_TRUE(
        FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
    captured = everything(first, *first_store);
    ASSERT_TRUE(first.End().ok());
  }
  ASSERT_EQ(captured.size(), 5u);
  ASSERT_NE(captured.front().bytes, captured.back().bytes) << "the frames cannot be told apart";

  for (const char* time : {"once", "twice"}) {
    SCOPED_TRACE(std::string("resumed ") + time);
    auto next_store = NewStore();
    FakeCameraAccess next_camera(next_store);
    CaptureSessionManager next = Manager({.camera = &next_camera, .frames = next_store.get()});
    ASSERT_TRUE(next.Resume(kProject).ok());
    EXPECT_TRUE(everything(next, *next_store) == captured);
    ASSERT_TRUE(next.End().ok());
  }
}

TEST_F(ResumedSession, ComesBackFromASessionThatWasNeverEnded) {
  // A tab evicted while the phone is being pointed around never reaches `End`, so a document
  // written only there would miss this.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  const size_t captured = first.Candidates(node).value.size();
  ASSERT_GT(captured, 0u);
  // The tab goes away here, with no `End`.

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second = Manager({.camera = &second_camera, .frames = second_store.get()});
  ASSERT_TRUE(second.Resume(kProject).ok());
  EXPECT_EQ(second.Candidates(node).value.size(), captured);
}

TEST_F(ResumedSession, ComesBackToTheSamePlanTheSessionWasCapturedAgainst) {
  // Node ids are indices into a tessellation. Replanned from the camera of the day, a session would
  // give its candidates to other cells, so the plan comes from the document (ADR 0077). With the
  // real tessellation, because a planner that ignores the field of view lays the same plan from
  // either lens.
  RingsCoveragePlannerEngine rings;
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.planner = &rings, .camera = &first_camera,
                                         .frames = first_store.get()});
  CapturePlanSpec spec = Spec();
  spec.acceptanceConeDeg = 7.5;
  ASSERT_TRUE(first.Begin(kProject, spec).ok());
  const CapturePlan planned = first.GetPlan().value;
  ASSERT_TRUE(first.End().ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  // A much wider lens on the way back, which would make a coarser sphere.
  CameraCapabilities wider = second_camera.Configured();
  wider.horizontalFovDeg = 110.0;
  wider.verticalFovDeg = 90.0;
  second_camera.SetCapabilities(wider);
  CaptureSessionManager second = Manager({.planner = &rings, .camera = &second_camera,
                                          .frames = second_store.get()});
  ASSERT_TRUE(second.Resume(kProject).ok());

  auto plan = second.GetPlan();
  ASSERT_TRUE(plan.ok()) << plan.status.detail;
  ASSERT_EQ(plan.value.nodes.size(), planned.nodes.size());
  for (size_t i = 0; i < plan.value.nodes.size(); ++i) {
    EXPECT_EQ(plan.value.nodes[i].id.value, planned.nodes[i].id.value) << "node " << i;
    EXPECT_DOUBLE_EQ(plan.value.nodes[i].acceptanceConeDeg, planned.nodes[i].acceptanceConeDeg);
  }
}

TEST_F(ResumedSession, ASessionDoesNotBeginWhereTheFilesCannotBeHad) {
  // Another tab may hold them. A capture that began anyway would keep nothing.
  auto inner = NewStore();
  StubbornStore stubborn(inner, 0);
  FakeCameraAccess camera(inner);
  CaptureSessionManager manager = Manager({.camera = &camera, .frames = &stubborn});
  stubborn.RefuseRemoval(true);
  EXPECT_EQ(manager.Begin(kProject, Spec()).status.code, StatusCode::Internal);
  stubborn.RefuseRemoval(false);
  EXPECT_FALSE(camera.IsOpen());
  sink.FailOpens(true);
  EXPECT_EQ(manager.Begin(kProject, Spec()).status.code, StatusCode::Busy);

  // The camera has to be open before the plan can be made, so this refusal has one to close.
  EXPECT_FALSE(camera.IsOpen()) << "the refused Begin left the camera open";

  // Not half-begun either.
  EXPECT_FALSE(manager.GetPlan().ok());
  sink.FailOpens(false);
  EXPECT_TRUE(manager.Begin(kProject, Spec()).ok());
}

TEST_F(ResumedSession, ASessionThatCannotBePlannedLeavesThePhotosAlone) {
  // Removing the project's photos is the one thing `Begin` cannot undo, so it comes after
  // everything that can refuse.
  auto inner = NewStore();
  StubbornStore stubborn(inner, 0);
  FakeCameraAccess camera(inner);

  CapturePlanSpec impossible = Spec();
  // A strategy the rings planner refuses. With a real planner, because the fixture's plans
  // anything. And in a field only the planner reads, because `Begin` fills in a field of view the
  // spec leaves unset from the camera.
  impossible.strategy = TessellationStrategy::Geodesic;
  RingsCoveragePlannerEngine rings;
  CaptureSessionManager planned = Manager({.planner = &rings, .camera = &camera,
                                           .frames = &stubborn});
  EXPECT_EQ(planned.Begin(kProject, impossible).status.code, StatusCode::Unsupported);

  EXPECT_EQ(stubborn.Removals(), 0) << "photos were removed for a session that never started";
}

bool second_store_pin(IFrameStoreAccess& store, const FrameRef& frame) {
  auto pinned = store.Pin(frame);
  if (!pinned.ok()) return false;
  return store.Release(frame).ok();
}

// A pose engine that will not start, so a resume fails after it has taken the frames back.
class UnwillingPoseEngine final : public IPoseEngine {
 public:
  Result<PoseState> Initial(PoseMode, MotionCapability) override {
    return Err<PoseState>(StatusCode::SensorUnavailable, "test", "not starting today");
  }
  Result<PoseState> Integrate(const PoseState&, std::span<const ImuSample>) override {
    return Err<PoseState>(StatusCode::SensorUnavailable, "test", "not starting today");
  }
  Result<double> Stability(std::span<const ImuSample>) override {
    return Err<double>(StatusCode::SensorUnavailable, "test", "not starting today");
  }
};

TEST_F(ResumedSession, AFailedRestoreLeavesTheCaptureWhereItWas) {
  // The document on disk still names the frames a resume adopts, and `Forget` takes the sink's copy
  // with it. Undoing a half-finished restore by forgetting what it had taken would delete the
  // user's sphere. So nothing is undone: a frame the store has taken back under its identity is the
  // frame the next attempt asks for.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(FireBurstOn(first, clock, node, burst).ok());
  ASSERT_EQ(first.Candidates(node).value.size(), 3u);
  ASSERT_TRUE(first.End().ok());

  auto inner = NewStore();
  {
    StubbornStore stubborn(inner, 2);   // it takes two of the three, then stops
    FakeCameraAccess failing_camera(inner);
    CaptureSessionManager attempt = Manager({.camera = &failing_camera, .frames = &stubborn});
    EXPECT_FALSE(attempt.Resume(kProject).ok());
  }

  // Against the same store, which is what a page that retries gets, since the store lives as long
  // as the worker does.
  FakeCameraAccess second_camera(inner);
  CaptureSessionManager second = Manager({.camera = &second_camera, .frames = inner.get()});
  ASSERT_TRUE(second.Resume(kProject).ok());

  auto restored = second.Candidates(node);
  ASSERT_TRUE(restored.ok()) << restored.status.detail;
  EXPECT_EQ(restored.value.size(), 3u);
  for (const Candidate& candidate : restored.value) {
    auto pinned = second_store_pin(*inner, candidate.frame);
    EXPECT_TRUE(pinned) << "candidate " << candidate.id.value;
  }
}

TEST_F(ResumedSession, AResumeThatFailsAfterTakingTheFramesCanStillBeTriedAgain) {
  // One step later: every frame is adopted and then the pose engine refuses.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto inner = NewStore();
  UnwillingPoseEngine unwilling;
  {
    FakeCameraAccess sulking(inner);
    CaptureSessionManager attempt = Manager({.pose = &unwilling, .camera = &sulking,
                                             .frames = inner.get()});
    EXPECT_EQ(attempt.Resume(kProject).status.code, StatusCode::SensorUnavailable);
  }

  FakeCameraAccess second_camera(inner);
  CaptureSessionManager second = Manager({.camera = &second_camera, .frames = inner.get()});
  EXPECT_TRUE(second.Resume(kProject).ok());
}

TEST_F(ResumedSession, ASensorOrPreviewThatWillNotStartIsWhatAResumeReports) {
  auto kept = NewStore();
  FakeCameraAccess lens(kept);
  CaptureSessionManager capture = Manager({.camera = &lens, .frames = kept.get()});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(capture, clock, AimedNode(capture), BurstSpec{}).ok());
  ASSERT_TRUE(capture.End().ok());

  sensor->RefuseStart(StatusCode::SensorPermissionDenied);
  EXPECT_EQ(capture.Resume(kProject).status.code, StatusCode::SensorPermissionDenied);
  EXPECT_FALSE(lens.IsOpen());
  sensor->RefuseStart(StatusCode::Ok);

  lens.FailPreview(true);
  EXPECT_EQ(capture.Resume(kProject).status.code, StatusCode::CameraUnavailable);
  EXPECT_FALSE(lens.IsOpen());
  EXPECT_FALSE(sensor->Running());
  lens.FailPreview(false);

  ASSERT_TRUE(capture.Resume(kProject).ok());
  EXPECT_EQ(capture.Coverage().value.nodesSatisfied, 1);
}

TEST_F(ResumedSession, ABeginThatIsRefusedLeavesTheLastCaptureToResume) {
  // Starting over ends the last capture, and only once the new one is certain to start.
  auto kept = NewStore();
  FakeCameraAccess lens(kept);
  CaptureSessionManager capture = Manager({.camera = &lens, .frames = kept.get()});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(capture, clock, AimedNode(capture), BurstSpec{}).ok());
  ASSERT_TRUE(capture.End().ok());

  UnwillingPoseEngine unwilling;
  CaptureSessionManager poseless =
      Manager({.pose = &unwilling, .camera = &lens, .frames = kept.get()});
  EXPECT_FALSE(poseless.Begin(kProject, Spec()).ok());
  EXPECT_FALSE(lens.IsOpen());
  sensor->RefuseStart(StatusCode::SensorPermissionDenied);
  EXPECT_FALSE(capture.Begin(kProject, Spec()).ok());
  sensor->RefuseStart(StatusCode::Ok);
  lens.FailPreview(true);
  EXPECT_FALSE(capture.Begin(kProject, Spec()).ok());
  lens.FailPreview(false);

  ASSERT_TRUE(capture.Resume(kProject).ok());
  EXPECT_EQ(capture.Coverage().value.nodesSatisfied, 1);
}

TEST_F(ResumedSession, DoesNotAskForTheCameraForAResumeThatCannotHappen) {
  // Everything a resume needs to know is on disk: the document, its plan, and whether the store
  // will take the frames back. `Begin` opens a camera first because the lens goes into its plan,
  // and a resume has the lens in the document. So one that is going to fail must not have asked for
  // permission and lit the indicator first.
  //
  // The failure here is a browser that gives the page no files, and so no photo of an earlier
  // capture.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  MemoryFrameStoreAccess sinkless{1 << 22};
  FakeCameraAccess camera(std::make_shared<MemoryFrameStoreAccess>(1 << 22));
  CaptureSessionManager attempt = Manager({.camera = &camera, .frames = &sinkless});

  EXPECT_FALSE(attempt.Resume(kProject).ok());
  EXPECT_EQ(camera.Opens(), 0);
}

TEST_F(ResumedSession, ASessionThatCannotBeReadIsNotReportedAsAbsent) {
  // `NotFound` says there is nothing to come back to, which a failed read does not. So the store's
  // own status comes back (ADR 0078).
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first = Manager({.camera = &first_camera, .frames = first_store.get()});
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(first.End().ok());
  // Two codes, so an answer the manager chose itself cannot pass for the store's.
  for (const StatusCode code : {StatusCode::StorageQuotaExceeded, StatusCode::CodecFailure}) {
    projects->RefuseReadsOf(kSessionDocumentKey, code);
    auto second_store = NewStore();
    FakeCameraAccess second_camera(second_store);
    CaptureSessionManager second = Manager({.camera = &second_camera,
                                            .frames = second_store.get()});
    const Result<SessionId> refused = second.Resume(kProject);
    EXPECT_EQ(refused.status.code, code) << refused.status.detail;
    EXPECT_EQ(second_camera.Opens(), 0);
  }
}

TEST_F(ResumedSession, WillNotResumeOverALiveSession) {
  // As in `Begin`: replacing a live session would drop its candidates, with their frames still in
  // the store and nothing holding the handles.
  auto store_with_sink = NewStore();
  FakeCameraAccess fresh_camera(store_with_sink);
  CaptureSessionManager manager_ = Manager({.camera = &fresh_camera,
                                            .frames = store_with_sink.get()});
  ASSERT_TRUE(manager_.Begin(kProject, Spec()).ok());
  auto resumed = manager_.Resume(kProject);
  EXPECT_EQ(resumed.status.code, StatusCode::FailedPrecondition);
}

}  // namespace
}  // namespace sphanorama
