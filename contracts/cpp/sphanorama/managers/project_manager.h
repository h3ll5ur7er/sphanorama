#pragma once
#include <string_view>
#include "sphanorama/types.h"

namespace sphanorama {

// V3 — project lifecycle and export. The only manager that touches IExportAccess.
// @boundary @facade
class IProjectManager {
 public:
  virtual ~IProjectManager() = default;

  // Every project that has a title, which is what makes it one (ADR 0094), and whether it holds a
  // capture that `ICaptureSessionManager::Resume` could take up, so that a page can offer it
  // without trying (ADR 0036).
  //
  // A project store that cannot answer fails the whole listing, since a capture must not read as
  // absent (ADR 0078). Photos that cannot be looked for are listed as if they were here, and
  // `Resume` says what is wrong (ADR 0097).
  virtual Result<std::vector<ProjectSummary>> List() = 0;
  // `InvalidArgument` for a title that is empty, is not UTF-8, or holds an ASCII control character.
  virtual Result<ProjectId> Create(std::string_view title) = 0;
  // Deletes the project for good: its photos, then its documents. A refusal leaves something to delete
  // again, and `Busy` means that the capture is open in another tab.
  //
  // End a live capture of it first. One that is not ended loses its photos at once, and every save it
  // tries from then on is refused, so nothing of the project comes back.
  virtual Status Delete(ProjectId project) = 0;

  // The user's own choice of a cell's photo, over the ranking's, from the next build's `Start` on
  // (ADR 0070). A photo the cell no longer holds is accepted here, and gives way to the ranking
  // there.
  //
  //   InvalidArgument     an unset cell or candidate, since zero is what `GetSelection` answers for
  //                       "nobody chose"; a candidate newer than the capture's document, since every
  //                       later identity is issued past every pick (ADR 0070)
  //   NotFound            no such project
  //   FailedPrecondition  a project that holds no capture
  //   Unsupported         a capture this build cannot read
  virtual Status SetSelection(ProjectId project, NodeId node, CandidateId candidate) = 0;

  // What was chosen for a cell. **Zero means that nobody has chosen, and is a success**, since
  // every identity starts at one, and a failure would look like a store that could not be read. A
  // project that does not exist and an unset cell are failures.
  virtual Result<CandidateId> GetSelection(ProjectId project, NodeId node) = 0;

  // Writes a build's preview to a file, always tagged as a photo sphere, since without the tag it
  // opens as a wide photograph (ADR 0087). It is shared where the spec asks and the device can, and
  // saved otherwise. Nothing is handed over unless the whole file is.
  //
  // `panorama` is what `IPanoramaBuildManager::Panorama` answered. That the file is named after the
  // right one is the client's to see to: any frame the store holds is written.
  //
  //   InvalidArgument     no preview, or a filename `ExportSpec::filename` does not allow
  //   FailedPrecondition  the store no longer holds the preview, since opening another capture lets
  //                       it go
  //   Unsupported         a projection other than equirectangular, a format the codec does not
  //                       write, or a device that can take no file
  //
  // Otherwise the codec's own status, or the device's.
  virtual Status Export(const PanoramaRef& panorama, const ExportSpec& spec) = 0;
};

}  // namespace sphanorama
