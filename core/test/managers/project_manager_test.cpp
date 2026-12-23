// Project lifecycle. Everything that survives a killed tab goes through here, so "what happens to
// a project that was never created" is load-bearing rather than an edge case.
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

// A store that answers a named document with a failure of the test's choosing.
//
// Every implementation of `IProjectStoreAccess` today refuses a missing document with `NotFound`
// and has no other way to fail, so the one case that matters here — a read that failed for some
// *other* reason — is not reachable against a real one. It is reachable through the contract, and
// a reader that folds every failure into "nobody has chosen here" would answer the ranking's pick
// to a storage error and say nothing to anybody.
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
  // A project holding a capture whose counter stands at `next`. A pick names a candidate a capture
  // issued, so every test that records one needs a capture to have issued it.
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

  // A complete build's panorama, as `IPanoramaBuildManager::Panorama` answers one: its preview, a
  // frame the core holds, and no tiles.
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
  // An untitled project is indistinguishable from every other untitled project in the listing,
  // which is the one screen where a user has to tell them apart.
  EXPECT_EQ(manager->Create("").status.code, StatusCode::InvalidArgument);
}

TEST_F(Projects, ListingIsEmptyBeforeAnythingIsCreated) {
  auto listed = manager->List();
  ASSERT_TRUE(listed.ok());
  EXPECT_TRUE(listed.value.empty());
}

TEST_F(Projects, AProjectWithASessionDocumentIsOfferedBackToTheUser) {
  // The page cannot find out by trying: `Resume` reads its document before it touches anything,
  // but a *successful* one opens the camera and starts tracking, so probing would commit to a
  // resume nobody asked for. The listing is the side-effect-free answer (ADR 0036).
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
  // `hasSession` false is what keeps a capture from being offered back. A read that failed is not a
  // document that is absent, so it is not answered as one (ADR 0078).
  auto interrupted = manager->Create("interrupted");
  ASSERT_TRUE(interrupted.ok());
  ASSERT_TRUE(store.WriteDocument(interrupted.value, "session", "sphanorama-session 1\n").ok());
  // Two codes, so an answer of the manager's own choosing cannot pass for the store's.
  for (const StatusCode code : {StatusCode::StorageQuotaExceeded, StatusCode::CodecFailure}) {
    UnreadableProjectStoreAccess unreadable(store, "session", code);
    ProjectManager listing(unreadable, frames, codec, exporter);
    auto listed = listing.List();
    EXPECT_FALSE(listed.ok())
        << "a project whose session could not be read was listed as having none";
    EXPECT_EQ(listed.status.code, code) << listed.status.detail;
  }

  // And absence is still absence.
  UnreadableProjectStoreAccess absent(store, "session", StatusCode::NotFound);
  ProjectManager listingAbsent(absent, frames, codec, exporter);
  auto none = listingAbsent.List();
  ASSERT_TRUE(none.ok()) << none.status.detail;
  EXPECT_FALSE(none.value.front().hasSession);
}

TEST_F(Projects, TheSessionFlagIsReadOffTheStoreEveryTime) {
  // Not latched at Create, and not cached from the last listing. A session document appears while
  // this manager is alive — CaptureSessionManager checkpoints one on the way out of every burst —
  // so a listing answering from anything but the store would report a capture as unresumable for
  // as long as the tab that made it stayed open, which is exactly the tab that can resume it.
  auto created = manager->Create("kitchen");
  ASSERT_FALSE(manager->List().value.front().hasSession);

  ASSERT_TRUE(store.WriteDocument(created.value, "session", "sphanorama-session 1\n").ok());
  EXPECT_TRUE(manager->List().value.front().hasSession);

  // And a manager that never saw it written agrees, which is the case that actually happens: the
  // page that resumes is a new process reading a store that outlived the last one.
  ProjectManager reloaded(store, frames, codec, exporter);
  EXPECT_TRUE(reloaded.List().value.front().hasSession);
}

