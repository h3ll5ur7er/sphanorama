#include "managers/capture_session_manager/capture_rig.h"

#include <limits>
#include <set>
#include <string>
#include <vector>

namespace sphanorama {
namespace {

// A pick on any cell of the plan, not just the first — a one-cell plan cannot tell the two apart.
TEST_F(CaptureSessionUnderPressure, ABeginStepsPastAPickOnTheLastCellOfThePlan) {
  Begin();
  const std::vector<CoverageNode> nodes = manager->GetPlan().value.nodes;
  ASSERT_GT(nodes.size(), 1u);
  ASSERT_TRUE(manager->End().ok());
  ASSERT_TRUE(projects->WriteDocument(kProject, SelectionDocumentKey(nodes.back().id), "1").ok());

  CaptureSessionManager fresh(rings, aiming, quality, preview, *camera, *sensor, *store,
                              *projects, clock);
  ASSERT_TRUE(fresh.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(fresh);
  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(FireBurstOn(fresh, clock, node, burst).ok());
  for (const Candidate& candidate : fresh.Candidates(node).value) {
    EXPECT_NE(candidate.id.value, 1u) << "a picked identity was issued to another frame";
  }
}

TEST_F(ResumedSession, NeverMintsACandidateIdentityTheDocumentAlreadyUsed) {
  // The counter and the candidates are two statements about the same session, and only the
  // candidates are acted on. A counter that has fallen behind them — a write torn between the
  // candidate lines and the session line — would have the next burst issue ids that name frames
  // the cell is already holding, and a cell with two candidates under one id has two frames as
  // far as everything downstream can tell.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  const std::vector<Candidate> before = first.Candidates(node).value;
  ASSERT_FALSE(before.empty());
  ASSERT_TRUE(first.End().ok());

  auto written = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(written.ok());
  ASSERT_TRUE(projects->WriteDocument(
      kProject, "session", SetField(written.value, "session", 2, "1")).ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());
  ASSERT_TRUE(FireBurstOn(second, clock, node, BurstSpec{}).ok());

  std::set<uint64_t> seen;
  for (const Candidate& candidate : second.Candidates(node).value) {
    EXPECT_TRUE(seen.insert(candidate.id.value).second)
        << "candidate " << candidate.id.value << " was issued twice";
  }
  // And the restored ones are still there rather than having been written over.
  EXPECT_GT(second.Candidates(node).value.size(), before.size());
}

// A pick past the document's counter — one an earlier build's door recorded, which checked
// nothing, or an edited one; `SetSelection` takes no such pick now — names an identity the counter
// never stepped past, and a resume restarting from that counter would issue it again — to a frame
// nobody picked, which a build would then honour as the pick (ADR 0070).
TEST_F(ResumedSession, NeverMintsACandidateIdentityAPickAlreadyNames) {
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  SessionDocument document;
  ASSERT_TRUE(DecodeSessionDocument(written.value, document));
  const uint64_t unseen = document.nextCandidate;
  ASSERT_TRUE(projects->WriteDocument(kProject, SelectionDocumentKey(node),
                                      std::to_string(unseen)).ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());
  ASSERT_TRUE(FireBurstOn(second, clock, node, BurstSpec{}).ok());
  for (const Candidate& candidate : second.Candidates(node).value) {
    EXPECT_NE(candidate.id.value, unseen) << "a picked identity was issued to another frame";
  }
}

// A new capture on a project keeps the picks the old one recorded — nothing deletes a document —
// and its counter restarts in a new tab, so it would otherwise issue the ids those picks name.
TEST_F(ResumedSession, ABeginNeverMintsACandidateIdentityAPickAlreadyNames) {
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(first.End().ok());
  ASSERT_TRUE(projects->WriteDocument(kProject, SelectionDocumentKey(node), "1").ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(second, clock, node, BurstSpec{}).ok());
  for (const Candidate& candidate : second.Candidates(node).value) {
    EXPECT_NE(candidate.id.value, 1u) << "a picked identity was issued to another frame";
  }
}

// Only an absent pick is no pick: one that cannot be read may name the very identity the counter
// is about to issue, so neither door opens on it — and neither opens the camera first.
TEST_F(ResumedSession, APickThatCannotBeReadRefusesBothDoors) {
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  projects->RefuseReadsOf(SelectionDocumentKey(node));

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  EXPECT_EQ(second.Resume(kProject).status.code, StatusCode::StorageQuotaExceeded);
  EXPECT_EQ(second_camera.Opens(), 0);
  EXPECT_EQ(second.Begin(kProject, Spec()).status.code, StatusCode::StorageQuotaExceeded);
  EXPECT_FALSE(second_camera.IsOpen()) << "a refused Begin left the camera open";
}

// No counter can step past the largest identity, so no capture can have issued it — and a document
// naming one would leave the counter wrapped to zero, below every candidate it holds.
TEST_F(ResumedSession, RefusesADocumentCarryingTheLargestIdentity) {
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  const std::string tampered = SetField(written.value, "candidate", 1,
                                        std::to_string(std::numeric_limits<uint64_t>::max()));
  ASSERT_NE(tampered, written.value);
  SessionDocument document;
  EXPECT_FALSE(DecodeSessionDocument(tampered, document));
  EXPECT_FALSE(ParseSelectionDocument(std::to_string(std::numeric_limits<uint64_t>::max())));
  // Nor any the page could not name exactly: an identity crosses to it as a double.
  const std::string past = std::to_string(uint64_t{1} << 53);
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "candidate", 1, past), document));
  // A pick is stepped past, so it needs the headroom `Resume` does: below 2^52.
  EXPECT_FALSE(ParseSelectionDocument(std::to_string(uint64_t{1} << 52)));
  EXPECT_TRUE(ParseSelectionDocument(std::to_string((uint64_t{1} << 52) - 1)));
  // The same for the other identities the document carries: past 2^53 the page and the spill sink
  // would see a frame or a session as its neighbour.
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "candidate", 3, past), document));
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "session", 1, past), document));
  // A reader accepts every identity a counter may issue, up to the last below 2^53.
  const std::string last = std::to_string((uint64_t{1} << 53) - 1);
  EXPECT_TRUE(DecodeSessionDocument(SetField(written.value, "candidate", 3, last), document));
  EXPECT_TRUE(DecodeSessionDocument(SetField(written.value, "session", 1, last), document));
}

