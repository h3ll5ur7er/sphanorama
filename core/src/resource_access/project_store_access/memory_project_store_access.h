#pragma once

#include <map>
#include <string>

#include "sphanorama/resource_access/project_store_access.h"

namespace sphanorama {

// Documents in memory for the life of the process, for the native build. Held to the same contract
// suite as the browser's store (ADR 0010).
class MemoryProjectStoreAccess final : public IProjectStoreAccess {
 public:
  Result<std::vector<ProjectId>> ListProjects() override;
  Result<ProjectId> IssueProjectId() override;
  Result<std::string> ReadDocument(ProjectId project, std::string_view key) override;
  Status WriteDocument(ProjectId project, std::string_view key, std::string_view value) override;
  Status DeleteProject(ProjectId project) override;

 private:
  std::map<uint64_t, std::map<std::string, std::string, std::less<>>> projects_;
  // The highest id issued or written: deleting a project does not hand its id out again.
  uint64_t highest_ = 0;
};

}  // namespace sphanorama
