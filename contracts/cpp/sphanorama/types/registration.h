#pragma once

#include <cstdint>
#include <limits>
#include <vector>

#include "sphanorama/types/frames.h"
#include "sphanorama/types/geometry.h"
#include "sphanorama/types/ids.h"
#include "sphanorama/types/motion.h"

namespace sphanorama {

// Features extracted from one frame, with the bytes left in the frame store.
//
// `descriptors` and `keypoints` are frames because that is what the store allocates (ADR 0051): `Gray8`,
// `count` rows, packed with `stride == width`, and not a picture.
//
// **Both of these frames belong to the caller, who must `Forget` each.** They are new; the frame they
// were extracted from stays the caller's, and is left resident in the heap whatever tier it was in, so
// a caller extracting over a sphere's worth of cold frames should expect the heap to fill, and cool them
// again itself. A `count` of zero means no frames were allocated and there is nothing to forget.
//
// Not every frame a contract hands back is the caller's to `Forget`: a panorama and a cell's
// candidates are still held by the core.
struct FeatureSet {
  FrameId frame;
  // The shape of that frame, which the keypoints are pixels of. It says how the phone was held: a
  // frame the other way round from the lens is read through the lens turned a quarter
  // (`LensForFrame`, ADR 0082), so `EstimatePairwise` reads each set through its own.
  int32_t width = 0, height = 0;
  // Rows are best-first: descending by the detector's own response, ties in the order it found them.
  // Which rows there are can be decided by where they lie as well as by strength — ORB's are spread
  // over the frame (ADR 0095) — so the first are the strongest of those kept, not of all the frame
  // has. A response is not comparable between scales, and the first rows are nearly all at one.
  int32_t count = 0;
  FrameRef descriptors;      // count rows x the detector's descriptor width
  // Eight bytes a row: two little-endian `float32`s, x then y, in pixels of the frame named above. The
  // response the rows are ordered by is not carried, because its scale is the detector's own and is not
  // comparable between frames, so the order is one a caller takes on trust.
  FrameRef keypoints;
  // Which extractor produced these descriptors, opaque to everyone but the implementation that stamped
  // it. The bytes carry no record of the metric they want, so an engine refuses any set whose stamp is
  // not its own, and a caller may pair only sets that came from the same engine (ADR 0058). Zero means
  // nobody stamped it, which is also a refusal.
  int32_t extractor = 0;
};

// One correspondence a pairwise rotation agrees with: where it sits in frame `a` and where in
// frame `b`, in pixels. Pixels rather than directions, because a direction is a pixel already taken
// through a lens, and the matches exist to let a lens be fitted after the fact (ADR 0066). Floats,
// because the detectors' keypoints are floats and the matches are what bounds a pair's memory.
//
// **Not a pixel until something writes one**: zero would be the image's corner matched to itself.
// `Refine` refuses a match that is not finite.
struct PixelMatch {
  float ax = std::numeric_limits<float>::quiet_NaN();
  float ay = std::numeric_limits<float>::quiet_NaN();
  float bx = std::numeric_limits<float>::quiet_NaN();
  float by = std::numeric_limits<float>::quiet_NaN();
};

struct PairwiseResult {
  FrameId a, b;
  // **Not a rotation until something writes one**, unlike `Quat`'s own default, which is the identity
  // and would claim that the two frames face the same way.
  Quat relativeRotation{0, 0, 0, 0};
  int32_t inliers = 0;
  // How many correspondences the inliers are counted out of, which is what `accepted` is decided by.
  // Eleven agreeing of forty and eleven of a hundred and twenty-eight are not the same evidence. Zero
  // only on a result no engine filled in.
  int32_t correspondences = 0;
  // Over the inliers, so it says how tightly the rotation fits what backs it, and nothing at all of how
  // much that is.
  double medianResidualPx = 0;
  // **Whether a global solve should use this edge, which is not the same question as whether an answer
  // exists** (ADR 0056). A refusal means no rotation gathered enough agreement to be worth returning.
  // False here means one did, and only a minority of the correspondences back it: the best the pixels
  // offered, not to be chained. `Refine` leaves it out, and a caller wanting it counted should ask for
  // another frame.
  bool accepted = false;
  // The correspondences the returned rotation agrees with, as many as `inliers`. Carried because the
  // focal length is invisible to a pair and visible to a loop of them: `Refine` refits the pairs from
  // these under each focal length it tries (ADR 0066), and weighs a pair by how far they spread over the
  // frame (ADR 0095). At most one a feature of frame `a`. Empty on a pair built without them, whose
  // rotation cannot be refitted, and then `Refine` passes the lens through.
  std::vector<PixelMatch> inlierMatches;
};

// One frame's sensor prior, with the frame it belongs to. A `PoseSample` has no frame of its own:
// the motion port produces them long before any frame exists and almost none ever belong to one, so
// the pairing is made here, by whoever holds both — the capture records each candidate's pose beside
// its pixels (ADR 0065).
//
// **No prior is spelled with `confidence` zero**, which is what a default `PoseSample` holds, so a
// pose left unset is no prior rather than a claim that the phone was held level. It is the only
// spelling: `Refine` refuses a confidence outside [0, 1], and an orientation that is not a rotation
// where the confidence claims one, rather than reading either as absent.
struct FramePrior {
  FrameId frame;
  PoseSample pose;
  // The frame's shape, which says how the phone was held, and so which way round the lens reads
  // the pixels a pair's `inlierMatches` give for it (`LensForFrame`, ADR 0082). Here because the
  // priors are the frame set: one per frame, where a pair's would be two copies to disagree.
  int32_t width = 0, height = 0;
};

// One consistent set of absolute rotations for the frames of a capture, and how far to trust it.
//
// Every figure is in degrees, because the solve is over rotations.
struct GlobalSolution {
  // The frames the solve placed, in the order their priors were given. A frame it could not place is
  // left out of both of these and named in `droppedFrames`, so neither ever holds a value that was
  // not solved for.
  std::vector<FrameId> frames;
  std::vector<Quat> rotations;      // parallel to frames

