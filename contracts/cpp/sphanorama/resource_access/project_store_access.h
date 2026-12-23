#pragma once
#include <string_view>
#include <vector>
#include "sphanorama/types.h"

namespace sphanorama {

// V12 — where project metadata is persisted. Documents only, never pixels: the split is what
// makes "resume after the browser killed the tab" a metadata read plus lazy pixel faulting.
// @boundary
class IProjectStoreAccess {
 public:
  virtual ~IProjectStoreAccess() = default;

  virtual Result<std::vector<ProjectId>> ListProjects() = 0;

  // An identity for a new project, above every id this store holds and every one it has issued
  // since it was opened, removed or not. Issuing creates nothing; the first document written does.
  // One page's ids ascend in the order it issued them, which is how a page tells the newest
  // capture; across pages, only as nearly as ADR 0081 says.
  // `FailedPrecondition` when no id is left that a double holds exactly, since every id crosses to
  // the page as one.
  //
  // The store's to answer rather than the manager's, because the store is the only thing every
  // page shares. A page's listing is a copy taken when it loaded, so one past the highest id in it
  // may be an id another tab has written since, and a write creates on demand. Where another page
  // writes the same storage, an id is one that page all but certainly does not issue too; ADR 0081
  // says how near to certain.
  virtual Result<ProjectId> IssueProjectId() = 0;
  virtual Result<std::string> ReadDocument(ProjectId project, std::string_view key) = 0;
  // A document is UTF-8 text, and anything else is `InvalidArgument`: the browser keeps it as a
  // JavaScript string, which cannot hold other bytes (ADR 0091).
  //
  // `Ok` says that the document was accepted, and every read here answers it from now on. It does
  // not say that it was saved: the browser saves behind the call, so a full disk, or a tab killed
  // first, loses an accepted write and nothing here ever answers for it (ADR 0014). The page hears
  // of it and tells the user (ADR 0079). So a manager may rely on what this page reads back, and
  // has to make do with an earlier version of any document, or none, on the next. A removal is
  // accepted the same way.
  virtual Status WriteDocument(ProjectId project, std::string_view key, std::string_view value) = 0;
  virtual Status DeleteProject(ProjectId project) = 0;
};

}  // namespace sphanorama