// A pick no counter can step past is one no counter will reach either, and stepping past it would
// leave this capture — and every later one in the tab — unable to take a frame. Written underneath
// the manager, since `SetSelection` takes only a candidate a capture issued: these are edited picks.
// Stepped past one well inside the bound, the capture resumes. Stepped past one short of it, the
// next identity issued is the bound `Resume` refuses — the cost ADR 0070 names — and what it wrote
// is still a document a build reads.
TEST_F(ResumedSession, APickAtTheTopOfTheRangeLeavesTheCaptureAbleToTakeFrames) {
  auto store_with_sink = NewStore();
  FakeCameraAccess camera(store_with_sink);
  CaptureSessionManager manager(planner, pose, quality, preview, camera, *sensor, *store_with_sink,
                                *projects, clock);
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = manager.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(manager.End().ok());
  // A pick well inside the bound, the last a counter is stepped past and the first it is not, and
  // picks that leave fewer identities than a burst takes, each of which, stepped past, left no burst
  // able to finish.
  const uint64_t top = uint64_t{1} << 53;
  // The one short of the bound last: the counter it moves is the tab's, so every capture after it
  // here would start where it left off.
  struct Pick { uint64_t value; bool resumes; };
  for (const auto& [pick, resumes] : {Pick{uint64_t{1} << 51, true}, Pick{uint64_t{1} << 52, true},
                                      Pick{top - 5, true}, Pick{top - 2, true},
                                      Pick{top - 1, true}, Pick{(uint64_t{1} << 52) - 1, false}}) {
    ASSERT_TRUE(projects->WriteDocument(kProject, SelectionDocumentKey(node),
                                        std::to_string(pick)).ok());
    ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
    EXPECT_TRUE(FireBurstOn(manager, clock, node, BurstSpec{}).ok()) << "pick " << pick;
    EXPECT_FALSE(manager.Candidates(node).value.empty()) << "pick " << pick;
    for (const Candidate& candidate : manager.Candidates(node).value) {
      EXPECT_LT(candidate.id.value, top) << "pick " << pick << " issued " << candidate.id.value;
    }
    ASSERT_TRUE(manager.End().ok());
    auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
    ASSERT_TRUE(written.ok());
    SessionDocument document;
    EXPECT_TRUE(DecodeSessionDocument(written.value, document)) << "pick " << pick;
    if (!resumes) continue;
    // And what it wrote is a document a reload resumes.
    auto store = NewStore();
    FakeCameraAccess fresh_camera(store);
    CaptureSessionManager fresh(planner, pose, quality, preview, fresh_camera, *sensor, *store,
                                *projects, clock);
    auto resumed = fresh.Resume(kProject);
    EXPECT_TRUE(resumed.ok()) << "pick " << pick << ": " << resumed.status.detail;
    if (resumed.ok()) { EXPECT_TRUE(fresh.End().ok()); }
  }
}

