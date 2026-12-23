#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V1 — how a capture session is sequenced. Holds the live session: the plan, the per-cell
// candidate sets, the current pose estimate.
//
// It decides *when* to ask each engine, never *how*: it does not decide what "best" means (V6),
// where a reticle sits (V4), or how bytes are stored (V11).
// @boundary @facade
class ICaptureSessionManager {
 public:
  virtual ~ICaptureSessionManager() = default;

  // Opens a capture session on a project that already exists.
  //
  // Refuses before the camera opens: `NotFound` for no such project, `SensorUnavailable` when no
  // motion sensor can place a frame (ADR 0044). `InvalidArgument` for a spec, and `Internal` for a
  // plan, that no resume could read back (ADR 0077). It never issues a candidate identity that a
  // recorded pick of this plan names (ADR 0070), and the store's status when a pick cannot be read.
  virtual Result<SessionId> Begin(ProjectId project, const CapturePlanSpec& spec) = 0;

  // Picks a session back up from its stored document, on the cells it was captured against and
  // with the frames the store still holds. Motion is asked again, and refused as `Begin` does.
  //
  // `NotFound` when nothing was captured, the store's own status when it could not be read
  // (ADR 0078), and `Unsupported`, with the document kept, for one no capture could have written.
  // A candidate whose stored pose is unusable comes back with its frame and no aim (ADR 0065).
  virtual Result<SessionId> Resume(ProjectId project) = 0;

  virtual Result<CapturePlan> GetPlan() const = 0;

  // The session's tick, called from the capture loop whether or not the sensor has anything new:
  // it takes what `IMotionSensorAccess` holds, folds it into the pose and answers where to go.
  //
  // It also takes at most one frame of an armed burst, since a port cannot wait (ADR 0018). The
  // action reads `Firing` until the burst is full, then `CellDone`, or `TooFast` if the camera has
  // left the armed cell, which drops the burst (ADR 0075). A failing tick drops it too, and
  // releases its locks.
  virtual Result<CaptureGuidance> OnMotion() = 0;

  // Locks the camera and arms a burst at a cell. The ticks that follow take its frames, the first
  // no sooner than `burst.settleMs`, the rest no closer than `burst.intervalMs` or the camera's
  // own frame period, and `Candidates` has them once a tick says `CellDone`.
  //
  // `FailedPrecondition` while another burst is in flight, or unless a measured pose is inside the
  // cell's acceptance cone: a burst files whatever the camera sees under this cell (ADR 0041).
  virtual Status ArmBurst(NodeId node, const BurstSpec& burst) = 0;

  // What the camera can do, as this session last read it: at `Begin`, `Resume` and every
  // `ArmBurst`. A metric the platform would not say keeps its last known value, and zero means it
  // never said (ADR 0045). `FailedPrecondition` with no session open.
  virtual Result<CameraCapabilities> CameraInUse() const = 0;

  virtual Result<CoverageState> Coverage() const = 0;

  // A cell's candidates, best first by `IFrameQualityEngine::Rank`. A build takes the first whose
  // pose was measured, or the first where none was (ADR 0070).
  virtual Result<std::vector<Candidate>> Candidates(NodeId node) const = 0;

  // One candidate's pixels, reduced to a long edge of `maxEdge`, which is at most
  // `kFramePreviewMaxEdge` (ADR 0038).
  //
  // `NotFound` for a cell not in the plan or a candidate it no longer holds, which a page showing
  // a strip from before a retake can ask for. The frame is put back in the tier it was found in,
  // so browsing does not fill the heap.
  virtual Result<FramePreview> CandidatePreview(NodeId node, CandidateId candidate,
                                                int32_t maxEdge) const = 0;

  // Makes a cell ready to be shot again, dropping a burst in flight on it.
  //
  // With `replace`, its frames are forgotten and it is a hole that guidance leads back to. A frame
  // the store will not forget stays, and so does the cell's coverage. Without `replace` they are
  // kept, so the cell still reads as captured and nothing asks for the new burst by itself.
  virtual Status RequestRetake(NodeId node, bool replace) = 0;

  // Appends a cell at each gap's target, so guidance leads there, writes the plan down and answers
  // it (ADR 0086). No existing cell is moved or renumbered.
  //
  // `FailedPrecondition` with no session, while a burst is armed, while a cell is still to shoot,
  // or for gaps judged against this capture as it no longer stands. `InvalidArgument` for a target
  // that is not a rotation, or past 2000 cells. The store's own status where it would not write.
  // Any refusal leaves the plan as it was.
  virtual Result<CapturePlan> FillGaps(const FoundGaps& found) = 0;

  // Writes the session down for a resume, drops a burst in flight and closes the camera.
  virtual Status End() = 0;
};

}  // namespace sphanorama
