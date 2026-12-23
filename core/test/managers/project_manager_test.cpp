#include <gtest/gtest.h>

#include <limits>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "managers/project_manager/project_manager.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/fake_export_access.h"
#include "support/fake_image_codec_access.h"
#include "support/fake_project_store_access.h"
#include "support/fake_spill_sink.h"
#include "support/recording_frame_store_access.h"
#include "utilities/session_document.h"

namespace sphanorama {
namespace {

// A store that fails the reads of one document with a code of the test's choosing. No real store
// refuses a read with anything but `NotFound`, but the contract allows it, and a manager that took
// every failure for "nobody has chosen here" would answer a storage error with the ranking's pick.
class UnreadableProjectStoreAccess final : public IProjectStoreAccess {
 public:
  UnreadableProjectStoreAccess(IProjectStoreAccess& real, std::string key, StatusCode code)
      : real_(real), key_(std::move(key)), code_(code) {}

  Result<std::vector<ProjectId>> ListProjects() override { return real_.ListProjects(); }
  Result<ProjectId> IssueProjectId() override { return real_.IssueProjectId(); }
  Result<std::string> ReadDocument(ProjectId project, std::string_view key) override {
    if (key == key_) return Err<std::string>(code_, "test", "this document will not come back");
    return real_.ReadDocument(project, key);
  }
  Status WriteDocument(ProjectId project, std::string_view key, std::string_view value) override {
    return real_.WriteDocument(project, key, value);
  }
  Status DeleteProject(ProjectId project) override { return real_.DeleteProject(project); }

 private:
  IProjectStoreAccess& real_;
  std::string key_;
  StatusCode code_;
};

// A store that issues the id the test names, or refuses to issue one.
class IssuingProjectStoreAccess final : public IProjectStoreAccess {
 public:
  IssuingProjectStoreAccess(IProjectStoreAccess& real, Result<ProjectId> issue)
      : real_(real), issue_(std::move(issue)) {}

  Result<std::vector<ProjectId>> ListProjects() override { return real_.ListProjects(); }
  Result<ProjectId> IssueProjectId() override { return issue_; }
  Result<std::string> ReadDocument(ProjectId project, std::string_view key) override {
    return real_.ReadDocument(project, key);
  }
  Status WriteDocument(ProjectId project, std::string_view key, std::string_view value) override {
    return real_.WriteDocument(project, key, value);
  }
  Status DeleteProject(ProjectId project) override { return real_.DeleteProject(project); }

 private:
  IProjectStoreAccess& real_;
  Result<ProjectId> issue_;
};

class Projects : public ::testing::Test {
 protected:
  void SetUp() override {
    manager = std::make_unique<ProjectManager>(store, frames, codec, exporter);
  }
  // A project with a capture whose counter stands at `next`, since a pick names a candidate that a
  // capture issued.
  Result<ProjectId> Captured(const char* title, uint64_t next = 100, bool withFrame = false) {
    auto created = manager->Create(title);
    EXPECT_TRUE(created.ok());
    SessionDocument stored;
    stored.session = 1;
    stored.nextCandidate = next;
    // A plan has a cell at least, and a document without one is refused (ADR 0077).
    CoverageNode cell;
    cell.id = NodeId{1};
    cell.acceptanceConeDeg = stored.spec.acceptanceConeDeg;
    stored.nodes.push_back(cell);
    if (withFrame) {
      Candidate frame;
      frame.id = CandidateId{1};
      frame.node = cell.id;
      frame.frame.id = FrameId{1};
      frame.frame.buffer = BufferId{1};
      frame.frame.format = PixelFormat::RGBA8;
      frame.frame.width = 64;
      frame.frame.height = 48;
      frame.frame.stride = 64 * 4;
      stored.candidates.push_back(frame);
    }
    const std::string text = EncodeSessionDocument(stored);
    SessionDocument decoded;
    EXPECT_TRUE(DecodeSessionDocument(text, decoded));
    EXPECT_TRUE(store.WriteDocument(created.value, kSessionDocumentKey, text).ok());
    return created;
  }

  FakeProjectStoreAccess store;
  FakeSpillSink sink;
  MemoryFrameStoreAccess frames{1 << 20, &sink};
  FakeExportAccess exporter;
  // Over the same store, which the codec reads the panorama's pixels from.
  FakeImageCodecAccess codec{
      std::shared_ptr<IFrameStoreAccess>(&frames, [](IFrameStoreAccess*) {})};
  std::unique_ptr<ProjectManager> manager;

  // A complete build's panorama, as `IPanoramaBuildManager::Panorama` answers one: a preview the
  // core holds, and no tiles.
  PanoramaRef Panorama(int32_t width = 64, int32_t height = 32) {
    auto frame = frames.Allocate(width, height, PixelFormat::RGBA8);
    EXPECT_TRUE(frame.ok());
    PanoramaRef panorama;
    panorama.build = BuildId{3};
    panorama.width = width;
    panorama.height = height;
    panorama.preview = frame.value;
    return panorama;
  }