// The review strip's door takes every frame a capture issued and no identity none did. A pick of
// one nobody issued stepped the tab's counter past it, onto identities this door then refused — on
// this project and every later one in the tab.
TEST_F(ResumedSession, EveryCandidateACaptureIssuedCanBePickedAndNoUnissuedOneCan) {
  auto store_with_sink = NewStore();
  FakeImageCodecAccess codec(store_with_sink);
  FakeExportAccess exporter;
  ProjectManager picker{*projects, *store_with_sink, codec, exporter};
  FakeCameraAccess camera(store_with_sink);
  CaptureSessionManager manager(planner, pose, quality, preview, camera, *sensor, *store_with_sink,
                                *projects, clock);
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = manager.GetPlan().value.nodes.front().id;
  for (const uint64_t unissued : {(uint64_t{1} << 51) - 1, (uint64_t{1} << 52) - 1}) {
    EXPECT_EQ(picker.SetSelection(kProject, node, CandidateId{unissued}).code,
              StatusCode::InvalidArgument) << unissued;
  }
  ASSERT_TRUE(FireBurstOn(manager, clock, node, BurstSpec{}).ok());
  ASSERT_FALSE(manager.Candidates(node).value.empty());
  std::set<uint64_t> earlier;
  for (const Candidate& candidate : manager.Candidates(node).value) {
    EXPECT_TRUE(picker.SetSelection(kProject, node, candidate.id).ok()) << candidate.id.value;
    earlier.insert(candidate.id.value);
  }
  // Nor the very next identity, which nothing has issued yet: the door stops at the counter.
  EXPECT_EQ(picker.SetSelection(kProject, node, CandidateId{*earlier.rbegin() + 1}).code,
            StatusCode::InvalidArgument);
  ASSERT_TRUE(manager.End().ok());

  // A pick below the counter moves it nowhere: a capture begun after one, on the same project,
  // issues none of the identities the first did.
  ASSERT_TRUE(picker.SetSelection(kProject, node, CandidateId{*earlier.begin()}).ok());
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(manager, clock, node, BurstSpec{}).ok());
  for (const Candidate& candidate : manager.Candidates(node).value) {
    EXPECT_EQ(earlier.count(candidate.id.value), 0u) << "reissued " << candidate.id.value;
  }
  ASSERT_TRUE(manager.End().ok());

  constexpr ProjectId kOther{2};
  ASSERT_TRUE(projects->WriteDocument(kOther, "title", "another").ok());
  ASSERT_TRUE(manager.Begin(kOther, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(manager, clock, node, BurstSpec{}).ok());
  ASSERT_FALSE(manager.Candidates(node).value.empty());
  for (const Candidate& candidate : manager.Candidates(node).value) {
    EXPECT_TRUE(picker.SetSelection(kOther, node, candidate.id).ok()) << candidate.id.value;
  }
}

