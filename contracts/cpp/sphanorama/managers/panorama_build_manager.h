#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V2 — how a panorama is built, including incremental rebuild.
// @boundary @facade
class IPanoramaBuildManager {
 public:
  virtual ~IPanoramaBuildManager() = default;

  // Builds from what the project's capture wrote down: its session document, one frame per cell —
  // the cell's manual pick where one was recorded and the cell still holds it, and otherwise the
  // best-ranked frame the capture wrote down whose pose was measured — and the capture's field of
  // view at the frames' long and short edges, the wider angle across the longer (ADR 0070), each
  // frame read through it as that frame was held (ADR 0082). Frames are paired only where their
  // poses were measured, so a cell whose frame was not — a pick of one, or a cell with no other —
  // is left out of the panorama, and the build still completes. What it reads is what the capture
  // last managed to write down: a rewrite that failed leaves the document behind the capture, and a
  // build started meanwhile uses the older ranking — refused only where a recorded pick is newer
  // than it, which an earlier build's `SetSelection` or an edited store can leave.
  //
  // Only the checks happen here. The work is done by `Poll`, one step a call — a frame's features,
  // a pair, the solve, its gaps, the preview — so that no call holds the core's one thread for a
  // whole build. A capture that predates its stored cells is replanned in the gaps' step, not here.
  //
  // `NotFound` for a project that does not exist or holds no capture; `Unsupported` for a document
  // this build cannot read, as `ICaptureSessionManager::Resume` answers; `FailedPrecondition` while
  // another build is running, on a store with no spill tier, for a capture with nothing in it, one
  // whose frames the store no longer holds — a tab reloaded without resuming, or a tier a newer
  // capture emptied, or a document a failed rewrite left naming frames a retake had discarded — one
  // with no measured pose, frames of more than one size either way
  // round, a field of view that is not a lens, and a recorded pick newer than the document, which
  // an earlier build's `SetSelection` or an edited store can leave; `Internal` for a recorded pick
  // that is not a candidate at all; the store's own status, whole, where it could not read the
  // title, the document or a pick, say which tier it holds, or say where a frame is — none of which
  // says the thing is absent; `Unsupported` for a cubemap, a tier above `Preview` or a
  // `ghostAware` build, which are not built yet, and `InvalidArgument` for an output narrower than
  // two. Starting after a build has finished releases the finished one's panorama,
  // and if the store will not, this refuses with the store's status and the finished build stands.
  virtual Result<BuildId> Start(ProjectId project, const BuildSpec& spec) = 0;

  // Does the build's next step and says where it has got to. A step that fails puts back any
  // capture frame it left out of its tier, and what the store will not put back yet is retried by
  // `Cancel` and the next `Start`, as the build's own frames are. Putting back only ever cools a
  // frame and releases only the pin an engine left, once, so a retry leaves a frame something else
  // has moved or pinned since where that component put it. The preview is not drawn when a frame's
  // tier cannot be read, since that is what a refusal would need to put it back.
  // A finished build — `Complete` or
  // `Failed` — answers the same progress however often it is asked, and `failure` says why one
  // failed. `fraction` counts steps: it never goes back, and it is one exactly when the build is
  // complete.
  virtual Result<BuildProgress> Poll(BuildId build) = 0;

  // A complete build's panorama: today only its preview, an equirectangular `RGBA8` frame no wider
  // than the spec's `outputWidth` or 2048, and no tiles. **The core holds it**, until the build is
  // cancelled or another is started, so a caller reads it and does not `Forget` it.
  // `FailedPrecondition` for a build that has not completed, and for one whose panorama the store
  // no longer holds — a new capture empties the store it is in; the store's own status where it
  // could not say.
  virtual Result<PanoramaRef> Panorama(BuildId build) = 0;

  // The same preview as pixels, for the page to draw: it has no store to resolve the handle
  // `Panorama` answers against. The whole preview, unreduced — the caller chose its size in the
  // spec it started with, and the build already holds it at that size (ADR 0071). Refused as
  // `Panorama` refuses, and with the store's own status where it would not read the preview or let
  // go of it after; a pin left by a release the store refused is the build's, and `Cancel` gives it
  // back with the rest.
  virtual Result<FramePreview> PanoramaPreview(BuildId build) = 0;

  // `Unsupported` for a build that exists, because nothing detects movers yet — an empty report
  // would read as a scene with none.
  virtual Result<GhostReport> Ghosts(BuildId build) = 0;

  // Where a complete build's sphere is open, and where to aim to fill it: the capture's plan
  // judged against each frame where the solve placed it, through the solve's lens, which is also
  // the lens a fill frame is judged through (ADR 0084, ADR 0085). That lens is the capture's own
  // except where the loops saw its focal length (ADR 0066), so only there does a wrong lens show
  // as gaps. Asked in a step of its own after the solve, so `Poll` stays one step a call.
  //
  // Empty is nothing open that the plan asks for: a plan of bands without caps is judged only up to
  // its highest cell, so its poles are not judged at all. A gap wider than one frame comes back as
  // several, so the count is of fill frames rather than of holes. A plan
  // `ICaptureSessionManager::Resume` would not take as the capture's is answered `Unsupported`, as
  // `Resume` answers it and by the same rules — a spec no plan could be laid from, cells this
  // build cannot replan or that no document could hold, a candidate filed under no cell — and only
  // a judgement `FindGaps` itself refuses, such as a fill lens too narrow, with the planner's own
  // status. Either way the build completes regardless: the panorama does not depend on it.
  // `FailedPrecondition` for a build that has not completed, or that failed. Answered with the
  // capture it judged, as the document `Start` read says, which a fill is held to (ADR 0086).
  virtual Result<FoundGaps> Gaps(BuildId build) = 0;

  // The mechanism behind both retakes and manual candidate switching: recompute only the
  // transitive closure downstream of the changed cells (docs/04 §4.8). An incremental rebuild
  // must equal a full rebuild bit for bit — that invariant is the safety net under the feature.
  //
  // `Unsupported` for a build that exists, until that rebuild does: a success here would be a
  // panorama claiming a retake it never saw. Starting a new build is the whole rebuild meanwhile.
  virtual Status Invalidate(BuildId build, std::span<const NodeId> dirty) = 0;

  // Ends a build, running or finished, and gives back everything it holds — the features it had
  // read and the panorama it made. After it the build is `NotFound`. A frame the store will not
  // release or forget is kept, the store's status is answered, and cancelling again retries it; one
  // the store no longer holds at all is given back already.
  virtual Status Cancel(BuildId build) = 0;
};

}  // namespace sphanorama
