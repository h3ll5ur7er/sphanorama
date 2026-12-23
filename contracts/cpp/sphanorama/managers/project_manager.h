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
  // capture to come back to. Coming back is `ICaptureSessionManager::Resume`, since only that
  // manager can hand out a live session (ADR 0029); this lets a page offer it without trying it
  // (ADR 0036).
  //
  // It reads each capture's whole document, to say whether this build can read it and whether its
  // photos are here. Where the project store cannot say, the listing fails with its status, rather than
  // showing a capture as absent (ADR 0078). Where it is only the photos of one that cannot be looked for,
  // that one is listed as if they were here, and `Resume` answers what is wrong (ADR 0097).
  virtual Result<std::vector<ProjectSummary>> List() = 0;
  // `InvalidArgument` for a title that is empty, is not UTF-8, or holds an ASCII control character.
  virtual Result<ProjectId> Create(std::string_view title) = 0;
  // Deletes the project for good: its photos, then its documents. A refusal leaves something to delete
  // again, and `Busy` means that the capture is open in another tab.
  //
  // End a live capture of it first. One that is not ended loses its photos at once, and every save it
  // tries from then on is refused, so nothing of the project comes back.
  virtual Status Delete(ProjectId project) = 0;

  // The user's own choice of a cell's photo, over the ranking's. It takes effect at the next
  // build's `Start` (ADR 0070). Rebuilding only what it changes (ADR 0004) is not built yet. A
  // photo the cell no longer holds is accepted here, and gives way to the ranking there.
  //
  //   InvalidArgument     an unset cell or candidate, since zero is what `GetSelection` answers for
  //                       "nobody chose"; a candidate newer than the capture's document, since every
  //                       later identity is issued past every pick (ADR 0070)
  //   NotFound            no such project
  //   FailedPrecondition  a project that holds no capture
  //   Unsupported         a capture this build cannot read
  virtual Status SetSelection(ProjectId project, NodeId node, CandidateId candidate) = 0;

  // What was chosen for a cell. **A zero candidate means nobody has chosen, and it is a success.**
  // Every identity starts at 1, so no choice can be zero, and as a failure it would look like a
  // store that could not be read. A project that does not exist and an unset cell are failures.
  virtual Result<CandidateId> GetSelection(ProjectId project, NodeId node) = 0;

  // Writes a build's panorama to a file and hands it to the device (ADR 0087): its preview, since a
  // build has nothing else yet, encoded and always tagged as a photo sphere, whatever
  // `attachGPanoXmp` says, since without the tag the file opens as a wide photograph; then shared
  // where the spec asks and the device can, and saved otherwise. The client hands across what
  // `IPanoramaBuildManager::Panorama` answered: the managers never call each other.
  //
  // It names no project because it can vouch for none. A `PanoramaRef` is the client's word for
  // what it holds, and any frame the store has is written under it, so that this is the panorama
  // the file is named after is the client's to get right.
  //
  // `InvalidArgument` for a panorama with no preview and for a filename `ExportSpec::filename` does
  // not allow, since once saved a file's name is all that says what it holds; `FailedPrecondition`
  // for a preview the store no longer holds, since opening another capture lets it go; `Unsupported` for a
  // projection other than equirectangular, a format the codec does not write, and a device with no
  // way to take a file. Otherwise the codec's own status, or the device's. Nothing is handed over
  // unless the whole file is.
  //
  // The manager's own refusals come before the store is asked, and the store before the codec, so a
  // panorama that is gone is said to be before it is encoded.
  virtual Status Export(const PanoramaRef& panorama, const ExportSpec& spec) = 0;
};

}  // namespace sphanorama
