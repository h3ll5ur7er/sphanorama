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
  // ADR 0044 applies to the second door as well as the first, and a resume is where it is easiest
  // to miss: the capability is read from the device rather than from the document — a sphere says
  // which sphere it is, never what the phone it came back on can sense — so a session begun on a
  // phone with a sensor can be resumed on one without, or on the same phone after the user
  // declined the permission this time.
  //
  // Refused before `Open`, like `Begin`, and this fixture's camera counts asks rather than state.
  auto store_with_sink = NewStore();
  FakeCameraAccess first_camera(store_with_sink);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor,
                              *store_with_sink, *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  FakeMotionSensorAccess blind(MotionCapability::None);
  FakeCameraAccess second_camera(store_with_sink);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, blind,
                               *store_with_sink, *projects, clock);

  EXPECT_EQ(second.Resume(kProject).status.code, StatusCode::SensorUnavailable);
  EXPECT_EQ(second_camera.Opens(), 0);

  // And the capture is still there to be resumed on a device that can. A refusal that had taken
  // the document or the frames with it would turn "not on this phone" into "not ever".
  FakeCameraAccess third_camera(store_with_sink);
  CaptureSessionManager third(planner, pose, quality, preview, third_camera, *sensor,
                              *store_with_sink, *projects, clock);
  EXPECT_TRUE(third.Resume(kProject).ok());
}

TEST_F(ResumedSession, AResumeCheckpointsTheSpecItWasPlannedFromRatherThanTheDeviceItCameBackOn) {
  // `CapturePlanSpec.motion` is filled from the live capability at `Begin` and stored, and a review
  // round called the stored value stale because `Resume` decides on the live one instead. A fix
  // that put the live capability back into the session's spec was written, and reverted once it
  // became clear what it meant: a resume replanned from exactly these bytes, so a spec field that
  // follows the device made the tessellation follow the device — and node ids are indices into a
  // tessellation, so the resume after that would file every restored candidate under a different
  // cell. The field is not a record of this phone; it is an input the sphere was planned with. A
  // resume takes the stored cells now and replans only a version-2 document (ADR 0077), but the
  // spec is still the record of what was asked for, and a version-2 document is replanned from it.
  //
  // Both versions passed all 511 tests, which is why this exists. Nothing reads `motion` back
  // today (`docs/03-architecture.md` says no planner does), so behaviour cannot tell them apart —
  // but the document can, and the document is where the damage would be.
  auto store_with_sink = NewStore();
  FakeCameraAccess first_camera(store_with_sink);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor,
                              *store_with_sink, *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  const auto storedMotion = [&]() -> int {
    auto document = projects->ReadDocument(kProject, "session");
    EXPECT_TRUE(document.ok()) << document.status.detail;
    if (!document.ok()) return -1;
    // The `spec` line's last field, which is where `EncodeSessionDocument` puts the capability.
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

  // Back on a device that senses more than the one it started on, and it captures another cell —
  // so `Checkpoint` runs and rewrites the document from the plan's spec.
  FakeMotionSensorAccess richer(MotionCapability::GyroAccelMag);
  FakeCameraAccess second_camera(store_with_sink);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, richer,
                               *store_with_sink, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());
  ASSERT_TRUE(
      FireBurstOn(second, clock, second.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(second.End().ok());

  EXPECT_EQ(storedMotion(), begun)
      << "the document now records the phone that resumed the capture rather than the sphere that "
         "was planned";

  // And from a version-2 document, which is replanned and then written back as version 3 with the
  // spec it carried: once upgraded, nothing replans it, so a device leaking in here stays.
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
  CaptureSessionManager third(planner, pose, quality, preview, third_camera, richer,
                              *store_with_sink, *projects, clock);
  ASSERT_TRUE(third.Resume(kProject).ok());
  ASSERT_TRUE(third.End().ok());
  auto upgraded = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(upgraded.ok());
  ASSERT_EQ(upgraded.value.rfind(stamp, 0), 0u) << "the version-2 document was not written back";
  EXPECT_EQ(storedMotion(), begun) << "replanned from a version-2 document";
}

TEST_F(ResumedSession, ASessionWorthResumingIsVisibleInTheProjectListing) {
  // The two halves of ADR 0036 meeting: this manager writes the session document, and
  // `ProjectManager::List` is what tells the page one is there without opening a camera to find
  // out. They agree on a key in a store they share and on nothing else - so a checkpoint written
  // under a name the listing does not look for would leave a captured sphere unoffered, with
  // both managers' own suites green. This is the only test that would notice.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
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
    // And in this tier: `Begin` emptied it under a new token and the checkpoint wrote that one, so
    // a page holding it offers this capture back (ADR 0083).
    EXPECT_FALSE(summary.sessionInAnotherTier) << "project " << summary.id.value;
  }
}

TEST_F(ResumedSession, ANewSessionEmptiesTheSpillTier) {
  // Frame identities restart at 1 in every process, and the tier does not (ADR 0030). A capture
  // that began against a tier still holding the last one's frames would hand its own frame 1 the
  // slot an abandoned frame 1 is sitting in — and the free list would hand it back later to a
  // read that succeeds. Emptying it at Begin is what keeps the identities this store is about to
  // issue unclaimed.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  ASSERT_GT(sink.HeldCount(), 0u) << "the arrangement never spilled anything to empty";

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Begin(kProject, Spec()).ok());

  EXPECT_EQ(sink.HeldCount(), 0u) << "the new capture began on top of the old one's frames";
}