// Offered, a capture whose photos are gone would be refused, and offered again on every load, while one
// that can be resumed was not (ADR 0083).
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

// A document this build cannot read cannot say which photos it names. It stays on offer, so the
// refusal can say it is kept for a build that can read it (ADR 0039).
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

  // And only it: a readable session is not, nor a project with no session at all.
  ASSERT_TRUE(Captured("readable").ok());
  ASSERT_TRUE(manager->Create("never captured").ok());
  listed = manager->List();
  ASSERT_TRUE(listed.ok()) << listed.status.detail;
  for (const ProjectSummary& summary : listed.value) {
    EXPECT_EQ(summary.sessionUnreadable, summary.title == "unreadable") << summary.title;
  }
}

// A device that cannot say whether it has a capture's photos has not said that it has none, and one such
// capture must not hide the others. Opening it is what tells the reason.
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
  // Of none at all `Resume` says that they are gone, and so does this.
  capture.unsaved = {1, 2, 3, 4, 5};
  ASSERT_TRUE(
      store.WriteDocument(created.value, kSessionDocumentKey, EncodeSessionDocument(capture)).ok());
  EXPECT_EQ(listed().nodesSatisfied, 0);
  EXPECT_TRUE(listed().photosMissing);

  // One this build cannot read has not been counted, which is not the same as holding none.
  ASSERT_TRUE(store.WriteDocument(created.value, kSessionDocumentKey, filled + "gains 1\n").ok());
  EXPECT_TRUE(listed().sessionUnreadable);
  EXPECT_EQ(listed().nodesTotal, 0);
  EXPECT_EQ(listed().nodesSatisfied, 0);
}

// A tab that captured a project while another deleted it still has the title, and writes its document
// back under an id that has none. No pick is taken in it and no build is made of it, so it is not
// offered.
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
  // Listed without its name, which costs a blank row; left out, its capture would not be offered
  // back.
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

// The photos go first: refused by another tab, or killed before the documents went, the project is
// still listed and can be deleted again. The other way round, gigabytes would stay that nothing names.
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
  // A manual candidate choice takes the same path as a retake: it marks the node dirty for the
  // next build (ADR 0004). Recording it is what makes that possible.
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
  // The write path must not be able to create state the read path calls impossible. Zero is what
  // `GetSelection` answers for "nobody has chosen here", so a document *containing* zero is a
  // contradiction — and it was reachable, because `SetSelection` wrote whatever it was handed.
  // `Id::valid()` is `value != 0` and every counter here starts at 1, so an unset id is a caller
  // mistake rather than a choice.
  auto created = Captured("kitchen");
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{3}, CandidateId{0}).code,
            StatusCode::InvalidArgument);
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{0}, CandidateId{7}).code,
            StatusCode::InvalidArgument);
  // Nor the largest identity, which no counter can step past and so none can have issued.
  EXPECT_EQ(manager->SetSelection(created.value, NodeId{3},
                                  CandidateId{std::numeric_limits<uint64_t>::max()}).code,
            StatusCode::InvalidArgument);

  // And nothing was written: the cell still reads as one nobody has chosen for, rather than as a
  // document this manager cannot parse.
  auto chosen = manager->GetSelection(created.value, NodeId{3});
  EXPECT_TRUE(chosen.ok()) << chosen.status.detail;
  EXPECT_EQ(chosen.value.value, 0u);
}

TEST_F(Projects, AskingAboutAnUnsetCellIsACallerMistakeRatherThanAnEmptyAnswer) {
  // The mirror of the rule above. `SetSelection` refuses an unset cell, so `selection/0` is a key
  // nothing can ever write — and answering "nobody has chosen here" for it would make a caller
  // passing an uninitialised id indistinguishable from a cell that genuinely has no override.
  // The sentinel is worth protecting: it only means something because every other answer is a
  // real one.
  auto created = manager->Create("kitchen");
  auto asked = manager->GetSelection(created.value, NodeId{0});
  EXPECT_FALSE(asked.ok());
  EXPECT_EQ(asked.status.code, StatusCode::InvalidArgument);

  // A real cell with nothing recorded still answers zero, so this cannot pass by refusing every
  // cell that has not been chosen for.
  auto empty = manager->GetSelection(created.value, NodeId{9});
  EXPECT_TRUE(empty.ok()) << empty.status.detail;
  EXPECT_EQ(empty.value.value, 0u);
}