  ExportSpec Spec(const std::string& filename = "kitchen.jpg") {
    ExportSpec spec;
    spec.filename = filename;
    return spec;
  }
};

TEST_F(Projects, ANewProjectAppearsInTheListing) {
  auto created = manager->Create("kitchen");
  ASSERT_TRUE(created.ok());
  auto listed = manager->List();
  ASSERT_TRUE(listed.ok());
  ASSERT_EQ(listed.value.size(), 1u);
  EXPECT_EQ(listed.value.front().id.value, created.value.value);
  EXPECT_EQ(listed.value.front().title, "kitchen");
}

TEST_F(Projects, ProjectsGetDistinctIdentities) {
  EXPECT_NE(manager->Create("a").value.value, manager->Create("b").value.value);
}

TEST_F(Projects, AnEmptyTitleIsRefused) {
  // Untitled projects cannot be told apart in the listing, the one screen where a user has to.
  EXPECT_EQ(manager->Create("").status.code, StatusCode::InvalidArgument);
}

TEST_F(Projects, ListingIsEmptyBeforeAnythingIsCreated) {
  auto listed = manager->List();
  ASSERT_TRUE(listed.ok());
  EXPECT_TRUE(listed.value.empty());
}

TEST_F(Projects, AProjectWithASessionDocumentIsOfferedBackToTheUser) {
  // The page cannot find out by trying, because a resume that succeeds opens the camera and starts
  // tracking (ADR 0036).
  auto interrupted = manager->Create("interrupted");
  auto untouched = manager->Create("untouched");
  ASSERT_TRUE(interrupted.ok());
  ASSERT_TRUE(untouched.ok());
  ASSERT_TRUE(store.WriteDocument(interrupted.value, "session", "sphanorama-session 1\n").ok());

  auto listed = manager->List();
  ASSERT_TRUE(listed.ok());
  ASSERT_EQ(listed.value.size(), 2u);
  for (const ProjectSummary& summary : listed.value) {
    EXPECT_EQ(summary.hasSession, summary.id.value == interrupted.value.value)
        << "project " << summary.id.value;
  }
}

TEST_F(Projects, AListingThatCannotTellWhetherThereIsASessionSaysSo) {
  // `hasSession` false keeps a capture from being offered back, and a read that failed has not said
  // that there is none (ADR 0078).
  auto interrupted = manager->Create("interrupted");
  ASSERT_TRUE(interrupted.ok());
  ASSERT_TRUE(store.WriteDocument(interrupted.value, "session", "sphanorama-session 1\n").ok());
  // Two codes, so an answer the manager chose itself cannot pass for the store's.
  for (const StatusCode code : {StatusCode::StorageQuotaExceeded, StatusCode::CodecFailure}) {
    UnreadableProjectStoreAccess unreadable(store, "session", code);
    ProjectManager listing(unreadable, frames, codec, exporter);
    auto listed = listing.List();
    EXPECT_FALSE(listed.ok())
        << "a project whose session could not be read was listed as having none";
    EXPECT_EQ(listed.status.code, code) << listed.status.detail;
  }

  // Absence is still absence.
  UnreadableProjectStoreAccess absent(store, "session", StatusCode::NotFound);
  ProjectManager listingAbsent(absent, frames, codec, exporter);
  auto none = listingAbsent.List();
  ASSERT_TRUE(none.ok()) << none.status.detail;
  EXPECT_FALSE(none.value.front().hasSession);
}

TEST_F(Projects, TheSessionFlagIsReadOffTheStoreEveryTime) {
  // A session document appears while this manager is alive, because a capture writes one after
  // every burst. A listing that answered from anything but the store would call that capture
  // unresumable in the very tab that made it.
  auto created = manager->Create("kitchen");
  ASSERT_FALSE(manager->List().value.front().hasSession);

  ASSERT_TRUE(store.WriteDocument(created.value, "session", "sphanorama-session 1\n").ok());
  EXPECT_TRUE(manager->List().value.front().hasSession);

  // A manager that never saw it written agrees, as after a reload.
  ProjectManager reloaded(store, frames, codec, exporter);
  EXPECT_TRUE(reloaded.List().value.front().hasSession);
}

// Offered, a capture whose photos are gone would be refused, and offered again on every load (ADR
// 0083).
TEST_F(Projects, ACaptureWhosePhotosAreGoneIsListedAsSo) {
  const auto kept = Captured("kept", 100, true);
  const auto gone = Captured("gone", 100, true);
  ASSERT_TRUE(Captured("no photo taken").ok());
  ASSERT_TRUE(frames.Open(kept.value).ok());
  const auto photo = frames.Allocate(8, 8, PixelFormat::RGBA8);
  ASSERT_TRUE(frames.Demote(photo.value, Residency::Spilled).ok());
  ASSERT_TRUE(frames.Open(ProjectId{404}).ok());

  const auto missing = [&] {
    std::set<std::string> titles;
    const auto listed = manager->List();
    EXPECT_TRUE(listed.ok()) << listed.status.detail;
    EXPECT_EQ(listed.value.size(), 3u);
    for (const ProjectSummary& summary : listed.value) {
      EXPECT_TRUE(summary.hasSession) << summary.title;
      if (summary.photosMissing) titles.insert(summary.title);
    }
    return titles;
  };
  EXPECT_EQ(missing(), std::set<std::string>{"gone"});
  // Asked on every listing.
  ASSERT_TRUE(frames.Remove(kept.value).ok());
  EXPECT_EQ(missing(), (std::set<std::string>{"gone", "kept"}));
}

// A document this build cannot read does not say which photos it names. It stays on offer, so that
// the refusal can say it is kept for a build that can read it (ADR 0039).
TEST_F(Projects, ASessionThisBuildCannotReadIsNotSaidToMissItsPhotos) {
  auto created = manager->Create("unreadable");
  ASSERT_TRUE(created.ok());
  ASSERT_TRUE(store.WriteDocument(created.value, "session", "sphanorama-session 1\n").ok());
  auto listed = manager->List();
  ASSERT_TRUE(listed.ok()) << listed.status.detail;
  EXPECT_TRUE(listed.value.front().hasSession);
  EXPECT_FALSE(listed.value.front().photosMissing);
  // Said, so the page can rank it after any capture it can give back.
  EXPECT_TRUE(listed.value.front().sessionUnreadable);

  // A readable session is not, nor a project with no session.
  ASSERT_TRUE(Captured("readable").ok());
  ASSERT_TRUE(manager->Create("never captured").ok());
  listed = manager->List();
  ASSERT_TRUE(listed.ok()) << listed.status.detail;
  for (const ProjectSummary& summary : listed.value) {
    EXPECT_EQ(summary.sessionUnreadable, summary.title == "unreadable") << summary.title;
  }
}

// A device that cannot say whether it has a capture's photos has not said that it has none, and one
// such capture must not hide the others.
TEST_F(Projects, ACaptureWhosePhotosCannotBeLookedForIsListedAsIfTheyWereThere) {
  ASSERT_TRUE(Captured("captured", 100, true).ok());
  ASSERT_TRUE(manager->Create("nothing captured").ok());
  ASSERT_TRUE(manager->List().value.front().photosMissing) << "the premise: it has none";

  sink.FailHasPhotos(true);
  const auto listed = manager->List();
  ASSERT_TRUE(listed.ok()) << listed.status.detail;
  ASSERT_EQ(listed.value.size(), 2u);
  EXPECT_TRUE(listed.value.front().hasSession);
  EXPECT_FALSE(listed.value.front().photosMissing);
}

// What the page asks before it erases a capture: one without a photo costs nothing to start over.
TEST_F(Projects, AListingSaysHowManyCellsOfACaptureHoldAPhoto) {
  auto created = manager->Create("kitchen");
  ASSERT_TRUE(created.ok());
  const auto listed = [&] {
    auto all = manager->List();
    EXPECT_TRUE(all.ok()) << all.status.detail;
    return all.ok() && all.value.size() == 1 ? all.value.front() : ProjectSummary{};
  };
  EXPECT_EQ(listed().nodesTotal, 0) << "nothing was captured here";

  SessionDocument capture;
  capture.session = 1;
  capture.nextCandidate = 10;
  for (uint64_t node = 1; node <= 5; ++node) {
    CoverageNode cell;
    cell.id = NodeId{node};
    cell.acceptanceConeDeg = capture.spec.acceptanceConeDeg;
    capture.nodes.push_back(cell);
  }
  ASSERT_TRUE(
      store.WriteDocument(created.value, kSessionDocumentKey, EncodeSessionDocument(capture)).ok());
  EXPECT_EQ(listed().nodesTotal, 5);
  EXPECT_EQ(listed().nodesSatisfied, 0);

  // A burst leaves a cell with several photos, and it is one cell still.
  uint64_t next = 1;
  for (const uint64_t node : {2, 4, 2, 4, 4}) {
    Candidate photo;
    photo.id = CandidateId{next};
    photo.node = NodeId{node};
    photo.frame.id = FrameId{next};
    photo.frame.buffer = BufferId{next};
    capture.candidates.push_back(photo);
    ++next;
  }
  const std::string filled = EncodeSessionDocument(capture);
  ASSERT_TRUE(store.WriteDocument(created.value, kSessionDocumentKey, filled).ok());
  EXPECT_EQ(listed().nodesTotal, 5);
  EXPECT_EQ(listed().nodesSatisfied, 2);

  // A photo that the disk never took is not there after a reload. One is enough for the cell.
  capture.unsaved = {1, 2, 4};
  ASSERT_TRUE(
      store.WriteDocument(created.value, kSessionDocumentKey, EncodeSessionDocument(capture)).ok());
  EXPECT_EQ(listed().nodesSatisfied, 2);
  capture.unsaved = {2, 4, 5};
  ASSERT_TRUE(
      store.WriteDocument(created.value, kSessionDocumentKey, EncodeSessionDocument(capture)).ok());
  EXPECT_EQ(listed().nodesSatisfied, 1);
  // With none left `Resume` says that they are gone, and so does this.
  capture.unsaved = {1, 2, 3, 4, 5};
  ASSERT_TRUE(
      store.WriteDocument(created.value, kSessionDocumentKey, EncodeSessionDocument(capture)).ok());
  EXPECT_EQ(listed().nodesSatisfied, 0);
  EXPECT_TRUE(listed().photosMissing);

  // One this build cannot read has not been counted.
  ASSERT_TRUE(store.WriteDocument(created.value, kSessionDocumentKey, filled + "gains 1\n").ok());
  EXPECT_TRUE(listed().sessionUnreadable);
  EXPECT_EQ(listed().nodesTotal, 0);
  EXPECT_EQ(listed().nodesSatisfied, 0);
}

// A tab that captured a project while another deleted it still writes its document back, under an
// id that has no title. No pick is taken in it and no build is made of it, so it is not offered.
TEST_F(Projects, ACaptureLeftUnderADeletedProjectIsNotListed) {
  auto created = Captured("kitchen", 100, true);
  ASSERT_TRUE(created.ok());
  const std::string checkpoint = store.ReadDocument(created.value, kSessionDocumentKey).value;
  ASSERT_TRUE(manager->Delete(created.value).ok());
  ASSERT_TRUE(store.WriteDocument(created.value, kSessionDocumentKey, checkpoint).ok());
  ASSERT_TRUE(manager->Create("garden").ok());

  auto listed = manager->List();
  ASSERT_TRUE(listed.ok()) << listed.status.detail;
  ASSERT_EQ(listed.value.size(), 1u);
  EXPECT_EQ(listed.value.front().title, "garden");
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{1}, CandidateId{1}).code,
            StatusCode::NotFound);
}

