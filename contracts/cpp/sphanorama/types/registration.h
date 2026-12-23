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
// `descriptors` and `keypoints` are `FrameRef`s rather than bare buffers, and ADR 0051 says why:
// the store allocates frames and nothing else, so a `BufferId` here named a resource nothing could
// produce. They are `Gray8` allocations of `count` rows — which is honest about the layout, tightly
// packed with `stride == width`, and a lie about the content, since a descriptor is not a pixel.
// That is a cost the ADR records rather than hides; the alternative was a `PixelFormat::Opaque`.
//
// **Both of these frames belong to the caller, who must `Forget` each.** They are new; the frame
// they were extracted from stays the caller's and its pixels are unchanged — but *not* untouched,
// which an earlier draft of this comment claimed. Extraction pins it, and a pin/release cycle
// leaves a frame resident in the heap whatever tier it was in before: a spilled frame is faulted
// back in, and `Release` assigns the resident tier rather than restoring the one it found. `IFramePreviewEngine::Reduce`
// has the same mechanics and is careful to promise only that the frame is released; this promises
// the same and no more. A caller extracting over a sphere's worth of cold frames should expect the
// heap to fill, and cool them again itself.
//
// `ICameraAccess::PeekPreviewFrame` is the precedent for the ownership rule rather than this being
// the first of its kind — it hands back a frame the caller never asked the store for by name, says
// so in nearly these words, and has a contract-suite assertion behind it. It was the only one that
// said it until `ICompositionEngine::RenderPreview` (ADR 0068). Several other calls hand a frame
// back without saying who owns it —
// `IFrameStoreAccess::Allocate` itself, `IImageCodecAccess::Decode`,
// `ICompositionEngine::BlendTile` and `ICaptureSessionManager::Candidates`;
// `ICompositionEngine::RenderPreview` was among them until ADR 0068 gave it an implementation and a
// sentence, and `IPanoramaBuildManager::Panorama` until ADR 0070 did — the other way: the core
// keeps that one. No total is given, because four attempts at
// one were each short by one and the argument never depended on it.
//
// They are not all the same shape, which is the part worth carrying: a `Panorama`'s tiles and a
// cell's candidates are frames the *core* is still holding, so a caller reading this rule onto them
// would forget a frame still in use. The store answers a *second* `Forget` with `NotFound`, so what
// is undetectable is the first one — the frames are gone and the holder finds out later.
// A `count` of zero means no frames were allocated and there is nothing to forget.
struct FeatureSet {
  FrameId frame;
  // The shape of that frame, which the keypoints are pixels of. It says how the phone was held: a
  // frame the other way round from the lens is read through the lens turned a quarter
  // (`LensForFrame`, ADR 0082), so `EstimatePairwise` reads each set through its own.
  int32_t width = 0, height = 0;
  // Rows are **best-first**: descending by the detector's own response, ties in the order it found
  // them.
  //
  // The engine sorts rather than trusting the detector, because the detectors do not agree on this
  // and two of them do not do it at all. It is also what makes the cap honest: keeping the first
  // `count` of an unsorted list would discard better features than it kept, which for ORB — whose
  // pyramid levels are capped separately and concatenated — is not hypothetical. Asked for 500 on a
  // frame ruled into eight-pixel squares at 768 square, ORB returns 1,145 and SIFT 740.
  //
  // **"Best" is the detector's own word, and it is not a promise about scale.** ORB's response is a
  // Harris score computed at each pyramid level and never normalised across them, so ordering by it
  // orders largely by octave: on this repository's texture at 768 square, where the full set spans
  // eight octaves, the top 50 rows are 48 octave-0 features and the top 100 are 85. An earlier
  // version of this comment told a matcher it "can take the first `k` rows and stop", which is true
  // about strength and misleading about everything else — those `k` are the strongest responses and
  // they are nearly all at one scale. A caller wanting features spread across scales has to arrange
  // that itself; this order will not give it.
  int32_t count = 0;
  FrameRef descriptors;      // count rows x the detector's descriptor width
  // Eight bytes a row: two little-endian `float32`s, x then y, in pixels of the frame named above.
  // Written down here because it was a constant in the engine's anonymous namespace and nowhere a
  // caller could read it, which made a row of this frame undecodable from the contract alone.
  //
  // The response the rows are ordered *by* is not carried. That is deliberate — its scale is
  // detector-specific and not comparable between frames, so a caller thresholding on it would be
  // reading a number that means something different for every detector — but the cost is real and
  // belongs here rather than in a commit message: the best-first promise above is one a caller has
  // to take on trust, because nothing in this struct lets them check it.
  FrameRef keypoints;
  // Which extractor produced these descriptors, opaque to everyone but the implementation that
  // stamped it. An engine refuses any set whose stamp is not its own, so a caller may pair only sets
  // that came back from the same engine — which is the obligation, not a guarantee the engine can
  // make: an implementation is free to give two of its instances the same identity, and the one in
  // this tree does (ADR 0058 records what that costs). Comparing the two sets to *each other* is the
  // blind rule this replaced, and it
  // passes two sets that agree because one foreign extractor wrote both. The bytes carry no record
  // of the metric they want, so an engine handed a foreign set matches them under its own and
  // answers confidently. Zero means nobody stamped it, which is also a refusal.
  //
  // Not a detector enum, because a caller never chooses the detector and an implementation with no
  // notion of ORB should still satisfy this interface. The values are an implementation's private
  // business; the only operation the contract defines on them is equality.
  int32_t extractor = 0;
};

