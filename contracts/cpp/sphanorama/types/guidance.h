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
// `CellDone` is an *edge*: the manager emits it on the one tick a burst fills, and callers act on
// it once — **unless that tick fails**. Releasing the camera's locks is the last thing a filled
// burst does, and a track that refuses returns that failure from `OnMotion`, so the cell is
// committed and no action announces it. The failure winning is deliberate (a camera left locked is
// the worse problem), which makes this a caller's problem: anything mirroring coverage off
// `CellDone` has to re-read it on a failed tick too. `AlreadyCaptured` is a *level*: the camera is resting inside the cone of a cell that
// already holds a capture, and it is true on every tick the phone stays there. They were briefly
// the same value, which turned a once-per-cell refresh into one per animation frame.
//
// `TooFast` is an edge too: the tick a burst was dropped because the camera left the cell it was
// armed at before the burst was full (ADR 0075). Nothing the burst took is kept, and the cell is
// still wanted, so the dwell starts again once the camera is back on it. Unless that tick fails,
// as `CellDone`'s can: a track that refuses to drop its locks returns that failure instead, and
// the burst is dropped all the same.
//
// Appended rather than inserted: the wire carries the index.
enum class GuidanceAction : uint8_t {
  Seek, HoldStill, Firing, CellDone, SphereDone, TooFast, AlreadyCaptured, Fire
};
// `Fire` is an *edge*, like `CellDone` and unlike `AlreadyCaptured`: it is reported on the tick a
// dwell completes and not on the ticks either side, and a client arms a burst on it exactly as it
// would have on a press. The manager cannot arm for itself — a burst is paced by the client's
// ticks over a preview frame the client keeps resident (ADR 0018) — so the decision is here and
// the call is the client's.
//
// An edge, but not a once-per-cell one, and the difference is a client's to handle. A `Fire` the
// client could not act on — a lock write that timed out, a camera busy for an instant — is
// offered again after another full dwell, because since ADR 0044 there is no shutter to fall back
// on and a refused arm otherwise strands the capture with the ring full and nothing that will
// ever fire again. A client that arms on every `Fire` is doing the right thing: a burst that
// starts changes the action, so no second `Fire` follows one that took.
//
// Appended, because the wire carries this enum as an index (ADR 0043).

struct CaptureGuidance {
  NodeId targetNode;
  double angularErrorDeg = 0;
  // How far the phone is rolled about its own view, in degrees and in (-180, 180]: positive is
  // clockwise as the user, looking along the view, sees the phone turn, and it wraps at a half-turn
  // (ADR 0072). It is the roll from level where the phone looks, whichever cell is the target, so a
  // level phone reads zero and, aimed at the centre of a cell at least 15 degrees from a pole, a
  // phone reads the roll its frame will have. Within 15 degrees of straight up or down it fades,
  // and within 5 it is zero, so a cell at a pole asks for none. Unsteady only for a phone turned a
  // half-turn from level between 5 and 15 degrees from a pole: upside down, or pitched back past
  // straight up or down.
  double rollErrorDeg = 0;
  double stability = 0;          // [0,1]
  GuidanceAction action = GuidanceAction::Seek;
  // Whether the orientation this answer was computed from was a measurement at all.
  //
  // It is here because a client has to know which of two answers it is reading and has no other
  // way to find out. With no aim, `angularErrorDeg` is measured from an identity nobody chose and
  // comes back near zero for whichever cell happens to sit there — so a page that drew its
  // reticle from it would show a closed ring on a pose nothing had measured, and a horizon rolled
  // against nothing. It parks both instead.
  //
  // Guessing from "the sensor started" is not the same fact: it is wrong for every tick before
  // the first sample arrives, which is what turned twelve browser tests red when the page tried.
  //
  // It used to gate a shutter as well, on a device that captured without an aim at all. That
  // device is refused now (ADR 0044) and the shutter is gone with it; this field is presentation.
  //
  // Appended rather than inserted, because field order is wire order.
  bool aimKnown = false;
  // How much of the dwell the camera has served on this cell, in [0,1]. One at the moment `action`
  // is `Fire`, zero whenever there is nothing to hold on.
  //
  // Published so the ring the user watches and the trigger that fires are **the same number in the
  // same message**. A client counting its own dwell would be a second copy of a fact this manager
  // already holds, and the two would disagree exactly when it mattered — a progress bar that
  // filled and did not fire, or fired before it filled.
  //
  // It can fill more than once for one cell, and that is not the disagreement above. `Fire` is
  // re-offered after another full dwell when nothing acted on it, so a client whose arm was
  // refused — or is simply still crossing the worker — sees the ring restart from zero and climb
  // again. The ring and the trigger still agree; what a client owes its user in that window is a
  // word about the arm, because a ring that fills twice with nothing happening reads as a control
  // that has stopped working.
  //
  // The dwell is counted here rather than in a client for a reason a client cannot work around:
  // `performance.now()` keeps moving when the sensor stops delivering, so a page counting elapsed
  // time matures its dwell on guidance about a cell the phone may have left. This manager has the
  // sample timestamps and `IClock` side by side, and declines to accumulate over an interval no
  // pose arrived in (ADR 0043).
  //
  // Appended, for the same reason as the field above.
  double heldFraction = 0;
  // Whether the camera would not let go of a finished burst's locks. The cell is captured all the
  // same, and the next ticks try again.
  bool cameraStillLocked = false;
};

struct CoverageState {
  int32_t nodesTotal = 0;
  int32_t nodesSatisfied = 0;
  double coveredSolidAngleFraction = 0;
  std::vector<NodeId> holes;
  std::vector<NodeId> underOverlapped;
};

}  // namespace sphanorama