// A title that could not be read has not said that there is no project (ADR 0078).
TEST_F(Projects, ATitleThatCannotBeReadIsNotAMissingProject) {
  auto created = Captured("kitchen");
  UnreadableProjectStoreAccess broken{store, "title", StatusCode::StorageQuotaExceeded};
  ProjectManager asking{broken, frames, codec, exporter};
  EXPECT_EQ(asking.SetSelection(created.value, NodeId{1}, CandidateId{1}).code,
            StatusCode::StorageQuotaExceeded);
  EXPECT_EQ(asking.GetSelection(created.value, NodeId{1}).status.code,
            StatusCode::StorageQuotaExceeded);
  // Listed without its name, because left out, its capture would not be offered back.
  auto listed = asking.List();
  ASSERT_TRUE(listed.ok()) << listed.status.detail;
  ASSERT_EQ(listed.value.size(), 1u);
  EXPECT_EQ(listed.value.front().title, "");
  EXPECT_TRUE(listed.value.front().hasSession);
}

TEST_F(Projects, DeletingRemovesItFromTheListing) {
  auto created = manager->Create("kitchen");
  ASSERT_TRUE(manager->Delete(created.value).ok());
  EXPECT_TRUE(manager->List().value.empty());
}

TEST_F(Projects, DeletingTakesThePhotosWithIt) {
  const auto kitchen = Captured("kitchen", 100, true);
  const auto garden = Captured("garden", 100, true);
  for (const ProjectId project : {garden.value, kitchen.value}) {
    ASSERT_TRUE(frames.Open(project).ok());
    const auto photo = frames.Allocate(8, 8, PixelFormat::RGBA8);
    ASSERT_TRUE(frames.Demote(photo.value, Residency::Spilled).ok());
  }
  // The open one, and one from an earlier page.
  ASSERT_TRUE(manager->Delete(kitchen.value).ok());
  EXPECT_EQ(sink.HeldCount(kitchen.value), 0u);
  EXPECT_EQ(sink.HeldCount(garden.value), 1u);
  ASSERT_TRUE(manager->Delete(garden.value).ok());
  EXPECT_EQ(sink.HeldCount(garden.value), 0u);
  EXPECT_TRUE(manager->List().value.empty());
}