// One correspondence a pairwise rotation agrees with: where it sits in frame `a` and where in
// frame `b`, in pixels. Pixels rather than directions, because a direction is a pixel already taken
// through a lens, and the matches exist to let a lens be fitted after the fact (ADR 0066). Floats,
// because the detectors' keypoints are floats and the matches are what bounds a pair's memory.
//
// **Not a pixel until something writes one**, as `PairwiseResult::relativeRotation` is not a
// rotation: zero would be the image's corner matched to itself — finite, counted, and in a
// reviewer's probe enough to pull a fit 3% out. `Refine` refuses a match that is not finite.
struct PixelMatch {
  float ax = std::numeric_limits<float>::quiet_NaN();
  float ay = std::numeric_limits<float>::quiet_NaN();
  float bx = std::numeric_limits<float>::quiet_NaN();
  float by = std::numeric_limits<float>::quiet_NaN();
};

struct PairwiseResult {
  FrameId a, b;
  // **Not a rotation until something writes one**, unlike `Quat`'s own default, which is the
  // identity: a pair whose counts were filled in and whose rotation was not would otherwise claim
  // its two frames share an orientation, and `Refine` would believe it at full weight. The solver's
  // own edge type defaults the same way for the same reason.
  Quat relativeRotation{0, 0, 0, 0};
  int32_t inliers = 0;
  // How many correspondences the inliers are counted *out of*, which is the denominator `accepted`
  // is decided by. **Zero only on a result no engine filled in**, which a caller never sees: every
  // `Ok` return from `EstimatePairwise` sets it, and a refusal carries no result at all. That is an
  // invariant rather than a type guarantee, so it is asserted where it could break — the acceptance
  // test requires it positive on every answer — rather than left to the reader to infer from a
  // default that would make `inliers / correspondences` undefined.
  //
  // **Without it `accepted` is a verdict a caller cannot re-derive or refine.** The field below is
  // one bit, and a global solve told to weigh a weak edge holds `inliers` alone: eleven agreeing
  // out of forty and eleven out of a hundred and twenty-eight are the same number here and are not
  // the same evidence. Carrying the denominator is what turns "the engine decided" into "the
  // engine measured and a caller may decide differently" — which is the shape every other refusal
  // in this core takes, and which ADR 0056's Rejected section claims for this one.
  int32_t correspondences = 0;
  // Over the inliers, so it is bounded by the estimator's own inlier radius by construction. It
  // says how *tightly* the rotation fits the correspondences that back it and nothing at all about
  // how many those are — taking it over every correspondence instead was tried and is worse, since
  // a matcher leaves a majority of junk by design and the number became a property of the junk.
  double medianResidualPx = 0;
  // **Whether a global solve should use this edge, which is not the same question as whether an
  // answer exists.** A refusal means no rotation gathered enough agreement to be worth returning;
  // `accepted` false with an answer present means one did, and a minority of the correspondences
  // back it. Those are different facts and the field earns its place only because they come apart
  // in practice. On a checkerboard ring three of eleven ORB pairs fail the gate, and **they do not
  // fail it the same way**: two return a rotation that fits its own support to under a pixel — 20
  // correspondences of 141, and 13 of 154 — while the third gathers no consensus at all and is
  // refused. An earlier version of this comment called all three "a rotation that fits its support",
  // which collapses the very distinction this field exists to draw, in the paragraph drawing it.
  //
  // So a caller may read `relativeRotation` on an unaccepted result — it is the best the pixels
  // offered — but should not chain it: `Refine` leaves it out (ADR 0065), and a caller wanting it
  // counted should ask for another frame. An earlier implementation set this from the same condition that decided the
  // refusal, which made it a constant `true` on every returned result and told a caller nothing.
  bool accepted = false;
  // The correspondences the returned rotation agrees with, which `inliers` counts — so on an engine's
  // answer the two are the same number, and `Refine` refuses an accepted pair where they are not.
  // Carried because the focal length is invisible to a pair and visible to a loop of them: `Refine`
  // refits every accepted pair between frames the solve places from these, under each lens it tries
  // (ADR 0066). At most one per feature of frame `a`, so bounded by the detector's cap. Empty on a
  // pair built without them, whose rotation cannot be refitted, and then — if the solve places both
  // its frames — `Refine` passes the lens through.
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
// **Every figure is in degrees because the solve is over rotations**, including when the lens was
// fitted: the fit is scored by how well the pairs agree as rotations (ADR 0066).
struct GlobalSolution {
  // The frames the solve placed, in the order their priors were given. A frame it could not place is
  // left out of both of these and named in `droppedFrames`, so neither ever holds a value that was
  // not solved for.
  std::vector<FrameId> frames;
  std::vector<Quat> rotations;      // parallel to frames

