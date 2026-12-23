// The questions every manager asks about a saved capture, answered here once.
#include <gtest/gtest.h>

#include <string>

#include "utilities/saved_capture.h"

namespace sphanorama {
namespace {

constexpr ProjectId kProject{7};

Result<std::string> Refused(StatusCode code) {
  return Err<std::string>(code, "a store", "why");
}

SessionDocument Capture(uint64_t generation, bool withFrame) {
  SessionDocument capture;
  capture.session = 1;
  capture.generation = generation;
  CoverageNode cell;
  cell.id = NodeId{1};
  cell.acceptanceConeDeg = capture.spec.acceptanceConeDeg;
  capture.nodes.push_back(cell);
  if (withFrame) {
    Candidate candidate;
    candidate.id = CandidateId{1};
    candidate.node = cell.id;
    candidate.frame.id = FrameId{1};
    candidate.frame.buffer = BufferId{1};
    capture.candidates.push_back(candidate);
  }
  return capture;
}

TEST(SavedCapture, AProjectIsThereWhenItsTitleIs) {
  EXPECT_TRUE(ProjectExists(kProject, Ok(std::string("kitchen")), "Asker").ok());

  const Status absent = ProjectExists(kProject, Refused(StatusCode::NotFound), "Asker");
  EXPECT_EQ(absent.code, StatusCode::NotFound);
  EXPECT_EQ(absent.component, "Asker");
  EXPECT_EQ(absent.detail, "project 7 does not exist");
}

TEST(SavedCapture, AStoreThatCouldNotSayHasNotSaidNo) {
  const Status title =
      ProjectExists(kProject, Refused(StatusCode::StorageQuotaExceeded), "Asker");
  EXPECT_EQ(title.code, StatusCode::StorageQuotaExceeded);
  EXPECT_EQ(title.component, "a store");
  EXPECT_EQ(title.detail, "why");

  const Status capture =
      ReadCapture(kProject, Refused(StatusCode::StorageQuotaExceeded), "Asker").status;
  EXPECT_EQ(capture.code, StatusCode::StorageQuotaExceeded);
  EXPECT_EQ(capture.component, "a store");
  EXPECT_EQ(capture.detail, "why");
}

TEST(SavedCapture, ACaptureIsReadOrItsAbsenceIsSaid) {
  const Result<SessionDocument> read =
      ReadCapture(kProject, Ok(EncodeSessionDocument(Capture(3, true))), "Asker");
  ASSERT_TRUE(read.ok()) << read.status.detail;
  EXPECT_EQ(read.value.generation, 3u);
  EXPECT_EQ(read.value.candidates.size(), 1u);

  const Status absent = ReadCapture(kProject, Refused(StatusCode::NotFound), "Asker").status;
  EXPECT_EQ(absent.code, StatusCode::NotFound);
  EXPECT_EQ(absent.component, "Asker");
  EXPECT_EQ(absent.detail, "project 7 holds no capture");

  const Status unreadable =
      ReadCapture(kProject, Ok(std::string("sphanorama-session 999\n")), "Asker").status;
  EXPECT_EQ(unreadable.code, StatusCode::Unsupported);
  EXPECT_EQ(unreadable.component, "Asker");
}

TEST(SavedCapture, ATierHoldsTheCaptureThatNamesIt) {
  EXPECT_TRUE(TierHolds(3, Capture(3, true)));
  EXPECT_FALSE(TierHolds(4, Capture(3, true)));
  EXPECT_FALSE(TierHolds(0, Capture(3, true)));
  EXPECT_FALSE(TierHolds(3, Capture(0, true)));
  EXPECT_FALSE(TierHolds(3, Capture(0, false)));
}

// Zero is a store with no tier. Its identities start again with every page, so a frame found there
// by its number is whichever this page took.
TEST(SavedCapture, AStoreWithNoTierHoldsNobodysFrames) {
  EXPECT_FALSE(TierHolds(0, Capture(0, true)));
  EXPECT_TRUE(TierHolds(0, Capture(0, false))) << "and there are none to miss";
}

}  // namespace
}  // namespace sphanorama