// The photos go first. If another tab refuses that, or the page is killed before the documents go,
// the project is still listed and can be deleted again. The other way round, gigabytes would stay
// that nothing names.
TEST_F(Projects, ADeleteThatCannotTakeThePhotosLeavesTheProject) {
  const auto created = Captured("kitchen", 100, true);
  ASSERT_TRUE(frames.Open(created.value).ok());
  const auto photo = frames.Allocate(8, 8, PixelFormat::RGBA8);
  ASSERT_TRUE(frames.Demote(photo.value, Residency::Spilled).ok());

  sink.FailRemoves(true);
  EXPECT_EQ(manager->Delete(created.value).code, StatusCode::Busy);
  ASSERT_EQ(manager->List().value.size(), 1u);
  EXPECT_FALSE(manager->List().value.front().photosMissing);

  sink.FailRemoves(false);
  EXPECT_TRUE(manager->Delete(created.value).ok());
}

TEST_F(Projects, DeletingSomethingThatDoesNotExistIsRefused) {
  EXPECT_EQ(manager->Delete(ProjectId{404}).code, StatusCode::NotFound);
}

TEST_F(Projects, SelectionIsRecordedAgainstTheProject) {
  auto created = Captured("kitchen");
  const auto before = store.WriteCount();
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());
  EXPECT_GT(store.WriteCount(), before);
}

TEST_F(Projects, SelectionOnAnUnknownProjectIsRefused) {
  EXPECT_EQ(manager->SetSelection(ProjectId{404}, NodeId{1}, CandidateId{1}).code,
            StatusCode::NotFound);
}

