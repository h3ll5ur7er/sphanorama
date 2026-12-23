#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "sphanorama/types.h"

namespace sphanorama {

// One consistent set of absolute rotations from many independently measured relative ones: the maths
// under `IRegistrationEngine::Refine`, here because it needs quaternions and no pixels (ADR 0065).
//
// Chained in order, every pair's error is carried by every frame after it, and the pair that closes a
// ring is thrown away, though it is the one that says how far the chain drifted. Averaging uses every
// pair at once and shares the disagreement out.
//
// Relative rotations say nothing of which way the whole faces, its gauge. The anchors do. They are
// weighed low, because a phone's orientation is degrees out where a pair is hundredths. However low,
// above zero, each piece is turned bodily to where its anchors agree best (ADR 0064).

// A measured relation between two frames, in the convention `IRegistrationEngine` answers in:
// `rotation` is `conjugate(q[to]) * q[from]`, which is what `EstimatePairwise(a, b, ...)` answers with
// for `from = a` and `to = b`.
struct RelativeRotation {
  int32_t from = 0;
  int32_t to = 0;
  // Not a rotation until something writes one, so an edge nobody measured is refused. The identity would
  // be a measurement: that the two frames face the same way.
  Quat rotation{0, 0, 0, 0};

  // How much this edge is believed beside the others and the anchors. Only the ratios matter. Zero takes
  // the edge out of the solve, but not out of the checks.
  double weight = 1.0;
};

struct AveragedRotations {
  // Parallel to `anchors` on a valid answer, and empty on a refusal. A frame that could not be placed
  // holds the identity, which a level phone also reports, so it is named in `unplaced`.
  std::vector<Quat> rotations;

  // Frames no chain of believed edges joins to a usable anchor, ascending. However well such frames are
  // measured against each other, nothing says where they sit.
  std::vector<int32_t> unplaced;

  // How far the answer leaves each edge it used, in degrees, and how many those are. Read them together:
  // no disagreement over eleven edges and none over zero are the same two figures. An edge that weighs
  // nothing, or whose frames were not placed, is not used.
  double medianEdgeErrorDeg = 0;
  double maxEdgeErrorDeg = 0;
  int32_t edgesUsed = 0;

  // How many anchors were usable rotations. The other figures read better with one than with twelve, since
  // one has nothing to disagree with. Zero on a refusal.
  int32_t anchorsUsed = 0;

  // How many pieces the believed edges join the placed frames into. Only the anchors place one piece
  // against another, so more than one means seams as far out as the anchors are, which no edge figure
  // shows. A frame on its anchor alone is a piece of one.
  int32_t pieces = 0;

  // Placed frames no believed edge touches, ascending: they rest on their anchor and on no pixel.
  std::vector<int32_t> priorOnly;

  // The frames of every piece where some place was settled by the eigensolver's scan order and not by the
  // evidence, ascending: neighbours a half turn apart about a frame, or anchors a half turn apart about a
  // piece. In a capture that is a registration gone badly wrong.
  //
  // The whole piece, because the rest of it is averaged against what the coin decided, and on any sweep,
  // because later sweeps inherit the choice (ADR 0073). A tie is judged with a margin (ADR 0080). One the
  // solve passes through and settles away from leaves no trace, so this can be empty where a coin did
  // decide.
  std::vector<int32_t> ambiguous;

  // Each moves every frame to the average of what its edges and its anchor say, and then all the frames
  // at once.
  int32_t sweeps = 0;

  // False when the sweeps ran out before the largest move fell under tolerance. The rotations are still
  // the best the solver reached.
  bool converged = false;

  bool valid = false;
};

// Solve for absolute rotations, given relative measurements between frames and a prior for each.
//
// `anchors` is one entry a frame, indexed as the edges index it, and `anchorWeight` is what each counts
// for beside an edge. An anchor that is not a usable rotation says there is no prior for that frame. Spell
// it `Quat{0, 0, 0, 0}`, since `Quat`'s own default is the identity and claims a level phone. A NaN is
// read the same way, and `anchorsUsed` is where it shows.
//
// An `anchorWeight` of zero leaves the anchors placing the frames to begin with, and nothing more.
//
// The whole input is refused when any of it cannot be read: no frames, no usable anchor, an edge naming a
// frame that is not there or the same frame twice, an edge whose rotation is not one, or a weight that is
// negative or not finite. An edge is checked whatever it weighs. A frame nothing joins to an anchor is
// not a refusal.
//
// The order of the edges can matter only where they contradict each other: the first to reach a frame
// decides where the sweeps start from.
AveragedRotations AverageRotations(std::span<const RelativeRotation> edges,
                                   std::span<const Quat> anchors, double anchorWeight);

}  // namespace sphanorama
