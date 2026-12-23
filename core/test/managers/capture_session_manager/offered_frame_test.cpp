#include "managers/capture_session_manager/capture_rig.h"

#include <limits>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <vector>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, AnOfferedFrameThatCannotBeScoredIsRefusedRatherThanAccepted) {
  // Same reasoning, except the frame belongs to the caller — so it is reported, not forgotten.
  RefusingFrameQualityEngine refusing;
  CaptureSessionManager manager(planner, pose, refusing, preview, *camera, *sensor, *store,
                                *projects, clock);
  ASSERT_TRUE(manager.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(manager);

  auto frame = store->Allocate(4, 4, PixelFormat::RGBA8);
  ASSERT_TRUE(frame.ok());
  // A pose the solve would refuse is refused at the door, before anything is scored: the pose's
  // code, not the quality engine's. Scoring first would re-heat a cooled cell on every broken offer.
  PoseSample broken;
  broken.confidence = 1.5;
  EXPECT_EQ(manager.OfferFrame(node, frame.value, broken).status.code,
            StatusCode::InvalidArgument);

  auto verdict = manager.OfferFrame(node, frame.value, PoseSample{});
  EXPECT_EQ(verdict.status.code, StatusCode::ComputeUnavailable);
  EXPECT_TRUE(manager.Candidates(node).value.empty());
  // Not forgotten: the caller passed it in and still owns it.
  EXPECT_TRUE(store->ResidencyOf(frame.value).ok());
}

TEST_F(CaptureSession, AnOfferedPoseTheSolveWouldRefuseIsRefusedAtTheDoor) {
  // `Refine` refuses such a pose as a prior (ADR 0065). Accepted here, it would be covered and
  // ranked, and refuse any solve built from this session's candidates, a component away.
  Begin();
  const NodeId node = FirstNode();
  auto frame = store->Allocate(4, 4, PixelFormat::RGBA8);
  ASSERT_TRUE(frame.ok());

  PoseSample outOfRange;
  outOfRange.confidence = 1.5;
  PoseSample notARotation;
  notARotation.orientation = Quat{0, 0, 0, 0};
  notARotation.confidence = 1.0;
  for (const PoseSample& pose : {outOfRange, notARotation}) {
    const Result<FrameVerdict> verdict = manager->OfferFrame(node, frame.value, pose);
    EXPECT_EQ(verdict.status.code, StatusCode::InvalidArgument);
    EXPECT_NE(verdict.status.detail.find("pose"), std::string::npos) << verdict.status.detail;
    EXPECT_TRUE(manager->Candidates(node).value.empty());
  }
  // Not forgotten: the caller passed it in and still owns it.
  EXPECT_TRUE(store->ResidencyOf(frame.value).ok());
  // An unanchored pose is not a defect, and is accepted as before — and so is every well-formed
  // anchored one, down to the least confidence above zero: the door has two sides.
  EXPECT_TRUE(manager->OfferFrame(node, frame.value, PoseSample{}).ok());
  for (const double confidence : {std::numeric_limits<double>::denorm_min(), 0.5, 1.0}) {
    PoseSample anchored;
    anchored.confidence = confidence;
    auto another = store->Allocate(4, 4, PixelFormat::RGBA8);
    ASSERT_TRUE(another.ok());
    const Result<FrameVerdict> verdict = manager->OfferFrame(node, another.value, anchored);
    EXPECT_TRUE(verdict.ok()) << confidence << ": " << verdict.status.detail;
  }
}

