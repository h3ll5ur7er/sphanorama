#include "managers/capture_session_manager/capture_rig.h"

#include <algorithm>
#include <functional>
#include <iomanip>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace sphanorama {
namespace {

// The case ADR 0034 left open, and the only one where a resume can succeed with the wrong
// pixels. Two unfinished spheres, in two projects: the second `Begin` empties the tier and then
// reissues identities from 1, so the frames the *first* project's document names are the second
// capture's now — same identities, same size, really there. `Adopt` takes them, `Pin` faults them
// in, nothing fails, and the sphere that comes back is somebody else's.
//
// This manager cannot reach across and invalidate that document: it reads documents by project id
// and `IProjectStoreAccess` has no listing. So the tier says which capture it is holding, and a
// document that names another one is refused (ADR 0035).
TEST_F(ResumedSession, RefusesADocumentFromACaptureTheTierNoLongerHolds) {
  constexpr ProjectId kOther{2};
  ASSERT_TRUE(projects->WriteDocument(kOther, "title", "a second unfinished sphere").ok());

  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  const std::vector<Candidate> captured = first.Candidates(node).value;
  ASSERT_FALSE(captured.empty());
  ASSERT_TRUE(first.End().ok());

  // What the first project's document now names, and what is behind it. Read here rather than
  // asserted at the end, because the point of the test is that both of these survive the second
  // capture unchanged in every respect except the one that matters.
  const uint64_t named = captured.front().frame.id.value;
  ASSERT_TRUE(sink.Holds(named)) << "the arrangement never spilled the frame it is about";
  const std::vector<uint8_t> written = sink.Held(named);

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  // Frames the second capture can be told apart by. Every FakeCameraAccess fills from 1, so
  // without this the two captures write identical bytes and the assertion below could not tell a
  // tier that had been written over from one nothing had touched. Set rather than taken: peeking
  // a frame first would step this store's identity counter, and the whole point of the second
  // store is that it starts where a fresh process starts.
  second_camera.FillFrom(0x80);

  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Begin(kOther, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(second, clock, second.GetPlan().value.nodes.front().id,
                          BurstSpec{}).ok());
  ASSERT_TRUE(second.End().ok());

  // The collision, stated rather than assumed: the identity the first project's document carries
  // is in the tier, at the size it expects, holding the second capture's pixels. Without these
  // two lines the refusal below could be passing because nothing collided.
  ASSERT_TRUE(sink.Holds(named)) << "the second capture never reissued the identity in question";
  ASSERT_EQ(sink.Held(named).size(), written.size());
  ASSERT_NE(sink.Held(named), written) << "the second capture wrote the same bytes, so this test "
                                          "cannot tell a refusal from a coincidence";

  auto third_store = NewStore();
  FakeCameraAccess third_camera(third_store);
  CaptureSessionManager third(planner, pose, quality, preview, third_camera, *sensor, *third_store,
                              *projects, clock);

  auto resumed = third.Resume(kProject);
  EXPECT_FALSE(resumed.ok()) << "the first sphere came back holding the second capture's pixels";
  EXPECT_EQ(resumed.status.code, StatusCode::FailedPrecondition);
  // Never asked for: everything that can refuse a resume refuses it before the indicator lights.
  EXPECT_EQ(third_camera.Opens(), 0);
  // And the document stays. A generation mismatch is a statement about the tier in front of it,
  // not about the capture: a session that fell back to a tier of its own (ADR 0030) says exactly
  // this about a resident tier that still holds its frames.
  EXPECT_TRUE(projects->ReadDocument(kProject, "session").ok());
}

TEST_F(ResumedSession, TheDocumentSaysWhichTierItsFramesAreIn) {
  // The other half of the refusal above, and the one that keeps it honest: a document written
  // against the tier it captured into resumes, because the token it carries is the token the tier
  // still answers with. A check that refused everything would pass the test above and take the
  // feature with it.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const NodeId node = first.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(first, clock, node, BurstSpec{}).ok());
  const size_t captured = first.Candidates(node).value.size();
  ASSERT_GT(captured, 0u);
  ASSERT_TRUE(first.End().ok());

  // What was written down, against what the tier says. Read out of the document rather than
  // asserted through a successful resume, because a resume that ignored the field entirely would
  // look exactly the same from the outside.
  auto written = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(written.ok());
  auto tier = first_store->TierGeneration();
  ASSERT_TRUE(tier.ok());
  std::istringstream lines(written.value);
  std::string line;
  uint64_t recorded = 0;
  bool found = false;
  while (std::getline(lines, line)) {
    if (line.rfind("tier ", 0) != 0) continue;
    std::istringstream in(line);
    std::string tag;
    ASSERT_TRUE(in >> tag >> recorded);
    found = true;
  }
  ASSERT_TRUE(found) << "the document does not say which tier its frames are in";
  EXPECT_EQ(recorded, tier.value);

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  auto resumed = second.Resume(kProject);
  ASSERT_TRUE(resumed.ok()) << resumed.status.detail;
  EXPECT_EQ(second.Candidates(node).value.size(), captured);
}

TEST_F(ResumedSession, WritesNoDocumentAgainstATierThatCannotSayWhichCaptureItHolds) {
  // A page whose worker script is older than the module calling it: the tier is there, it spills,
  // and it cannot answer the one question a document has to record. Writing one anyway would file
  // this capture under whatever token the field defaults to, and a later resume would match it.
  //
  // The capture itself carries on, which is the direction the rest of the core takes with a
  // degraded device. What is lost is the resume, and only for as long as the page is half-updated.
  sink.FailGenerations(true);
  auto store = NewStore();
  FakeCameraAccess camera(store);
  CaptureSessionManager manager_(planner, pose, quality, preview, camera, *sensor, *store,
                                 *projects, clock);
  ASSERT_TRUE(manager_.Begin(kProject, Spec()).ok());
  const NodeId node = manager_.GetPlan().value.nodes.front().id;
  ASSERT_TRUE(FireBurstOn(manager_, clock, node, BurstSpec{}).ok());
  EXPECT_GT(manager_.Candidates(node).value.size(), 0u) << "the capture failed instead of the "
                                                           "document";

  EXPECT_FALSE(projects->ReadDocument(kProject, "session").ok())
      << "a document was written that cannot say which capture it belongs to";
}

TEST_F(ResumedSession, RefusesToResumeAgainstATierThatCannotSayWhichCaptureItHolds) {
  // The same half-updated page, one reload later. The document is from a build that could ask;
  // the tier in front of it cannot answer, so nothing here can tell whether those frames are the
  // ones it names. Refusing is the only answer that is not a guess.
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
  sink.FailGenerations(true);
  EXPECT_FALSE(second.Resume(kProject).ok());
  EXPECT_EQ(second_camera.Opens(), 0);

  // And it comes back when the page does, which is what makes this a refusal rather than a loss.
  sink.FailGenerations(false);
  EXPECT_TRUE(second.Resume(kProject).ok());
}

// The rings planner with every cell turned about the vertical: the same ids, in other directions.
// What a later build's planner looks like to a capture begun under this one, which is how ADR 0076
// moved a 16:9 lens's cells while every stored id still named one of them.
class TurnedCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  explicit TurnedCoveragePlannerEngine(ICoveragePlannerEngine& inner) : inner_(inner) {}

