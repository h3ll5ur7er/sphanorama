#pragma once
#include "sphanorama/types.h"

namespace sphanorama {

// V2 — how a panorama is built, including incremental rebuild.
// @boundary @facade
class IPanoramaBuildManager {
 public:
  virtual ~IPanoramaBuildManager() = default;

  // Builds from what the project's capture last managed to write down (ADR 0070): one frame a cell,
  // the one picked for it where the cell still holds that, and otherwise the best-ranked whose pose
  // was measured. A cell with no such frame is left out of the panorama, and the build still
  // completes. Each frame is read through the capture's field of view, the way round it was held
  // (ADR 0082).
  //
  // Only the checks happen here. `Poll` does the work a step a call, so that no call holds the
  // core's one thread for a whole build. Starting releases the panorama of a build that has
  // finished; if the store will not, this refuses with the store's status and the finished build
  // stands.
  //
  //   NotFound            no such project, or it holds no capture
  //   Busy                another build is running
  //   Unsupported         a document this build cannot read; a cubemap, a tier above `Preview` or a
  //                       `ghostAware` build, which are not built yet
  //   InvalidArgument     an output narrower than two pixels
  //   InsufficientCoverage  a capture with nothing in it
  //   FailedPrecondition  a capture none of whose poses was measured, whose photos this page does not
  //                       hold, or whose frames are not one size either way round; a field of view that
  //                       is not a lens; a pick newer than the document
  //   Internal            a recorded pick that is not a candidate at all
  //
  // Otherwise the store's own status, whole, where it could not read a document or say where a frame
  // is: neither says that the thing is absent.
  virtual Result<BuildId> Start(ProjectId project, const BuildSpec& spec) = 0;

  // Does the build's next step and says where it has got to. `fraction` counts steps: it never goes
  // back, and is one exactly when the build is complete. A build that has ended, `Complete` or
  // `Failed`, answers the same however often it is asked, and `failure` says why one failed.
  //
  // A step that fails puts back any capture frame it left out of its tier. What the store will not
  // take back yet is retried by `Cancel` and by the next `Start`. That only ever cools a frame, and
  // releases only the pin an engine left, so a frame that something else has moved or pinned since
  // is left alone.
  virtual Result<BuildProgress> Poll(BuildId build) = 0;

  // A complete build's panorama: today only its preview, an equirectangular `RGBA8` frame no wider
  // than the spec's `outputWidth` or 2048, and no tiles. **The core holds it** until the build is
  // cancelled or another is started, so a caller does not `Forget` it. `FailedPrecondition` for a
  // build that has not completed, and for a preview the store no longer holds, since opening
  // another capture lets it go.
  virtual Result<PanoramaRef> Panorama(BuildId build) = 0;

  // The same preview as pixels, for the page to draw, which has no store to look a handle up in. At
  // its full size, since the caller chose that in the spec (ADR 0071). Refused as `Panorama`
  // refuses, and with the store's own status where it would not read the preview or let go of it
  // after.
  virtual Result<FramePreview> PanoramaPreview(BuildId build) = 0;

  // Where a complete build's sphere is open, and where to aim to fill it: the capture's plan judged
  // against each frame where the solve placed it, through the lens the solve settled on (ADR 0084,
  // ADR 0085). With the capture it judged, which a fill is held to (ADR 0086).
  //
  // One entry is one frame to take, so a gap wider than a frame is several. None is nothing open
  // that the plan asks for: a plan of bands without caps says nothing of the poles.
  //
  // `FailedPrecondition` for a build that has not completed. `Unsupported` for a plan
  // `ICaptureSessionManager::Resume` would not take either, by the same rules, and the planner's
  // own status where it could not judge. The build completes regardless: its panorama does not need
  // this.
  virtual Result<FoundGaps> Gaps(BuildId build) = 0;

  // Ends a build, running or finished, and gives back everything it holds. After it the build is
  // `NotFound`. Where the store will not let go of a frame, its status is answered and cancelling
  // again retries it.
  virtual Status Cancel(BuildId build) = 0;
};

}  // namespace sphanorama