TEST_F(Projects, AnUnsetIdIsNotASelection) {
  // Zero is what `GetSelection` answers for "nobody has chosen here", so it must never be written.
  // `Id::valid()` is `value != 0`, and every counter starts at 1.
  auto created = Captured("kitchen");
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{3}, CandidateId{0}).code,
            StatusCode::InvalidArgument);
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{0}, CandidateId{7}).code,
            StatusCode::InvalidArgument);
  // Nor the largest identity, which no counter can step past.
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{3},
                                  CandidateId{std::numeric_limits<uint64_t>::max()}).code,
            StatusCode::InvalidArgument);

  // And nothing was written.
  auto chosen = manager->GetSelection(created.value, NodeId{3});
  EXPECT_TRUE(chosen.ok()) << chosen.status.detail;
  EXPECT_EQ(chosen.value.value, 0u);
}

TEST_F(Projects, AskingAboutAnUnsetCellIsACallerMistakeRatherThanAnEmptyAnswer) {
  // `SetSelection` refuses an unset cell, so `selection/0` is a key nothing can write. Answered
  // "nobody has chosen here", an id the caller never set would look like a real cell.
  auto created = manager->Create("kitchen");
  auto asked = manager->GetSelection(created.value, NodeId{0});
  EXPECT_FALSE(asked.ok());
  EXPECT_EQ(asked.status.code, StatusCode::InvalidArgument);

  // A real cell with nothing recorded still answers zero.
  auto empty = manager->GetSelection(created.value, NodeId{9});
  EXPECT_TRUE(empty.ok()) << empty.status.detail;
  EXPECT_EQ(empty.value.value, 0u);
}

TEST_F(Projects, AReadThatFailedIsNotACellNobodyHasChosenFor) {
  // A failure is not absence. Answered zero, a cell whose pick could not be read would show the
  // ranking's photo, and the screen would quietly disagree with the build.
  auto created = Captured("kitchen");
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());

  UnreadableProjectStoreAccess broken{store, "selection/3", StatusCode::Internal};
  ProjectManager reader{broken, frames, codec, exporter};
  auto chosen = reader.GetSelection(created.value, NodeId{3});
  EXPECT_FALSE(chosen.ok()) << "a store that could not answer was read as an unchosen cell";
  EXPECT_EQ(chosen.status.code, StatusCode::Internal);

  // A missing document still answers zero through the same store.
  auto empty = reader.GetSelection(created.value, NodeId{4});
  EXPECT_TRUE(empty.ok()) << empty.status.detail;
  EXPECT_EQ(empty.value.value, 0u);
}

TEST_F(Projects, ARecordedSelectionCanBeReadBack) {
  // A client that has just been reloaded knows of no pick, and the build reads this document.
  auto created = Captured("kitchen");
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());

  auto chosen = manager->GetSelection(created.value, NodeId{3});
  ASSERT_TRUE(chosen.ok()) << chosen.status.detail;
  EXPECT_EQ(chosen.value.value, 7u);
}

TEST_F(Projects, ACellNobodyHasChosenForAnswersZeroRatherThanFailing) {
  // Not `NotFound`: a client tells a call that failed from one that worked by its status, so an
  // unreadable project would look like one nobody has edited.
  auto created = manager->Create("kitchen");
  auto chosen = manager->GetSelection(created.value, NodeId{9});
  ASSERT_TRUE(chosen.ok()) << chosen.status.detail;
  EXPECT_EQ(chosen.value.value, 0u);
  EXPECT_FALSE(chosen.value.valid());
}

TEST_F(Projects, ASelectionIsPerCellAndPerProject) {
  // The key carries the cell and the project.
  auto kitchen = Captured("kitchen");
  auto garden = Captured("garden");
  ASSERT_TRUE(manager->SetSelection(kitchen.value, NodeId{3}, CandidateId{7}).ok());
  ASSERT_TRUE(manager->SetSelection(kitchen.value, NodeId{4}, CandidateId{11}).ok());
  ASSERT_TRUE(manager->SetSelection(garden.value, NodeId{3}, CandidateId{2}).ok());

  EXPECT_EQ(manager->GetSelection(kitchen.value, NodeId{3}).value.value, 7u);
  EXPECT_EQ(manager->GetSelection(kitchen.value, NodeId{4}).value.value, 11u);
  EXPECT_EQ(manager->GetSelection(garden.value, NodeId{3}).value.value, 2u);
}

TEST_F(Projects, TheLastChoiceForACellIsTheOneThatAnswers) {
  // A second press overwrites the first.
  auto created = Captured("kitchen");
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{8}).ok());
  EXPECT_EQ(manager->GetSelection(created.value, NodeId{3}).value.value, 8u);
}

TEST_F(Projects, ASelectionDocumentThatIsNotACandidateIsRefusedRatherThanGuessed) {
  // Anything with the page's origin can edit this storage, so what comes back is checked. A parser
  // that stops at the first non-digit would answer 7 for "7x", a candidate nobody chose.
  auto created = Captured("kitchen");
  for (const char* garbage : {"", "  ", "seven", "7x", "-1", "0", "9999999999999999999999"}) {
    ASSERT_TRUE(store.WriteDocument(created.value, "selection/3", garbage).ok()) << garbage;
    auto chosen = manager->GetSelection(created.value, NodeId{3});
    EXPECT_FALSE(chosen.ok()) << "\"" << garbage << "\" was read as a selection";
    EXPECT_EQ(chosen.status.code, StatusCode::Internal) << garbage;
  }

  // A real one still reads.
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());
  EXPECT_EQ(manager->GetSelection(created.value, NodeId{3}).value.value, 7u);
}

