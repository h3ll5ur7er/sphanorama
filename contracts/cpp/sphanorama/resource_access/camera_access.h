#pragma once
#include "sphanorama/types.h"

namespace sphanorama {

// V9 — where camera frames come from. It offers a lens and a latest frame, and nothing of
// getUserMedia, so that a folder of frames can stand in for a camera in a manager's test.
//
// Every call reads or writes state the device already holds, so that it can answer within the call
// (ADR 0014). A burst takes time, so there is no verb for one: CaptureSessionManager paces it over
// PeekPreviewFrame, a frame a tick (ADR 0018).
// @boundary
class ICameraAccess {
 public:
  virtual ~ICameraAccess() = default;

  virtual Result<CameraCapabilities> Open(const CameraOpenSpec& spec) = 0;

  // What the camera can do now. It opens nothing and asks the user nothing.
  //
  // Asked again wherever it is used (ADR 0045), because it moves: a camera whose exposure was just
  // locked long can drop from 30 frames a second to 15, and `maxBurstFps` is what a burst is paced
  // by (ADR 0018, ADR 0032).
  //
  // `FailedPrecondition` before `Open`, and `CameraUnavailable` where there is no camera at all.
  virtual Result<CameraCapabilities> Capabilities() = 0;
  virtual Status StartPreview() = 0;
  virtual Status StopPreview() = 0;

  // The latest frame, as a handle into the frame store. Every frame of every burst comes through
  // here.
  //
  // **Each call allocates a frame that the caller must `Forget`.** No two answer the same handle:
  // the manager keeps these as a burst's candidates, and would score a frame whose bytes had been
  // overwritten and forget it twice. It is why a camera port may reach the frame store (ADR 0021).
  //
  // `FailedPrecondition` before `StartPreview`, `CameraUnavailable` where the camera shows nothing
  // just now, and otherwise the store's own status.
  virtual Result<FrameRef> PeekPreviewFrame() = 0;

  // Takes these locks, or is `FailedPrecondition` where the camera does not hold every one of them
  // already: the page sets them first and reads them back, because a burst must not believe in an
  // exposure that is still moving (ADR 0022). With none named it gives them all back. That is asked
  // for and not waited for, so there `Ok` does not say that the camera let go.
  virtual Status SetLocks(bool exposure, bool whiteBalance, bool focus) = 0;
  virtual Status Close() = 0;
};

}  // namespace sphanorama