TEST_F(ResumedSession, ResumingLeavesTheSpillTierAlone) {
  // The other half, and the one that makes the first half safe to write: a resume is the reason
  // the tier survives a reload at all, so a store that emptied it on the way in would destroy
  // exactly the frames it was opened to recover. `Clears()` rather than `HeldCount()`, because a
  // clear that ran and found nothing looks identical from the outside — and it is the call, not
  // its effect, that would be the bug here.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  const int clearsAfterCapture = sink.Clears();
  const size_t heldAfterCapture = sink.HeldCount();
  ASSERT_GT(heldAfterCapture, 0u);

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());

  EXPECT_EQ(sink.Clears(), clearsAfterCapture) << "the resume emptied the tier it came back for";
  EXPECT_EQ(sink.HeldCount(), heldAfterCapture);
}

TEST_F(ResumedSession, AnAbandonedSphereCannotBeHalfResumed) {
  // The pair, end to end, and the property that actually matters to somebody holding the phone:
  // after starting over, the old capture is gone in *both* respects. Begin empties the tier and
  // its Checkpoint replaces the project's session document in the same call, so there is no
  // moment at which the paperwork names frames the tier no longer has.
  //
  // This is the case the scope note in docs/06-roadmap.md is about — one unfinished sphere,
  // resumed by the person standing in the same spot. Two projects are a different question, and
  // this manager still cannot see another project's document to invalidate it — what closes that
  // case is the tier saying which capture it is holding, in
  // `RefusesADocumentFromACaptureTheTierNoLongerHolds` below (ADR 0035).
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Begin(kProject, Spec()).ok());
  const NodeId node = second.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(second.End().ok());

  auto third_store = NewStore();
  FakeCameraAccess third_camera(third_store);
  CaptureSessionManager third(planner, pose, quality, preview, third_camera, *sensor, *third_store,
                              *projects, clock);
  ASSERT_TRUE(third.Resume(kProject).ok());

  // Empty, not the old sphere's candidates: what came back describes the capture that started
  // over. A resume that produced the abandoned cell here would be pointing at pixels the Begin
  // above threw away.
  auto restored = third.Candidates(node);
  ASSERT_TRUE(restored.ok()) << restored.status.detail;
  EXPECT_TRUE(restored.value.empty()) << "the abandoned sphere came back without its pixels";

  // And the pixels went with the paperwork. Without this the test passes on the document alone —
  // Begin's Checkpoint replaces it either way — while the tier quietly keeps every frame of every
  // sphere the phone has ever abandoned. That is the disk half, and nothing else asserts it.
  EXPECT_EQ(sink.HeldCount(), 0u) << "the abandoned sphere's frames are still on the disk";
}