TEST_F(Projects, AReadThatFailedIsNotACellNobodyHasChosenFor) {
  // Absence is the sentinel; a failure is not absence. Folding every refusal into zero would show
  // the ranking's pick for a cell whose override could not be read — the screen quietly
  // disagreeing with the build, which is the failure this whole call exists to end — and it would
  // do it without a word in the logs.
  auto created = Captured("kitchen");
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());

  UnreadableProjectStoreAccess broken{store, "selection/3", StatusCode::Internal};
  ProjectManager reader{broken, frames, codec, exporter};
  auto chosen = reader.GetSelection(created.value, NodeId{3});
  EXPECT_FALSE(chosen.ok()) << "a store that could not answer was read as an unchosen cell";
  EXPECT_EQ(chosen.status.code, StatusCode::Internal);

  // And a genuinely missing document still answers zero through the same store, so this cannot
  // pass by refusing every read.
  auto empty = reader.GetSelection(created.value, NodeId{4});
  EXPECT_TRUE(empty.ok()) << empty.status.detail;
  EXPECT_EQ(empty.value.value, 0u);
}

TEST_F(Projects, ARecordedSelectionCanBeReadBack) {
  // The whole point, and what was missing: a pick was written here and read nowhere, so the only
  // thing that knew which candidate was in force was the client that had just set it — and a
  // reload forgets that. The build reads this document; now so can whoever has to show it.
  auto created = Captured("kitchen");
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());

  auto chosen = manager->GetSelection(created.value, NodeId{3});
  ASSERT_TRUE(chosen.ok()) << chosen.status.detail;
  EXPECT_EQ(chosen.value.value, 7u);
}

TEST_F(Projects, ACellNobodyHasChosenForAnswersZeroRatherThanFailing) {
  // Zero is a real answer here, not an absence dressed as one: `Id::valid()` is `value != 0` and
  // every counter in these contracts starts at 1, so no selection can be zero.
  //
  // It matters that this is not `NotFound`. A client reads a Result's status to tell a call that
  // failed from one that worked, so folding "nobody has chosen here" into the failure branch
  // would make an unreadable project look exactly like an unedited one — and the review strip
  // would show the automatic pick in force either way, which is right for one and a lie for the
  // other.
  auto created = manager->Create("kitchen");
  auto chosen = manager->GetSelection(created.value, NodeId{9});
  ASSERT_TRUE(chosen.ok()) << chosen.status.detail;
  EXPECT_EQ(chosen.value.value, 0u);
  EXPECT_FALSE(chosen.value.valid());
}

TEST_F(Projects, ASelectionIsPerCellAndPerProject) {
  // One key per node, and the key carries the project. Reading a cell's pick must not answer with
  // its neighbour's, and two projects that both chose something for cell 3 must not share it.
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
  // Changing a pick overwrites rather than accumulating, which is what a user pressing a second
  // thumbnail means.
  auto created = Captured("kitchen");
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{8}).ok());
  EXPECT_EQ(manager->GetSelection(created.value, NodeId{3}).value.value, 8u);
}

