#include "managers/capture_session_manager/capture_rig.h"

#include <vector>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, BeginOpensTheCameraSoAPreviewCanStart) {
  Begin();
  // Opening is the manager's job, not the client's: the client calls a use case, and everything
  // that use case needs to happen is sequenced here. Preview too — a burst is peeks now, and a
  // peek before StartPreview is a FailedPrecondition.
  EXPECT_TRUE(camera->PeekPreviewFrame().ok());
}

TEST_F(CaptureSession, ACellIsStillCapturedWhenTheStoreHasNoSpillTier) {
  // This fixture's store has no sink, which is the native build and any browser whose OPFS handle
  // did not open. Spilling a committed cell is an optimisation, so a store that cannot do it must
  // still capture: a refusal from the tier is not a refusal of the capture.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = FirstNode();
  ASSERT_TRUE(FireBurst(node, burst).ok());

  const std::vector<Candidate> captured = manager->Candidates(node).value;
  ASSERT_EQ(captured.size(), 3u);
  for (const auto& candidate : captured) {
    EXPECT_NE(store->ResidencyOf(candidate.frame).value, Residency::Spilled);
  }
}

//
// The other half of `Candidates`: a person choosing between five frames of the same wall has to
// see them, and a `FrameRef` is no use to a page with no frame store to resolve one against
// (ADR 0038). What the manager owns here is the lookup and the residency — the reduction itself
// is the preview engine's, and its own suite is where the pixels are asserted.

TEST_F(CaptureSession, APreviewShowsTheFrameACandidateNames) {
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer(planner, pose, quality, reducer, *camera, *sensor, *store,
                               *projects, clock);
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(viewer);
  ASSERT_TRUE(FireBurstOn(viewer, clock, node, BurstSpec{}).ok());
  const std::vector<Candidate> ranked = viewer.Candidates(node).value;
  ASSERT_FALSE(ranked.empty());

  auto preview = viewer.CandidatePreview(node, ranked.front().id, 128);
  ASSERT_TRUE(preview.ok()) << preview.status.detail;
  // The frame it names, not merely a frame: a lookup that took the first candidate of the cell
  // would pass every other assertion here while showing the wrong picture.
  EXPECT_EQ(preview.value.frame.value, ranked.front().frame.id.value);
  EXPECT_EQ(preview.value.format, PixelFormat::RGBA8);
  EXPECT_GT(preview.value.width, 0);
  EXPECT_GT(preview.value.height, 0);
  EXPECT_EQ(preview.value.pixels.size(),
            static_cast<size_t>(preview.value.width * preview.value.height * 4));
}

TEST_F(CaptureSession, APreviewOfACandidateTheCellNoLongerHoldsIsNotFound) {
  // A replace-retake forgets a cell's frames, and a review client can be holding a strip it
  // fetched a moment before that happened. `candidates.ts` already copes with a *selection* that
  // outlives what it names; this is the same staleness one call further down.
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer(planner, pose, quality, reducer, *camera, *sensor, *store,
                               *projects, clock);
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(viewer);
  ASSERT_TRUE(FireBurstOn(viewer, clock, node, BurstSpec{}).ok());
  const CandidateId stale = viewer.Candidates(node).value.front().id;

  ASSERT_TRUE(viewer.RequestRetake(node, true).ok());
  auto preview = viewer.CandidatePreview(node, stale, 128);
  EXPECT_EQ(preview.status.code, StatusCode::NotFound);
}

TEST_F(CaptureSession, APreviewOfACellThatIsNotInThePlanIsNotFound) {
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer(planner, pose, quality, reducer, *camera, *sensor, *store,
                               *projects, clock);
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());

  auto preview = viewer.CandidatePreview(NodeId{9999}, CandidateId{1}, 128);
  EXPECT_EQ(preview.status.code, StatusCode::NotFound);
}

TEST_F(CaptureSession, APreviewWithoutASessionIsRefused) {
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer(planner, pose, quality, reducer, *camera, *sensor, *store,
                               *projects, clock);

  auto preview = viewer.CandidatePreview(NodeId{1}, CandidateId{1}, 128);
  EXPECT_EQ(preview.status.code, StatusCode::FailedPrecondition);
}

TEST_F(CaptureSessionUnderPressure, ACapturedCellsFramesLeaveTheHeap) {
  // The moment a burst is ranked, its frames are cold: nothing looks at a captured cell's pixels
  // again until the build or the review client asks, and both of those go through Pin, which
  // faults them back in. Holding them in the heap until then is holding the whole sphere.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(*manager);
  ASSERT_TRUE(FireBurst(node, burst).ok());

  const std::vector<Candidate> captured = manager->Candidates(node).value;
  ASSERT_EQ(captured.size(), 3u);
  for (const auto& candidate : captured) {
    EXPECT_EQ(store->ResidencyOf(candidate.frame).value, Residency::Spilled);
  }
  EXPECT_EQ(store->Budget().value.heapUsedBytes, 0);
  // The bytes, not a relabelling — and the size the ceilings above were chosen from.
  ASSERT_TRUE(sink.Holds(captured.front().frame.id.value));
  EXPECT_EQ(sink.Held(captured.front().frame.id.value).size(),
            static_cast<size_t>(kPreviewFrameBytes));
}

