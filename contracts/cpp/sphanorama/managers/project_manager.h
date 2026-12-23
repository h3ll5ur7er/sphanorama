#pragma once
#include <string_view>
#include "sphanorama/types.h"

namespace sphanorama {

// V3 — project lifecycle and export. The only manager that touches IExportAccess.
// @boundary @facade
class IProjectManager {
 public:
  virtual ~IProjectManager() = default;

  // No Resume here, deliberately. Picking a capture back up means handing a live session to
  // whatever owns session state, and that is `ICaptureSessionManager` — this manager could only
  // ever have returned a SessionId it had no way to make (ADR 0029).
  //
  // `hasSession` is not that method coming back. It reports that a session document exists, which
  // is metadata about a project and nothing a caller could mistake for a session: there is no
  // SessionId in a summary, and nothing here hands back what is in the document — `SetSelection`
  // reads its candidate counter and nothing else (ADR 0070). It is what lets a page offer a resume
  // rather than discover one by attempting it (ADR 0036).
  //
  // Only a document that is not there is "no session". A read that failed any other way fails the
  // listing with the store's status, because a summary saying there is none is what keeps a
  // capture from being offered back, and the page's other press empties the tier holding its
  // frames (ADR 0078). So does a tier that cannot say which capture it holds, when a session needs
  // placing against it: a listing that answered "not elsewhere" for it would offer a capture
  // `Resume` refuses (ADR 0083).
  virtual Result<std::vector<ProjectSummary>> List() = 0;
  // `InvalidArgument` for a title that is empty, is not UTF-8, or holds an ASCII control character.
  virtual Result<ProjectId> Create(std::string_view title) = 0;
  virtual Status Delete(ProjectId project) = 0;

  // A manual override of automatic burst selection, read by the next build's `Start` — a partial
  // rebuild from one dirty node is the design (ADR 0004) and not built yet, so today a pick takes
  // effect on a new build (ADR 0070). A pick of a candidate the cell no longer holds is accepted
  // here and gives way to the ranking there.
  //
  // An unset cell or candidate is refused. Zero is what `GetSelection` answers for "nobody has
  // chosen here", so writing one would put the two halves of this pair in contradiction: a
  // document the writer accepted and the reader has to call corrupt.
  //
  // So is a candidate at or past the candidate counter the project's session document recorded,
  // and one at or past 2^52 whatever the counter says. Every pick is a point the tab's candidate
  // counter is stepped past, so one past every counter would move it where no capture has been, and
  // every identity it then issued would be one this refuses (ADR 0070). The counter is the tab's
  // rather than the project's, so a candidate another project's capture issued is accepted, and at
  // the build gives way to the ranking as any pick the cell does not hold does. A project no capture
  // was ever begun in is `FailedPrecondition`, a document that cannot be read answers as `Start`
  // does, and a pick of a frame whose checkpoint has not been written is refused as newer than the
  // document, as the build would refuse it.
  virtual Status SetSelection(ProjectId project, NodeId node, CandidateId candidate) = 0;

  // What was chosen for a cell, or nothing.
  //
  // The counterpart of `SetSelection`, and it exists because nothing else could answer: a pick was
  // written here and read nowhere, so a review client's only way to show which candidate was in
  // force was to remember its own writes — which a reload forgets, along with the choice the user
  // had just made.
  //
  // **A zero candidate means nobody has chosen here, and it is a success.** `Id::valid()` is
  // `value != 0` and every counter in these contracts starts at 1, so zero is a value no selection
  // can have. It is deliberately not `NotFound`: a caller reads a Result's status to tell a call
  // that failed from one that worked, and folding "no override" into the failure branch would make
  // a project this build cannot read look exactly like one nobody has edited. A project that does
  // not exist is still a failure, because that is a question about the project rather than an
  // answer about the cell — and so is an unset cell, which nothing can have written a selection
  // for. The sentinel only means something because every other answer is a real one.
  virtual Result<CandidateId> GetSelection(ProjectId project, NodeId node) = 0;

  // Writes a build's panorama to a file and hands it to the device (ADR 0087): encoded by
  // `IImageCodecAccess` and always tagged as a photo sphere, whatever `attachGPanoXmp` says, since
  // an equirectangular file without the tag opens as a wide photograph; then shared where the spec
  // asks and the device can, and saved otherwise. The panorama is what
  // `IPanoramaBuildManager::Panorama` answers, which the client hands across: the managers never
  // call each other. Its preview is what is written, since a build has nothing else yet.
  //
  // `NotFound` for a project that does not exist; `InvalidArgument` for a spec with no filename, or
  // one that holds a separator or an ASCII control character, or does not end in its format's
  // extension after a stem (`ExportSpec::filename`), since once saved a file's name is all that
  // says what it holds, and a panorama with no preview; `FailedPrecondition` for one whose preview
  // the store no longer holds, since a new capture empties it, which is what
  // `IPanoramaBuildManager::Panorama` says of the same handle. `Unsupported` for what this build
  // cannot write or hand over: a projection other than equirectangular, a format the codec does not
  // write, and a device with no way to take a file. Otherwise the codec's own status where it would
  // not write the panorama, and the device's where it would not take the file. Nothing is handed
  // over unless the whole file is.
  //
  // The manager's own refusals come before the store is asked, and the store before the codec, so a
  // panorama that is gone is said to be before it is encoded; a stale one asked for a format or
  // quality the codec refuses is said to be gone first.
  virtual Status Export(ProjectId project, const PanoramaRef& panorama, const ExportSpec& spec) = 0;
};

}  // namespace sphanorama