TEST_F(Projects, ASelectionDocumentThatIsNotACandidateIsRefusedRatherThanGuessed) {
  // Written underneath the manager, because no contract writes this shape — which is the point.
  // The document went through a store that outlives the process and lives in storage anything
  // with the origin can edit, so "this manager wrote it" is not a reason to trust what comes
  // back. A partial parse is the trap worth naming: "7x" would answer 7 to anything that stopped
  // reading at the first non-digit, and the pick shown would be a candidate nobody chose.
  auto created = Captured("kitchen");
  for (const char* garbage : {"", "  ", "seven", "7x", "-1", "0", "9999999999999999999999"}) {
    ASSERT_TRUE(store.WriteDocument(created.value, "selection/3", garbage).ok()) << garbage;
    auto chosen = manager->GetSelection(created.value, NodeId{3});
    EXPECT_FALSE(chosen.ok()) << "\"" << garbage << "\" was read as a selection";
    EXPECT_EQ(chosen.status.code, StatusCode::Internal) << garbage;
  }

  // And a real one still reads, so this cannot pass by refusing everything.
  ASSERT_TRUE(manager->SetSelection(created.value, NodeId{3}, CandidateId{7}).ok());
  EXPECT_EQ(manager->GetSelection(created.value, NodeId{3}).value.value, 7u);
}

// A pick names a candidate a capture of this project issued: one below its document's counter. A
// pick of one nobody issued stepped the tab's counter past it, onto identities nobody could pick
// (ADR 0070).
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

  // And whatever a counter has reached, never one without the headroom `Resume` needs: an edited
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

// Neither is a capture nobody issued anything in, so neither may be read as one.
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
  // The same answer `SetSelection` gives, and for the same reason: a project that does not exist
  // is a failure rather than a cell nobody has chosen for.
  auto chosen = manager->GetSelection(ProjectId{404}, NodeId{1});
  EXPECT_FALSE(chosen.ok());
  EXPECT_EQ(chosen.status.code, StatusCode::NotFound);
}

// A build's panorama, encoded and tagged, handed to the device under the name asked for (ADR 0087).
// The client hands the panorama across from the build manager: the managers never call each other.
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
  // The codec's bytes, of the panorama's preview: the fake writes a tag and then the pixels.
  ASSERT_EQ(saved.bytes.size(), 4u + 64u * 32u * 4u);
  EXPECT_EQ(std::string(saved.bytes.begin(), saved.bytes.begin() + 4), "SPH0");
  // Tagged though the spec did not ask: an equirectangular file without the tag opens as a wide
  // photograph, which is the one thing an export of a sphere must not do.
  ASSERT_FALSE(spec.encode.attachGPanoXmp) << "the premise: the spec did not ask";
  EXPECT_TRUE(codec.LastSpec().attachGPanoXmp);
  // And otherwise the spec as asked.
  EXPECT_EQ(codec.LastSpec().format, EncodeFormat::Jpeg);
  EXPECT_EQ(codec.LastSpec().quality, 77);
  EXPECT_EQ(codec.LastSpec().fullPanoWidth, 64);
  EXPECT_EQ(codec.LastSpec().fullPanoHeight, 32);
}

// Shared where the spec asks and the device can, saved otherwise: a share sheet that is not there
// is no reason to export nothing.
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

// Nothing leaves the device for an export that is refused, at whichever step refuses it.
TEST_F(Projects, ARefusedExportLeavesNothingBehind) {
  // The manager's own refusal, before anything is encoded: a device that took a nameless file would
  // otherwise be the only check.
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
  // And the device's own answer where it would not take the file.
  exporter.RefuseExports(StatusCode::StorageQuotaExceeded);
  EXPECT_EQ(manager->Export(Panorama(), Spec()).code, StatusCode::StorageQuotaExceeded);
  EXPECT_TRUE(exporter.artifacts().empty());
  // Nor where it cannot say whether it shares: neither shared nor saved behind the question.
  exporter.RefuseExports(StatusCode::Ok);
  exporter.RefuseCanShare(StatusCode::Internal);
  ExportSpec shared = Spec();
  shared.share = true;
  EXPECT_EQ(manager->Export(Panorama(), shared).code, StatusCode::Internal);
  EXPECT_TRUE(exporter.artifacts().empty());
}