TEST_F(CaptureSessionUnderPressure, ASphereLargerThanTheCeilingIsStillCaptured) {
  // The one that matters. Six cells of three frames is more than twice what this store can hold
  // at once, which is the phone's situation in miniature: without a policy the fourth cell's
  // first allocation is refused and the capture stops halfway round with no way forward.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const std::vector<CoverageNode> nodes = manager->GetPlan().value.nodes;
  ASSERT_GT(nodes.size(), 6u);

  int64_t captured = 0;
  for (size_t cell = 0; cell < 6; ++cell) {
    // Turned to face each cell before shooting it, because a burst may only be armed at the cell
    // the camera is on. Six cells is six places to stand, which is what capturing a sphere is.
    TurnTo(*manager, aiming, nodes[cell].targetOrientation);
    const Status fired = FireBurst(nodes[cell].id, burst);
    ASSERT_TRUE(fired.ok()) << "cell " << cell << ": " << fired.detail;
    captured += kPreviewFrameBytes * burst.frameCount;
    EXPECT_LE(store->Budget().value.heapUsedBytes, kCeilingBytes);
  }
  // Says out loud that the capture did not fit, so this cannot pass by the ceiling being roomy.
  EXPECT_GT(captured, kCeilingBytes);
  EXPECT_EQ(store->Budget().value.spilledBytes, captured);
}

TEST_F(CaptureSessionUnderPressure, ASinkThatRefusesTheWriteDoesNotCostTheCell) {
  // A phone with no quota left. The cell is already ranked and committed by the time anything is
  // sent to the sink, so a refusal there is a capture that could not be made cheaper — not a
  // capture that failed. The frames stay in the heap and the session carries on until an
  // allocation genuinely does not fit, which is the honest place to find out.
  sink.FailWrites(true);
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(*manager);
  ASSERT_TRUE(FireBurst(node, burst).ok());

  EXPECT_EQ(manager->Candidates(node).value.size(), 3u);
  EXPECT_EQ(store->Budget().value.heapUsedBytes, kPreviewFrameBytes * 3);
}

TEST_F(CaptureSessionUnderPressure, ReadingAPreviewLeavesASpilledFrameSpilled) {
  // The failure ADR 0023 named in advance and did not solve: "a review client faulting a sphere's
  // frames back in to display them is a caller with no natural finished moment". Reading a
  // preview goes through Pin, which faults the frame in; leaving it resident means a user who
  // opens three cells has filled a phone's heap by browsing. The moment is knowable exactly — the
  // reduced copy exists — and the session is what knows it, which is the same split as `Cool`.
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer(rings, aiming, quality, reducer, *camera, *sensor, *store, *projects,
                               clock);
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(viewer);
  ASSERT_TRUE(FireBurstOn(viewer, clock, node, burst).ok());

  const std::vector<Candidate> captured = viewer.Candidates(node).value;
  ASSERT_EQ(captured.size(), 3u);
  ASSERT_EQ(store->ResidencyOf(captured.front().frame).value, Residency::Spilled);

  auto preview = viewer.CandidatePreview(node, captured.front().id, 128);
  ASSERT_TRUE(preview.ok()) << preview.status.detail;
  EXPECT_EQ(store->ResidencyOf(captured.front().frame).value, Residency::Spilled)
      << "a frame faulted in to be looked at stayed in the heap";
  // And the heap is genuinely back where it was, not merely relabelled.
  EXPECT_EQ(store->Budget().value.heapUsedBytes, 0);
}

TEST_F(CaptureSessionUnderPressure, ReadingAPreviewPutsAFrameBackInTheTierItCameFrom) {
  // The two tests around this one cover the tiers `MemoryFrameStoreAccess` can actually be in.
  // The contract promises more than that — "whatever residency a frame had before this call, it
  // has after it" — and a restore written as `if it was spilled` keeps that promise only by
  // coincidence, for as long as no store has a third tier. A `GpuTexture` frame would be faulted
  // into the heap to be looked at and quietly left there, which is the same leak this whole
  // mechanism exists to stop, in the one case nothing here can see.
  RecordingFrameStoreAccess recording{*store};
  BoxFramePreviewEngine reducer{recording};
  CaptureSessionManager viewer(rings, aiming, quality, reducer, *camera, *sensor, recording,
                               *projects, clock);
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 2;
  const NodeId node = AimedNode(viewer);
  ASSERT_TRUE(FireBurstOn(viewer, clock, node, burst).ok());
  const std::vector<Candidate> captured = viewer.Candidates(node).value;
  ASSERT_FALSE(captured.empty());

  // From here the store says every frame is in a tier this build has never produced.
  recording.ClaimResidency(Residency::GpuTexture);
  const size_t before = recording.demotions().size();
  auto preview = viewer.CandidatePreview(node, captured.front().id, 64);
  ASSERT_TRUE(preview.ok()) << preview.status.detail;

  ASSERT_GT(recording.demotions().size(), before)
      << "the frame was read and nothing was asked to put it back";
  EXPECT_EQ(recording.demotions().back(), Residency::GpuTexture)
      << "the frame was put back somewhere other than where it was found";
}

