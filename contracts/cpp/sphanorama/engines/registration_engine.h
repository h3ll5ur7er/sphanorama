#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V7 — how frames are aligned.
class IRegistrationEngine {
 public:
  virtual ~IRegistrationEngine() = default;

  // Features found in one frame. **The two frames in the answer belong to the caller**, who must
  // `Forget` each (`FeatureSet`, ADR 0051). A `count` of zero means nothing was allocated and there is
  // nothing to forget.
  //
  // The set carries this implementation's `extractor` stamp and the frame's width and height, without
  // which `EstimatePairwise` refuses it.
  //
  // The frame handed in is left alone, except that reading it pins it, and a spilled frame is then left
  // in the heap: a caller working through cold frames should expect that.
  //
  // An implementation may refuse with `Unsupported` (a format with no luma plane to read),
  // `InvalidArgument` (geometry the store is not holding), `NotFound` (a handle naming no frame),
  // `FrameStoreExhausted` (no room for the answer), or `Internal` (its own machinery refused; the
  // OpenCV-backed one reports OpenCV's assertions this way).
  virtual Result<FeatureSet> ExtractFeatures(const FrameRef&) = 0;

  // The rotation that carries a direction in frame `a`'s camera to frame `b`'s, which is
  // `conjugate(q[b]) * q[a]`. The sensor's word on it enters as a prior that seeds and bounds the
  // search, never as truth. An answer is never far from it (ADR 0095).
  //
  // **The two `FeatureSet`s belong to the caller, and this call does not consume them.** It may pin and
  // release their frames and must not `Forget` any of the four, on a refusal either: the caller may
  // estimate the same pair twice, or one set against several others.
  //
  // The lens is a parameter because the answer cannot be computed without it: matched pixels determine
  // `K R inverse(K)` and nothing of the `R` alone (ADR 0054).
  //
  // **One lens for a capture, read as each frame was held.** A phone turned a quarter hands its
  // frames back the other way round, and the glass is the same, so each set is read through the
  // lens turned to its frame's shape (`FeatureSet::width`, `LensForFrame`, ADR 0082). `Refine`
  // reads each frame's matches the same way, by the shape its prior names.
  //
  // How it refuses:
  //
  // - `RegistrationFailed`: the two frames do not go together. Too few correspondences survived
  //   matching, too few of them agreed on one rotation, or those that did turn the pair too far from the
  //   prior. The detail says which, for a human.
  // - `InvalidArgument`: the inputs could not be read as a pair. An empty feature set, a set this
  //   engine's extractor did not produce (ADR 0058), a prior that is not a usable rotation, a lens that
  //   cannot project or that cannot be read for either set's frame, turned or not (ADR 0082), a keypoint
  //   outside the frame its set names, a frame whose declared rows are narrower than what they carry or
  //   do not fit the bytes it holds, or two sets whose descriptor rows are different widths.
  // - `Pin`'s own status, whole, when a frame could not be pinned, so its `component` is the store.
  // - `Internal` when the compute library throws.
  //
  // An `Ok` result is not the same as an accepted one: see `PairwiseResult::accepted` (ADR 0056).
  virtual Result<PairwiseResult> EstimatePairwise(const FeatureSet& a, const FeatureSet& b,
                                                  const Quat& prior, const Intrinsics& lens) = 0;

  // One consistent set of absolute rotations from the pairwise ones and the sensor priors.
  //
  // The pairs are relative and independently estimated; the priors are absolute and out by degrees.
  // Where the accepted pairs join the frames, the pairs decide how they sit relative to each other
  // and the priors decide which way they face, which is the one thing the pairs cannot say. The
  // priors also pull on that shape, each on its own frame, far more weakly than the pairs hold it — so
  // they barely correct it: an accepted pair ten degrees wrong on an open chain stays ten degrees wrong,
  // and the error figures read clean over it, since nothing else the pairs say contradicts it. Only
  // another pair does, such as a ring's closing one. A pair counts for how well its matches fix its
  // rotation, which is how many they are and how far they spread over the frame, up to a limit that
  // no pair goes past (ADR 0095). That decides between pairs that disagree. Pairs that alone join two
  // parts are believed, however little they count for. Where the pairs do not join the frames, nothing
  // but the priors relates one piece to the other, and the seam between them is placed to the priors' degrees
  // — `GlobalSolution::pieces` says how many pieces there were. That is why a ring's closing pair is
  // worth having: a chain throws it away, and it is the measurement of how far the chain drifted.
  //
  // **An accepted pair the others contradict is left out** and counted in
  // `GlobalSolution::pairsLeftOut` (ADR 0095). Where a focal length is fitted, that is judged under it,
  // since under a lens a few percent out right pairs contradict each other too. A pair no other checks is
  // kept, however far out: it may be all that joins two pieces, or be in a loop that does not close
  // without saying where.
  //
  // **Each prior names its frame**, and the priors are the frame set: a pair naming a frame with no
  // prior is refused rather than guessed at. Only accepted pairs are used — `accepted` is exactly
  // the question "should a global solve use this edge" (ADR 0056) — so what an unaccepted pair
  // carries, its rotation and its counts, can neither move the answer nor refuse it. The frames it
  // names are checked all the same: a stranger is a caller and a capture disagreeing about which
  // frames exist. A prior counts only if its `confidence` is above zero, since zero is a direction
  // relative to wherever the sensor started (ADR 0041), and averaged in with anchored priors would
  // turn the whole answer toward that accident. Zero is the only way to say there is no prior.
  //
  // **The focal length is scaled to what the pairs close best under**, and nothing else of the lens is
  // changed (ADR 0066). A pair cannot see its focal length, since its pixels fit as well under one a few
  // percent out, but a loop of them closes only near one. Where the accepted pairs close no loop, carry
  // too few matches, or do not say it to two tenths of a percent, `initial` comes back as given and the
  // rotations are read as measured under it. `GlobalSolution::focalScale` says what the scale stands
  // for: the lens guessed wrong, and the length of the arm that held it.
  //
  // Refusals: `InvalidArgument` for no priors, an invalid or repeated frame among them, a prior whose
  // confidence is outside [0, 1] or whose orientation is not a rotation while its confidence claims
  // one, a frame whose shape the lens cannot be read for, turned or not (ADR 0082), a lens
  // `IsUsableLens` would not accept, a pair naming a frame with no prior or the same frame twice, or an
  // accepted pair no engine answers with: a rotation that is not one, no inliers, fewer correspondences
  // than inliers, or `inlierMatches` that are neither empty nor as many as its `inliers`, or are not
  // all finite pixels inside the frames their priors name. It is that whatever the priors say.
  // `FailedPrecondition` when every prior's confidence is zero, because then nothing says which way the
  // reconstruction faces. `Internal` for anything the implementation's own machinery throws. A frame
  // with no prior is not a refusal: it is placed through its pairs, or named in `droppedFrames`.
  virtual Result<GlobalSolution> Refine(std::span<const PairwiseResult> pairs,
                                        std::span<const FramePrior> priors,
                                        const Intrinsics& initial) = 0;
};

}  // namespace sphanorama