// Once saved, a file has no mime type left, only its name: a name that says another format, or
// none, would hand over a sphere nothing opens as one. Refused before anything is encoded.
TEST_F(Projects, ANameThatSaysAnotherFormatIsRefused) {
  for (const std::string name :
       {"sphere.png", "sphere", "sphere.jpg.txt", "sphere.", ".jpg", "jpg", "JPEG"}) {
    const Status refused = manager->Export(Panorama(), Spec(name));
    EXPECT_EQ(refused.code, StatusCode::InvalidArgument) << name;
    EXPECT_EQ(refused.component, "ProjectManager") << name;
  }
  // A base name, as a device saves one: no directory to put it in, and nothing a C string would
  // stop at or a terminal would act on, wherever in the name it is.
  for (const std::string& name : {std::string("photos/.jpg"), std::string("photos\\x.jpg"),
                                 std::string("../../x.jpg"), std::string("sphere\0.jpg", 11),
                                 std::string("sphere\t.jpg"), std::string("sphere\x7f.jpg"),
                                 std::string("\x1b[2Jsphere.jpg"),
                                 std::string("sphere\x1f.jpg")}) {
    const Status refused = manager->Export(Panorama(), Spec(name));
    EXPECT_EQ(refused.code, StatusCode::InvalidArgument) << name.size();
    EXPECT_EQ(refused.component, "ProjectManager") << name.size();
  }
  // And for every format, not only the default one.
  for (const auto& [format, name] : {std::pair{EncodeFormat::Png, "kitchen.jpg"},
                                     std::pair{EncodeFormat::Avif, "kitchen.png"}}) {
    ExportSpec spec = Spec(name);
    spec.encode.format = format;
    EXPECT_EQ(manager->Export(Panorama(), spec).code, StatusCode::InvalidArgument)
        << name;
  }
  EXPECT_EQ(codec.EncodeCalls(), 0);
  EXPECT_TRUE(exporter.artifacts().empty());
  // Either spelling of JPEG's extension, in either case, is JPEG's.
  for (const std::string name :
       {"sphere.jpg", "sphere.jpeg", "SPHERE.JPG", "the.sphere.Jpeg", "sph\xc3\xa8re.jpg",
        "the sphere.jpg"}) {
    EXPECT_TRUE(manager->Export(Panorama(), Spec(name)).ok()) << name;
  }
  EXPECT_EQ(exporter.artifacts().size(), 6u) << "a name in any script, or with a space, is a name";
}

// Opening another capture empties the store, so a panorama from before that is no longer there: built
// again rather than read as a project that is gone, as `Panorama` would have said one call earlier.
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
  // codec is.
  EXPECT_EQ(manager->Export(panorama, Spec("")).code, StatusCode::InvalidArgument);
  EXPECT_EQ(manager->Export(panorama, Spec("kitchen.png")).code,
            StatusCode::InvalidArgument);
  PanoramaRef cubed = panorama;
  cubed.projection = Projection::Cubemap;
  EXPECT_EQ(manager->Export(cubed, Spec()).code, StatusCode::Unsupported);
  // And what only the codec refuses is not the manager's to check: the panorama is gone first.
  ExportSpec rough = Spec();
  rough.encode.quality = 0;
  const Status roughStale = manager->Export(panorama, rough);
  EXPECT_EQ(roughStale.code, StatusCode::FailedPrecondition);
  EXPECT_EQ(roughStale.component, "ProjectManager");
  EXPECT_EQ(codec.EncodeCalls(), encodes) << "nothing encoded for a panorama that is gone";
  // And a store that cannot say where the frame is has not said it is gone: its own answer.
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
  // The manager is rebuilt on every page load; the store is not. A counter that restarts at 1
  // hands the next project an id that is already taken, and WriteDocument then overwrites a real
  // project's title instead of creating a new one — silent data loss, one reload later.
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
  // The page's store holds text, so bytes that are not come back changed, and a control character
  // is one that no list of projects can show.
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
  // Not one past the highest the manager can see. A page's listing is a copy taken when it loaded,
  // so another tab may have written that id since, and the title would land on its project
  // (ADR 0081). Above every id the store holds, so a manager that counted would not get here.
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
