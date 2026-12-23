#pragma once

#include <cstdint>
#include <vector>

#include "sphanorama/types/candidates.h"
#include "sphanorama/types/geometry.h"
#include "sphanorama/types/ids.h"
#include "sphanorama/types/motion.h"
#include "sphanorama/types/plan.h"

namespace sphanorama {

// What the user should do about the cell guidance is naming.
//
// `CellDone`, `TooFast`, `SensorSilent` and `Fire` are edges: each is said on one tick, and a client
// acts on it once. The rest are said for as long as they hold.
//
// - `CellDone`: the burst is full and the cell is captured.
// - `TooFast`: the burst was dropped with everything it took, because the camera left the cell
//   (ADR 0075). The cell is still wanted.
// - `SensorSilent`: the same, because the motion sensor stopped reporting (ADR 0093). Not `TooFast`,
//   since a phone that lies still can do it, and holding it stiller does not help.
// - `AlreadyCaptured`: the camera is resting on a cell that holds a capture.
// - `Fire`: the dwell is full and the client arms a burst, as only its ticks can pace one (ADR 0043).
//   One it could not act on is said again after another dwell.
//
// Append only, since the wire carries the index.
enum class GuidanceAction : uint8_t {
  Seek, HoldStill, Firing, CellDone, SphereDone, TooFast, AlreadyCaptured, Fire,
  SensorSilent
};

// Whether what has been captured would survive the tab (ADR 0093).
//
// `Saving` lasts for a few ticks after a cell: its photos go out one a tick and the session document
// after them, so a client goes on ticking until it is over, also when it has stopped capturing.
// `NotSaving` is a refusal, by a full disk for one, that later ticks go on trying to undo. A device
// with no spill tier at all reads `Saved`, since the page knows that before a capture starts. A
// session document that the disk refuses reads `Saved` too, since only the page hears of that
// (`IProjectStoreAccess::WriteDocument`).
enum class SaveState : uint8_t { Saved, Saving, NotSaving };

struct CaptureGuidance {
  NodeId targetNode;
  double angularErrorDeg = 0;
  // How far the phone is rolled from level about its own view, in degrees and in (-180, 180]:
  // positive is clockwise as the user looking along the view sees it. It is the same whichever cell
  // is the target. It fades within 15 degrees of straight up or down and is zero within 5, so a cell
  // at a pole asks for no roll (ADR 0072).
  double rollErrorDeg = 0;
  double stability = 0;          // [0,1]
  GuidanceAction action = GuidanceAction::Seek;
  // Whether a sensor has measured the direction the rest was worked out from. Without one the errors
  // are measured from a direction nobody chose, and can read zero.
  bool aimKnown = false;
  // How much of the dwell has been served on this cell, in [0,1]: one on the tick that says `Fire`,
  // and zero with nothing to hold. Drawn as it stands, the ring fills when the burst fires.
  double heldFraction = 0;
  // Whether the camera would not let go of a finished burst's locks. The cell is captured all the
  // same, and the next ticks try again.
  bool cameraStillLocked = false;
  SaveState saveState = SaveState::Saved;
};

struct CoverageState {
  int32_t nodesTotal = 0;
  int32_t nodesSatisfied = 0;
  double coveredSolidAngleFraction = 0;
  std::vector<NodeId> holes;
  std::vector<NodeId> underOverlapped;
};

}  // namespace sphanorama