// A second capture in the same tab carries the counter on, so it hands the page no identity the
// first one already did — a late pick for the first would otherwise name a frame of the second.
TEST_F(ResumedSession, ASecondCaptureInOneTabIssuesNoIdentityTheFirstDid) {
  auto store_with_sink = NewStore();
  FakeCameraAccess camera(store_with_sink);
  CaptureSessionManager manager(planner, pose, quality, preview, camera, *sensor, *store_with_sink,
                                *projects, clock);
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = manager.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(manager, clock, node, BurstSpec{}).ok());
  std::set<uint64_t> earlier;
  for (const Candidate& candidate : manager.Candidates(node).value) earlier.insert(candidate.id.value);
  ASSERT_FALSE(earlier.empty());
  ASSERT_TRUE(manager.End().ok());

  constexpr ProjectId kOther{2};
  ASSERT_TRUE(projects->WriteDocument(kOther, "title", "another").ok());
  ASSERT_TRUE(manager.Begin(kOther, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(manager, clock, node, BurstSpec{}).ok());
  ASSERT_FALSE(manager.Candidates(node).value.empty());
  for (const Candidate& candidate : manager.Candidates(node).value) {
    EXPECT_EQ(earlier.count(candidate.id.value), 0u) << "candidate " << candidate.id.value;
  }
}