  // The lens the rotations are expressed under, which a compositor needs beside them: `Refine`'s
  // `initial` with the focal length fitted where `lensFitted` says so, and every field as given
  // where it does not (ADR 0066).
  Intrinsics intrinsics;

  // How far the answer leaves the pairs it used, and over how many. Read them together: no
  // disagreement over eleven pairs and none over zero are the same two figures and not the same fact.
  // Where `lensFitted`, "the pairs" are each pair refitted from its matches under the fitted lens,
  // not the `relativeRotation` it was handed: those were measured under the lens the fit replaced.
  double medianEdgeErrorDeg = 0;
  double maxEdgeErrorDeg = 0;
  int32_t edgesUsed = 0;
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
  // Whether this call fitted the focal length, rather than `intrinsics.estimated`, which says
  // whether a lens was ever estimated and is passed through with the rest of an unfitted one — a
  // lens a device kept from an earlier capture is an estimate this call did not make. False where
  // the fit is not an answer (ADR 0066): the placed frames' accepted pairs close no loop; one of
  // them keeps fewer than three matches with a direction at the shortest focal length searched; any
  // trial of the search, the misread one below included, could not be scored on those matches; the cost does not rise on both sides
  // of its least, as at an end of the range or with no least at all; the lens gives the frame's
  // corner no direction; or the least is not precise — `focalSpread` and `focalModelError`, combined
  // as independent errors, over two tenths of a percent, or not less than the lens handed in's own
  // `focalUncertainty` (ADR 0067) — however far it lies from the lens handed in.
  bool lensFitted = false;
  // Where the least puts the focal length, as a multiple of `intrinsics`' own, wherever it is
  // precise — every condition above but the last, whether or not it was taken — and zero, which is
  // never a scale, where it is not. So one where `lensFitted`. A lens a device keeps is amended with
  // every precise least, including one this call did not take because the kept lens handed in was
  // surer: a capture of a shape the kept lens was made from shares its model error, so it is surer
  // only where its noise is below the kept lens's, and it measured the lens either way (ADR 0067).
  double focalScale = 0.0;
  // How far the focal length's least could be from where it is, as a standard deviation in its
  // natural log — about the fraction it could be out — from the scatter the pairs' own residuals put
  // on it (ADR 0066). The pairs' noise alone, which more matches or another capture of the same lens
  // average down; what a lens model a little wrong does is `focalModelError`, which they do not.
  // Reported wherever the search reached a least — the cost rising on both sides of it — taken or
  // not, so a caller can weigh a fitted lens against others and see how near a refused one came;
  // infinite where it did not: no loop, too few matches, a trial not scored, or a least at an end of
  // the range. Loops that cannot see the focal length leave a cost flat but for rounding, which may
  // still rise either side of some scale: they report infinity or a spread of tens of percent and
  // more, never one a fit could be taken on.
  double focalSpread = std::numeric_limits<double>::infinity();
  // How far the least moves, in the same units, under a lens whose furthest corner is misread by a
  // thousandth of the focal length — on a 65-degree lens half a pixel at 640 x 480, a pixel at 1280 —
  // as a k1 the
  // lens does not carry. A fraction of the focal length, not pixels, so it does not change with the
  // size of the frame. Not noise: a lens's distortion is the same in every capture, so more captures
  // do not shrink it, and more matches move it only by where they sit — the misreading grows toward
  // the corner — which is why it is reported apart from `focalSpread`. On a 65-degree lens, 0.02 to
  // 0.05% where loops see the focal length well, as a ring or a grid does, and more where the matches
  // crowd one edge of the frame: 0.09% for a ring whose every other pair keeps only its top row. 0.27
  // to 0.33% on a lone small loop or a chain of them, which read distortion through the same curve of
  // the tangent they read the focal length through. Less on a wider lens, whose corner is further
  // out — 0.025% and 0.058% at 104 degrees — and more on a narrower one. A scale, not a bound: other radial errors of the same size move a
  // least from a quarter to three times as far, and tangential distortion or a rolling shutter by
  // more. Infinite where `focalSpread` is, and where the lens gives the frame's corner no direction.
  double focalModelError = std::numeric_limits<double>::infinity();
};

}  // namespace sphanorama
