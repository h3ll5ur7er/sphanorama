#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V1 — how a capture session is sequenced. Holds the live session: the plan, the per-cell
// candidate sets, the current pose estimate.
//
// It decides *when* to ask each engine, never *how*: it does not decide what "best" means (V6),
// where a reticle sits (V4), or how bytes are stored (V11).
//
// What each code means here. A refusal by a port or a store keeps its own code.
//
//   FailedPrecondition   no session is open; for `Begin` and `Resume`, one is
//                        `Resume`: none of the capture's photos are on this device
//                        `FillGaps`: a cell is still to shoot, or the capture has changed since the
//                        build that found the gaps
//   NotFound             no such project, no capture to resume, no such cell, no such candidate
//   SensorUnavailable    `Begin`, `Resume`: nothing here says which way the phone points (ADR 0044)
//   NotAimed             `ArmBurst`: the camera is off the cell, or no recent reading says where it is
//   Busy                 `ArmBurst`, `FillGaps`: a burst is under way
//                        `Begin`, `Resume`: another tab has this capture open
//   InvalidArgument      a plan spec, burst spec or gap that means nothing
//   Unsupported          `Resume`: a document no capture could have written, which is kept
//   Internal             an engine answered a plan or a pose that nothing could use
// @boundary @facade
class ICaptureSessionManager {
 public:
  virtual ~ICaptureSessionManager() = default;

  // Opens a session on a project that already exists, and turns on the camera and the sensor. Success
  // replaces the capture the project held, and no other project's (ADR 0097). A refusal turns them off
  // again and leaves the project as it was, but for one: where the old photos were deleted and the phone
  // then gave no files for new ones, the capture is gone.
  //
  // It never issues a candidate identity that a recorded pick of this plan names (ADR 0070).
  virtual Result<SessionId> Begin(ProjectId project, const CapturePlanSpec& spec) = 0;

  // Picks a session back up from its document, on the cells it was captured against.
  //
  // A cell whose photos are gone is a hole again, and a photo whose stored pose is unusable comes
  // back without an aim (ADR 0065). A store that cannot say whether it has a photo reopens nothing.
  virtual Result<SessionId> Resume(ProjectId project) = 0;

  virtual Result<CapturePlan> GetPlan() const = 0;

  // The session's tick, called from the capture loop whether or not the sensor has anything new:
  // it takes what `IMotionSensorAccess` holds, folds it into the pose and answers where to go.
  //
  // It also takes at most one frame of an armed burst (ADR 0018) and writes at most one photo of an
  // earlier one to disk (ADR 0093). A failing tick drops the burst and releases its locks. Ticks may
  // stop for as long as the page likes: a burst does not outlive that, and the session does.
  virtual Result<CaptureGuidance> OnMotion() = 0;

  // Locks the camera and arms a burst at a cell, which the camera has to be on: a burst files
  // whatever it sees under that cell (ADR 0041).
  //
  // The ticks that follow take its frames, the first no sooner than `burst.settleMs`, the rest no
  // closer than `burst.intervalMs` or the camera's own frame period.
  virtual Status ArmBurst(NodeId node, const BurstSpec& burst) = 0;

  // What the camera can do, as this session last read it: at `Begin`, `Resume` and every
  // `ArmBurst`. A metric the platform would not say keeps its last known value, and zero means it
  // never said (ADR 0045).
  virtual Result<CameraCapabilities> CameraInUse() const = 0;

  virtual Result<CoverageState> Coverage() const = 0;

  // A cell's candidates, best first by `IFrameQualityEngine::Rank`. A build takes the first whose
  // pose was measured, or the first where none was (ADR 0070).
  virtual Result<std::vector<Candidate>> Candidates(NodeId node) const = 0;

  // One candidate's pixels, reduced to a long edge of `maxEdge`, which is at most
  // `kFramePreviewMaxEdge` (ADR 0038). The frame is put back in the tier it was found in, so
  // browsing does not fill the heap.
  virtual Result<FramePreview> CandidatePreview(NodeId node, CandidateId candidate,
                                                int32_t maxEdge) const = 0;

  // Makes a cell ready to be shot again, dropping a burst in flight on it.
  //
  // The cell is a hole that guidance leads back to, until a burst fills it. With `replace` its photos
  // are deleted, which is written down first, so a store that will not write it keeps them. Without
  // `replace` they stay until that burst, which is then kept whole: a cell holds eight photos, so the
  // worst of the old ones go, but never the one that was picked. The session forgets such a request when
  // it ends.
  //
  // A camera that would not give its locks back is reported in place of all that. The burst is gone, and
  // asking again does the rest.
  virtual Status RequestRetake(NodeId node, bool replace) = 0;

  // Appends a cell at each gap's target, so guidance leads there, writes the plan down and answers
  // it (ADR 0086). No existing cell is moved or renumbered, and a refusal leaves the plan as it was.
  // A plan holds at most 2000 cells.
  virtual Result<CapturePlan> FillGaps(const FoundGaps& found) = 0;

  // Drops a burst in flight, turns off the camera and the sensor, and writes the session down for a
  // resume. The session is over whatever it answers. A refusal says that something will not come
  // back: a photo that found no room, whose cell a resume opens again, or what the last document
  // missed.
  virtual Status End() = 0;
};

}  // namespace sphanorama
