// A capture whose documents stop reaching the disk. The browser's store accepts a document before
// it saves it, so the manager is never told. A tab killed then leaves an older document over a
// spill tier that has moved on: it names frames that are gone, and not all that are there.
#include "managers/capture_session_manager/capture_rig.h"

#include <memory>
#include <vector>

namespace sphanorama {
namespace {

class UnsavedDocuments : public ResumedSession {
 protected:
  void SetUp() override {
    ResumedSession::SetUp();
    tiered = NewStore();
    lens = std::make_unique<FakeCameraAccess>(tiered);
    capture.reset(new CaptureSessionManager(
        Manager({.planner = &rings, .camera = lens.get(), .frames = tiered.get()})));
    ASSERT_TRUE(capture->Begin(kProject, Spec()).ok());
    cells = capture->GetPlan().value.nodes;
    Shoot(cells[0]);
    projects->FailSaves(true);
  }

  void Shoot(const CoverageNode& cell) {
    TurnTo(*capture, *sensor, pose, cell.targetOrientation);
    const Status fired = FireBurstOn(*capture, clock, cell.id, BurstSpec{});
    ASSERT_TRUE(fired.ok()) << fired.detail;
  }

  size_t Photos(size_t cell) { return capture->Candidates(cells[cell].id).value.size(); }

  // The tab dies as it stands, and the next page resumes from what is on disk.
  void KillAndResume() {
    projects->Reopen();
    auto fresh = NewStore();
    auto fresh_lens = std::make_unique<FakeCameraAccess>(fresh);
    fresh_lens->FillFrom(kSecondLens);
    capture.reset(new CaptureSessionManager(
        Manager({.planner = &rings, .camera = fresh_lens.get(), .frames = fresh.get()})));
    tiered = std::move(fresh);
    lens = std::move(fresh_lens);
    const auto resumed = capture->Resume(kProject);
    ASSERT_TRUE(resumed.ok()) << resumed.status.detail;
  }

  // Every photo the capture names can be read, which a build asks of each of them.
  void ExpectEveryPhotoIsThere() {
    for (const CoverageNode& cell : cells) {
      for (const Candidate& candidate : capture->Candidates(cell.id).value) {
        EXPECT_TRUE(tiered->Pin(candidate.frame).ok()) << "cell " << cell.id.value;
        EXPECT_TRUE(tiered->Release(candidate.frame).ok());
      }
    }
  }

  // What every pixel is at least, in a photo taken since the tab died.
  static constexpr uint8_t kSecondLens = 100;

  RingsCoveragePlannerEngine rings;
  std::shared_ptr<MemoryFrameStoreAccess> tiered;
  std::unique_ptr<FakeCameraAccess> lens;
  std::unique_ptr<CaptureSessionManager> capture;
  std::vector<CoverageNode> cells;
};

TEST_F(UnsavedDocuments, ACellShotMeanwhileIsAHoleAgainAndCanBeShotAgain) {
  Shoot(cells[1]);
  ASSERT_EQ(Photos(1), 5u);
  KillAndResume();
  EXPECT_EQ(Photos(0), 5u);
  EXPECT_EQ(Photos(1), 0u);

  // Under the identities the lost photos had, whose bytes are still in the tier.
  projects->FailSaves(false);
  Shoot(cells[1]);
  KillAndResume();
  EXPECT_EQ(Photos(1), 5u);
  for (const Candidate& candidate : capture->Candidates(cells[1].id).value) {
    const auto pixels = tiered->Pin(candidate.frame);
    ASSERT_TRUE(pixels.ok()) << pixels.status.detail;
    EXPECT_GE(pixels.value.front(), kSecondLens) << "the photo is one from before the tab died";
    EXPECT_TRUE(tiered->Release(candidate.frame).ok());
  }
}

TEST_F(UnsavedDocuments, ACellEmptiedMeanwhileIsAHoleRatherThanPhotosThatAreGone) {
  // Beside one that stays, because a capture that has lost every photo is refused.
  projects->FailSaves(false);
  Shoot(cells[1]);
  projects->FailSaves(true);
  ASSERT_TRUE(capture->RequestRetake(cells[0].id, /*replace=*/true).ok());
  KillAndResume();
  EXPECT_EQ(Photos(0), 0u);
  EXPECT_EQ(Photos(1), 5u);
  EXPECT_EQ(capture->Coverage().value.nodesSatisfied, 1);
}

TEST_F(UnsavedDocuments, ACellTrimmedMeanwhileKeepsThePhotosThatAreLeft) {
  // Ranked backwards, so a burst pushes out what the one before it took.
  ReversedQualityEngine keepsTheLast;
  projects->FailSaves(false);
  ASSERT_TRUE(capture->End().ok());
  capture.reset(new CaptureSessionManager(Manager({.planner = &rings,
                                                   .quality = &keepsTheLast,
                                                   .camera = lens.get(),
                                                   .frames = tiered.get()})));
  ASSERT_TRUE(capture->Begin(kProject, Spec()).ok());
  Shoot(cells[0]);
  projects->FailSaves(true);
  Shoot(cells[0]);
  ASSERT_EQ(Photos(0), 8u);

  KillAndResume();
  EXPECT_EQ(Photos(0), 3u) << "the document on disk names five, and two of them were let go";
  ExpectEveryPhotoIsThere();
}

}  // namespace
}  // namespace sphanorama