// A candidate a capture of this project issued is one below its document's counter. A pick of any
// other would step the tab's counter past it, onto identities nobody could pick (ADR 0070).
TEST_F(Projects, APickNamesACandidateACaptureIssued) {
  auto created = Captured("kitchen", 8);
  EXPECT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{4}, CandidateId{8}).code,
            StatusCode::InvalidArgument);
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{4},
                                  CandidateId{(uint64_t{1} << 51) - 1}).code,
            StatusCode::InvalidArgument);
  EXPECT_EQ(manager->GetSelection(created.value, NodeId{3}).value.value, 7u);
  EXPECT_EQ(manager->GetSelection(created.value, NodeId{4}).value.value, 0u);

  // Whatever a counter has reached, never one without the headroom `Resume` needs. An edited
  // document's counter can stand past it.
  auto edited = Captured("garden", (uint64_t{1} << 52) + 5);
  EXPECT_EQ(manager->SetSelection(edited.value, NodeId{3}, CandidateId{uint64_t{1} << 52}).code,
            StatusCode::InvalidArgument);
  EXPECT_TRUE(manager->SetSelection(edited.value, NodeId{3},
                                    CandidateId{(uint64_t{1} << 52) - 1}).ok());
}

TEST_F(Projects, APickInAProjectNothingWasCapturedInIsRefused) {
  auto created = manager->Create("kitchen");
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).code,
            StatusCode::FailedPrecondition);
  EXPECT_EQ(manager->GetSelection(created.value, NodeId{3}).value.value, 0u);
}

// Neither is a capture nobody issued anything in.
TEST_F(Projects, APickAgainstACaptureThatCannotBeReadIsRefused) {
  auto created = Captured("kitchen");
  UnreadableProjectStoreAccess broken{store, kSessionDocumentKey, StatusCode::Internal};
  ProjectManager picker{broken, frames, codec, exporter};
  EXPECT_EQ(picker.SetSelection(created.value, NodeId{3}, CandidateId{7}).code,
            StatusCode::Internal);

  // The answer `Start` gives a document this build cannot read.
  ASSERT_TRUE(store.WriteDocument(created.value, kSessionDocumentKey, "sphanorama-session 999").ok());
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).code,
            StatusCode::Unsupported);
  EXPECT_EQ(manager->GetSelection(created.value, NodeId{3}).value.value, 0u);
}

TEST_F(Projects, ReadingASelectionFromAnUnknownProjectIsRefused) {
  // As from `SetSelection`: a project that does not exist is not a cell nobody has chosen for.
  auto chosen = manager->GetSelection(ProjectId{404}, NodeId{1});
  EXPECT_FALSE(chosen.ok());
  EXPECT_EQ(chosen.status.code, StatusCode::NotFound);
}

// A build's panorama, encoded and tagged, handed to the device under the name asked for (ADR 0087).
// The client brings the panorama from the build manager, because managers do not call each other.
TEST_F(Projects, ExportingWritesThePanoramaAsATaggedJpegUnderTheNameAsked) {
  ExportSpec spec = Spec();
  spec.encode.quality = 77;
  spec.encode.fullPanoWidth = 64;
  spec.encode.fullPanoHeight = 32;
  const Status status = manager->Export(Panorama(), spec);
  ASSERT_TRUE(status.ok()) << status.detail;
  ASSERT_EQ(exporter.artifacts().size(), 1u);
  const FakeExportAccess::Artifact& saved = exporter.artifacts().front();
  EXPECT_EQ(saved.filename, "kitchen.jpg");
  EXPECT_EQ(saved.mimeType, "image/jpeg");
  EXPECT_FALSE(saved.shared);
  // The fake codec writes a tag and then the preview's pixels.
  ASSERT_EQ(saved.bytes.size(), 4u + 64u * 32u * 4u);
  EXPECT_EQ(std::string(saved.bytes.begin(), saved.bytes.begin() + 4), "SPH0");
  // Tagged though the spec did not ask, because without the tag an equirectangular file opens as a
  // wide photograph.
  ASSERT_FALSE(spec.encode.attachGPanoXmp) << "the premise: the spec did not ask";
  EXPECT_TRUE(codec.LastSpec().attachGPanoXmp);
  // Otherwise the spec as asked.
  EXPECT_EQ(codec.LastSpec().format, EncodeFormat::Jpeg);
  EXPECT_EQ(codec.LastSpec().quality, 77);
  EXPECT_EQ(codec.LastSpec().fullPanoWidth, 64);
  EXPECT_EQ(codec.LastSpec().fullPanoHeight, 32);
}

// A missing share sheet is no reason to export nothing.
TEST_F(Projects, ExportingSharesWhereItCanAndSavesWhereItCannot) {
  ExportSpec spec = Spec();
  spec.share = true;
  ASSERT_TRUE(manager->Export(Panorama(), spec).ok());
  ASSERT_EQ(exporter.artifacts().size(), 1u);
  EXPECT_TRUE(exporter.artifacts().back().shared);
  FakeExportAccess unshared(/*canShare=*/false);
  ProjectManager saving(store, frames, codec, unshared);
  ASSERT_TRUE(saving.Export(Panorama(), spec).ok());
  ASSERT_EQ(unshared.artifacts().size(), 1u);
  EXPECT_FALSE(unshared.artifacts().back().shared);
}