TEST_F(ResumedSession, BringsBackTheCandidatesAndTheBytesBehindThem) {
  // The reload case, and the last code-shaped item in Phase 1's exit criterion. A call comes in
  // mid-capture and the tab is evicted; coming back has to find the cells already captured *and*
  // the pixels behind them. Coverage without pixels would be worse than starting over — a map
  // that says done, pointing at frames nothing can ever build from.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);

  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  auto before = first.Candidates(node);
  ASSERT_TRUE(before.ok()) << before.status.detail;
  ASSERT_FALSE(before.value.empty());
  ASSERT_TRUE(first.End().ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);

  auto resumed = second.Resume(kProject);
  ASSERT_TRUE(resumed.ok()) << resumed.status.detail;

  auto after = second.Candidates(node);
  ASSERT_TRUE(after.ok()) << after.status.detail;
  ASSERT_EQ(after.value.size(), before.value.size());
  EXPECT_EQ(after.value.front().id.value, before.value.front().id.value);
  EXPECT_EQ(after.value.front().frame.id.value, before.value.front().frame.id.value);
  // Ranked order, not the order they were written down in: `Candidates` promises best-first, and
  // a restore that hands back its own document order would quietly replace the engine's answer.
  for (size_t i = 0; i < after.value.size(); ++i) {
    EXPECT_EQ(after.value[i].id.value, before.value[i].id.value) << "candidate " << i;
  }

  // The bytes, not only the paperwork. This is the assertion the whole feature is for: the frame
  // was allocated by a store that no longer exists, and pinning it here has to fault it in from
  // the sink under the identity the document carried.
  const FrameRef& frame = after.value.front().frame;
  auto pinned = second_store->Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  EXPECT_EQ(pinned.value.size(), static_cast<size_t>(frame.stride) * frame.height);
  EXPECT_TRUE(second_store->Release(frame).ok());
}

TEST_F(ResumedSession, AResumedCaptureIsSavedWithEveryCandidateItCameBackWith) {
  // A resume that restores everything can still write a document that names none of it, and the
  // photographs are then lost at the resume after that one. So the comparison is across two.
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
    CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor,
                                *first_store, *projects, clock);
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
    CaptureSessionManager next(planner, pose, quality, preview, next_camera, *sensor, *next_store,
                               *projects, clock);
    ASSERT_TRUE(next.Resume(kProject).ok());
    EXPECT_TRUE(everything(next, *next_store) == captured);
    ASSERT_TRUE(next.End().ok());
  }
}

TEST_F(ResumedSession, ComesBackFromASessionThatWasNeverEnded) {
  // The case the feature exists for, and the one a document written only by End would miss: a
  // tab evicted while the phone is still being pointed around never reaches End at all. What is
  // on disk has to be whatever was true at the last cell, not whatever a clean exit wrote.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  const size_t captured = first.Candidates(node).value.size();
  ASSERT_GT(captured, 0u);
  // And now the tab goes away. No End, no close, no chance to tidy up.

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());
  EXPECT_EQ(second.Candidates(node).value.size(), captured);
}