  // The lens the rotations are expressed under, which a compositor needs beside them: the one handed
  // in, with its focal lengths times `focalScale`.
  Intrinsics intrinsics;
  // How much longer the focal length is that the pairs close best under, or one where they do not say
  // precisely enough (ADR 0066).
  //
  // Not a measure of the camera. It puts right a lens guessed wrong, and it also takes up the arm's
  // length: a phone held out turns about the person, which moves near things as a longer lens would,
  // and 20 cm in a furnished room reads as 1.12. So it belongs to this capture's rotations, and is not
  // the lens to start the next capture from (ADR 0095).
  double focalScale = 1.0;
  // Whether `focalScale` was fitted.
  bool lensFitted = false;

  // How far the answer leaves the pairs it used, and over how many. Read them together: no
  // disagreement over eleven pairs and none over zero are the same two figures and not the same fact.
  // Under a `focalScale` that was fitted, each pair is read again from its matches, and its own
  // `relativeRotation` is not what it is compared with.
  double medianEdgeErrorDeg = 0;
  double maxEdgeErrorDeg = 0;
  int32_t edgesUsed = 0;
  // How many accepted pairs were left out because the others agree with each other and not with them
  // (ADR 0095). Never one that is all that joins two pieces: nothing contradicts it, and without it
  // the sphere would have a seam more.
  int32_t pairsLeftOut = 0;
  // How many priors were anchored rotations, and so had a say in which way the answer faces. The
  // edge figures cannot tell a reconstruction twelve priors agreed on from one a single surviving
  // prior pinned; the second reads better on every other field.
  int32_t priorsUsed = 0;
  // How many pieces the accepted pairs join the placed frames into. The pairs place frames within a
  // piece, the priors pulling on them only at a weight far below a pair's; only the priors place
  // one piece against another, so above one the answer has seams that rest on the priors' degrees
  // rather than the pixels' hundredths — and nothing else here says so.
  // A frame placed on its prior alone is a piece of one.
  int32_t pieces = 0;

  // Frames whose prior did not count — not an anchored rotation — and that no accepted pair connects
  // to one that did.
  std::vector<FrameId> droppedFrames;
  // Frames placed by their prior alone, because no accepted pair touches them: they rest on no pixel.
  std::vector<FrameId> priorOnlyFrames;
  // The frames of every piece where some place was settled by the solver's scan order rather than
  // the evidence — pairs that cancel, or priors a half turn apart. The whole piece, because the
  // rest of it is averaged against what the coin decided (ADR 0073). A tie is judged with a margin,
  // so one the solver's own arithmetic splits slightly is still seen (ADR 0080); but one the solve
  // passes through and then settles away from leaves no trace, so this can be empty over a
  // placement a coin decided, whatever the edge errors read.
  std::vector<FrameId> ambiguousFrames;
  // False when the solve ran out of sweeps; the rotations are the best it reached.
  bool converged = false;
};

}  // namespace sphanorama
