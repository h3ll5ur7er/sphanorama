#pragma once

#include "sphanorama/resource_access/project_store_access.h"

namespace sphanorama::bridge {

// IProjectStoreAccess over the worker's document host. IndexedDB answers later and a port answers
// within the call, so the host keeps every document in memory and saves it behind the call
// (ADR 0014).
class BrowserProjectStoreAccess final : public IProjectStoreAccess {
 public:
  Result<std::vector<ProjectId>> ListProjects() override;
  Result<ProjectId> IssueProjectId() override;
  Result<std::string> ReadDocument(ProjectId project, std::string_view key) override;
  Status WriteDocument(ProjectId project, std::string_view key, std::string_view value) override;
  Status DeleteProject(ProjectId project) override;
};

}  // namespace sphanorama::bridge