TEST_F(CaptureSession, AFrameOfferedDuringABurstSurvivesThatBurstRollingBack) {
  // OfferFrame's frames belong to the caller, and forgetting someone else's handle is the worse
  // bug — its own comment says so. An index into the cell was not an ownership boundary, because
  // an offer lands in the same vector; the burst's frames are held apart from it instead.
  RefusingFrameQualityEngine refusing;
  CaptureOrderQualityEngine scoring;
  Begin();
  const NodeId node = FirstNode();

  auto offered = store->Allocate(4, 4, PixelFormat::RGBA8);
  ASSERT_TRUE(offered.ok());
  ASSERT_TRUE(manager->OfferFrame(node, offered.value, PoseSample{}).ok());
  ASSERT_EQ(manager->Candidates(node).value.size(), 1u);

  // A burst over the same cell that then fails to score, taking its own frames back with it.
  BurstSpec burst;
  burst.frameCount = 2;
  ASSERT_TRUE(manager->ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // past the settle, so the tick below reaches the camera
  ASSERT_TRUE(camera->StopPreview().ok());   // the next peek fails, abandoning the burst
  EXPECT_FALSE(manager->OnMotion({}).ok());

  auto survivors = manager->Candidates(node);
  ASSERT_TRUE(survivors.ok());
  ASSERT_EQ(survivors.value.size(), 1u) << "the offered frame went with the burst";
  EXPECT_EQ(survivors.value.front().frame.id.value, offered.value.id.value);
  // And it is still in the store, not forgotten on someone else's behalf.
  EXPECT_TRUE(store->ResidencyOf(offered.value).ok());
}

TEST_F(CaptureSessionUnderPressure, AnOfferedFrameIsNotCooledByALaterBurst) {
  // The cell is not an ownership boundary. `OfferFrame` appends the caller's own candidate to the
  // same vector a burst commits into, so cooling the vector wholesale demotes a handle the
  // manager never owned — and the caller's next Pin then faults from a sink it does not know
  // exists, or is refused at a ceiling it has no way to see.
  //
  // The manager's own comment on `pending_` says exactly this about a rollback mark. The same
  // vector, the same reason, one line further down.
  Begin();
  const NodeId node = AimedNode(*manager);

  auto borrowed = store->Allocate(8, 8, PixelFormat::RGBA8);
  ASSERT_TRUE(borrowed.ok());
  ASSERT_TRUE(manager->OfferFrame(node, borrowed.value, PoseSample{}).ok());

  BurstSpec burst;
  burst.frameCount = 3;
  ASSERT_TRUE(FireBurst(node, burst).ok());

  EXPECT_NE(store->ResidencyOf(borrowed.value).value, Residency::Spilled)
      << "a frame the caller still owns was sent to the sink";
  // And the burst's own frames still went, so this is not the policy being switched off.
  const std::vector<Candidate> captured = manager->Candidates(node).value;
  ASSERT_EQ(captured.size(), 4u);
  int spilled = 0;
  for (const auto& candidate : captured) {
    if (store->ResidencyOf(candidate.frame).value == Residency::Spilled) ++spilled;
  }
  EXPECT_EQ(spilled, 3);
}

// Reads pixels the way the real engine does, and then refuses — at whichever of the two doors a
// test asks for. Both refusals are contract behaviour rather than contrivance: `Score` may fail
// after it has measured the siblings for exposure agreement, and `Rank` may fail on a set it
// cannot order. Without something that produces them, `OfferFrame`'s cooling on those paths could
// be deleted with every test still green, which is the definition of a line nobody is holding.
class ReadsThenRefusesQualityEngine final : public IFrameQualityEngine {
 public:
  explicit ReadsThenRefusesQualityEngine(IFrameStoreAccess& frames) : real_(frames) {}

  // Flipped after the burst that sets the scene, so the same engine can capture honestly first.
  bool refuseScoring = false;
  bool refuseRanking = false;

  Result<QualityScore> Score(const FrameRef& frame, const PoseSample& pose,
                             const NodeContext& context) override {
    // Delegated first, so the siblings are genuinely read — the failure has to arrive *after*
    // the faulting-in, or it proves nothing about what the caller does on the way out.
    auto scored = real_.Score(frame, pose, context);
    if (refuseScoring) {
      return Err<QualityScore>(StatusCode::Internal, "test", "refused after reading the siblings");
    }
    return scored;
  }

  Result<std::vector<CandidateId>> Rank(std::span<const Candidate> candidates,
                                        const SelectionPolicy& policy) override {
    if (refuseRanking) {
      return Err<std::vector<CandidateId>>(StatusCode::Internal, "test", "refused to rank");
    }
    return real_.Rank(candidates, policy);
  }

 private:
  SharpnessFrameQualityEngine real_;
};

TEST_F(CaptureSessionUnderPressure, AnOfferIntoACapturedCellCoolsWhatItFaultedIn) {
  // The third door onto the same leak, and the one nothing was watching. `Score` measures every
  // sibling for exposure agreement, each measurement `Pin`s, and `Pin` faults a `Spilled` frame
  // back into the heap and leaves it `HeapEncoded` — so an offer into an already-captured cell
  // re-heats the whole cell. `Cool` has exactly one call site, inside `Disarm`, and `Disarm`
  // returns immediately unless a burst is firing: `OfferFrame` never arms one, so nothing sent
  // them back down.
  //
  // The existing offer tests all offer *before* the burst, when there is nothing spilled to
  // fault in, which is why the order that leaks had no test. And the offered frame itself is the
  // caller's: it stays in the heap, because changing the residency of a borrowed handle is the
  // surprise `Cool` already declines to spring.
  SharpnessFrameQualityEngine sharp{*store};
  CaptureSessionManager real(rings, aiming, sharp, preview, *camera, *sensor, *store, *projects,
                             clock);
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(real);
  ASSERT_TRUE(FireBurstOn(real, clock, node, burst).ok());
  ASSERT_EQ(store->Budget().value.heapUsedBytes, 0) << "the burst never left the heap";

  auto imported = store->Allocate(32, 24, PixelFormat::RGBA8);
  ASSERT_TRUE(imported.ok());
  ASSERT_EQ(real.OfferFrame(node, imported.value, PoseSample{}).value, FrameVerdict::Accepted);

  for (const auto& candidate : real.Candidates(node).value) {
    if (candidate.frame.id.value == imported.value.id.value) continue;
    EXPECT_EQ(store->ResidencyOf(candidate.frame).value, Residency::Spilled)
        << "an offer faulted a captured cell back into the heap and left it there";
  }
  // The caller's frame, and only the caller's frame.
  EXPECT_NE(store->ResidencyOf(imported.value).value, Residency::Spilled)
      << "a borrowed frame was spilled out from under its owner";
  EXPECT_EQ(store->Budget().value.heapUsedBytes, kPreviewFrameBytes);
}

TEST_F(CaptureSessionUnderPressure, AnOfferRefusedByScoringStillCoolsWhatItFaultedIn) {
  // The refusal paths out of `OfferFrame` leave the same mess as the success path, because the
  // faulting-in has already happened by the time the engine says no. A rollback that puts the
  // cell's *contents* back and not its residency is only half a rollback.
  ReadsThenRefusesQualityEngine engine{*store};
  CaptureSessionManager real(rings, aiming, engine, preview, *camera, *sensor, *store, *projects,
                             clock);
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(real);
  ASSERT_TRUE(FireBurstOn(real, clock, node, burst).ok());
  ASSERT_EQ(store->Budget().value.heapUsedBytes, 0);

  engine.refuseScoring = true;
  auto imported = store->Allocate(32, 24, PixelFormat::RGBA8);
  ASSERT_TRUE(imported.ok());
  EXPECT_FALSE(real.OfferFrame(node, imported.value, PoseSample{}).ok());

  for (const auto& candidate : real.Candidates(node).value) {
    EXPECT_EQ(store->ResidencyOf(candidate.frame).value, Residency::Spilled);
  }
  EXPECT_EQ(store->Budget().value.heapUsedBytes, kPreviewFrameBytes)
      << "only the caller's own frame should still be resident";
}

TEST_F(CaptureSessionUnderPressure, AnOfferRefusedByRankingStillCoolsWhatItFaultedIn) {
  // The second door. `Score` succeeded here, so every sibling was read and is in the heap; the
  // cell is rolled back by `pop_back` and the residency has to come back with it.
  ReadsThenRefusesQualityEngine engine{*store};
  CaptureSessionManager real(rings, aiming, engine, preview, *camera, *sensor, *store, *projects,
                             clock);
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(real);
  ASSERT_TRUE(FireBurstOn(real, clock, node, burst).ok());
  ASSERT_EQ(store->Budget().value.heapUsedBytes, 0);

  engine.refuseRanking = true;
  auto imported = store->Allocate(32, 24, PixelFormat::RGBA8);
  ASSERT_TRUE(imported.ok());
  EXPECT_FALSE(real.OfferFrame(node, imported.value, PoseSample{}).ok());

  const std::vector<Candidate> cell = real.Candidates(node).value;
  ASSERT_EQ(cell.size(), 3u) << "the refused offer was left in the cell";
  for (const auto& candidate : cell) {
    EXPECT_EQ(store->ResidencyOf(candidate.frame).value, Residency::Spilled);
  }
  EXPECT_EQ(store->Budget().value.heapUsedBytes, kPreviewFrameBytes)
      << "only the caller's own frame should still be resident";
}

TEST_F(CaptureSession, AnOfferedFrameTakesItsPlaceInTheRankingRatherThanTheEnd) {
  // An imported frame is evidence like any other and may be the best of the set. Appending it
  // unranked would put a better frame behind worse ones for the rest of the session.
  ReversedQualityEngine reversed;
  CaptureSessionManager ranked(planner, pose, reversed, preview, *camera, *sensor, *store,
                               *projects, clock);
  ASSERT_TRUE(ranked.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 2;
  const NodeId node = ranked.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(ranked, clock, node, burst).ok());

  auto imported = store->Allocate(8, 8, PixelFormat::RGBA8);
  ASSERT_TRUE(imported.ok());
  ASSERT_TRUE(ranked.OfferFrame(node, imported.value, PoseSample{}).ok());

  const std::vector<Candidate> strip = ranked.Candidates(node).value;
  ASSERT_EQ(strip.size(), 3u);
  // Last to arrive, so first under this ranking — which is the point: position is the ranking's
  // to decide, not arrival's.
  EXPECT_EQ(strip[0].frame.id.value, imported.value.id.value);
}

// An offered frame is ranked into the cell and can push one of its burst's frames out, which the
// store then forgets — so the document has to stop naming it there and then, not at the next burst.
TEST_F(CaptureSession, AFramePushedOutByAnOfferIsNoLongerWrittenDown) {
  ReversedQualityEngine reversed;
  CaptureSessionManager ranked(planner, pose, reversed, preview, *camera, *sensor, *store,
                               *projects, clock);
  ASSERT_TRUE(ranked.Begin(kProject, Spec()).ok());
  const NodeId node = ranked.GetPlan().value.nodes.front().id;
  // Bursts until the cell stops growing, so the offer has to push something out.
  BurstSpec burst;
  burst.frameCount = 5;
  size_t held = 0;
  for (int retake = 0; retake < 4; ++retake) {
    ASSERT_TRUE(FireBurstOn(ranked, clock, node, burst).ok()) << "burst " << retake;
    held = ranked.Candidates(node).value.size();
  }
  auto imported = store->Allocate(8, 8, PixelFormat::RGBA8);
  ASSERT_TRUE(imported.ok());
  ASSERT_TRUE(ranked.OfferFrame(node, imported.value, PoseSample{}).ok());
  ASSERT_EQ(ranked.Candidates(node).value.size(), held) << "the offer did not push anything out";

  std::set<uint64_t> holding;
  for (const Candidate& candidate : ranked.Candidates(node).value) {
    holding.insert(candidate.id.value);
  }
  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  SessionDocument document;
  ASSERT_TRUE(DecodeSessionDocument(written.value, document));
  for (const Candidate& candidate : document.candidates) {
    if (candidate.node != node) continue;
    EXPECT_EQ(holding.count(candidate.id.value), 1u)
        << "the document still names candidate " << candidate.id.value;
  }
}

TEST_F(CaptureSession, AnOfferThatCannotBeRankedLeavesTheCellAlone) {
  // Symmetric with the burst path, which rolls back a set nobody could rank. A cell holding a
  // candidate the selection engine has already failed on is worse than a rejected offer: the
  // failure is invisible and the strip is in an order nothing chose.
  ReversedQualityEngine reversed;
  CaptureSessionManager ranked(planner, pose, reversed, preview, *camera, *sensor, *store,
                               *projects, clock);
  ASSERT_TRUE(ranked.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 2;
  const NodeId node = ranked.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(ranked, clock, node, burst).ok());

  auto imported = store->Allocate(8, 8, PixelFormat::RGBA8);
  ASSERT_TRUE(imported.ok());
  reversed.FailRanking(true);
  EXPECT_FALSE(ranked.OfferFrame(node, imported.value, PoseSample{}).ok());
  EXPECT_EQ(ranked.Candidates(node).value.size(), 2u);
}

TEST_F(ResumedSession, ACandidatePoseOfferFrameWouldRefuseIsRestoredUnanchored) {
  // The document is a door a pose comes in by, like `OfferFrame`, and a burst's candidate is written
  // back by every checkpoint, so a pose restored as it stands would refuse every `Refine` built
  // from the capture. Refusing the document instead cost the whole sphere: the page reads a refused
  // document as one a later build can open, and the one button it leaves clears the tier. So the
  // frame is kept and only the claim is dropped — the pose comes back unanchored, which is what a
  // pose nobody measured already is (ADR 0065).
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  auto written = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(written.ok());

  const auto resumed = [&](const std::string& document) {
    EXPECT_TRUE(projects->WriteDocument(kProject, "session", document).ok());
    auto store_with_sink = NewStore();
    FakeCameraAccess camera(store_with_sink);
    CaptureSessionManager attempt(planner, pose, quality, preview, camera, *sensor,
                                  *store_with_sink, *projects, clock);
    EXPECT_TRUE(attempt.Resume(kProject).ok());
    auto cell = attempt.Candidates(node);
    EXPECT_TRUE(cell.ok());
    return cell.value;
  };
  const std::vector<Candidate> untouched = resumed(written.value);
  ASSERT_GE(untouched.size(), 2u) << "a second candidate shows the demotion is only the tampered one";
  ASSERT_GT(untouched.front().pose.confidence, 0.0) << "a burst's pose is anchored";

  // `candidate <id> <node> <frame> <buffer> <format> <w> <h> <stride> <ts> <hash> <pose ts>
  // <qw> <qx> <qy> <qz> <wx> <wy> <wz> <confidence> …`, tampered on the first candidate line and,
  // separately, the last, so a rule that reads only one of them is not enough.
  constexpr size_t kId = 1;
  constexpr size_t kConfidence = 19;
  const size_t firstAt = written.value.find("candidate ");
  const size_t lastAt = written.value.rfind("\ncandidate ") + 1;
  ASSERT_NE(firstAt, lastAt) << "the burst writes more than one candidate";
  // Tampers the candidate line starting at `at`, and names the candidate it tampered.
  const auto tamper = [&](size_t at, const std::vector<std::pair<size_t, std::string>>& edits) {
    const size_t end = written.value.find('\n', at);
    std::string line = written.value.substr(at, end - at);
    for (const auto& [field, value] : edits) line = SetField(line + "\n", "candidate", field, value);
    std::istringstream in(line);
    std::vector<std::string> fields;
    for (std::string token; fields.size() <= kId && in >> token;) fields.push_back(token);
    std::string out = written.value;
    out.replace(at, end - at + 1, line);
    return std::make_pair(out, std::stoull(fields[kId]));
  };
  std::vector<std::vector<std::pair<size_t, std::string>>> defects = {
      {{kConfidence, "1.5"}}, {{kConfidence, "-0.25"}},
      {{kConfidence, "1"}, {12, "0"}, {13, "0"}, {14, "0"}, {15, "0"}}};

  for (const size_t at : {firstAt, lastAt}) for (const auto& edits : defects) {
    const auto [document, tamperedId] = tamper(at, edits);
    ASSERT_NE(document, written.value);
    const std::vector<Candidate> cell = resumed(document);
    ASSERT_EQ(cell.size(), untouched.size()) << "every frame of the cell survives";
    for (size_t i = 0; i < cell.size(); ++i) {
      EXPECT_FALSE(PoseSampleDefect(cell[i].pose).has_value());
      if (cell[i].id.value == tamperedId) {
        EXPECT_EQ(cell[i].pose.confidence, 0.0) << "the claim is dropped";
      } else {
        EXPECT_EQ(cell[i].pose.confidence, untouched[i].pose.confidence) << "and only that one";
      }
    }
  }
}

}  // namespace
}  // namespace sphanorama
