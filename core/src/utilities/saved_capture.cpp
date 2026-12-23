#include "utilities/saved_capture.h"

#include <utility>

namespace sphanorama {

Status ProjectExists(ProjectId project, const Result<std::string>& title, const char* component) {
  if (title.status.code != StatusCode::NotFound) return title.status;
  return Fail(StatusCode::NotFound, component,
              "project " + std::to_string(project.value) + " does not exist");
}

Result<SessionDocument> ReadCapture(ProjectId project, const Result<std::string>& document,
                                    const char* component) {
  if (document.status.code == StatusCode::NotFound) {
    return Err<SessionDocument>(StatusCode::NotFound, component,
                                "project " + std::to_string(project.value) + " holds no capture");
  }
  if (!document.ok()) return document.status;
  SessionDocument capture;
  if (!DecodeSessionDocument(document.value, capture)) {
    return Err<SessionDocument>(StatusCode::Unsupported, component,
                                "this project's capture was written by a build that cannot be read here");
  }
  return Ok(std::move(capture));
}

bool TierHolds(uint64_t tier, const SessionDocument& capture) {
  return capture.generation == tier && (tier != 0 || capture.candidates.empty());
}

}  // namespace sphanorama