TEST_F(CaptureSessionUnderPressure, ReadingAPreviewLeavesAResidentFrameResident) {
  // The other direction, and it is not symmetry for its own sake. `OfferFrame`'s frames belong to
  // the caller (ADR 0023), so a preview that *spilled* one would send a handle somebody else is
  // holding to a sink they do not know exists. What this restores is the residency it found, not
  // a residency it prefers.
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer(rings, aiming, quality, reducer, *camera, *sensor, *store, *projects,
                               clock);
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(viewer);

  auto borrowed = store->Allocate(8, 8, PixelFormat::RGBA8);
  ASSERT_TRUE(borrowed.ok());
  ASSERT_TRUE(viewer.OfferFrame(node, borrowed.value, PoseSample{}).ok());
  const CandidateId offered = viewer.Candidates(node).value.front().id;
  ASSERT_NE(store->ResidencyOf(borrowed.value).value, Residency::Spilled);

  ASSERT_TRUE(viewer.CandidatePreview(node, offered, 128).ok());
  EXPECT_NE(store->ResidencyOf(borrowed.value).value, Residency::Spilled)
      << "a frame the caller still owns was sent to the sink to tidy up after a preview";
}

TEST_F(CaptureSessionUnderPressure, ARetakeThatIsAbandonedStillCoolsWhatItFaultedIn) {
  // Cooling on the way out of a *successful* burst only is a leak with a plausible cover story.
  // Scoring a retake reads its siblings, which faults the cell's spilled frames back into the
  // heap and leaves them there; if that burst then ends any other way — a failure, or the retake
  // this test uses — nothing sends them back down, and they hold the ceiling for the rest of the
  // session. Which is the allocation failure the whole policy exists to prevent, arriving by the
  // one path that skips the policy.
  SharpnessFrameQualityEngine sharp{*store};
  CaptureSessionManager real(rings, aiming, sharp, preview, *camera, *sensor, *store, *projects,
                             clock);
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(real);
  ASSERT_TRUE(FireBurstOn(real, clock, node, burst).ok());
  ASSERT_EQ(store->Budget().value.heapUsedBytes, 0);

  // A second burst on the same cell, taken far enough to score against the spilled siblings and
  // then abandoned rather than completed.
  ASSERT_TRUE(real.RequestRetake(node, /*replace=*/false).ok());
  ASSERT_TRUE(real.ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // past the settle, so the tick below takes a frame
  ASSERT_TRUE(real.OnMotion({}).ok());
  clock.AdvanceMs(burst.intervalMs);
  ASSERT_TRUE(real.OnMotion({}).ok());
  ASSERT_GT(store->Budget().value.heapUsedBytes, 0) << "nothing was faulted in to leave behind";

  ASSERT_TRUE(real.RequestRetake(node, /*replace=*/false).ok());

  for (const auto& candidate : real.Candidates(node).value) {
    EXPECT_EQ(store->ResidencyOf(candidate.frame).value, Residency::Spilled);
  }
  EXPECT_EQ(store->Budget().value.heapUsedBytes, 0);
}

TEST_F(CaptureSessionUnderPressure, ARetakeIsScoredAgainstEvidenceThatLeftTheHeap) {
  // A retake adds to the evidence pool, and scoring a frame against its siblings reads their
  // pixels — which are in the sink by then. This is the interaction that would make spilling
  // quietly lossy: siblings that cannot be read are skipped rather than reported, so a broken
  // fault-in would show up as exposure agreement silently computed against nothing.
  SharpnessFrameQualityEngine sharp{*store};
  CaptureSessionManager real(rings, aiming, sharp, preview, *camera, *sensor, *store, *projects,
                             clock);
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(real);
  ASSERT_TRUE(FireBurstOn(real, clock, node, burst).ok());

  ASSERT_TRUE(real.RequestRetake(node, /*replace=*/false).ok());
  const Status again = FireBurstOn(real, clock, node, burst);
  ASSERT_TRUE(again.ok()) << again.detail;
  const std::vector<Candidate> pool = real.Candidates(node).value;
  ASSERT_EQ(pool.size(), 6u);

  // And they go back down, all six. Scoring faulted the first burst's frames into the heap to
  // read them, so a policy that cooled only the frames its own burst took would leave them there
  // — and a cell retaken a few times would sit in the heap for the rest of the session, which is
  // the failure this exists to prevent, arriving by the door marked "already handled".
  for (const auto& candidate : pool) {
    EXPECT_EQ(store->ResidencyOf(candidate.frame).value, Residency::Spilled);
  }
  EXPECT_EQ(store->Budget().value.heapUsedBytes, 0);
}

}  // namespace
}  // namespace sphanorama