// The type a file is handed over as is the format it was written in.
TEST_F(Projects, AnExportIsHandedOverAsTheFormatItWasWrittenIn) {
  for (const auto& [format, mime] : {std::pair{EncodeFormat::Png, "image/png"},
                                     std::pair{EncodeFormat::Avif, "image/avif"}}) {
    const char* extension = format == EncodeFormat::Png ? "png" : "avif";
    ExportSpec spec = Spec(std::string("kitchen.") + extension);
    spec.encode.format = format;
    ASSERT_TRUE(manager->Export(Panorama(), spec).ok());
    EXPECT_EQ(exporter.artifacts().back().mimeType, mime);
    EXPECT_EQ(codec.LastSpec().format, format) << "the codec is asked for the format named";
  }
}

// Nothing leaves the device, whichever step refuses.
TEST_F(Projects, ARefusedExportLeavesNothingBehind) {
  // The manager's own refusal, before anything is encoded.
  const Status nameless = manager->Export(Panorama(), Spec(""));
  EXPECT_EQ(nameless.code, StatusCode::InvalidArgument);
  EXPECT_EQ(nameless.component, "ProjectManager");
  PanoramaRef cubed = Panorama();
  cubed.projection = Projection::Cubemap;
  EXPECT_EQ(manager->Export(cubed, Spec()).code, StatusCode::Unsupported);
  PanoramaRef none = Panorama();
  none.preview = FrameRef{};
  EXPECT_EQ(manager->Export(none, Spec()).code, StatusCode::InvalidArgument);
  EXPECT_EQ(codec.EncodeCalls(), 0) << "the manager's refusals come before the codec is asked";
  codec.RefuseEncodes(StatusCode::CodecFailure);
  EXPECT_EQ(manager->Export(Panorama(), Spec()).code, StatusCode::CodecFailure);
  codec.RefuseEncodes(StatusCode::Ok);
  EXPECT_TRUE(exporter.artifacts().empty());
  // The device's own answer, where it would not take the file.
  exporter.RefuseExports(StatusCode::StorageQuotaExceeded);
  EXPECT_EQ(manager->Export(Panorama(), Spec()).code, StatusCode::StorageQuotaExceeded);
  EXPECT_TRUE(exporter.artifacts().empty());
  // Nor where it cannot say whether it shares.
  exporter.RefuseExports(StatusCode::Ok);
  exporter.RefuseCanShare(StatusCode::Internal);
  ExportSpec shared = Spec();
  shared.share = true;
  EXPECT_EQ(manager->Export(Panorama(), shared).code, StatusCode::Internal);
  EXPECT_TRUE(exporter.artifacts().empty());
}

// Once saved, a file has only its name to say what it is, so one that says another format, or none,
// would not open as a sphere. Refused before anything is encoded.
TEST_F(Projects, ANameThatSaysAnotherFormatIsRefused) {
  for (const std::string name :
       {"sphere.png", "sphere", "sphere.jpg.txt", "sphere.", ".jpg", "jpg", "JPEG"}) {
    const Status refused = manager->Export(Panorama(), Spec(name));
    EXPECT_EQ(refused.code, StatusCode::InvalidArgument) << name;
    EXPECT_EQ(refused.component, "ProjectManager") << name;
  }
  // A base name, with no directory, and with nothing in it that a C string would stop at or a
  // terminal would act on.
  for (const std::string& name : {std::string("photos/.jpg"), std::string("photos\\x.jpg"),
                                 std::string("../../x.jpg"), std::string("sphere\0.jpg", 11),
                                 std::string("sphere\t.jpg"), std::string("sphere\x7f.jpg"),
                                 std::string("\x1b[2Jsphere.jpg"),
                                 std::string("sphere\x1f.jpg")}) {
    const Status refused = manager->Export(Panorama(), Spec(name));
    EXPECT_EQ(refused.code, StatusCode::InvalidArgument) << name.size();
    EXPECT_EQ(refused.component, "ProjectManager") << name.size();
  }
  // For every format, and not only the default one.
  for (const auto& [format, name] : {std::pair{EncodeFormat::Png, "kitchen.jpg"},
                                     std::pair{EncodeFormat::Avif, "kitchen.png"}}) {
    ExportSpec spec = Spec(name);
    spec.encode.format = format;
    EXPECT_EQ(manager->Export(Panorama(), spec).code, StatusCode::InvalidArgument)
        << name;
  }
  EXPECT_EQ(codec.EncodeCalls(), 0);
  EXPECT_TRUE(exporter.artifacts().empty());
  // Either spelling of JPEG's extension, in either case.
  for (const std::string name :
       {"sphere.jpg", "sphere.jpeg", "SPHERE.JPG", "the.sphere.Jpeg", "sph\xc3\xa8re.jpg",
        "the sphere.jpg"}) {
    EXPECT_TRUE(manager->Export(Panorama(), Spec(name)).ok()) << name;
  }
  EXPECT_EQ(exporter.artifacts().size(), 6u) << "a name in any script, or with a space, is a name";
}

