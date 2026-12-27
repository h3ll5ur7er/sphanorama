#pragma once

#include <cstdint>
#include <limits>
#include <vector>

#include "sphanorama/types/frames.h"
#include "sphanorama/types/geometry.h"
#include "sphanorama/types/ids.h"
#include "sphanorama/types/motion.h"

namespace sphanorama {

// Features extracted from one frame. The bytes are two new frames in the store, which **the caller
// must `Forget`** (ADR 0051): `Gray8`, a row a feature, packed. A `count` of zero has none.
struct FeatureSet {
  FrameId frame;
  // The shape of that frame, which the keypoints are pixels of. It says how the phone was held, and
  // so which way round the lens reads them (`LensForFrame`, ADR 0082).
  int32_t width = 0, height = 0;
  // Rows are best first, by the detector's own response, and ties in the order it found them. They
  // are the strongest of those kept, which can be chosen by where they lie too: ORB's are spread
  // over the frame (ADR 0095).
  int32_t count = 0;
  FrameRef descriptors;  // count rows, each as wide as the detector's descriptor
  // Eight bytes a row: x then y as little-endian `float32`, in pixels of the frame named above.
  FrameRef keypoints;
  // Which extractor produced these, opaque to everyone but the engine that stamped it. The bytes do
  // not say how they are to be compared, so an engine refuses a set whose stamp is not its own
  // (ADR 0058). Zero means nobody stamped it, and is refused too.
  int32_t extractor = 0;
};

// One match a pairwise rotation agrees with: where it sits in frame `a` and in frame `b`, in
// pixels. Not in directions, which are pixels already taken through a lens, and the lens is fitted
// from these (ADR 0066). It starts as NaN, which `Refine` refuses: zero would be the image's corner
// matched to itself.
struct PixelMatch {
  float ax = std::numeric_limits<float>::quiet_NaN();
  float ay = std::numeric_limits<float>::quiet_NaN();
  float bx = std::numeric_limits<float>::quiet_NaN();
  float by = std::numeric_limits<float>::quiet_NaN();
};

struct PairwiseResult {
  FrameId a, b;
  // Not a rotation until something writes one. `Quat`'s own default would claim that the two frames
  // face the same way.
  Quat relativeRotation{0, 0, 0, 0};
  int32_t inliers = 0;
  // How many matches the inliers are counted out of, which is what `accepted` is decided by: eleven
  // agreeing of forty say more than eleven of a hundred. Zero only on a result no engine filled in.
  int32_t correspondences = 0;
  // Over the inliers, so it says how tightly the rotation fits what backs it, and nothing of how
  // much that is.
  double medianResidualPx = 0;
  // **Whether a global solve should use this pair**, which is not whether there is an answer
  // (ADR 0056). False means that only a minority of the matches back it: the best the pixels
  // offered, and not to be built on. `Refine` leaves it out.
  bool accepted = false;
  // The matches the rotation agrees with, as many as `inliers`. A focal length cannot be seen in
  // one pair and can in a loop of them, so `Refine` fits the pairs again from these under each one
  // it tries (ADR 0066), and weighs a pair by how far they spread (ADR 0095). Empty on a pair built
  // without them, and then no focal length is fitted.
  std::vector<PixelMatch> inlierMatches;
};

// One frame's sensor prior, with the frame it belongs to. A `PoseSample` names no frame, since the
// sensor makes them long before there is one, so whoever holds both pairs them here (ADR 0065).
//
// **`confidence` zero is how to say that there is no prior**, and the only way. It is what a
// default `PoseSample` holds, so a pose left unset does not claim that the phone was level.
struct FramePrior {
  FrameId frame;
  PoseSample pose;
  // The frame's shape, which says how the phone was held, and so which way round the lens reads the
  // pixels of a pair's `inlierMatches` (`LensForFrame`, ADR 0082).
  int32_t width = 0, height = 0;
};

// What two frames both show, in pixels of each.
struct MatchedFrames {
  FrameId a, b;
  std::vector<PixelMatch> matches;
};

// One consistent set of absolute rotations for a capture's frames, and how far to trust it. Every
// error is in degrees.
struct GlobalSolution {
  // The frames the solve placed, in the order their priors were given. One it could not place is in
  // `droppedFrames` and in neither of these.
  std::vector<FrameId> frames;
  std::vector<Quat> rotations;  // parallel to frames

  // The lens the rotations are expressed under: the one handed in, with its focal lengths times
  // `focalScale`.
  Intrinsics intrinsics;
  // How much longer the focal length is that the pairs and the sensor close best under, or one where
  // they do not say to within 3% (ADR 0066, ADR 0110).
  //
  // Not a measure of the camera, nor a lens to start the next capture from (ADR 0095). It also
  // takes up the length of the arm: a phone held out turns about the person, which moves near
  // things as a longer lens would, and 20 cm in a furnished room reads as 1.12.
  double focalScale = 1.0;

  // What the placed frames show of each other. A phone in a hand moves as it turns, so of a room no
  // rotations bring all of it together, and what is left between two frames is for whoever paints them
  // to even out (ADR 0113). Empty where the pairs came without their matches.
  std::vector<MatchedFrames> matched;

  // How far the answer leaves the pairs it used, and over how many. Read them together: no
  // disagreement over eleven pairs and none over zero are the same two figures. Under a fitted
  // `focalScale` a pair is compared as its matches read under it, and not by its own
  // `relativeRotation`.
  double medianEdgeErrorDeg = 0;
  double maxEdgeErrorDeg = 0;
  int32_t edgesUsed = 0;
  // How many accepted pairs were left out because the others agree with each other and not with
  // them, and the sensor does not take their side (ADR 0095). Never one that is all that joins two pieces, since nothing contradicts it.
  int32_t pairsLeftOut = 0;
  // How many priors were anchored rotations, and so had a say in which way the answer faces. The
  // error figures cannot tell an answer twelve priors agreed on from one that a single prior
  // pinned.
  int32_t priorsUsed = 0;
  // How many pieces the accepted pairs join the placed frames into. Only the priors place one piece
  // against another, each by the turns to its neighbours, so above one the answer has seams that are
  // degrees out, and no other figure says so. A frame placed on its prior alone is a piece of one.
  int32_t pieces = 0;

  // Frames with no anchored prior that no accepted pair connects to one that has it.
  std::vector<FrameId> droppedFrames;
  // Frames placed by their prior alone, since no accepted pair touches them.
  std::vector<FrameId> priorOnlyFrames;
  // The frames of every piece where the solver's scan order, and not the evidence, settled some
  // place: pairs that cancel, or priors a half turn apart. The whole piece, because the rest of it
  // is averaged against what the coin decided (ADR 0073). It can be empty where a coin did decide,
  // since a tie the solve passes through leaves no trace (ADR 0080).
  std::vector<FrameId> ambiguousFrames;
  // False when the solve ran out of sweeps; the rotations are the best it reached.
  bool converged = false;
};

}  // namespace sphanorama