// A counter is stepped past a stored identity only where half the range is left above it, which no
// capture comes near issuing. Nearer the top, the counter could issue into what the reader refuses,
// so `Resume` refuses the document instead. One within the bound resumes and captures, and what that
// capture writes a build can read. Whether a reload can resume it too depends on how near the bound
// it started: from well inside it, it can, and from one short of the bound — which only an edited
// document holds — the next identity issued is the bound, which it refuses.
TEST_F(ResumedSession, AResumeStepsPastNoIdentityThatLeavesNoHeadroom) {
  // The session, a candidate and a frame, each one short of the bound and at it — and the candidate
  // counter, which may stand one past the largest identity it would have issued. The values two
  // review rounds reproduced with, just below the reader's own bound. And a counter well inside the
  // bound, with the candidate it went on to issue, where a reload resumes what it wrote.
  struct Case { std::string tag; size_t field; uint64_t value; bool headroom; bool resumesAgain; };
  const uint64_t bound = uint64_t{1} << 52;
  const uint64_t picked = uint64_t{1} << 51;
  const uint64_t top = (uint64_t{1} << 53) - 1;
  const std::vector<Case> cases = {
      {"session", 1, bound - 1, true, false},   {"session", 1, bound, false, false},
      {"session", 1, top, false, false},        {"candidate", 1, bound - 1, true, false},
      {"candidate", 1, bound, false, false},    {"candidate", 3, bound - 1, true, false},
      {"candidate", 3, bound, false, false},    {"candidate", 3, top, false, false},
      {"session", 2, bound, true, false},       {"session", 2, bound + 1, false, false},
      {"session", 2, picked, true, true},       {"candidate", 1, picked, true, true},
  };
  for (const auto& [tag, field, value, headroom, resumesAgain] : cases) {
    SCOPED_TRACE(tag + " field " + std::to_string(field) + " = " + std::to_string(value));
    // A capture of its own each time: the follow-up `Begin` below empties the tier.
    auto first_store = NewStore();
    FakeCameraAccess first_camera(first_store);
    CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor,
                                *first_store, *projects, clock);
    ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
    const NodeId node = first.GetPlan().value.nodes.front().id;
    ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
    ASSERT_TRUE(first.End().ok());
    auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
    ASSERT_TRUE(written.ok());
    ASSERT_TRUE(projects->WriteDocument(kProject, kSessionDocumentKey,
                                        SetField(written.value, tag, field, std::to_string(value)))
                    .ok());

    auto store = NewStore();
    FakeCameraAccess camera(store);
    CaptureSessionManager manager(planner, pose, quality, preview, camera, *sensor, *store,
                                  *projects, clock);
    auto resumed = manager.Resume(kProject);
    if (!headroom) {
      EXPECT_EQ(resumed.status.code, StatusCode::Unsupported);
      // Before anything with a side effect: no camera, and no counter stepped — the store's survives
      // even `Clear`, so a frame adopted on the way to refusing would leave every later capture in
      // the tab issuing what `Resume` refuses.
      EXPECT_EQ(camera.Opens(), 0);
      constexpr ProjectId kOther{2};
      ASSERT_TRUE(projects->WriteDocument(kOther, "title", "another").ok());
      ASSERT_TRUE(manager.Begin(kOther, Spec()).ok());
      EXPECT_TRUE(FireBurstOn(manager, clock, node, BurstSpec{}).ok());
      ASSERT_TRUE(manager.End().ok());
      auto other_store = NewStore();
      FakeCameraAccess other_camera(other_store);
      CaptureSessionManager other(planner, pose, quality, preview, other_camera, *sensor,
                                  *other_store, *projects, clock);
      auto reloaded = other.Resume(kOther);
      EXPECT_TRUE(reloaded.ok()) << reloaded.status.detail;
      if (reloaded.ok()) { EXPECT_TRUE(other.End().ok()); }
      continue;
    }
    ASSERT_TRUE(resumed.ok()) << resumed.status.detail;
    EXPECT_TRUE(FireBurstOn(manager, clock, node, BurstSpec{}).ok());
    ASSERT_TRUE(manager.End().ok());
    // And a capture begun after it, whose session and frames follow on from the stepped counters.
    ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
    EXPECT_TRUE(FireBurstOn(manager, clock, node, BurstSpec{}).ok());
    ASSERT_TRUE(manager.End().ok());
    auto rewritten = projects->ReadDocument(kProject, kSessionDocumentKey);
    ASSERT_TRUE(rewritten.ok());
    SessionDocument document;
    EXPECT_TRUE(DecodeSessionDocument(rewritten.value, document));
    if (!resumesAgain) continue;
    auto again_store = NewStore();
    FakeCameraAccess again_camera(again_store);
    CaptureSessionManager again(planner, pose, quality, preview, again_camera, *sensor,
                                *again_store, *projects, clock);
    auto reloaded = again.Resume(kProject);
    EXPECT_TRUE(reloaded.ok()) << reloaded.status.detail;
    if (reloaded.ok()) { EXPECT_TRUE(again.End().ok()); }
  }
}

// The counter a pick moved — one past the document's counter, written underneath the manager as an
// earlier build's door or an edit could — is written down at once: behind it, a build started before
// the next burst reads the pick as newer than the document and refuses, while the strip shows the
// ranking in force.
TEST_F(ResumedSession, AResumeWritesDownACounterAPickMoved) {
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  SessionDocument before;
  ASSERT_TRUE(DecodeSessionDocument(written.value, before));
  const uint64_t unseen = before.nextCandidate;
  ASSERT_TRUE(projects->WriteDocument(kProject, SelectionDocumentKey(node),
                                      std::to_string(unseen)).ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());
  auto rewritten = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(rewritten.ok());
  SessionDocument after;
  ASSERT_TRUE(DecodeSessionDocument(rewritten.value, after));
  EXPECT_GT(after.nextCandidate, unseen);
}

}  // namespace
}  // namespace sphanorama
