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
                                "another version of this app saved this capture, and this build cannot "
                                "read it");
  }
  return Ok(std::move(capture));
}

}  // namespace sphanorama
