#pragma once
#include "sphanorama/types.h"

namespace sphanorama {

// V2 — how a panorama is built, including incremental rebuild.
// @boundary @facade
class IPanoramaBuildManager {
 public:
  virtual ~IPanoramaBuildManager() = default;

  // Builds from what the project's capture last managed to write down (ADR 0070): one frame a cell, the
  // one picked for it where the cell still holds that, and otherwise the best-ranked whose pose was
  // measured. A cell with no such frame is left out of the panorama, and the build still completes.
  // Each frame is read through the capture's field of view, the way round it was held (ADR 0082).
  //
  // Only the checks happen here. `Poll` does the work a step a call, so that no call holds the core's
  // one thread for a whole build. Starting releases the panorama of a build that has finished; if the
  // store will not, this refuses with the store's status and the finished build stands.
  //
  //   NotFound            no such project, or it holds no capture
  //   Busy                another build is running
  //   Unsupported         a document this build cannot read; a cubemap, a tier above `Preview` or a
  //                       `ghostAware` build, which are not built yet
  //   InvalidArgument     an output narrower than two pixels
  //   FailedPrecondition  a capture with nothing in it, none of whose poses was measured, whose photos
  //                       this page does not hold, or whose frames are not one size either way round;
  //                       a field of view that is not a lens; a pick newer than the document
  //   Internal            a recorded pick that is not a candidate at all
  //
  // Otherwise the store's own status, whole, where it could not read a document, say which tier it holds
  // or say where a frame is: none of those says that the thing is absent.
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

  // Ends a build, running or finished, and gives back everything it holds — the features it had
  // read and the panorama it made. After it the build is `NotFound`. A frame the store will not
  // release or forget is kept, the store's status is answered, and cancelling again retries it; one
  // the store no longer holds at all is given back already.
  virtual Status Cancel(BuildId build) = 0;
};

}  // namespace sphanorama