  Result<CapturePlan> Plan(const CapturePlanSpec& spec, const Intrinsics& lens) override {
    auto plan = inner_.Plan(spec, lens);
    if (!plan.ok()) return plan;
    const Quat turn = FromAxisAngle(Vec3{0.0, 1.0, 0.0}, 0.2);
    for (CoverageNode& node : plan.value.nodes) {
      node.targetOrientation = Multiply(turn, node.targetOrientation);
    }
    return plan;
  }
  Result<CaptureGuidance> Locate(const PoseSample& current, const CapturePlan& plan,
                                 const CoverageState& coverage) override {
    return inner_.Locate(current, plan, coverage);
  }
  Result<CoverageState> Evaluate(const CapturePlan& plan,
                                 std::span<const Candidate> candidates) override {
    return inner_.Evaluate(plan, candidates);
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan& plan,
                                            std::span<const PlacedFrame> frames,
                                            const Intrinsics& fillLens) override {
    return inner_.FindGaps(plan, frames, fillLens);
  }

 private:
  ICoveragePlannerEngine& inner_;
};

// The cell straight ahead, which is the only one this fixture's camera can arm: it looks nowhere
// else.
NodeId CellAhead(const CapturePlan& plan) {
  return std::max_element(plan.nodes.begin(), plan.nodes.end(),
                          [](const CoverageNode& a, const CoverageNode& b) {
                            return -Direction(a.targetOrientation).z
                                   < -Direction(b.targetOrientation).z;
                          })
      ->id;
}

TEST_F(ResumedSession, KeepsThePlanItWasBegunWithWhenThePlannerHasSinceChanged) {
  // Node ids name cells of one tessellation, and the planner that made it is not the planner a
  // later build ships. Replanned from the stored spec, every candidate was filed under whichever
  // cell now holds its id, and the cells actually shot read as holes (ADR 0077).
  RingsCoveragePlannerEngine rings;
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(rings, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const CapturePlan planned = first.GetPlan().value;
  // Not the first cell, so its id says something about where it is in the plan.
  const NodeId shot = CellAhead(planned);
  ASSERT_NE(shot.value, planned.nodes.front().id.value);
  ASSERT_TRUE(FireBurstOn(first, clock, shot, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  const auto expectTheBegunPlan = [&](const CapturePlan& resumed, const char* when) {
    // The spec too, which the page reads the lens from: it is the one part of a resumed plan no
    // planner made, so nothing else would put it there.
    EXPECT_EQ(resumed.spec.horizontalFovDeg, planned.spec.horizontalFovDeg) << when;
    EXPECT_EQ(resumed.spec.verticalFovDeg, planned.spec.verticalFovDeg) << when;
    EXPECT_EQ(resumed.spec.overlapTarget, planned.spec.overlapTarget) << when;
    EXPECT_EQ(resumed.spec.acceptanceConeDeg, planned.spec.acceptanceConeDeg) << when;
    EXPECT_EQ(resumed.spec.coverPoles, planned.spec.coverPoles) << when;
    ASSERT_EQ(resumed.nodes.size(), planned.nodes.size()) << when;
    for (size_t i = 0; i < planned.nodes.size(); ++i) {
      const CoverageNode& was = planned.nodes[i];
      const CoverageNode& is = resumed.nodes[i];
      EXPECT_EQ(is.id.value, was.id.value) << when << ", cell " << i;
      EXPECT_EQ(is.ringIndex, was.ringIndex) << when << ", cell " << i;
      EXPECT_EQ(is.acceptanceConeDeg, was.acceptanceConeDeg) << when << ", cell " << i;
      // Bit for bit: a direction that moved in its last place on every resume would drift.
      EXPECT_EQ(is.targetOrientation.w, was.targetOrientation.w) << when << ", cell " << i;
      EXPECT_EQ(is.targetOrientation.x, was.targetOrientation.x) << when << ", cell " << i;
      EXPECT_EQ(is.targetOrientation.y, was.targetOrientation.y) << when << ", cell " << i;
      EXPECT_EQ(is.targetOrientation.z, was.targetOrientation.z) << when << ", cell " << i;
    }
  };

  TurnedCoveragePlannerEngine turned(rings);
  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(turned, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());
  expectTheBegunPlan(second.GetPlan().value, "resumed");
  EXPECT_FALSE(second.Candidates(shot).value.empty());

  // And again after the resumed session has written the document itself: a checkpoint that wrote
  // down what the planner in front of it lays would bring the misfiling back one resume later.
  ASSERT_TRUE(FireBurstOn(second, clock, CellAhead(second.GetPlan().value), BurstSpec{}).ok());
  ASSERT_TRUE(second.End().ok());
  auto third_store = NewStore();
  FakeCameraAccess third_camera(third_store);
  CaptureSessionManager third(turned, pose, quality, preview, third_camera, *sensor, *third_store,
                              *projects, clock);
  ASSERT_TRUE(third.Resume(kProject).ok());
  expectTheBegunPlan(third.GetPlan().value, "resumed twice");
}

TEST_F(ResumedSession, ADocumentFromBeforePlansWereStoredIsReplanned) {
  // Version 2 carries the spec and not the cells. Refusing it would strand every capture in flight
  // when this build arrives, most of which replan correctly; so it is replanned, as every resume
  // was before (ADR 0077).
  RingsCoveragePlannerEngine rings;
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(rings, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  const CapturePlan planned = first.GetPlan().value;
  ASSERT_TRUE(FireBurstOn(first, clock, CellAhead(planned), BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  std::istringstream lines(written.value);
  std::string older;
  int cells = 0;
  for (std::string line; std::getline(lines, line);) {
    if (line.rfind("cell ", 0) == 0) {
      ++cells;
      continue;
    }
    older += line + "\n";
  }
  ASSERT_EQ(cells, static_cast<int>(planned.nodes.size()));
  const std::string stamp = "sphanorama-session 3";
  ASSERT_EQ(older.rfind(stamp, 0), 0u);
  older.replace(0, stamp.size(), "sphanorama-session 2");
  ASSERT_TRUE(projects->WriteDocument(kProject, kSessionDocumentKey, older).ok());

  TurnedCoveragePlannerEngine turned(rings);
  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(turned, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());
  // Replanned by the planner in front of it, which is the turned one: the only plan it has.
  const CapturePlan replanned = second.GetPlan().value;
  ASSERT_EQ(replanned.nodes.size(), planned.nodes.size());
  EXPECT_NE(replanned.nodes[1].targetOrientation.w, planned.nodes[1].targetOrientation.w);
}

TEST_F(ResumedSession, RefusesADocumentFromAShapeThisBuildCannotRead) {
  // A half-read document is a coverage map missing the cells whose lines did not parse, which
  // says "captured" about a sphere with holes in it. Refusing is the only honest answer, and the
  // document is kept rather than deleted: the bytes it names may still be in the sink.
  // A real document with a newer version stamped on it, rather than a stub: a document that is
  // malformed anyway would be refused by the parse and prove nothing about the version line.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto written = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(written.ok());
  const std::string stamp = "sphanorama-session 3";
  std::string newer = written.value;
  ASSERT_EQ(newer.rfind(stamp, 0), 0u);
  newer.replace(0, stamp.size(), "sphanorama-session 4");
  ASSERT_TRUE(projects->WriteDocument(kProject, "session", newer).ok());

  auto store_with_sink = NewStore();
  FakeCameraAccess fresh_camera(store_with_sink);
  CaptureSessionManager manager_(planner, pose, quality, preview, fresh_camera, *sensor,
                                 *store_with_sink, *projects, clock);

  EXPECT_EQ(manager_.Resume(kProject).status.code, StatusCode::Unsupported);
  EXPECT_FALSE(fresh_camera.IsOpen());
  EXPECT_TRUE(projects->ReadDocument(kProject, "session").ok());
}

TEST(SessionDocument, APlansCellsAreMeasurementsWhateverItsSpecSays) {
  // `PlanDefect` is the whole of what stands between a cell and `ArmBurst`, and the decoder runs
  // it with no spec rule beside it. A cone no narrower than the capture's is not enough on its own:
  // under a spec of `inf`, or 1e300, a cell of the same is inside the capture's and accepts a
  // camera aimed anywhere. So the cell's cone is a measurement by itself, under a right angle.
  const auto cell = [](double cone) {
    CoverageNode node;
    node.id = NodeId{1};
    node.acceptanceConeDeg = cone;
    return std::vector<CoverageNode>{node};
  };
  const auto spec = [](double cone) {
    CapturePlanSpec asked;
    asked.acceptanceConeDeg = cone;
    return asked;
  };
  const double inf = std::numeric_limits<double>::infinity();
  const double nan = std::numeric_limits<double>::quiet_NaN();
  for (const double cone : {inf, 1e300, 90.0, nan}) {
    EXPECT_TRUE(PlanDefect(cell(cone), spec(cone)).has_value()) << "cone " << cone;
  }
  EXPECT_FALSE(PlanDefect(cell(89.9), spec(89.9)).has_value());
  EXPECT_FALSE(PlanDefect(cell(5.0), spec(5.0)).has_value());

}

// One bound at every door (ADR 0086): a fill refuses past it, and so does the decoder, which is
// the door a document past it would come in by — edited, or written before the bound moved.
TEST_F(ResumedSession, RefusesADocumentCarryingMoreCellsThanAPlanHolds) {
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  SessionDocument document;
  ASSERT_TRUE(DecodeSessionDocument(written.value, document));
  ASSERT_EQ(document.nodes.size(), 1u) << "the premise: the cells below are all the others";

  std::string full = written.value;
  for (uint64_t id = 2; id <= kMostCellsAPlanHolds; ++id) {
    full += "cell " + std::to_string(id) + " 1 1 0 0 0 5\n";
  }
  ASSERT_TRUE(DecodeSessionDocument(full, document));
  EXPECT_EQ(document.nodes.size(), kMostCellsAPlanHolds);
  const std::string over =
      full + "cell " + std::to_string(kMostCellsAPlanHolds + 1) + " 1 1 0 0 0 5\n";
  EXPECT_FALSE(DecodeSessionDocument(over, document));
}

TEST_F(ResumedSession, RefusesADocumentWhoseCellsCannotBeAimedAt) {
  // A stored cell is acted on without a planner to vouch for it: guidance aims at it, coverage
  // counts it. Each of these is a cell no planner lays, and a document carrying one was edited.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());
  SessionDocument document;
  ASSERT_TRUE(DecodeSessionDocument(written.value, document));
  ASSERT_FALSE(document.nodes.empty());

  // Fields: tag, id, ring, w, x, y, z, cone.
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "cell", 1, "0"), document));
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "cell", 2, "-1"), document));
  std::string unrotated = written.value;
  for (size_t field = 3; field <= 6; ++field) unrotated = SetField(unrotated, "cell", field, "0");
  EXPECT_FALSE(DecodeSessionDocument(unrotated, document));
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "cell", 3, "nan"), document));
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "cell", 7, "0"), document));
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "cell", 7, "inf"), document));
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "cell", 7, "nan"), document));
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "cell", 7, "1e400"), document));
  // A cone wider than the one asked for, which no planner lays: it would arm a burst on a cell the
  // camera is nowhere near. The spec's is 5; a hair past it is as wide as 1e300 for this rule.
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "cell", 7, "1e300"), document));
  EXPECT_FALSE(DecodeSessionDocument(SetField(written.value, "cell", 7, "5.0000000001"), document));
  // As wide as the spec's when the spec's is as wide as a document can spell, which no resume
  // takes and the decoder is not the one to say so: the cell's cone is refused by itself.
  EXPECT_FALSE(DecodeSessionDocument(
      SetField(SetField(written.value, "spec", 5, "1e300"), "cell", 7, "1e300"), document));
  // The spec's own, and narrower, are cells a planner could lay.
  EXPECT_TRUE(DecodeSessionDocument(SetField(written.value, "cell", 7, "5"), document));
  EXPECT_TRUE(DecodeSessionDocument(SetField(written.value, "cell", 7, "1"), document));
  // A target that is a rotation only once normalised, which the page draws without normalising.
  // Within a rounding of unit is what a planner writes — the rings planner lays cells 2.2e-16 off
  // on some lenses — and a millionth either way is not.
  {
    SessionDocument read;
    ASSERT_TRUE(DecodeSessionDocument(written.value, read));
    const Quat target = read.nodes.front().targetOrientation;
    const auto scaled = [&](double factor) {
      std::string text = written.value;
      const double parts[] = {target.w, target.x, target.y, target.z};
      for (size_t field = 3; field <= 6; ++field) {
        std::ostringstream digits;
        digits << std::setprecision(17) << factor * parts[field - 3];
        text = SetField(text, "cell", field, digits.str());
      }
      return text;
    };
    EXPECT_FALSE(DecodeSessionDocument(scaled(2.0), document));
    EXPECT_FALSE(DecodeSessionDocument(scaled(1.0 + 1e-6), document));
    EXPECT_FALSE(DecodeSessionDocument(scaled(1.0 - 1e-6), document));
    EXPECT_TRUE(DecodeSessionDocument(scaled(1.0 + 1e-12), document));
    EXPECT_TRUE(DecodeSessionDocument(scaled(1.0 - 1e-12), document));
  }

  // Cells under a version that never had them: the version says what shape the rest is.
  std::string mislabelled = written.value;
  const std::string stamp = "sphanorama-session 3";
  ASSERT_EQ(mislabelled.rfind(stamp, 0), 0u);
  mislabelled.replace(0, stamp.size(), "sphanorama-session 2");
  EXPECT_FALSE(DecodeSessionDocument(mislabelled, document));

  // Two cells under one id, which coverage would count as one and guidance aim at as two.
  std::string twice = written.value;
  const size_t at = twice.find("\ncell ");
  ASSERT_NE(at, std::string::npos);
  const size_t end = twice.find('\n', at + 1);
  twice += twice.substr(at + 1, end - at);
  EXPECT_FALSE(DecodeSessionDocument(twice, document));

  // And a version-3 document with no cells at all, which no plan is.
  std::istringstream lines(written.value);
  std::string bare;
  for (std::string line; std::getline(lines, line);) {
    if (line.rfind("cell ", 0) != 0) bare += line + "\n";
  }
  EXPECT_FALSE(DecodeSessionDocument(bare, document));
}