TEST_F(ResumedSession, DoesNotBringBackAFrameTheSessionNeverOwned) {
  // An offered frame is the caller's handle — a file import, a manual shutter — and this session
  // never spilled it, because cooling deliberately touches only its own (ADR 0023). So there is
  // nothing in the sink under that name, and writing it into the document would restore a
  // candidate whose first Pin fails: a cell claiming evidence it cannot produce. The handle went
  // away with the tab that owned it, and the honest restore is the one that says so by not
  // holding it.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  const size_t captured = first.Candidates(node).value.size();

  auto imported = first_store->Allocate(8, 8, PixelFormat::RGBA8);
  ASSERT_TRUE(imported.ok());
  ASSERT_TRUE(first.OfferFrame(node, imported.value, PoseSample{}).ok());
  ASSERT_EQ(first.Candidates(node).value.size(), captured + 1);
  ASSERT_TRUE(first.End().ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());

  auto restored = second.Candidates(node);
  ASSERT_TRUE(restored.ok()) << restored.status.detail;
  EXPECT_EQ(restored.value.size(), captured);
  // The property underneath the count: every candidate a resumed cell holds can produce its
  // pixels. A restored cell that cannot is the failure this whole feature exists to avoid.
  for (const Candidate& candidate : restored.value) {
    auto pinned = second_store->Pin(candidate.frame);
    EXPECT_TRUE(pinned.ok()) << "candidate " << candidate.id.value << ": " << pinned.status.detail;
    if (pinned.ok()) {
      EXPECT_TRUE(second_store->Release(candidate.frame).ok());
    }
  }
}

