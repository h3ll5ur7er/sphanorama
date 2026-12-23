#include "managers/capture_session_manager/capture_rig.h"

#include <vector>

namespace sphanorama {
namespace {

TEST_F(CaptureSession, BeginOpensTheCameraAndStartsItsPreview) {
  Begin();
  // Opening the camera and starting the preview is the manager's work. A peek before `StartPreview`
  // is a `FailedPrecondition`.
  EXPECT_TRUE(camera->PeekPreviewFrame().ok());
}

TEST_F(CaptureSession, ACellIsStillCapturedWhenTheStoreHasNoSpillTier) {
  // This fixture's store has no sink, as in the native build and in a browser whose OPFS handle did
  // not open. Spilling a committed cell is an optimisation, so without it the capture goes on.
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

// A person choosing between five frames has to see them, and a page has no store to read a
// `FrameRef` with (ADR 0038). The lookup and the residency are the manager's. The reduction is the
// preview engine's, whose own tests check the pixels.

TEST_F(CaptureSession, APreviewShowsTheFrameACandidateNames) {
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer = Manager({.preview = &reducer});
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(viewer);
  ASSERT_TRUE(FireBurstOn(viewer, clock, node, BurstSpec{}).ok());
  const std::vector<Candidate> ranked = viewer.Candidates(node).value;
  ASSERT_FALSE(ranked.empty());

  auto preview = viewer.CandidatePreview(node, ranked.front().id, 128);
  ASSERT_TRUE(preview.ok()) << preview.status.detail;
  // A lookup that took the cell's first candidate would pass every other assertion here with the
  // wrong picture.
  EXPECT_EQ(preview.value.frame.value, ranked.front().frame.id.value);
  EXPECT_EQ(preview.value.format, PixelFormat::RGBA8);
  EXPECT_GT(preview.value.width, 0);
  EXPECT_GT(preview.value.height, 0);
  EXPECT_EQ(preview.value.pixels.size(),
            static_cast<size_t>(preview.value.width * preview.value.height * 4));
}

TEST_F(CaptureSession, APreviewOfACandidateTheCellNoLongerHoldsIsNotFound) {
  // A replacing retake forgets a cell's frames, and a review client can hold a strip it fetched a
  // moment before.
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer = Manager({.preview = &reducer});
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
  CaptureSessionManager viewer = Manager({.preview = &reducer});
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());

  auto preview = viewer.CandidatePreview(NodeId{9999}, CandidateId{1}, 128);
  EXPECT_EQ(preview.status.code, StatusCode::NotFound);
}

TEST_F(CaptureSession, APreviewWithoutASessionIsRefused) {
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer = Manager({.preview = &reducer});

  auto preview = viewer.CandidatePreview(NodeId{1}, CandidateId{1}, 128);
  EXPECT_EQ(preview.status.code, StatusCode::FailedPrecondition);
}

TEST_F(CaptureSessionUnderPressure, ACapturedCellsFramesLeaveTheHeap) {
  // Nothing looks at a captured cell's pixels until a build or the review client asks, and both go
  // through `Pin`, which reads them back in.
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
  // The bytes are there, of the size the ceilings above were chosen from.
  ASSERT_TRUE(sink.Holds(captured.front().frame.id.value));
  EXPECT_EQ(sink.Held(captured.front().frame.id.value).size(),
            static_cast<size_t>(kPreviewFrameBytes));
}

TEST_F(CaptureSessionUnderPressure, ASphereLargerThanTheCeilingIsStillCaptured) {
  // Six cells of three frames are more than twice what this store can hold at once. Without
  // spilling, the third cell's last frame would be refused and the capture would stop.
  Begin();
  BurstSpec burst;
  burst.frameCount = 3;
  const std::vector<CoverageNode> nodes = manager->GetPlan().value.nodes;
  ASSERT_GT(nodes.size(), 6u);

  int64_t captured = 0;
  for (size_t cell = 0; cell < 6; ++cell) {
    // A burst may only be armed at the cell the camera is on.
    TurnTo(*manager, *sensor, aiming, nodes[cell].targetOrientation);
    const Status fired = FireBurst(nodes[cell].id, burst);
    ASSERT_TRUE(fired.ok()) << "cell " << cell << ": " << fired.detail;
    captured += kPreviewFrameBytes * burst.frameCount;
    EXPECT_LE(store->Budget().value.heapUsedBytes, kCeilingBytes);
  }
  // The premise: the capture did not fit.
  EXPECT_GT(captured, kCeilingBytes);
  EXPECT_EQ(store->Budget().value.spilledBytes, captured);
}

TEST_F(CaptureSessionUnderPressure, ASinkThatRefusesTheWriteDoesNotCostTheCell) {
  // A phone with no quota left. The cell is ranked and committed by the time anything is sent to
  // the sink, so the frames stay in the heap and the session goes on until an allocation does not
  // fit.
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
  // Reading a preview goes through `Pin`, which reads the frame into the heap. Left there, a user
  // who opens cells would fill the heap by browsing (ADR 0023). The session knows when the reduced
  // copy exists.
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer = Manager({.preview = &reducer});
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
  EXPECT_EQ(store->Budget().value.heapUsedBytes, 0);
}

TEST_F(CaptureSessionUnderPressure, ReadingAPreviewPutsAFrameBackInTheTierItCameFrom) {
  // `MemoryFrameStoreAccess` has only the two tiers of the tests around this one. A restore written
  // as "if it was spilled" would pass both, and leave a `GpuTexture` frame in the heap.
  RecordingFrameStoreAccess recording{*store};
  BoxFramePreviewEngine reducer{recording};
  CaptureSessionManager viewer = Manager({.preview = &reducer, .frames = &recording});
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 2;
  const NodeId node = AimedNode(viewer);
  ASSERT_TRUE(FireBurstOn(viewer, clock, node, burst).ok());
  const std::vector<Candidate> captured = viewer.Candidates(node).value;
  ASSERT_FALSE(captured.empty());

  // The store now says that every frame is in a tier this build never produces.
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
  // What a preview restores is the tier it found. A frame the sink refused is in the heap, and
  // looking at it is no reason to try the sink again.
  BoxFramePreviewEngine reducer{*store};
  CaptureSessionManager viewer = Manager({.preview = &reducer});
  ASSERT_TRUE(viewer.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(viewer);
  BurstSpec burst;
  burst.frameCount = 1;
  sink.FailWrites(true);
  ASSERT_TRUE(FireBurstOn(viewer, clock, node, burst).ok());
  sink.FailWrites(false);
  const Candidate resident = viewer.Candidates(node).value.front();
  ASSERT_EQ(store->ResidencyOf(resident.frame).value, Residency::HeapUnpinned);

  ASSERT_TRUE(viewer.CandidatePreview(node, resident.id, 128).ok());
  EXPECT_EQ(store->ResidencyOf(resident.frame).value, Residency::HeapUnpinned);
}

TEST_F(CaptureSessionUnderPressure, ARetakeThatIsAbandonedLeavesNothingInTheHeap) {
  CaptureSessionManager real = Manager();
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(real);
  ASSERT_TRUE(FireBurstOn(real, clock, node, burst).ok());
  ASSERT_EQ(store->Budget().value.heapUsedBytes, 0);

  ASSERT_TRUE(real.RequestRetake(node, /*replace=*/false).ok());
  ASSERT_TRUE(real.ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);   // past the settle, so the tick below takes a frame
  ASSERT_TRUE(real.OnMotion().ok());
  clock.AdvanceMs(burst.intervalMs);
  ASSERT_TRUE(real.OnMotion().ok());
  ASSERT_EQ(store->Budget().value.heapUsedBytes, kPreviewFrameBytes * 2);

  ASSERT_TRUE(real.RequestRetake(node, /*replace=*/false).ok());
  for (int tick = 0; tick < burst.frameCount; ++tick) ASSERT_TRUE(real.OnMotion().ok());

  for (const auto& candidate : real.Candidates(node).value) {
    EXPECT_EQ(store->ResidencyOf(candidate.frame).value, Residency::Spilled);
  }
  EXPECT_EQ(store->Budget().value.heapUsedBytes, 0);
}

TEST_F(CaptureSessionUnderPressure, ACellsFramesStayInTheSpillTierDuringARetake) {
  // A burst has to fit in the heap, and not also everything the cell already had.
  CaptureSessionManager real = Manager();
  ASSERT_TRUE(real.Begin(kProject, Spec()).ok());
  BurstSpec burst;
  burst.frameCount = 3;
  const NodeId node = AimedNode(real);
  ASSERT_TRUE(FireBurstOn(real, clock, node, burst).ok());
  const std::vector<Candidate> siblings = real.Candidates(node).value;
  ASSERT_EQ(siblings.size(), 3u);

  ASSERT_TRUE(real.RequestRetake(node, /*replace=*/false).ok());
  ASSERT_TRUE(real.ArmBurst(node, burst).ok());
  clock.AdvanceMs(burst.settleMs);
  for (int32_t taken = 1; taken <= burst.frameCount; ++taken) {
    ASSERT_TRUE(real.OnMotion().ok());
    clock.AdvanceMs(burst.intervalMs);
    EXPECT_EQ(store->Budget().value.heapUsedBytes, kPreviewFrameBytes * taken);
    for (const Candidate& sibling : siblings) {
      EXPECT_EQ(store->ResidencyOf(sibling.frame).value, Residency::Spilled);
    }
  }
  ASSERT_EQ(real.Candidates(node).value.size(), 6u);
  for (int32_t tick = 0; tick < burst.frameCount; ++tick) ASSERT_TRUE(real.OnMotion().ok());
  EXPECT_EQ(store->Budget().value.heapUsedBytes, 0);
}

}  // namespace
}  // namespace sphanorama