// Opening another capture empties the store, so an earlier panorama is no longer there. It is to be
// built again, as `Panorama` would say, and not a project that is gone.
TEST_F(Projects, APanoramaTheStoreNoLongerHoldsIsToBeBuiltAgain) {
  const PanoramaRef panorama = Panorama();
  ASSERT_TRUE(manager->Export(panorama, Spec()).ok());
  ASSERT_TRUE(frames.Open(ProjectId{404}).ok());
  const int encodes = codec.EncodeCalls();
  const Status stale = manager->Export(panorama, Spec());
  EXPECT_EQ(stale.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(stale.component, "ProjectManager");
  EXPECT_EQ(exporter.artifacts().size(), 1u) << "only the first export left the device";
  // Asked after what the caller got wrong, which building again would not mend, and before the
  // codec.
  EXPECT_EQ(manager->Export(panorama, Spec("")).code, StatusCode::InvalidArgument);
  EXPECT_EQ(manager->Export(panorama, Spec("kitchen.png")).code,
            StatusCode::InvalidArgument);
  PanoramaRef cubed = panorama;
  cubed.projection = Projection::Cubemap;
  EXPECT_EQ(manager->Export(cubed, Spec()).code, StatusCode::Unsupported);
  // What only the codec refuses is not the manager's to check, so the missing panorama is the
  // answer.
  ExportSpec rough = Spec();
  rough.encode.quality = 0;
  const Status roughStale = manager->Export(panorama, rough);
  EXPECT_EQ(roughStale.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(roughStale.component, "ProjectManager");
  EXPECT_EQ(codec.EncodeCalls(), encodes) << "nothing encoded for a panorama that is gone";
  // A store that cannot say where the frame is has not said that it is gone, so its own answer
  // comes back.
  RecordingFrameStoreAccess unsure(frames);
  unsure.RefuseResidency(true);
  ProjectManager asking(store, unsure, codec, exporter);
  const Status unknown = asking.Export(Panorama(), Spec());
  EXPECT_EQ(unknown.code, StatusCode::Internal);
  EXPECT_EQ(unknown.component, "RecordingFrameStoreAccess");
  EXPECT_EQ(exporter.artifacts().size(), 1u);
  EXPECT_EQ(codec.EncodeCalls(), encodes);
}

TEST_F(Projects, IdsDoNotCollideWithProjectsThatOutlivedTheManager) {
  // The manager is rebuilt on every page load and the store is not. An id that is already taken
  // would overwrite a real project's title.
  auto first = manager->Create("kitchen");
  auto second = manager->Create("garden");
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(second.ok());

  ProjectManager reloaded(store, frames, codec, exporter);
  auto third = reloaded.Create("balcony");
  ASSERT_TRUE(third.ok());
  EXPECT_NE(third.value.value, first.value.value);
  EXPECT_NE(third.value.value, second.value.value);

  auto listed = reloaded.List();
  ASSERT_TRUE(listed.ok());
  EXPECT_EQ(listed.value.size(), 3u);
}

TEST_F(Projects, ATitleThatIsNotPlainTextIsRefusedBeforeAnythingIsStored) {
  // The browser's store holds text, so other bytes come back changed, and no list of projects can
  // show a control character.
  using namespace std::string_view_literals;
  for (const std::string_view title :
       {"a\0b"sv, "\0"sv, "two\nlines"sv, "\x7F"sv, "ab\xF0"sv, "\xF7\x80\x80\x80"sv}) {
    EXPECT_EQ(manager->Create(title).status.code, StatusCode::InvalidArgument)
        << testing::PrintToString(std::string(title));
  }
  EXPECT_EQ(store.WriteCount(), 0);

  const std::string title = "sph\xC3\xA8re \xE5\x85\xA8 \xF0\x9F\x98\x80";
  ASSERT_TRUE(manager->Create(title).ok());
  EXPECT_EQ(manager->List().value.at(0).title, title);
}

TEST_F(Projects, ANewProjectTakesTheIdTheStoreIssues) {
  // Not one past the highest the manager can see: a page's listing is a copy from when it loaded,
  // and another tab may have written that id since (ADR 0081). The id issued here is below one the
  // store holds, so a manager that counted would not get it.
  ASSERT_TRUE(store.WriteDocument(ProjectId{3}, "title", "theirs").ok());
  IssuingProjectStoreAccess issuing(store, Ok(ProjectId{2}));
  ProjectManager tab(issuing, frames, codec, exporter);

  auto created = tab.Create("mine");
  ASSERT_TRUE(created.ok());
  EXPECT_EQ(created.value.value, 2u);
  EXPECT_EQ(store.ReadDocument(ProjectId{2}, "title").value, "mine");
  EXPECT_EQ(store.ReadDocument(ProjectId{3}, "title").value, "theirs");
}

TEST_F(Projects, AStoreThatIssuesNoIdCreatesNoProject) {
  IssuingProjectStoreAccess issuing(
      store, Err<ProjectId>(StatusCode::FailedPrecondition, "test", "no id left"));
  ProjectManager tab(issuing, frames, codec, exporter);

  EXPECT_EQ(tab.Create("mine").status.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(store.WriteCount(), 0);
}

}  // namespace
}  // namespace sphanorama