TEST_F(ResumedSession, RefusesAStoredSpecNoPlanCouldHaveBeenLaidFrom) {
  // A resume that takes the stored cells runs no planner, and the planner was what refused a spec
  // that is not a lens; the page reads the spec back to size its overlay (ADR 0077). Refused before
  // the camera, and the document is kept.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
  auto written = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(written.ok());

  // Fields: tag, strategy, horizontal, vertical, overlap, cone, poles, motion. Each names the clause
  // it is refused by, since a field of view of nothing also leaves no cone room. The camera's lens
  // is 66 by 50, so a cone of 25 is half the narrower field.
  const std::vector<std::tuple<size_t, std::string, std::string>> edits = {
      {2, "0", "field of view"},  {3, "-30", "field of view"}, {2, "200", "field of view"},
      {3, "200", "field of view"}, {2, "180.0001", "field of view"},
      {3, "180.0001", "field of view"}, {2, "180", "field of view"},
      {3, "180", "field of view"},      {3, "0", "field of view"},  {4, "5", "overlap"},
      {4, "1", "overlap"},         {4, "-0.5", "overlap"},      {5, "1e300", "cone"},
      {5, "25", "cone"}};
  for (const auto& [field, value, clause] : edits) {
    const std::string edited = SetField(written.value, "spec", field, value);
    ASSERT_TRUE(projects->WriteDocument(kProject, kSessionDocumentKey, edited).ok());
    auto store_with_sink = NewStore();
    FakeCameraAccess camera(store_with_sink);
    CaptureSessionManager resumed(planner, pose, quality, preview, camera, *sensor,
                                  *store_with_sink, *projects, clock);
    // `Unsupported`, as for a cell no plan was laid with: pressing resume again would refuse again,
    // and the page offers "try again" on anything else.
    const Result<SessionId> refused = resumed.Resume(kProject);
    EXPECT_EQ(refused.status.code, StatusCode::Unsupported) << "field " << field << " = " << value;
    EXPECT_NE(refused.status.detail.find(clause), std::string::npos)
        << "field " << field << " = " << value << ": " << refused.status.detail;
    EXPECT_EQ(camera.Opens(), 0) << "field " << field << " = " << value;
    auto kept = projects->ReadDocument(kProject, kSessionDocumentKey);
    ASSERT_TRUE(kept.ok()) << "field " << field << " = " << value;
    EXPECT_EQ(kept.value, edited) << "field " << field << " = " << value;
  }

  // The unedited document still resumes, so what refused each of those was the edit; and so does
  // each just inside a line, so the lines are where they say they are: a cone inside half the
  // narrower field, no overlap and nearly all of it, and a field of view just short of 180, which
  // is where a rectilinear lens stops and so where the build's camera model stops taking one.
  for (const std::string& text :
       {written.value, SetField(written.value, "spec", 5, "24.9"),
        SetField(written.value, "spec", 4, "0"), SetField(written.value, "spec", 4, "0.999"),
        SetField(written.value, "spec", 2, "179.9"),
        SetField(written.value, "spec", 3, "179.9")}) {
    ASSERT_TRUE(projects->WriteDocument(kProject, kSessionDocumentKey, text).ok());
    auto store_with_sink = NewStore();
    FakeCameraAccess camera(store_with_sink);
    CaptureSessionManager resumed(planner, pose, quality, preview, camera, *sensor,
                                  *store_with_sink, *projects, clock);
    auto back = resumed.Resume(kProject);
    EXPECT_TRUE(back.ok()) << back.status.detail;
    ASSERT_TRUE(resumed.End().ok());
  }
}

