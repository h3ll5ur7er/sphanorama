#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>

#include "sphanorama/resource_access/project_store_access.h"

namespace sphanorama {

// An in-memory document store. Documents only, never pixels — the same split the real IndexedDB
// store keeps, so that a "resume the session" test exercises metadata reload rather than a
// wholesale restore. Like the browser's it accepts a write before it is saved, so what a test reads
// here is what this page holds, and `Reopen` is what the disk does.
class FakeProjectStoreAccess final : public IProjectStoreAccess {
 public:
  Result<std::vector<ProjectId>> ListProjects() override;
  Result<ProjectId> IssueProjectId() override;
  Result<std::string> ReadDocument(ProjectId project, std::string_view key) override;
  Status WriteDocument(ProjectId project, std::string_view key, std::string_view value) override;
  Status DeleteProject(ProjectId project) override;

  int WriteCount() const { return write_count_; }
  // Reads of this key fail with `code`: no store here fails a read with anything but `NotFound`
  // otherwise, and a caller must not read any other failure as absence. Chosen by the test, so a
  // caller that answers a fixed code of its own instead of the store's can be told apart.
  void RefuseReadsOf(std::string key, StatusCode code = StatusCode::StorageQuotaExceeded) {
    unreadable_ = std::move(key);
    unreadable_code_ = code;
  }
  // The disk takes nothing more, while every write and removal goes on being accepted: how a full
  // one looks to the browser's port. Lifted, all of it is saved after all, as the page's host does.
  void FailSaves(bool fail) {
    if (!fail) saved_.reset();
    else if (!saved_) saved_ = projects_;
  }
  // The next page over the same disk: what was accepted and not saved is gone.
  void Reopen() {
    if (saved_) projects_ = *saved_;
  }
  // Writes of this key fail with `code` and leave the document as it was. No browser answers a full
  // disk this way: that is `FailSaves`.
  void RefuseWritesOf(std::string key, StatusCode code = StatusCode::StorageQuotaExceeded) {
    unwritable_ = std::move(key);
    unwritable_code_ = code;
  }

 private:
  using Projects = std::map<uint64_t, std::map<std::string, std::string, std::less<>>>;
  Projects projects_;
  // What the disk holds, while it is not all of the above.
  std::optional<Projects> saved_;
  // The highest id issued or written: deleting a project does not hand its id out again.
  uint64_t highest_ = 0;
  int write_count_ = 0;
  std::string unreadable_;
  StatusCode unreadable_code_ = StatusCode::StorageQuotaExceeded;
  std::string unwritable_;
  StatusCode unwritable_code_ = StatusCode::StorageQuotaExceeded;
};

// What the contract suite asks of any store, answered for this one.
struct FakeProjectStoreAccessFactory {
  static std::unique_ptr<IProjectStoreAccess> Create() {
    return std::make_unique<FakeProjectStoreAccess>();
  }
  static void FailSaves(IProjectStoreAccess& store) {
    static_cast<FakeProjectStoreAccess&>(store).FailSaves(true);
  }
};

}  // namespace sphanorama