TEST_F(ResumedSession, ComesBackToTheSamePlanTheSessionWasCapturedAgainst) {
  // Node ids are indices into a tessellation, so a resumed session that replanned from whatever
  // the camera reports today would hand every restored candidate to a different cell if the
  // phone came back in another orientation. The plan the candidates were captured against is
  // part of the session, and it is stored rather than recomputed from the lens: as the plan's own
  // cells, since ADR 0077, and before that as the field of view it was replanned from.
  // The real tessellation, not the null one: a planner that ignores the field of view lays the same
  // plan from either lens, and could not tell the two apart.
  RingsCoveragePlannerEngine rings;
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(rings, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  CapturePlanSpec spec = Spec();
  spec.acceptanceConeDeg = 7.5;
  ASSERT_TRUE(first.Begin(kProject, spec).ok());
  const CapturePlan planned = first.GetPlan().value;
  ASSERT_TRUE(first.End().ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  // A different lens on the way back — a much wider field of view, which is the input the
  // tessellation is actually made from. A Resume that replanned from the camera in front of it
  // would come back with a coarser sphere and hand every restored candidate to another cell.
  CameraCapabilities wider = second_camera.Configured();
  wider.horizontalFovDeg = 110.0;
  wider.verticalFovDeg = 90.0;
  second_camera.SetCapabilities(wider);
  CaptureSessionManager second(rings, pose, quality, preview, second_camera, *sensor, *second_store,
                               *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());

  auto plan = second.GetPlan();
  ASSERT_TRUE(plan.ok()) << plan.status.detail;
  ASSERT_EQ(plan.value.nodes.size(), planned.nodes.size());
  for (size_t i = 0; i < plan.value.nodes.size(); ++i) {
    EXPECT_EQ(plan.value.nodes[i].id.value, planned.nodes[i].id.value) << "node " << i;
    EXPECT_DOUBLE_EQ(plan.value.nodes[i].acceptanceConeDeg, planned.nodes[i].acceptanceConeDeg);
  }
}

// Placed with the other resume machinery because it is the same fixture's arrangement, but the
// subject is Begin: what happens when the tier a new capture is about to reuse will not let go.
TEST_F(ResumedSession, ASessionDoesNotBeginOnATierThatWillNotEmpty) {
  // The direction of the failure is the decision, and it is the opposite of the usual one. Almost
  // everywhere else here a degraded device is carried — no sensor means vision-only, no sink means
  // no spill. Not this: beginning anyway would put the new capture's frames on top of a sphere
  // that is still on disk and still named by a document, under the identities that document
  // carries. Declining is recoverable; capturing over it is not.
  auto inner = NewStore();
  StubbornStore stubborn(inner, 0);
  FakeCameraAccess camera(inner);
  CaptureSessionManager manager(planner, pose, quality, preview, camera, *sensor, stubborn,
                                *projects, clock);
  stubborn.RefuseClear(true);

  EXPECT_FALSE(manager.Begin(kProject, Spec()).ok());

  // And the camera goes back. The lens has to be read before the plan can be made, so this
  // refusal is reachable only with the camera already open — and an indicator left lit for a
  // session that never started is the user watching the app watch them.
  EXPECT_FALSE(camera.IsOpen()) << "the refused Begin left the camera open";

  // Not half-begun either: the manager has no session, so the next attempt is a first attempt.
  EXPECT_FALSE(manager.GetPlan().ok());
  stubborn.RefuseClear(false);
  EXPECT_TRUE(manager.Begin(kProject, Spec()).ok());
}

TEST_F(ResumedSession, ASessionThatCannotBePlannedLeavesTheTierAlone) {
  // Ordering, stated as a test because it is invisible from the outside once it is right. The
  // clear is the one irreversible thing Begin does, so it goes after everything that can refuse:
  // a Begin that emptied the tier and *then* failed to plan would have destroyed a capture on its
  // way to doing nothing at all.
  auto inner = NewStore();
  StubbornStore stubborn(inner, 0);
  FakeCameraAccess camera(inner);

  CapturePlanSpec impossible = Spec();
  // A strategy the rings planner does not lay, which it refuses. It has to be a *real* planner: the
  // fixture's null one plans anything, so nothing would refuse and the assertion below would pass
  // against a Begin that clears first. And it has to be a field nothing before the planner reads:
  // the field of view is substituted from the camera when the spec leaves it unset, which the first
  // arrangement here did and began perfectly happily. Nothing reads the strategy but the planner,
  // so it stays the planner's refusal wherever a spec check sits; the code says which refused.
  impossible.strategy = TessellationStrategy::Geodesic;
  RingsCoveragePlannerEngine rings;
  CaptureSessionManager planned(rings, pose, quality, preview, camera, *sensor, stubborn, *projects,
                                clock);
  EXPECT_EQ(planned.Begin(kProject, impossible).status.code, StatusCode::Unsupported);

  EXPECT_EQ(stubborn.Clears(), 0) << "the tier was emptied for a session that never started";
}

bool second_store_pin(IFrameStoreAccess& store, const FrameRef& frame) {
  auto pinned = store.Pin(frame);
  if (!pinned.ok()) return false;
  return store.Release(frame).ok();
}

// A pose engine that will not start, so a resume can be made to fail *after* it has taken the
// frames back. Everything before that point has already happened by then, which is the state the
// test below is about.
class UnwillingPoseEngine final : public IPoseEngine {
 public:
  Result<PoseState> Initial(PoseMode, MotionCapability) override {
    return Err<PoseState>(StatusCode::SensorUnavailable, "test", "not starting today");
  }
  Result<PoseState> Integrate(const PoseState&, std::span<const ImuSample>) override {
    return Err<PoseState>(StatusCode::SensorUnavailable, "test", "not starting today");
  }
  Result<PoseSample> Correct(const FrameRef&, const FrameRef&, const PoseSample&) override {
    return Err<PoseSample>(StatusCode::SensorUnavailable, "test", "not starting today");
  }
  Result<double> Stability(std::span<const ImuSample>) override {
    return Err<double>(StatusCode::SensorUnavailable, "test", "not starting today");
  }
};

TEST_F(ResumedSession, AFailedRestoreLeavesTheCaptureWhereItWas) {
  // The frames a resume adopts are not the resume's to throw away. They are the capture, they are
  // still named by the document on disk, and `Forget` takes the sink's copy with it — so undoing
  // a half-finished restore by forgetting what it had taken would delete the user's sphere to
  // tidy up after a failure, and every later attempt would pin-fail against an empty file.
  //
  // Nothing is undone, and nothing needs to be: a frame the store has taken back under the
  // identity the document gave it is exactly the frame the next attempt asks for.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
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
    CaptureSessionManager attempt(planner, pose, quality, preview, failing_camera, *sensor,
                                  stubborn, *projects, clock);
    EXPECT_FALSE(attempt.Resume(kProject).ok());
  }

  // Straight into a second attempt, against the same store — which is what a page retrying gets,
  // since the store lives as long as the worker does.
  FakeCameraAccess second_camera(inner);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor, *inner,
                               *projects, clock);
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
  // The same property one step later: everything is adopted and then the pose engine refuses. The
  // frames are in the store by that point, and an attempt that walked them back would hit exactly
  // the destructive path above — while one that leaves them makes the retry cheaper, not broken.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto inner = NewStore();
  UnwillingPoseEngine unwilling;
  {
    FakeCameraAccess sulking(inner);
    CaptureSessionManager attempt(planner, unwilling, quality, preview, sulking, *sensor, *inner,
                                  *projects, clock);
    EXPECT_EQ(attempt.Resume(kProject).status.code, StatusCode::SensorUnavailable);
  }

  FakeCameraAccess second_camera(inner);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor, *inner,
                               *projects, clock);
  EXPECT_TRUE(second.Resume(kProject).ok());
}