// Plans nothing, and says it planned.
class EmptyCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  Result<CapturePlan> Plan(const CapturePlanSpec& spec, const Intrinsics&) override {
    CapturePlan plan;
    plan.spec = spec;
    return Ok(std::move(plan));
  }
  Result<CaptureGuidance> Locate(const PoseSample&, const CapturePlan&,
                                 const CoverageState&) override {
    return Err<CaptureGuidance>(StatusCode::FailedPrecondition, "test", "plan has no cells");
  }
  Result<CoverageState> Evaluate(const CapturePlan&, std::span<const Candidate>) override {
    return Ok(CoverageState{});
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan&, std::span<const PlacedFrame>,
                                            const Intrinsics&) override {
    return Err<std::vector<CoverageGap>>(StatusCode::Unsupported, "test", "judges no gaps");
  }
};

TEST_F(ResumedSession, ABeginWhoseSpecNoResumeWouldTakeIsRefused) {
  // The same rule on the way in, whatever planner is wired in: a planner looser than it began a
  // capture and saved a document the same build would never resume. The fixture's null planner
  // plans anything with a cone, and the field of view comes from the camera.
  const std::vector<std::tuple<double, double, double>> lenses = {
      {0.0, 0.0, 5.0}, {200.0, 150.0, 5.0}, {180.0, 180.0, 5.0}, {15.0, 15.0, 10.0}};
  for (const auto& [h, v, cone] : lenses) {
    auto store_with_sink = NewStore();
    // Refused before the tier is emptied, too: a refusal after it would have destroyed whatever
    // capture the tier held on its way to doing nothing.
    StubbornStore stubborn(store_with_sink, 0);
    FakeCameraAccess camera(store_with_sink);
    CameraCapabilities lens = camera.Configured();
    lens.horizontalFovDeg = h;
    lens.verticalFovDeg = v;
    camera.SetCapabilities(lens);
    CaptureSessionManager manager(planner, pose, quality, preview, camera, *sensor, stubborn,
                                  *projects, clock);
    CapturePlanSpec spec = Spec();
    spec.acceptanceConeDeg = cone;
    EXPECT_EQ(manager.Begin(kProject, spec).status.code, StatusCode::InvalidArgument)
        << h << " by " << v << ", cone " << cone;
    EXPECT_FALSE(camera.IsOpen()) << h << " by " << v << ", cone " << cone;
    EXPECT_EQ(stubborn.Clears(), 0) << h << " by " << v << ", cone " << cone;
    EXPECT_FALSE(projects->ReadDocument(kProject, kSessionDocumentKey).ok());
  }
}

