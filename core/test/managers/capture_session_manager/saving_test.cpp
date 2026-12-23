// What a capture puts on disk, in which order, and what it says when the disk will not take it.
//
// A tab can be killed between any two calls. What is left then is the last session document that
// landed and whatever the spill tier holds, so the rule under test is about those two: the document
// names no frame the tier was not offered, and the tier drops none the document names (ADR 0093).
#include "managers/capture_session_manager/capture_rig.h"

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace sphanorama {
namespace {

std::vector<FrameRef> FramesOnDisk(FakeProjectStoreAccess& projects) {
  std::vector<FrameRef> named;
  const auto text = projects.ReadDocument(kProject, kSessionDocumentKey);
  SessionDocument document;
  if (text.ok() && DecodeSessionDocument(text.value, document)) {
    for (const Candidate& candidate : document.candidates) named.push_back(candidate.frame);
  }
  return named;
}

// The fixture's document store, checking each session document as it lands.
class WatchedProjects final : public IProjectStoreAccess {
 public:
  WatchedProjects(FakeProjectStoreAccess& inner, const FakeSpillSink& sink)
      : inner_(inner), sink_(sink) {}

  Result<std::vector<ProjectId>> ListProjects() override { return inner_.ListProjects(); }
  Result<ProjectId> IssueProjectId() override { return inner_.IssueProjectId(); }
  Result<std::string> ReadDocument(ProjectId project, std::string_view key) override {
    return inner_.ReadDocument(project, key);
  }
  Status WriteDocument(ProjectId project, std::string_view key, std::string_view value) override {
    const Status written = inner_.WriteDocument(project, key, value);
    for (const FrameRef& frame : FramesOnDisk(inner_)) {
      EXPECT_TRUE(sink_.Holds(frame.id.value))
          << "the document names frame " << frame.id.value << ", which is not on disk";
    }
    return written;
  }
  Status DeleteProject(ProjectId project) override { return inner_.DeleteProject(project); }

 private:
  FakeProjectStoreAccess& inner_;
  const FakeSpillSink& sink_;
};

// A store with a spill tier, checking each frame it is told to forget against the document.
class WatchedStore final : public IFrameStoreAccess {
 public:
  WatchedStore(IFrameStoreAccess& inner, FakeProjectStoreAccess& projects)
      : inner_(inner), projects_(projects) {}

  Result<FrameRef> Allocate(int32_t w, int32_t h, PixelFormat f) override {
    return inner_.Allocate(w, h, f);
  }
  Result<std::span<uint8_t>> Pin(const FrameRef& f) override { return inner_.Pin(f); }
  Status Release(const FrameRef& f) override { return inner_.Release(f); }
  Result<Residency> ResidencyOf(const FrameRef& f) override { return inner_.ResidencyOf(f); }
  Result<bool> Has(const FrameRef& f) override { return inner_.Has(f); }
  Status Demote(const FrameRef& f, Residency t) override { return inner_.Demote(f, t); }
  Status Adopt(const FrameRef& f) override { return inner_.Adopt(f); }
  Status Open(ProjectId project) override { return inner_.Open(project); }
  Status Remove(ProjectId project) override { return inner_.Remove(project); }
  Result<bool> HasPhotosOf(ProjectId project) override { return inner_.HasPhotosOf(project); }
  Status Forget(const FrameRef& frame) override {
    for (const FrameRef& named : FramesOnDisk(projects_)) {
      EXPECT_NE(named.id, frame.id) << "forgotten while the document on disk still names it";
    }
    return inner_.Forget(frame);
  }

 private:
  IFrameStoreAccess& inner_;
  FakeProjectStoreAccess& projects_;
};

// The rings plan, so that a full cell is not a full sphere: the sphere's last cell is saved at once.
class SavingCapture : public ResumedSession {
 protected:
  void SetUp() override {
    ResumedSession::SetUp();
    tiered = NewStore();
    lens = std::make_unique<FakeCameraAccess>(tiered);
    saving.reset(new CaptureSessionManager(Manager(
        {.planner = &rings, .camera = lens.get(), .frames = tiered.get()})));
  }

  // Ticks with nothing due, as the capture loop does between bursts.
  CaptureGuidance Idle(CaptureSessionManager& capture, int ticks = 1) {
    CaptureGuidance last;
    for (int tick = 0; tick < ticks; ++tick) {
      const auto guided = capture.OnMotion();
      EXPECT_TRUE(guided.ok()) << guided.status.detail;
      last = guided.value;
    }
    return last;
  }

  // Up to and including the tick that fills the burst, and not the ones that save it.
  CaptureGuidance FillWithoutSaving(CaptureSessionManager& capture, NodeId node) {
    const BurstSpec burst;
    EXPECT_TRUE(capture.ArmBurst(node, burst).ok());
    clock.AdvanceMs(burst.settleMs);
    CaptureGuidance guided;
    for (int tick = 0; tick < 20 && guided.action != GuidanceAction::CellDone; ++tick) {
      guided = Idle(capture);
      clock.AdvanceMs(burst.intervalMs);
    }
    EXPECT_EQ(guided.action, GuidanceAction::CellDone);
    return guided;
  }

  RingsCoveragePlannerEngine rings;
  std::shared_ptr<MemoryFrameStoreAccess> tiered;
  std::unique_ptr<FakeCameraAccess> lens;
  std::unique_ptr<CaptureSessionManager> saving;
};

TEST_F(SavingCapture, NothingOnDiskNamesAFrameThatIsNotThere) {
  CaptureOrderQualityEngine keepsTheFirst;   // a trim ends what the burst has just taken
  ReversedQualityEngine keepsTheLast;        // and one that ends what an earlier one did
  for (IFrameQualityEngine* ranking : {static_cast<IFrameQualityEngine*>(&keepsTheFirst),
                                       static_cast<IFrameQualityEngine*>(&keepsTheLast)}) {
    WatchedStore store(*tiered, *projects);
    WatchedProjects documents(*projects, sink);
    CaptureSessionManager capture =
        Manager({.planner = &rings, .quality = ranking, .camera = lens.get(), .frames = &store,
                 .projects = &documents});
    // A capture before this one, whose document must not outlive its frames either.
    ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
    const NodeId node = AimedNode(capture);
    for (int burst = 0; burst < 4; ++burst) {
      // The third while the store takes no document, so the trims pile up behind it.
      projects->RefuseWritesOf(burst == 2 ? kSessionDocumentKey : "");
      ASSERT_TRUE(FireBurstOn(capture, clock, node, BurstSpec{}).ok());
    }
    clock.AdvanceMs(10'000);   // past the wait after a refusal
    ASSERT_EQ(Idle(capture, 20).saveState, SaveState::Saved);
    ASSERT_EQ(capture.Candidates(node).value.size(), 8u);
    EXPECT_EQ(sink.HeldCount(), 8u) << "a trimmed frame is still on disk";
    EXPECT_EQ(FramesOnDisk(*projects).size(), 8u);

    // Retaken before the last burst is on disk, and once more with a burst in flight.
    FillWithoutSaving(capture, node);
    ASSERT_TRUE(capture.RequestRetake(node, /*replace=*/true).ok());
    EXPECT_EQ(sink.HeldCount(), 0u);
    FillWithoutSaving(capture, node);
    Idle(capture, 2);
    ASSERT_TRUE(capture.ArmBurst(node, BurstSpec{}).ok());
    clock.AdvanceMs(BurstSpec{}.settleMs);
    Idle(capture);
    ASSERT_TRUE(capture.RequestRetake(node, /*replace=*/true).ok());
    EXPECT_EQ(tiered->Budget().value.heapUsedBytes, 0);

    FillWithoutSaving(capture, node);
    ASSERT_TRUE(capture.End().ok());
    EXPECT_EQ(FramesOnDisk(*projects).size(), 5u);
    EXPECT_EQ(sink.HeldCount(), 5u);
  }
}

TEST_F(SavingCapture, ACellIsWrittenOutOnePhotoATick) {
  // Five at once stop the page for a fifth of a second, on every cell.
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*saving);
  const int documents = projects->WriteCount();
  EXPECT_EQ(FillWithoutSaving(*saving, node).saveState, SaveState::Saving);
  EXPECT_EQ(sink.Writes(), 0) << "the tick that ranks the burst has enough to do";

  for (int photo = 1; photo <= 5; ++photo) {
    EXPECT_EQ(projects->WriteCount(), documents) << "written with photos still to come";
    EXPECT_EQ(Idle(*saving).saveState, SaveState::Saving);
    EXPECT_EQ(sink.Writes(), photo);
  }
  EXPECT_EQ(Idle(*saving).saveState, SaveState::Saved);
  EXPECT_EQ(projects->WriteCount(), documents + 1);
  Idle(*saving, 5);
  EXPECT_EQ(projects->WriteCount(), documents + 1) << "and nothing is written twice";
  EXPECT_EQ(sink.Writes(), 5);

  // A retake's document does not wait for the photos that were already there.
  FillWithoutSaving(*saving, node);
  Idle(*saving, 5);
  EXPECT_EQ(Idle(*saving).saveState, SaveState::Saved);
  EXPECT_EQ(projects->WriteCount(), documents + 2);
}

TEST_F(SavingCapture, ATabKilledBetweenAPhotoAndTheDocumentLosesOnlyThatCell) {
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  const std::vector<CoverageNode> nodes = saving->GetPlan().value.nodes;
  const NodeId first = AimedNode(*saving);
  ASSERT_TRUE(FireBurstOn(*saving, clock, first, BurstSpec{}).ok());
  const auto& second = *std::find_if(nodes.begin(), nodes.end(), [&](const CoverageNode& node) {
    return node.id != first;
  });
  TurnTo(*saving, *sensor, pose, second.targetOrientation);
  FillWithoutSaving(*saving, second.id);
  Idle(*saving, 3);
  ASSERT_GT(sink.HeldCount(), 5u) << "the kill has to come partway through the second cell";

  auto fresh_store = NewStore();
  FakeCameraAccess fresh_camera(fresh_store);
  CaptureSessionManager resumed = Manager({.camera = &fresh_camera, .frames = fresh_store.get()});
  ASSERT_TRUE(resumed.Resume(kProject).ok());
  EXPECT_EQ(resumed.Candidates(first).value.size(), 5u);
  EXPECT_TRUE(resumed.Candidates(second.id).value.empty());
  EXPECT_EQ(resumed.Coverage().value.nodesSatisfied, 1);
}

TEST_F(SavingCapture, TheLastCellOfTheSphereIsSavedOnTheTickThatSaysSo) {
  // The page has nothing left to ask for, and the phone goes back in a pocket.
  CaptureSessionManager capture =
      Manager({.camera = lens.get(), .frames = tiered.get()});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  FillWithoutSaving(capture, AimedNode(capture));
  const CaptureGuidance done = Idle(capture);
  ASSERT_EQ(done.action, GuidanceAction::SphereDone);
  EXPECT_EQ(done.saveState, SaveState::Saved);
  EXPECT_EQ(FramesOnDisk(*projects).size(), 5u);
  EXPECT_EQ(sink.HeldCount(), 5u);
}

TEST_F(SavingCapture, AFailingTickSavesWhatIsWaiting) {
  // The page may stop ticking once a tick fails.
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*saving);
  FillWithoutSaving(*saving, node);
  ASSERT_TRUE(saving->ArmBurst(node, BurstSpec{}).ok());
  lens->BeLateFor(1);
  clock.AdvanceMs(BurstSpec{}.settleMs);
  ASSERT_FALSE(saving->OnMotion().ok());
  EXPECT_EQ(FramesOnDisk(*projects).size(), 5u);
}

TEST_F(SavingCapture, AFullDiskIsSaidAndSavingResumesOnceThereIsRoom) {
  StubbornStore counted(tiered);
  CaptureSessionManager capture =
      Manager({.planner = &rings, .camera = lens.get(), .frames = &counted});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(capture);
  ASSERT_EQ(Idle(capture).saveState, SaveState::Saved);
  sink.FailWrites(true);
  FillWithoutSaving(capture, node);
  EXPECT_EQ(Idle(capture, 6).saveState, SaveState::NotSaving);
  // Captured all the same, and named, so that a build in this tab has the photos.
  EXPECT_EQ(capture.Candidates(node).value.size(), 5u);
  EXPECT_EQ(FramesOnDisk(*projects).size(), 5u);
  EXPECT_EQ(sink.HeldCount(), 0u);

  // Not offered megabytes on every tick meanwhile.
  const int refused = counted.Demotions();
  EXPECT_EQ(refused, 5);
  clock.AdvanceMs(1'000);
  Idle(capture, 20);
  EXPECT_EQ(counted.Demotions(), refused);
  clock.AdvanceMs(10'000);
  Idle(capture, 20);
  EXPECT_EQ(counted.Demotions(), refused + 1);

  sink.FailWrites(false);
  clock.AdvanceMs(10'000);
  EXPECT_EQ(Idle(capture, 6).saveState, SaveState::Saved);
  EXPECT_EQ(sink.HeldCount(), 5u);
}

TEST_F(SavingCapture, ADocumentTheStoreWillNotTakeIsSaidAndTriedAgain) {
  projects->RefuseWritesOf(kSessionDocumentKey);
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  EXPECT_EQ(Idle(*saving).saveState, SaveState::NotSaving) << "refused from the first tick";
  ASSERT_TRUE(FireBurstOn(*saving, clock, AimedNode(*saving), BurstSpec{}).ok());
  EXPECT_EQ(Idle(*saving, 8).saveState, SaveState::NotSaving);

  projects->RefuseWritesOf("");
  clock.AdvanceMs(10'000);
  EXPECT_EQ(Idle(*saving).saveState, SaveState::Saved);
  EXPECT_EQ(FramesOnDisk(*projects).size(), 5u);
}

// `Delete` of a capture that was not ended first: the photos go at once, and nothing this session does
// afterwards brings any of the project back.
TEST_F(SavingCapture, AProjectDeletedWhileItIsCapturedStaysDeleted) {
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*saving);
  ASSERT_TRUE(FireBurstOn(*saving, clock, node, BurstSpec{}).ok());
  ASSERT_EQ(sink.HeldCount(kProject), 5u);
  FakeImageCodecAccess codec(tiered);
  FakeExportAccess exporter;
  ASSERT_TRUE(ProjectManager(*projects, *tiered, codec, exporter).Delete(kProject).ok());

  ASSERT_TRUE(FireBurstOn(*saving, clock, node, BurstSpec{}).ok());
  EXPECT_EQ(Idle(*saving, 10).saveState, SaveState::NotSaving);
  EXPECT_EQ(saving->RequestRetake(node, /*replace=*/true).code, StatusCode::NotFound);
  EXPECT_EQ(saving->End().code, StatusCode::NotFound) << "what was shot since is lost, and it says so";
  EXPECT_FALSE(lens->IsOpen());

  EXPECT_EQ(sink.HeldCount(kProject), 0u);
  EXPECT_EQ(projects->ReadDocument(kProject, kSessionDocumentKey).status.code, StatusCode::NotFound);
  EXPECT_TRUE(projects->ListProjects().value.empty());
}

// The photos the full disk refused are in this tab's memory, and only there. Resumed in the same tab,
// the capture has them and goes on offering them to the disk.
TEST_F(SavingCapture, APhotoTheDiskRefusedSurvivesAResumeInTheSameTab) {
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*saving);
  sink.FailWrites(true);
  ASSERT_TRUE(FireBurstOn(*saving, clock, node, BurstSpec{}).ok());
  ASSERT_TRUE(saving->End().ok());
  ASSERT_EQ(sink.HeldCount(), 0u) << "the premise";

  sink.FailWrites(false);
  ASSERT_TRUE(saving->Resume(kProject).ok());
  EXPECT_EQ(saving->Candidates(node).value.size(), 5u);
  Idle(*saving, 10);
  EXPECT_EQ(sink.HeldCount(), 5u);
}

TEST_F(CaptureSession, ADeviceWithNoTierIsNotReportedAsFailingToSave) {
  // It says so before the capture starts, and there is nothing here for a user to free.
  RingsCoveragePlannerEngine rings;
  CaptureSessionManager capture = Manager({.planner = &rings});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  ASSERT_TRUE(FireBurstOn(capture, clock, AimedNode(capture), BurstSpec{}).ok());
  EXPECT_EQ(capture.OnMotion().value.saveState, SaveState::Saved);
}

TEST_F(SavingCapture, ARetakeTheStoreWillNotWriteDownKeepsThePhotos) {
  // Forgotten first, the photos would be gone and the document would still call the cell captured.
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*saving);
  ASSERT_TRUE(FireBurstOn(*saving, clock, node, BurstSpec{}).ok());

  projects->RefuseWritesOf(kSessionDocumentKey, StatusCode::CodecFailure);
  EXPECT_EQ(saving->RequestRetake(node, /*replace=*/true).code, StatusCode::CodecFailure);
  EXPECT_EQ(saving->Candidates(node).value.size(), 5u);
  EXPECT_EQ(sink.HeldCount(), 5u);

  // The next document to land is of the capture as it stands, and takes nothing with it.
  projects->RefuseWritesOf("");
  clock.AdvanceMs(10'000);
  Idle(*saving);
  EXPECT_EQ(sink.HeldCount(), 5u);
  ASSERT_TRUE(saving->RequestRetake(node, /*replace=*/true).ok());
  EXPECT_TRUE(saving->Candidates(node).value.empty());
  EXPECT_EQ(sink.HeldCount(), 0u);
  EXPECT_TRUE(FramesOnDisk(*projects).empty());
}

TEST_F(SavingCapture, AnEndTheStoreWillNotWriteDownSaysSoAndEnds) {
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  projects->RefuseWritesOf(kSessionDocumentKey, StatusCode::CodecFailure);
  EXPECT_EQ(saving->End().code, StatusCode::CodecFailure);
  EXPECT_FALSE(lens->IsOpen());
  EXPECT_FALSE(saving->GetPlan().ok());
}

TEST_F(SavingCapture, AnEndOffersWhatTheDiskHadRefusedOnceMore) {
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(*saving);
  sink.FailWrites(true);
  FillWithoutSaving(*saving, node);
  ASSERT_EQ(Idle(*saving, 2).saveState, SaveState::NotSaving);
  ASSERT_EQ(sink.HeldCount(), 0u);

  sink.FailWrites(false);
  EXPECT_TRUE(saving->End().ok());
  EXPECT_EQ(sink.HeldCount(), 5u);
  EXPECT_EQ(FramesOnDisk(*projects).size(), 5u);
}

TEST_F(SavingCapture, APhotoIsKeptUntilTheOnesThatDisplacedItAreOnTheDisk) {
  ReversedQualityEngine newestFirst;
  CaptureSessionManager capture = Manager({.planner = &rings, .quality = &newestFirst,
                                           .camera = lens.get(), .frames = tiered.get()});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  const NodeId first = AimedNode(capture);
  ASSERT_TRUE(FireBurstOn(capture, clock, first, BurstSpec{}).ok());
  ASSERT_EQ(Idle(capture, 6).saveState, SaveState::Saved);
  const std::vector<FrameRef> safe = FramesOnDisk(*projects);
  sink.FailWrites(true);
  FillWithoutSaving(capture, first);
  ASSERT_EQ(Idle(capture, 6).saveState, SaveState::NotSaving);
  // What a page would find that is loaded now.
  std::set<uint64_t> named;
  for (const FrameRef& frame : FramesOnDisk(*projects)) named.insert(frame.id.value);
  for (const FrameRef& frame : safe) {
    EXPECT_TRUE(sink.Holds(frame.id.value)) << frame.id.value;
    EXPECT_TRUE(named.contains(frame.id.value)) << frame.id.value;
  }

  sink.FailWrites(false);
  CaptureGuidance guided;
  for (int tick = 0; tick < 20; ++tick) {
    clock.AdvanceMs(1000);
    guided = Idle(capture);
  }
  EXPECT_EQ(guided.saveState, SaveState::Saved);
  EXPECT_EQ(FramesOnDisk(*projects).size(), 8u);
  EXPECT_EQ(sink.HeldCount(), 8u);
}

TEST_F(SavingCapture, ACellRetakenAgainAndAgainOnAFullDiskHoldsNoMoreThanItsEight) {
  // A photo that never reached the disk is not kept for having been displaced.
  ReversedQualityEngine newestFirst;
  CaptureSessionManager capture = Manager({.planner = &rings, .quality = &newestFirst,
                                           .camera = lens.get(), .frames = tiered.get()});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  sink.FailWrites(true);
  const NodeId first = AimedNode(capture);
  for (int burst = 0; burst < 4; ++burst) FillWithoutSaving(capture, first);
  ASSERT_EQ(Idle(capture, 6).saveState, SaveState::NotSaving);
  const FrameRef photo = capture.Candidates(first).value.front().frame;
  EXPECT_EQ(tiered->Budget().value.heapUsedBytes, int64_t{8} * photo.stride * photo.height);
}

TEST_F(SavingCapture, ACellReplacedOnAFullDiskLeavesNoneOfItsPhotosBehind) {
  ReversedQualityEngine newestFirst;
  CaptureSessionManager capture = Manager({.planner = &rings, .quality = &newestFirst,
                                           .camera = lens.get(), .frames = tiered.get()});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  const NodeId first = AimedNode(capture);
  ASSERT_TRUE(FireBurstOn(capture, clock, first, BurstSpec{}).ok());
  ASSERT_EQ(Idle(capture, 6).saveState, SaveState::Saved);
  sink.FailWrites(true);
  FillWithoutSaving(capture, first);
  ASSERT_EQ(Idle(capture, 6).saveState, SaveState::NotSaving);

  // One that cannot be written down changes nothing, now or at the next document.
  const size_t named = FramesOnDisk(*projects).size();
  projects->RefuseWritesOf(kSessionDocumentKey);
  ASSERT_FALSE(capture.RequestRetake(first, /*replace=*/true).ok());
  projects->RefuseWritesOf("");
  clock.AdvanceMs(10'000);
  Idle(capture);
  EXPECT_EQ(FramesOnDisk(*projects).size(), named);

  ASSERT_TRUE(capture.RequestRetake(first, /*replace=*/true).ok());
  EXPECT_TRUE(FramesOnDisk(*projects).empty());
  EXPECT_EQ(sink.HeldCount(), 0u);
}

TEST_F(SavingCapture, AnEndThatLosesARetakeBringsBackThePhotosItDisplaced) {
  ReversedQualityEngine newestFirst;
  CaptureSessionManager capture = Manager({.planner = &rings, .quality = &newestFirst,
                                           .camera = lens.get(), .frames = tiered.get()});
  for (const int retakes : {1, 2}) {
    SCOPED_TRACE(retakes);
    ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
    const NodeId first = AimedNode(capture);
    ASSERT_TRUE(FireBurstOn(capture, clock, first, BurstSpec{}).ok());
    ASSERT_EQ(Idle(capture, 6).saveState, SaveState::Saved);
    const std::vector<FrameRef> safe = FramesOnDisk(*projects);
    sink.FailWrites(true);
    for (int retake = 0; retake < retakes; ++retake) FillWithoutSaving(capture, first);
    EXPECT_FALSE(capture.End().ok());
    sink.FailWrites(false);
    EXPECT_EQ(tiered->Budget().value.heapUsedBytes, 0);
    ASSERT_TRUE(capture.Resume(kProject).ok());
    std::set<uint64_t> kept;
    for (const Candidate& candidate : capture.Candidates(first).value) {
      kept.insert(candidate.frame.id.value);
    }
    for (const FrameRef& frame : safe) EXPECT_TRUE(kept.contains(frame.id.value));
    EXPECT_EQ(kept.size(), 5u);
    ASSERT_TRUE(capture.End().ok());
  }
}

TEST_F(SavingCapture, AnEndOnAFullDiskSaysSoAndKeepsWhatWasSaved) {
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  const NodeId first = AimedNode(*saving);
  ASSERT_TRUE(FireBurstOn(*saving, clock, first, BurstSpec{}).ok());
  ASSERT_EQ(Idle(*saving, 6).saveState, SaveState::Saved);
  ASSERT_TRUE(saving->RequestRetake(first, /*replace=*/false).ok());
  sink.FailWrites(true);
  FillWithoutSaving(*saving, first);
  EXPECT_FALSE(saving->End().ok()) << "five photos are gone, and nobody was told";
  EXPECT_EQ(tiered->Budget().value.heapUsedBytes, 0) << "held by nobody, and still charged for";

  // In the same page, whose store would otherwise still hold the frames the document names.
  sink.FailWrites(false);
  const auto again = saving->Resume(kProject);
  ASSERT_TRUE(again.ok()) << again.status.detail;
  EXPECT_EQ(saving->Candidates(first).value.size(), 5u);
}

TEST_F(SavingCapture, ACellWhosePhotosAnEndCouldNotSaveIsOpenAgain) {
  ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
  sink.FailWrites(true);
  FillWithoutSaving(*saving, AimedNode(*saving));
  EXPECT_FALSE(saving->End().ok());
  EXPECT_TRUE(FramesOnDisk(*projects).empty()) << "a listing would count the cell";
  sink.FailWrites(false);
  ASSERT_TRUE(saving->Resume(kProject).ok());
  EXPECT_EQ(saving->Coverage().value.nodesSatisfied, 0);
}

TEST_F(SavingCapture, ARolledBackFrameTheStoreWillNotLetGoOfIsForgottenLater) {
  StubbornStore stubborn(tiered);
  CaptureSessionManager capture =
      Manager({.planner = &rings, .camera = lens.get(), .frames = &stubborn});
  ASSERT_TRUE(capture.Begin(kProject, Spec()).ok());
  const NodeId node = AimedNode(capture);
  ASSERT_TRUE(capture.ArmBurst(node, BurstSpec{}).ok());
  clock.AdvanceMs(BurstSpec{}.settleMs);
  Idle(capture);
  stubborn.RefuseForget(true);
  ASSERT_TRUE(capture.RequestRetake(node, /*replace=*/false).ok());
  ASSERT_GT(tiered->Budget().value.heapUsedBytes, 0) << "the arrangement refused nothing";

  stubborn.RefuseForget(false);
  Idle(capture, 3);
  EXPECT_EQ(tiered->Budget().value.heapUsedBytes, 0);
}

class LostPhotos : public SavingCapture {
 protected:
  // Two cells on disk, and the tab that shot them gone.
  void SetUp() override {
    SavingCapture::SetUp();
    ASSERT_TRUE(saving->Begin(kProject, Spec()).ok());
    const std::vector<CoverageNode> nodes = saving->GetPlan().value.nodes;
    for (size_t cell = 0; cell < 2; ++cell) {
      TurnTo(*saving, *sensor, pose, nodes[cell].targetOrientation);
      ASSERT_TRUE(FireBurstOn(*saving, clock, nodes[cell].id, BurstSpec{}).ok());
      cells.push_back(nodes[cell].id);
    }
    lost = saving->Candidates(cells[0]).value;
    kept = saving->Candidates(cells[1]).value;
    ASSERT_TRUE(saving->End().ok());
    fresh = NewStore();
    fresh_lens = std::make_unique<FakeCameraAccess>(fresh);
  }

  std::vector<NodeId> cells;
  std::vector<Candidate> lost;
  std::vector<Candidate> kept;
  std::shared_ptr<MemoryFrameStoreAccess> fresh;
  std::unique_ptr<FakeCameraAccess> fresh_lens;
};

TEST_F(LostPhotos, ACellWhosePhotosAreGoneIsAHoleAgainAfterAResume) {
  for (const Candidate& candidate : lost) ASSERT_TRUE(sink.Drop(candidate.frame.id.value).ok());
  CaptureSessionManager resumed =
      Manager({.planner = &rings, .camera = fresh_lens.get(), .frames = fresh.get()});
  ASSERT_TRUE(resumed.Resume(kProject).ok());
  EXPECT_TRUE(resumed.Candidates(cells[0]).value.empty());
  EXPECT_EQ(resumed.Candidates(cells[1]).value.size(), 5u);
  EXPECT_EQ(resumed.Coverage().value.nodesSatisfied, 1);
  // Written down at once, since a build reads the document and fails on a frame it cannot find.
  EXPECT_EQ(FramesOnDisk(*projects).size(), 5u);

  // And shot again like any other hole.
  TurnTo(resumed, *sensor, pose, resumed.GetPlan().value.nodes[0].targetOrientation);
  EXPECT_TRUE(FireBurstOn(resumed, clock, cells[0], BurstSpec{}).ok());
  EXPECT_EQ(resumed.Coverage().value.nodesSatisfied, 2);
}

TEST_F(LostPhotos, ACellThatLostOnePhotoKeepsTheOthers) {
  ASSERT_TRUE(sink.Drop(lost.front().frame.id.value).ok());
  CaptureSessionManager resumed =
      Manager({.planner = &rings, .camera = fresh_lens.get(), .frames = fresh.get()});
  ASSERT_TRUE(resumed.Resume(kProject).ok());
  EXPECT_EQ(resumed.Candidates(cells[0]).value.size(), 4u);
  EXPECT_EQ(resumed.Coverage().value.nodesSatisfied, 2);
}

TEST_F(LostPhotos, ATierThatCannotSayReopensNothing) {
  // Not knowing is not the same as knowing they are gone, and a cell reopened is a photo forgotten.
  sink.FailHas(true);
  CaptureSessionManager resumed =
      Manager({.planner = &rings, .camera = fresh_lens.get(), .frames = fresh.get()});
  ASSERT_TRUE(resumed.Resume(kProject).ok());
  EXPECT_EQ(resumed.Coverage().value.nodesSatisfied, 2);
  EXPECT_EQ(FramesOnDisk(*projects).size(), 10u);
  EXPECT_EQ(sink.HeldCount(), 10u);
}

TEST_F(LostPhotos, AFrameNoStoreCouldHoldCostsItsPhotoAndNotTheResume) {
  size_t left = lost.size();
  for (const StatusCode code : {StatusCode::InvalidArgument, StatusCode::FrameStoreExhausted}) {
    auto inner = NewStore();
    FakeCameraAccess camera(inner);
    StubbornStore stubborn(inner);
    stubborn.RefuseToAdopt(lost[--left].frame.id, code);
    CaptureSessionManager resumed =
        Manager({.planner = &rings, .camera = &camera, .frames = &stubborn});
    const auto session = resumed.Resume(kProject);
    ASSERT_TRUE(session.ok()) << session.status.detail;
    EXPECT_EQ(resumed.Candidates(cells[0]).value.size(), left);
    EXPECT_EQ(resumed.Candidates(cells[1]).value.size(), 5u);
    ASSERT_TRUE(resumed.End().ok());
  }
}

}  // namespace
}  // namespace sphanorama
