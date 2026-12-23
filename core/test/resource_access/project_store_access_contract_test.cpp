// The project-store contract. Everything a session needs to survive a killed tab goes through
// here, so "what happens to a key that was never written" is a load-bearing question.
#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "sphanorama/resource_access/project_store_access.h"
#include "resource_access/project_store_access/memory_project_store_access.h"
#include "support/fake_project_store_access.h"
#if defined(PLATFORM_PORTS)
#include PLATFORM_PORTS
#endif

namespace sphanorama {
namespace {

constexpr ProjectId kProject{7};
constexpr ProjectId kOther{8};

template <typename Factory>
class ProjectStoreAccessContract : public ::testing::Test {
 protected:
  std::unique_ptr<IProjectStoreAccess> store = Factory::Create();
};

struct MemoryProjectStoreAccessFactory {
  static std::unique_ptr<IProjectStoreAccess> Create() {
    return std::make_unique<MemoryProjectStoreAccess>();
  }
  // It saves nowhere.
  static void FailSaves(IProjectStoreAccess&) {}
};

// A build for one platform adds that platform's port (`bridge/test/browser_ports.h`), which compiles
// nowhere else.
#if defined(PLATFORM_PORTS)
using Implementations =
    ::testing::Types<FakeProjectStoreAccessFactory, MemoryProjectStoreAccessFactory,
                     platform::ProjectStoreAccessFactory>;
#else
using Implementations = ::testing::Types<FakeProjectStoreAccessFactory,
                                         MemoryProjectStoreAccessFactory>;
#endif
TYPED_TEST_SUITE(ProjectStoreAccessContract, Implementations);

TYPED_TEST(ProjectStoreAccessContract, ADocumentComesBackAsItWasWritten) {
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", R"({"nodes":48})").ok());
  auto read = this->store->ReadDocument(kProject, "plan");
  ASSERT_TRUE(read.ok());
  EXPECT_EQ(read.value, R"({"nodes":48})");
}

TYPED_TEST(ProjectStoreAccessContract, TextComesBackWholeWhateverIsInIt) {
  // In a browser it becomes a JavaScript string and back: a NUL, a byte order mark in front, and a
  // character outside the basic plane are what such a trip loses.
  using namespace std::string_literals;
  for (const std::string& text : {""s, "a\0b"s, "\xEF\xBB\xBF{}"s, "\xF0\x9F\x8F\x94 1"s}) {
    ASSERT_TRUE(this->store->WriteDocument(kProject, "title", text).ok());
    auto read = this->store->ReadDocument(kProject, "title");
    ASSERT_TRUE(read.ok()) << read.status.detail;
    EXPECT_EQ(read.value, text);
  }
}

TYPED_TEST(ProjectStoreAccessContract, AMissingDocumentIsNotFoundRatherThanEmpty) {
  // An empty string would be indistinguishable from a document that was written empty, and a
  // resume path would silently start from a blank plan.
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", "{}").ok());
  EXPECT_EQ(this->store->ReadDocument(kProject, "absent").status.code, StatusCode::NotFound);
}

TYPED_TEST(ProjectStoreAccessContract, ReadingFromAnUnknownProjectIsNotFound) {
  EXPECT_EQ(this->store->ReadDocument(kProject, "plan").status.code, StatusCode::NotFound);
}

TYPED_TEST(ProjectStoreAccessContract, WritingTwiceReplaces) {
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", "first").ok());
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", "second").ok());
  EXPECT_EQ(this->store->ReadDocument(kProject, "plan").value, "second");
}

TYPED_TEST(ProjectStoreAccessContract, WhatTheDiskWillNotTakeIsAcceptedAllTheSame) {
  // Saving happens behind the call (ADR 0014), so no answer here can be read as "it is on disk".
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", "first").ok());
  ASSERT_TRUE(this->store->WriteDocument(kOther, "plan", "theirs").ok());
  TypeParam::FailSaves(*this->store);
  EXPECT_TRUE(this->store->WriteDocument(kProject, "plan", "second").ok());
  EXPECT_TRUE(this->store->DeleteProject(kOther).ok());
  EXPECT_EQ(this->store->ReadDocument(kProject, "plan").value, "second");
  EXPECT_EQ(this->store->ReadDocument(kOther, "plan").status.code, StatusCode::NotFound);
}

TYPED_TEST(ProjectStoreAccessContract, ProjectsAreIsolatedFromOneAnother) {
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", "mine").ok());
  ASSERT_TRUE(this->store->WriteDocument(kOther, "plan", "theirs").ok());
  EXPECT_EQ(this->store->ReadDocument(kProject, "plan").value, "mine");
  EXPECT_EQ(this->store->ReadDocument(kOther, "plan").value, "theirs");
}

TYPED_TEST(ProjectStoreAccessContract, ListingReportsEveryProjectWrittenExactlyOnce) {
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", "a").ok());
  ASSERT_TRUE(this->store->WriteDocument(kProject, "nodes", "b").ok());
  ASSERT_TRUE(this->store->WriteDocument(kOther, "plan", "c").ok());
  auto projects = this->store->ListProjects();
  ASSERT_TRUE(projects.ok());
  EXPECT_EQ(projects.value.size(), 2u);
}

TYPED_TEST(ProjectStoreAccessContract, ListingIsEmptyBeforeAnythingIsWritten) {
  auto projects = this->store->ListProjects();
  ASSERT_TRUE(projects.ok());
  EXPECT_TRUE(projects.value.empty());
}

TYPED_TEST(ProjectStoreAccessContract, DeletingRemovesEveryDocumentOfThatProject) {
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", "a").ok());
  ASSERT_TRUE(this->store->WriteDocument(kProject, "nodes", "b").ok());
  ASSERT_TRUE(this->store->DeleteProject(kProject).ok());
  EXPECT_EQ(this->store->ReadDocument(kProject, "plan").status.code, StatusCode::NotFound);
  EXPECT_EQ(this->store->ReadDocument(kProject, "nodes").status.code, StatusCode::NotFound);
}

TYPED_TEST(ProjectStoreAccessContract, DeletingLeavesOtherProjectsAlone) {
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", "a").ok());
  ASSERT_TRUE(this->store->WriteDocument(kOther, "plan", "b").ok());
  ASSERT_TRUE(this->store->DeleteProject(kProject).ok());
  EXPECT_EQ(this->store->ReadDocument(kOther, "plan").value, "b");
}

TYPED_TEST(ProjectStoreAccessContract, DeletingAnUnknownProjectIsNotFound) {
  EXPECT_EQ(this->store->DeleteProject(kProject).code, StatusCode::NotFound);
}

TYPED_TEST(ProjectStoreAccessContract, RejectsAnUnsetProjectOrEmptyKey) {
  EXPECT_EQ(this->store->WriteDocument(ProjectId{}, "plan", "x").code,
            StatusCode::InvalidArgument);
  EXPECT_EQ(this->store->WriteDocument(kProject, "", "x").code, StatusCode::InvalidArgument);
}

TYPED_TEST(ProjectStoreAccessContract, RefusesADocumentThatIsNotText) {
  // The browser keeps a document as a JavaScript string, so there these bytes come back changed.
  ASSERT_TRUE(this->store->WriteDocument(kProject, "plan", "caf\xC3\xA9").ok());
  EXPECT_EQ(this->store->WriteDocument(kProject, "plan", "caf\xE9").code,
            StatusCode::InvalidArgument);
  EXPECT_EQ(this->store->ReadDocument(kProject, "plan").value, "caf\xC3\xA9")
      << "a refusal leaves what was there";
}

TYPED_TEST(ProjectStoreAccessContract, AnIssuedIdIsOneNoProjectHolds) {
  ASSERT_TRUE(this->store->WriteDocument(kProject, "title", "a").ok());
  ASSERT_TRUE(this->store->WriteDocument(kOther, "title", "b").ok());
  auto issued = this->store->IssueProjectId();
  ASSERT_TRUE(issued.ok());
  EXPECT_TRUE(issued.value.valid());
  EXPECT_NE(issued.value.value, kProject.value);
  EXPECT_NE(issued.value.value, kOther.value);
}

TYPED_TEST(ProjectStoreAccessContract, IdsAscendInTheOrderTheyWereIssued) {
  // How a page tells the newest capture, which is the only one whose frames the tier holds.
  auto first = this->store->IssueProjectId();
  auto second = this->store->IssueProjectId();
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(second.ok());
  EXPECT_GT(second.value.value, first.value.value);
}

TYPED_TEST(ProjectStoreAccessContract, IssuingAnIdCreatesNothing) {
  ASSERT_TRUE(this->store->IssueProjectId().ok());
  EXPECT_TRUE(this->store->ListProjects().value.empty());
}

TYPED_TEST(ProjectStoreAccessContract, AnIdIsNotIssuedAgainOnceItsProjectIsDeleted) {
  // A deleted project's id names nothing on disk, but a document written against it may still
  // name it somewhere else. Within one opening of the store; the browser's forgets across a reload
  // what IndexedDB does not hold (ADR 0081).
  auto first = this->store->IssueProjectId();
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(this->store->WriteDocument(first.value, "title", "a").ok());
  ASSERT_TRUE(this->store->DeleteProject(first.value).ok());
  auto second = this->store->IssueProjectId();
  ASSERT_TRUE(second.ok());
  EXPECT_GT(second.value.value, first.value.value);
}

TYPED_TEST(ProjectStoreAccessContract, AnIdIsNotIssuedAtOrBelowOneWrittenWithoutBeingIssued) {
  // A write creates on demand, so a project can exist under an id this store never issued: one
  // an older build counted out, or one written before the store held the listing it has now.
  ASSERT_TRUE(this->store->WriteDocument(ProjectId{40}, "title", "a").ok());
  ASSERT_TRUE(this->store->DeleteProject(ProjectId{40}).ok());
  auto issued = this->store->IssueProjectId();
  ASSERT_TRUE(issued.ok());
  EXPECT_GT(issued.value.value, 40u);
}

TYPED_TEST(ProjectStoreAccessContract, NoIdIsIssuedThatADoubleCannotHold) {
  // Every id crosses to the page as a JavaScript number, where one past 2^53 is the same number
  // as its neighbour. Refused rather than issued, because two projects under one key is the
  // overwrite this method exists to prevent.
  constexpr uint64_t kLargestExact = (uint64_t{1} << 53) - 1;
  ASSERT_TRUE(this->store->WriteDocument(ProjectId{kLargestExact - 1}, "title", "a").ok());
  auto last = this->store->IssueProjectId();
  ASSERT_TRUE(last.ok());
  EXPECT_EQ(last.value.value, kLargestExact);
  EXPECT_EQ(this->store->IssueProjectId().status.code, StatusCode::FailedPrecondition);
}

// What the next page finds, which only the fake can be asked without waiting: the page's own host is
// covered in document-host.test.ts.
TEST(FakeProjectStore, WhatWasNotSavedIsGoneFromTheNextPage) {
  FakeProjectStoreAccess store;
  ASSERT_TRUE(store.WriteDocument(kProject, "plan", "saved").ok());
  ASSERT_TRUE(store.WriteDocument(kOther, "plan", "theirs").ok());
  store.FailSaves(true);
  ASSERT_TRUE(store.WriteDocument(kProject, "plan", "lost").ok());
  ASSERT_TRUE(store.DeleteProject(kOther).ok());
  store.Reopen();
  EXPECT_EQ(store.ReadDocument(kProject, "plan").value, "saved");
  EXPECT_EQ(store.ReadDocument(kOther, "plan").value, "theirs") << "a removal is saved too, or not";

  // Room again before the page goes: the host had kept what it could not save.
  ASSERT_TRUE(store.WriteDocument(kProject, "plan", "kept").ok());
  store.FailSaves(false);
  store.Reopen();
  EXPECT_EQ(store.ReadDocument(kProject, "plan").value, "kept");
}

}  // namespace
}  // namespace sphanorama
