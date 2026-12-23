#include "managers/project_manager/project_manager.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "utilities/saved_capture.h"
#include "utilities/session_document.h"
#include "utilities/utf8.h"

namespace sphanorama {
namespace {
constexpr const char* kComponent = "ProjectManager";

std::string_view MimeTypeOf(EncodeFormat format) {
  switch (format) {
    case EncodeFormat::Jpeg: return "image/jpeg";
    case EncodeFormat::Avif: return "image/avif";
    case EncodeFormat::Png: return "image/png";
  }
  return "application/octet-stream";
}

// An ASCII control character is where a C string stops, or what a terminal acts on.
bool HoldsControlCharacter(std::string_view text) {
  return std::any_of(text.begin(), text.end(), [](char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte < 0x20 || byte == 0x7F;
  });
}

// Whether a file's name says the format it holds: once saved, the name is all that does. No
// separator, since a directory is the device's to decide, and no control character; then a stem,
// and the format's extension. What one platform reserves beyond that is the export port's
// (`ExportSpec::filename`).
bool NameSays(std::string_view filename, EncodeFormat format) {
  if (HoldsControlCharacter(filename) || filename.find_first_of("/\\") != std::string_view::npos) {
    return false;
  }
  const size_t dot = filename.rfind('.');
  if (dot == std::string_view::npos || dot == 0) return false;
  std::string extension(filename.substr(dot + 1));
  for (char& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  switch (format) {
    case EncodeFormat::Jpeg: return extension == "jpg" || extension == "jpeg";
    case EncodeFormat::Avif: return extension == "avif";
    case EncodeFormat::Png: return extension == "png";
  }
  return false;
}
}  // namespace

ProjectManager::ProjectManager(IProjectStoreAccess& store, IFrameStoreAccess& frames,
                               IImageCodecAccess& codec, IExportAccess& exporter)
    : store_(store), frames_(frames), codec_(codec), exporter_(exporter) {}

Status ProjectManager::Exists(ProjectId project) {
  return ProjectExists(project, store_.ReadDocument(project, kTitleKey), kComponent);
}

Result<std::vector<ProjectSummary>> ProjectManager::List() {
  SPH_TRY(auto ids, store_.ListProjects());

  std::vector<ProjectSummary> summaries;
  summaries.reserve(ids.size());
  // Asked once a capture needs placing, so a listing with none does not depend on the tier.
  std::optional<uint64_t> tier;
  // Read on every listing rather than remembered: a capture is saved while this manager is alive, by
  // the very tab that would then be told there is nothing to resume.
  for (const ProjectId id : ids) {
    const auto title = store_.ReadDocument(id, kTitleKey);
    if (ProjectExists(id, title, kComponent).code == StatusCode::NotFound) continue;
    ProjectSummary summary;
    summary.id = id;
    if (title.ok()) summary.title = title.value;

    const auto document = store_.ReadDocument(id, kSessionDocumentKey);
    const auto capture = ReadCapture(id, document, kComponent);
    // Said to have none, a capture is not offered back, and the page's next press empties the tier its
    // photos are in. A read that failed has not said that, so the listing fails with it (ADR 0078).
    if (!document.ok() && document.status.code != StatusCode::NotFound) return document.status;
    summary.hasSession = document.ok();
    summary.sessionUnreadable = document.ok() && !capture.ok();
    if (capture.ok()) {
      std::set<uint64_t> filled;
      for (const Candidate& candidate : capture.value.candidates) filled.insert(candidate.node.value);
      summary.nodesTotal = static_cast<int32_t>(capture.value.nodes.size());
      summary.nodesSatisfied = static_cast<int32_t>(filled.size());
      if (!tier) {
        SPH_TRY(tier, frames_.TierGeneration());
      }
      summary.sessionInAnotherTier = !TierHolds(*tier, capture.value);
    }
    summaries.push_back(std::move(summary));
  }
  return Ok(std::move(summaries));
}

Result<ProjectId> ProjectManager::Create(std::string_view title) {
  if (title.empty()) {
    // An untitled project is indistinguishable from every other one in the listing, which is the
    // single screen where a user has to tell them apart.
    return Err<ProjectId>(StatusCode::InvalidArgument, kComponent, "a project needs a title");
  }
  // The browser's store keeps text, so a title it would change is refused by every build alike.
  if (!IsUtf8(title) || HoldsControlCharacter(title)) {
    return Err<ProjectId>(StatusCode::InvalidArgument, kComponent, "a project's title is plain text");
  }
  // Issued by the store rather than counted here. A listing is what this page loaded, so one past
  // the highest id in it may be an id another tab has written since, and a write creates on demand:
  // the title would land on that tab's project (ADR 0081).
  SPH_TRY(const ProjectId id, store_.IssueProjectId());
  if (auto written = store_.WriteDocument(id, kTitleKey, title); !written.ok()) return written;
  return Ok(id);
}

Status ProjectManager::Delete(ProjectId project) {
  return store_.DeleteProject(project);
}

Status ProjectManager::SetSelection(ProjectId project, NodeId node, CandidateId candidate) {
  // Before the project, because this is about the arguments rather than the store. Zero is what
  // `GetSelection` answers for "nobody has chosen here", so a document holding zero would be a
  // contradiction the read path has to call corrupt — a write that creates state its own reader
  // cannot represent. `Id::valid()` is `value != 0` and every counter in these contracts starts
  // at 1, so an unset id is a caller mistake and not a choice anybody made. So is one without the
  // headroom a pick needs, since every pick is stepped past (`IdentityWithHeadroom`).
  if (!node.valid() || !IdentityWithHeadroom(candidate.value)) {
    return Fail(StatusCode::InvalidArgument, kComponent,
                "a selection needs a real cell and a real candidate");
  }
  if (Status exists = Exists(project); !exists.ok()) return exists;
  // Only one below the counter its session document recorded. `Begin` and `Resume` step the tab's
  // counter past every pick, so one past every counter would move it where no capture has been, and
  // every identity it went on to issue would be one this door refuses (ADR 0070). The counter is the
  // tab's, so this is where a counter has been rather than what this project holds. A pick of a
  // frame whose checkpoint has not been written is refused too, as the build would refuse it.
  const auto capture =
      ReadCapture(project, store_.ReadDocument(project, kSessionDocumentKey), kComponent);
  // Not `NotFound`, which here means the project.
  if (capture.status.code == StatusCode::NotFound) {
    return Fail(StatusCode::FailedPrecondition, kComponent, capture.status.detail);
  }
  if (!capture.ok()) return capture.status;
  if (candidate.value >= capture.value.nextCandidate) {
    return Fail(StatusCode::InvalidArgument, kComponent,
                "that candidate is newer than this project's capture document");
  }
  // Read by the next build's `Start` (ADR 0070); a partial rebuild from this one dirty node is
  // ADR 0004's design and not built yet.
  return store_.WriteDocument(project, SelectionDocumentKey(node), std::to_string(candidate.value));
}

Result<CandidateId> ProjectManager::GetSelection(ProjectId project, NodeId node) {
  // The mirror of the rule in `SetSelection`, and it protects the sentinel rather than the store.
  // Nothing can write `selection/0`, so answering "nobody has chosen here" for it would make a
  // caller passing an uninitialised id look exactly like a cell that genuinely has no override.
  // Zero only means something as an answer because every other answer is a real one.
  if (!node.valid()) {
    return Err<CandidateId>(StatusCode::InvalidArgument, kComponent, "that is not a cell");
  }
  if (Status exists = Exists(project); !exists.ok()) return exists;
  // An absent document is the ordinary case — most cells are never overridden — so it answers
  // zero rather than failing. The contract says why that is not `NotFound`.
  //
  // `NotFound` and nothing else, because absence is the sentinel and a failure is not absence.
  // Every store today refuses a missing document exactly this way and has no other way to fail,
  // but the contract allows one — and folding a storage error into "nobody has chosen here" would
  // show the ranking's pick for a cell whose override could not be read, which is the screen
  // quietly disagreeing with the build, without a word anywhere.
  auto document = store_.ReadDocument(project, SelectionDocumentKey(node));
  if (!document.ok()) {
    if (document.status.code == StatusCode::NotFound) return Ok(CandidateId{0});
    return document.status;
  }

  // `ParseSelectionDocument` says why it is parsed rather than trusted.
  const std::optional<CandidateId> chosen = ParseSelectionDocument(document.value);
  if (!chosen) {
    return Err<CandidateId>(StatusCode::Internal, kComponent,
                            "this project's selection for that cell is not a candidate identity");
  }
  return Ok(*chosen);
}

Status ProjectManager::Export(ProjectId project, const PanoramaRef& panorama,
                             const ExportSpec& spec) {
  if (Status exists = Exists(project); !exists.ok()) return exists;
  if (!NameSays(spec.filename, spec.encode.format)) {
    return Fail(StatusCode::InvalidArgument, kComponent,
                "an export's filename names no directory and ends in its format's extension");
  }
  if (panorama.projection != Projection::Equirectangular) {
    return Fail(StatusCode::Unsupported, kComponent, "only an equirectangular panorama is written");
  }
  if (!panorama.preview.id.valid()) {
    return Fail(StatusCode::InvalidArgument, kComponent, "this panorama has no preview to write");
  }
  // A new capture empties the store, so a panorama handed across before one is gone: to be built
  // again, as `IPanoramaBuildManager::Panorama` says of it, rather than the `NotFound` that here
  // means the project. Only `NotFound` says so; a store that could not answer has not said it.
  if (auto held = frames_.ResidencyOf(panorama.preview); !held.ok()) {
    if (held.status.code != StatusCode::NotFound) return held.status;
    return Fail(StatusCode::FailedPrecondition, kComponent,
                "the store no longer holds this panorama; build again");
  }
  // Tagged whatever the spec says: an equirectangular file without the tag opens as a very wide
  // photograph, which is the one thing an export of a sphere must not do.
  EncodeSpec encode = spec.encode;
  encode.attachGPanoXmp = true;
  SPH_TRY(const std::vector<uint8_t> bytes, codec_.Encode(panorama.preview, encode));
  const std::string_view mime = MimeTypeOf(spec.encode.format);
  if (spec.share) {
    SPH_TRY(const bool canShare, exporter_.CanShare());
    if (canShare) return exporter_.Share(spec.filename, mime, bytes);
  }
  return exporter_.Save(spec.filename, mime, bytes);
}

}  // namespace sphanorama