TEST_F(ResumedSession, DoesNotAskForTheCameraForAResumeThatCannotHappen) {
  // Everything a resume needs to know before it can succeed is on disk: the document, the plan
  // that comes out of it, and whether the store will take the frames back. None of it needs a
  // camera — `Begin` opens one first only because the lens is an input to its plan, and Resume
  // has the lens in the document. So a resume that is going to fail must not have lit the
  // indicator and asked for permission on the way to failing.
  //
  // The failure driven here is the realistic one: a device whose OPFS handle did not open has a
  // store with no spill tier, which refuses every Adopt.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  MemoryFrameStoreAccess sinkless{1 << 22};
  FakeCameraAccess camera(std::make_shared<MemoryFrameStoreAccess>(1 << 22));
  CaptureSessionManager attempt(planner, pose, quality, preview, camera, *sensor, sinkless,
                                *projects, clock);

  EXPECT_FALSE(attempt.Resume(kProject).ok());
  EXPECT_EQ(camera.Opens(), 0);
}

TEST_F(ResumedSession, ASessionThatCannotBeReadIsNotReportedAsAbsent) {
  // `NotFound` says there is nothing to come back to. A read that failed has not said that, so the
  // store's own status comes back, and what the page shows names the store's failure rather than
  // an absence (ADR 0078).
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(first.End().ok());
  // Two codes, so an answer of the manager's own choosing cannot pass for the store's.
  for (const StatusCode code : {StatusCode::StorageQuotaExceeded, StatusCode::CodecFailure}) {
    projects->RefuseReadsOf(kSessionDocumentKey, code);
    auto second_store = NewStore();
    FakeCameraAccess second_camera(second_store);
    CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                                 *second_store, *projects, clock);
    const Result<SessionId> refused = second.Resume(kProject);
    EXPECT_EQ(refused.status.code, code) << refused.status.detail;
    EXPECT_EQ(second_camera.Opens(), 0);
  }
}

TEST_F(ResumedSession, WillNotResumeOverALiveSession) {
  // The same rule Begin has, for the same reason: replacing a live session drops its candidate
  // map with the frames still in the store and nothing left holding the handles.
  auto store_with_sink = NewStore();
  FakeCameraAccess fresh_camera(store_with_sink);
  CaptureSessionManager manager_(planner, pose, quality, preview, fresh_camera, *sensor,
                                 *store_with_sink, *projects, clock);
  ASSERT_TRUE(manager_.Begin(kProject, Spec()).ok());
  auto resumed = manager_.Resume(kProject);
  EXPECT_EQ(resumed.status.code, StatusCode::FailedPrecondition);
}

}  // namespace
}  // namespace sphanorama
