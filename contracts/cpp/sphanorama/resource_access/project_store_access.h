#pragma once
#include <string_view>
#include <vector>
#include "sphanorama/types.h"

namespace sphanorama {

// V12 — where project metadata is persisted. Documents only, never pixels, so that a capture is
// resumed by reading one and its photos only as they are needed.
// @boundary
class IProjectStoreAccess {
 public:
  virtual ~IProjectStoreAccess() = default;

  virtual Result<std::vector<ProjectId>> ListProjects() = 0;

  // An identity for a new project, above every id this store holds or has issued since it was
  // opened. It is the store's to answer because every page shares the store, and a page's own
  // listing is as old as the page. Two pages all but certainly get different ones (ADR 0081).
  // Issuing creates nothing; the first document written does.
  //
  // One page's ids ascend in the order it issued them, which is how a page tells the newest
  // capture. `FailedPrecondition` when no id is left that a double holds exactly, since every id
  // crosses to the page as one.
  virtual Result<ProjectId> IssueProjectId() = 0;
  virtual Result<std::string> ReadDocument(ProjectId project, std::string_view key) = 0;
  // A document is UTF-8 text, and anything else is `InvalidArgument`: the browser keeps it as a
  // JavaScript string, which cannot hold other bytes (ADR 0091).
  //
  // `Ok` says that the document was accepted, and every read here answers it from now on. It does
  // not say that it was saved: the browser saves behind the call, so a full disk, or a tab killed
  // first, loses an accepted write (ADR 0014). The page hears of it and tells the user (ADR 0079).
  // The next page may find an earlier version of any document, or none. A removal is accepted the
  // same way.
  virtual Status WriteDocument(ProjectId project, std::string_view key, std::string_view value) = 0;
  virtual Status DeleteProject(ProjectId project) = 0;
};

}  // namespace sphanorama