TEST_F(ResumedSession, AVersionTwoDocumentReplannedIntoNoCellsIsRefused) {
  // The version-2 path plans, and a plan of no cells would be checkpointed as a document the
  // decoder refuses, turning one that was readable into one that is not. Refused as `Begin` refuses
  // it, and the document is left as it was.
  RingsCoveragePlannerEngine rings;
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(rings, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(first.End().ok());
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

  EmptyCoveragePlannerEngine empty;
  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(empty, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  // A resume does not checkpoint an empty plan; its `End` would. So if it went through anyway, it
  // is ended before the document is read, or the document could not show the harm.
  const Result<SessionId> refused = second.Resume(kProject);
  const bool resumedAnyway = refused.ok();
  EXPECT_FALSE(resumedAnyway);
  // `Unsupported`: the planner is a pure function, so a resume pressed again would plan nothing
  // again.
  EXPECT_EQ(refused.status.code, StatusCode::Unsupported) << refused.status.detail;
  if (resumedAnyway) {
    ASSERT_TRUE(second.End().ok());
  }
  EXPECT_EQ(second_camera.Opens(), resumedAnyway ? 1 : 0);
  auto after = projects->ReadDocument(kProject, kSessionDocumentKey);
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value, older);
}

TEST_F(ResumedSession, AVersionTwoDocumentThePlannerRefusesIsKeptForABuildThatCan) {
  // A version-2 document is replanned, and a spec this build's planner refuses is refused on every
  // press: a capture begun under an earlier planner whose cone this one's line now refuses, or an
  // edited one. `Unsupported`, as the same spec stored with its cells is (ADR 0077), and not the
  // planner's own `InvalidArgument`, which says the caller asked for something else.
  RingsCoveragePlannerEngine rings;
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(rings, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(first.End().ok());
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

  // Fields: tag, strategy, horizontal, vertical, overlap, cone. Each names what refuses it: a
  // clause of the resume's rule, which a version-2 spec is held to as well, or the planner. A
  // horizontal field of 200 leaves the cone room on the 50-degree vertical one, so the
  // field-of-view clause alone refuses it. 24.5 on 66 by 50 is inside half the narrower field, so
  // only the rings planner's own degree of margin refuses it.
  // Asked of the rings planner and of the fixture's null one, which plans anything with a cone,
  // so that the rule and not the planner is what refuses the rule's edits.
  struct Edit {
    ICoveragePlannerEngine* planner;
    size_t field;
    std::string value;
    std::string refusedBy;
  };
  const std::vector<Edit> edits = {{&rings, 2, "200", "carries a field of view"},
                                   {&rings, 4, "5", "carries an overlap"},
                                   {&rings, 5, "24.5", "planner cannot plan"},
                                   {&planner, 2, "200", "carries a field of view"},
                                   {&planner, 4, "5", "carries an overlap"},
                                   {&planner, 5, "25", "carries an acceptance cone"}};
  for (const Edit& edit : edits) {
    const std::string edited = SetField(older, "spec", edit.field, edit.value);
    ASSERT_TRUE(projects->WriteDocument(kProject, kSessionDocumentKey, edited).ok());
    auto store_with_sink = NewStore();
    FakeCameraAccess camera(store_with_sink);
    CaptureSessionManager resumed(*edit.planner, pose, quality, preview, camera, *sensor,
                                  *store_with_sink, *projects, clock);
    const Result<SessionId> refused = resumed.Resume(kProject);
    const std::string which = "field " + std::to_string(edit.field) + " = " + edit.value;
    EXPECT_EQ(refused.status.code, StatusCode::Unsupported) << which << ": " << refused.status.detail;
    EXPECT_NE(refused.status.detail.find(edit.refusedBy), std::string::npos)
        << which << ": " << refused.status.detail;
    EXPECT_EQ(camera.Opens(), 0) << which;
    // Kept, for a build that can: the document is as it was written.
    auto kept = projects->ReadDocument(kProject, kSessionDocumentKey);
    ASSERT_TRUE(kept.ok()) << which;
    EXPECT_EQ(kept.value, edited) << which;
  }
}

TEST_F(ResumedSession, ABeginsPlannerSpeaksBeforeTheResumesRule) {
  // The resume's rule is held at `Begin` for a planner looser than it, after the planner rather
  // than before: a camera that reports no field of view is one the rings planner calls unknown,
  // which says more than a field of view that is not a lens.
  RingsCoveragePlannerEngine rings;
  auto store_with_sink = NewStore();
  FakeCameraAccess camera(store_with_sink);
  CameraCapabilities lens = camera.Configured();
  lens.horizontalFovDeg = 0.0;
  lens.verticalFovDeg = 0.0;
  camera.SetCapabilities(lens);
  CaptureSessionManager manager(rings, pose, quality, preview, camera, *sensor, *store_with_sink,
                                *projects, clock);
  const Result<SessionId> refused = manager.Begin(kProject, Spec());
  EXPECT_EQ(refused.status.code, StatusCode::InvalidArgument);
  EXPECT_NE(refused.status.detail.find("unknown"), std::string::npos) << refused.status.detail;
  EXPECT_EQ(refused.status.detail.find("this capture would be planned from"), std::string::npos)
      << refused.status.detail;
}

// The rings planner, returning a spec of its own beside the cells it laid.
class SpecRewritingCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  explicit SpecRewritingCoveragePlannerEngine(ICoveragePlannerEngine& inner) : inner_(inner) {}
  Result<CapturePlan> Plan(const CapturePlanSpec& spec, const Intrinsics& lens) override {
    auto plan = inner_.Plan(spec, lens);
    if (plan.ok()) plan.value.spec.horizontalFovDeg = 40.0;
    return plan;
  }
  Result<CaptureGuidance> Locate(const PoseSample& current, const CapturePlan& plan,
                                 const CoverageState& coverage) override {
    return inner_.Locate(current, plan, coverage);
  }
  Result<CoverageState> Evaluate(const CapturePlan& plan,
                                 std::span<const Candidate> candidates) override {
    return inner_.Evaluate(plan, candidates);
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan& plan,
                                            std::span<const PlacedFrame> frames,
                                            const Intrinsics& fillLens) override {
    return inner_.FindGaps(plan, frames, fillLens);
  }

 private:
  ICoveragePlannerEngine& inner_;
};

TEST_F(ResumedSession, APlanCarriesTheSpecItWasAskedFor) {
  // The contract does not promise a planner hands its spec back unchanged, and a session that kept
  // the spec it asked for beside the one the planner returned served the page one and stored the
  // other: the overlay was sized from one spec while the capture ran and from the other once
  // resumed (ADR 0077). One copy, the one asked for.
  //
  // Read where it is written, too: `Begin`'s own checkpoint, before any `End` rewrites it, since a
  // tab killed mid-capture never reaches one. And the resumes run on a wider lens than the 66 by
  // 50 the capture was begun on, so a spec taken from the camera in front of a resume is not the
  // one asked for by coincidence.
  RingsCoveragePlannerEngine rings;
  SpecRewritingCoveragePlannerEngine rewriting(rings);
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(rewriting, pose, quality, preview, first_camera, *sensor,
                              *first_store, *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  EXPECT_EQ(first.GetPlan().value.spec.horizontalFovDeg, 66.0) << "begun";
  {
    auto checkpointed = projects->ReadDocument(kProject, kSessionDocumentKey);
    ASSERT_TRUE(checkpointed.ok());
    SessionDocument document;
    ASSERT_TRUE(DecodeSessionDocument(checkpointed.value, document));
    EXPECT_EQ(document.spec.horizontalFovDeg, 66.0) << "checkpointed by Begin";
  }
  ASSERT_TRUE(first.End().ok());

  CameraCapabilities wider = first_camera.Configured();
  wider.horizontalFovDeg = 110.0;
  wider.verticalFovDeg = 90.0;
  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  second_camera.SetCapabilities(wider);
  CaptureSessionManager second(rewriting, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  ASSERT_TRUE(second.Resume(kProject).ok());
  EXPECT_EQ(second.GetPlan().value.spec.horizontalFovDeg, 66.0) << "resumed";
  EXPECT_EQ(second.GetPlan().value.spec.verticalFovDeg, 50.0) << "resumed";
  ASSERT_TRUE(second.End().ok());

  // And replanned from a version-2 document, where the planner runs again.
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
  auto third_store = NewStore();
  FakeCameraAccess third_camera(third_store);
  third_camera.SetCapabilities(wider);
  CaptureSessionManager third(rewriting, pose, quality, preview, third_camera, *sensor,
                              *third_store, *projects, clock);
  ASSERT_TRUE(third.Resume(kProject).ok());
  EXPECT_EQ(third.GetPlan().value.spec.horizontalFovDeg, 66.0) << "replanned";
  EXPECT_EQ(third.GetPlan().value.spec.verticalFovDeg, 50.0) << "replanned";
}

// The rings planner with every cell's cone a degree wider than the spec's, and the spec it returns
// either left alone or rewritten to match: a planner the contract allows, whose cells the decoder
// refuses.
class WideningCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  WideningCoveragePlannerEngine(ICoveragePlannerEngine& inner, bool saysSo)
      : inner_(inner), says_so_(saysSo) {}
  Result<CapturePlan> Plan(const CapturePlanSpec& spec, const Intrinsics& lens) override {
    auto plan = inner_.Plan(spec, lens);
    if (!plan.ok()) return plan;
    for (CoverageNode& node : plan.value.nodes) node.acceptanceConeDeg += 1.0;
    if (says_so_) plan.value.spec.acceptanceConeDeg += 1.0;
    return plan;
  }
  Result<CaptureGuidance> Locate(const PoseSample& current, const CapturePlan& plan,
                                 const CoverageState& coverage) override {
    return inner_.Locate(current, plan, coverage);
  }
  Result<CoverageState> Evaluate(const CapturePlan& plan,
                                 std::span<const Candidate> candidates) override {
    return inner_.Evaluate(plan, candidates);
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan& plan,
                                            std::span<const PlacedFrame> frames,
                                            const Intrinsics& fillLens) override {
    return inner_.FindGaps(plan, frames, fillLens);
  }

 private:
  ICoveragePlannerEngine& inner_;
  bool says_so_;
};

TEST_F(ResumedSession, ABeginWhosePlannerLaysCellsNoResumeCouldReadIsRefused) {
  // The decoder refuses a cell wider than the spec it was laid for, and the contract does not stop
  // a planner laying one. Begun, such a plan wrote a document from its first checkpoint that no
  // resume and no build could read (ADR 0077). Refused as an empty plan is, before the tier.
  RingsCoveragePlannerEngine rings;
  for (const bool saysSo : {false, true}) {
    WideningCoveragePlannerEngine widening(rings, saysSo);
    auto inner = NewStore();
    StubbornStore stubborn(inner, 0);
    FakeCameraAccess camera(inner);
    CaptureSessionManager manager(widening, pose, quality, preview, camera, *sensor, stubborn,
                                  *projects, clock);
    const auto begun = manager.Begin(kProject, Spec());
    ASSERT_FALSE(begun.ok()) << "says so " << saysSo;
    EXPECT_EQ(begun.status.code, StatusCode::Internal) << begun.status.detail;
    EXPECT_NE(begun.status.detail.find("not inside the capture's"), std::string::npos)
        << begun.status.detail;
    EXPECT_FALSE(camera.IsOpen()) << "says so " << saysSo;
    EXPECT_EQ(stubborn.Clears(), 0) << "says so " << saysSo;
    EXPECT_FALSE(projects->ReadDocument(kProject, kSessionDocumentKey).ok())
        << "says so " << saysSo;
  }
}

TEST_F(ResumedSession, ABeginsSpecIsJudgedBeforeItsCells) {
  // A spec no resume would take, planned into cells no resume could read, is the caller's mistake
  // before it is the planner's: `InvalidArgument` for the spec, not `Internal` for the cells.
  WideningCoveragePlannerEngine widening(planner, /*saysSo=*/false);
  auto store_with_sink = NewStore();
  FakeCameraAccess camera(store_with_sink);
  CameraCapabilities lens = camera.Configured();
  lens.horizontalFovDeg = 15.0;
  lens.verticalFovDeg = 15.0;
  camera.SetCapabilities(lens);
  CaptureSessionManager manager(widening, pose, quality, preview, camera, *sensor,
                                *store_with_sink, *projects, clock);
  CapturePlanSpec spec = Spec();
  spec.acceptanceConeDeg = 10.0;
  const Result<SessionId> refused = manager.Begin(kProject, spec);
  EXPECT_EQ(refused.status.code, StatusCode::InvalidArgument) << refused.status.detail;
  EXPECT_NE(refused.status.detail.find("this capture would be planned from"), std::string::npos)
      << refused.status.detail;

  // And a cone too narrow rather than too wide, and a NaN in each field the rule reads, which only
  // a planner that does not check the spec it is asked for lets reach the rule: the fixture's null
  // planner refuses a narrow cone first, and the rings planner a NaN. A NaN that passed would begin
  // a capture whose document no resume reads, or be reported as the planner's fault.
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const std::vector<std::pair<std::string, std::function<void(CapturePlanSpec&)>>> edits = {
      {"cone 0", [](CapturePlanSpec& s) { s.acceptanceConeDeg = 0.0; }},
      {"cone -1", [](CapturePlanSpec& s) { s.acceptanceConeDeg = -1.0; }},
      {"cone NaN", [nan](CapturePlanSpec& s) { s.acceptanceConeDeg = nan; }},
      {"horizontal NaN", [nan](CapturePlanSpec& s) { s.horizontalFovDeg = nan; }},
      {"vertical NaN", [nan](CapturePlanSpec& s) { s.verticalFovDeg = nan; }},
      {"overlap NaN", [nan](CapturePlanSpec& s) { s.overlapTarget = nan; }}};
  for (const auto& [which, edit] : edits) {
    CarelessCoveragePlannerEngine careless(5.0);
    auto other_store = NewStore();
    FakeCameraAccess other_camera(other_store);
    CaptureSessionManager loose(careless, pose, quality, preview, other_camera, *sensor,
                                *other_store, *projects, clock);
    CapturePlanSpec asked = Spec();
    asked.horizontalFovDeg = 66.0;
    asked.verticalFovDeg = 50.0;
    edit(asked);
    const Result<SessionId> refused = loose.Begin(kProject, asked);
    EXPECT_EQ(refused.status.code, StatusCode::InvalidArgument)
        << which << ": " << refused.status.detail;
    EXPECT_NE(refused.status.detail.find("this capture would be planned from"), std::string::npos)
        << which << ": " << refused.status.detail;
    EXPECT_FALSE(projects->ReadDocument(kProject, kSessionDocumentKey).ok()) << which;
  }
}

// Every way a planner's cell can be one no session document holds, each clause of `PlanDefect`
// that a caller can reach at least once, so that a caller asking something narrower is caught on
// its own path. Not the right angle: both callers hold the spec's cone under half a field short of
// 180 first, and a cell is no wider than the spec's, so that clause is pinned where it can decide,
// in `APlansCellsAreMeasurementsWhateverItsSpecSays` and the decoder's test.
//
// Five cones, which is the class rather than a member of it: `NaN` loses every comparison, `inf`
// wins them, `0.0` used to arm whenever the aim was exact, and `-inf` and `-5.0` used to be refused
// as bad aim. Three targets that once measured as `0.0` from somewhere, and one that is a rotation
// only once normalised, which the page draws without normalising. Then a cell filed where no
// document can find it: under an identity no counter issues, on a ring below zero, or twice.
struct UnreadableCell {
  double cone;
  Quat target;
  NodeId id;
  int32_t ring;
  bool twice;
};

std::vector<UnreadableCell> UnreadableCells() {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();
  std::vector<UnreadableCell> cells;
  for (const double cone : {nan, inf, -inf, 0.0, -5.0}) {
    cells.push_back({cone, Quat{}, NodeId{1}, 0, false});
  }
  for (const Quat target :
       {Quat{0, 0, 0, 0}, Quat{nan, 0, 0, 0}, Quat{inf, 0, 0, 0}, Quat{2, 0, 0, 0}}) {
    cells.push_back({5.0, target, NodeId{1}, 0, false});
  }
  cells.push_back({5.0, Quat{}, NodeId{0}, 0, false});
  cells.push_back({5.0, Quat{}, NodeId{uint64_t{1} << 53}, 0, false});
  cells.push_back({5.0, Quat{}, NodeId{1}, -1, false});
  cells.push_back({5.0, Quat{}, NodeId{1}, 0, true});
  return cells;
}

std::unique_ptr<CarelessCoveragePlannerEngine> Laying(const UnreadableCell& cell) {
  auto careless = std::make_unique<CarelessCoveragePlannerEngine>(cell.cone);
  careless->PointNowhere(cell.target);
  careless->FileAs(cell.id, cell.ring);
  if (cell.twice) careless->LayTwice();
  return careless;
}

std::string Describe(const UnreadableCell& cell) {
  std::ostringstream text;
  text << "cone " << cell.cone << ", target (" << cell.target.w << ", " << cell.target.x
       << "), id " << cell.id.value << ", ring " << cell.ring << (cell.twice ? ", twice" : "");
  return text.str();
}

TEST_F(ResumedSession, ABeginWhosePlannerLaysCellsThatAreNotMeasurementsIsRefused) {
  // These cells used to begin, and `ArmBurst` refused the first two kinds one at a time. An
  // infinite cone puts every direction legitimately inside it, and a degenerate target measures
  // as dead on from any aim, so neither looks wrong to the comparison that arms a burst. The
  // decoder refuses every one of them, so the first checkpoint wrote a document nothing could
  // resume or build from; `Begin` refuses them now, before the tier is emptied, and `ArmBurst` no
  // longer asks (ADR 0077).
  for (const UnreadableCell& cell : UnreadableCells()) {
    auto inner = NewStore();
    StubbornStore stubborn(inner, 0);
    FakeCameraAccess camera(inner);
    auto careless = Laying(cell);
    CaptureSessionManager manager(*careless, pose, quality, preview, camera, *sensor, stubborn,
                                  *projects, clock);
    const auto begun = manager.Begin(kProject, Spec());
    ASSERT_FALSE(begun.ok()) << "a capture began on a cell with " << Describe(cell);
    EXPECT_EQ(begun.status.code, StatusCode::Internal) << begun.status.detail;
    EXPECT_NE(begun.status.detail.find("no resume could read"), std::string::npos)
        << begun.status.detail;
    EXPECT_FALSE(camera.IsOpen()) << Describe(cell);
    EXPECT_EQ(stubborn.Clears(), 0) << "the tier was emptied for a capture that never began";
    EXPECT_FALSE(projects->ReadDocument(kProject, kSessionDocumentKey).ok()) << Describe(cell);
  }
}

TEST_F(ResumedSession, AVersionTwoDocumentReplannedIntoCellsNoResumeCouldReadIsKept) {
  // The same plans from a version-2 replan: resumed, its first checkpoint overwrote a document
  // that could be read with one that could not. Refused, and the document is left as it was.
  //
  // Both widenings, since one that rewrites its spec to match is told apart from the stored spec
  // only by which of the two the cells are judged against; and every unreadable cell, so that a
  // replan asking less than `PlanDefect` does is caught here and not only at `Begin`.
  RingsCoveragePlannerEngine rings;
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(rings, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(first.End().ok());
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

  WideningCoveragePlannerEngine quietly(rings, /*saysSo=*/false);
  WideningCoveragePlannerEngine sayingSo(rings, /*saysSo=*/true);
  std::vector<std::pair<std::string, ICoveragePlannerEngine*>> planners = {
      {"widening quietly", &quietly}, {"widening and saying so", &sayingSo}};
  std::vector<std::unique_ptr<CarelessCoveragePlannerEngine>> careless;
  for (const UnreadableCell& cell : UnreadableCells()) {
    careless.push_back(Laying(cell));
    planners.emplace_back(Describe(cell), careless.back().get());
  }
  for (const auto& [which, laying] : planners) {
    ASSERT_TRUE(projects->WriteDocument(kProject, kSessionDocumentKey, older).ok());
    auto second_store = NewStore();
    FakeCameraAccess second_camera(second_store);
    CaptureSessionManager second(*laying, pose, quality, preview, second_camera, *sensor,
                                 *second_store, *projects, clock);
    const Result<SessionId> refused = second.Resume(kProject);
    const bool resumedAnyway = refused.ok();
    EXPECT_EQ(refused.status.code, StatusCode::Unsupported) << which << ": "
                                                            << refused.status.detail;
    if (resumedAnyway) {
      ASSERT_TRUE(second.End().ok());
    }
    EXPECT_EQ(second_camera.Opens(), resumedAnyway ? 1 : 0) << which;
    auto after = projects->ReadDocument(kProject, kSessionDocumentKey);
    ASSERT_TRUE(after.ok()) << which;
    EXPECT_EQ(after.value, older) << which;
  }
}

TEST_F(ResumedSession, ABeginWhosePlannerLaysNoCellsIsRefused) {
  // No planner shipped lays an empty plan, and nothing in the contract forbids one. Begun, it
  // checkpointed a document with no cells, which the decoder refuses as one that lost them: a
  // capture nothing could resume, build or pick in (ADR 0077). Refused like a plan that failed,
  // with the camera closed and the tier left alone.
  auto inner = NewStore();
  StubbornStore stubborn(inner, 0);
  FakeCameraAccess camera(inner);
  EmptyCoveragePlannerEngine empty;
  CaptureSessionManager manager(empty, pose, quality, preview, camera, *sensor, stubborn,
                                *projects, clock);
  EXPECT_FALSE(manager.Begin(kProject, Spec()).ok());
  EXPECT_FALSE(camera.IsOpen());
  EXPECT_EQ(stubborn.Clears(), 0);
  EXPECT_FALSE(projects->ReadDocument(kProject, kSessionDocumentKey).ok());
}

TEST_F(ResumedSession, RefusesADocumentCarryingAnIdentityOfZero) {
  // Zero is not an identity here: `Id::valid()` is `value != 0`, and every counter in this
  // codebase starts at 1. A document carrying one is a document this build cannot honour — and
  // restoring it anyway would file candidates and frames under names nothing can legitimately
  // hold, so the first thing to go wrong would go wrong a long way from here.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto written = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(written.ok());

  // `session <id> <nextCandidate>` and `candidate <id> <node> <frame> <buffer> …`.
  const std::vector<std::pair<std::string, size_t>> identities = {
      {"session", 1}, {"session", 2},
      {"candidate", 1}, {"candidate", 2}, {"candidate", 3}, {"candidate", 4},
  };
  for (const auto& [tag, field] : identities) {
    const std::string tampered = SetField(written.value, tag, field, "0");
    ASSERT_NE(tampered, written.value) << tag << " field " << field << " was not found";
    ASSERT_TRUE(projects->WriteDocument(kProject, "session", tampered).ok());

    auto store_with_sink = NewStore();
    FakeCameraAccess camera(store_with_sink);
    CaptureSessionManager attempt(planner, pose, quality, preview, camera, *sensor,
                                  *store_with_sink, *projects, clock);
    EXPECT_FALSE(attempt.Resume(kProject).ok()) << tag << " field " << field;
    EXPECT_FALSE(camera.IsOpen()) << tag << " field " << field;
  }
}

TEST_F(ResumedSession, RefusesADocumentThatNamesAnotherTier) {
  // The field on its own, out of a real document with everything else exactly as the manager
  // wrote it. The two-project test above is the same refusal reached the way a phone reaches it;
  // this one is what would still be true if some future Begin stopped clearing the tier.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto written = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(written.ok());
  const std::string tampered = SetField(written.value, "tier", 1, "999999");
  ASSERT_NE(tampered, written.value) << "no tier line to corrupt";
  ASSERT_TRUE(projects->WriteDocument(kProject, "session", tampered).ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  auto resumed = second.Resume(kProject);
  EXPECT_EQ(resumed.status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(second_camera.Opens(), 0);
  EXPECT_TRUE(projects->ReadDocument(kProject, "session").ok()) << "the refusal deleted it";
}

TEST_F(ResumedSession, RefusesADocumentWithNoTierLineAtAll) {
  // A missing line must not read as a token of zero, because zero is a real answer: it is what a
  // host with no spill tier reports, and matching it is what lets such a host resume at all. So a
  // document that simply does not say would come back cleanly on exactly the hosts that cannot
  // check anything — which is the opposite of what the line is for.
  //
  // A store with no sink on both sides, deliberately. Against a tier that answers with a token,
  // a missing line is refused by the comparison whatever the parser does, and this test would
  // have passed without reaching the rule it is about.
  auto tierless = std::make_shared<MemoryFrameStoreAccess>(1 << 22);
  FakeCameraAccess first_camera(tierless);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *tierless,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(first.End().ok());

  auto written = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(written.ok());
  // One line taken out of a document that is otherwise exactly what the manager wrote: anything
  // malformed in a second way would be refused before the missing line was ever missed.
  std::string kept;
  std::string line;
  bool dropped = false;
  for (std::istringstream lines(written.value); std::getline(lines, line);) {
    if (line.rfind("tier ", 0) == 0) {
      dropped = true;
      continue;
    }
    kept += line + "\n";
  }
  ASSERT_TRUE(dropped) << "there was no tier line to remove";
  ASSERT_TRUE(projects->WriteDocument(kProject, "session", kept).ok());

  auto second_tierless = std::make_shared<MemoryFrameStoreAccess>(1 << 22);
  FakeCameraAccess second_camera(second_tierless);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_tierless, *projects, clock);
  EXPECT_EQ(second.Resume(kProject).status.code, StatusCode::Unsupported);
  EXPECT_EQ(second_camera.Opens(), 0);

  // And the same document with its line put back does resume, so what is under test is the line
  // and not the arrangement around it.
  ASSERT_TRUE(projects->WriteDocument(kProject, "session", written.value).ok());
  EXPECT_TRUE(second.Resume(kProject).ok());
}

TEST_F(ResumedSession, RefusesALineCarryingMoreThanItShould) {
  // All-or-nothing means the whole line, not the prefix of it this build happens to understand.
  // A line with a field on the end is a document from a shape this one does not have — the
  // version gate is the only sanctioned way to read one of those, and reading the part that fits
  // is how a session comes back missing whatever the extra field was there to say.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto written = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(written.ok());

  for (const std::string& tag : {std::string("session"), std::string("lens"),
                                 std::string("spec"), std::string("candidate")}) {
    std::string tampered;
    for (std::istringstream lines(written.value); std::getline(lines, tampered);) {
      if (tampered.rfind(tag + " ", 0) == 0) break;
    }
    ASSERT_FALSE(tampered.empty()) << tag;
    const std::string extended =
        std::string(written.value).replace(written.value.find(tampered), tampered.size(),
                                           tampered + " 7");
    ASSERT_TRUE(projects->WriteDocument(kProject, "session", extended).ok());

    auto store_with_sink = NewStore();
    FakeCameraAccess camera(store_with_sink);
    CaptureSessionManager attempt(planner, pose, quality, preview, camera, *sensor,
                                  *store_with_sink, *projects, clock);
    EXPECT_FALSE(attempt.Resume(kProject).ok()) << "a trailing field on the " << tag << " line";
  }
}

// Replans as the inner planner does, under other identities: a later planner's different
// tessellation, which ADR 0077 stores cells to survive.
class RenumberingCoveragePlannerEngine final : public ICoveragePlannerEngine {
 public:
  explicit RenumberingCoveragePlannerEngine(ICoveragePlannerEngine& inner) : inner_(inner) {}
  Result<CapturePlan> Plan(const CapturePlanSpec& spec, const Intrinsics& lens) override {
    auto plan = inner_.Plan(spec, lens);
    if (!plan.ok()) return plan;
    for (CoverageNode& node : plan.value.nodes) node.id = NodeId{node.id.value + 1000};
    return plan;
  }
  Result<CaptureGuidance> Locate(const PoseSample& current, const CapturePlan& plan,
                                 const CoverageState& coverage) override {
    return inner_.Locate(current, plan, coverage);
  }
  Result<CoverageState> Evaluate(const CapturePlan& plan,
                                 std::span<const Candidate> candidates) override {
    return inner_.Evaluate(plan, candidates);
  }
  Result<std::vector<CoverageGap>> FindGaps(const CapturePlan& plan,
                                            std::span<const PlacedFrame> frames,
                                            const Intrinsics& fillLens) override {
    return inner_.FindGaps(plan, frames, fillLens);
  }

 private:
  ICoveragePlannerEngine& inner_;
};

// `FilesEveryCandidate` asked of a version-2 document's replan, which is the case ADR 0077 stores
// cells for: a later planner lays other cells, and a candidate filed under none of them is refused,
// not resumed.
TEST_F(ResumedSession, RefusesAReplanThatDoesNotLayTheCellsTheCaptureWasTakenIn) {
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());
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
  ASSERT_NE(older.find("candidate "), std::string::npos) << "the premise: a candidate to file";

  for (const bool renumbered : {false, true}) {
    ASSERT_TRUE(projects->WriteDocument(kProject, kSessionDocumentKey, older).ok());
    RenumberingCoveragePlannerEngine later(planner);
    auto second_store = NewStore();
    FakeCameraAccess second_camera(second_store);
    CaptureSessionManager second(renumbered ? static_cast<ICoveragePlannerEngine&>(later)
                                            : static_cast<ICoveragePlannerEngine&>(planner),
                                 pose, quality, preview, second_camera, *sensor, *second_store,
                                 *projects, clock);
    const Result<SessionId> resumed = second.Resume(kProject);
    if (!renumbered) {
      // The control: the same document, replanned into its own cells, resumes.
      EXPECT_TRUE(resumed.ok()) << resumed.status.detail;
      if (resumed.ok()) {
        ASSERT_TRUE(second.End().ok());
      }
      continue;
    }
    EXPECT_EQ(resumed.status.code, StatusCode::Unsupported) << resumed.status.detail;
    EXPECT_EQ(resumed.status.detail,
              "this project's session document names a cell this plan does not have");
    EXPECT_EQ(second_camera.Opens(), 0);
  }
}

TEST_F(ResumedSession, RefusesADocumentNamingACellThePlanDoesNotHave) {
  // A document naming a candidate under a cell its own cells do not include, which only an edited
  // or torn one does, and which the decoder does not compare (ADR 0077); `Resume` and a build
  // judging its gaps do, through `FilesEveryCandidate` (ADR 0085). A candidate filed under
  // a cell the sphere does not have is one `Coverage` counts and nothing can ever aim at — a
  // capture that can never finish, with no way to see why.
  auto first_store = NewStore();
  FakeCameraAccess first_camera(first_store);
  CaptureSessionManager first(planner, pose, quality, preview, first_camera, *sensor, *first_store,
                              *projects, clock);
  ASSERT_TRUE(first.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(first, clock, first.GetPlan().value.nodes.front().id, BurstSpec{}).ok());
  ASSERT_TRUE(first.End().ok());

  auto document = projects->ReadDocument(kProject, "session");
  ASSERT_TRUE(document.ok());
  // Move one candidate to a cell number no tessellation this size reaches.
  std::string tampered = document.value;
  const size_t at = tampered.find("candidate ");
  ASSERT_NE(at, std::string::npos);
  const size_t idEnd = tampered.find(' ', tampered.find(' ', at) + 1);
  tampered.replace(idEnd + 1, tampered.find(' ', idEnd + 1) - idEnd - 1, "99999");
  ASSERT_TRUE(projects->WriteDocument(kProject, "session", tampered).ok());

  auto second_store = NewStore();
  FakeCameraAccess second_camera(second_store);
  CaptureSessionManager second(planner, pose, quality, preview, second_camera, *sensor,
                               *second_store, *projects, clock);
  EXPECT_FALSE(second.Resume(kProject).ok());
  // Never asked for, rather than opened and closed again: the prompt and the indicator have
  // already happened by the time a failure path gets round to closing it.
  EXPECT_EQ(second_camera.Opens(), 0);
}

TEST_F(ResumedSession, RefusesAProjectThatWasNeverCaptured) {
  // A project with a title and no session document is one that was created and never begun.
  // Resuming it has to say so rather than handing back an empty session, which would read as a
  // capture whose cells had all been lost.
  auto store_with_sink = NewStore();
  FakeCameraAccess fresh_camera(store_with_sink);
  CaptureSessionManager manager_(planner, pose, quality, preview, fresh_camera, *sensor,
                                 *store_with_sink, *projects, clock);
  auto resumed = manager_.Resume(kProject);
  EXPECT_EQ(resumed.status.code, StatusCode::NotFound);
  // And it must not have opened the camera to find that out.
  EXPECT_FALSE(fresh_camera.IsOpen());
}

TEST_F(ResumedSession, ACandidatePoseRefineWouldRefuseIsRestoredUnanchored) {
  // Restored as it stands, the pose would be written back by every checkpoint and refuse every
  // `Refine` built from the capture; refusing the document would cost the whole sphere. So the
  // frame is kept and only the claim is dropped (ADR 0065).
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
