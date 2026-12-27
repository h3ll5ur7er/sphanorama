#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V7 — how frames are aligned.
class IRegistrationEngine {
 public:
  virtual ~IRegistrationEngine() = default;

  // The features of one frame, stamped with this engine's `extractor` and the frame's shape. **Both
  // frames in the answer are the caller's to `Forget`**, and a `count` of zero has none (ADR 0051).
  // Reading a spilled frame leaves it in the heap.
  //
  //   Unsupported          a format with no brightness to read
  //   InvalidArgument      a shape the store's bytes do not have
  //   NotFound             a handle that names no frame
  //   FrameStoreExhausted  no room for the answer
  //   Internal             the compute library refused
  virtual Result<FeatureSet> ExtractFeatures(const FrameRef&) = 0;

  // The rotation that carries a direction in frame `a`'s camera to frame `b`'s:
  // `conjugate(q[b]) * q[a]`. The two poses are the sensor's word on where each frame looked. They
  // seed and bound the search, so an answer is never far from the turn between them: further about
  // the world's up, where a compass is wrong, than about any other axis (ADR 0110). An `Ok` is an
  // answer, and `PairwiseResult::accepted` says whether it is one to build on (ADR 0056).
  //
  // The sets stay the caller's, who may match one against several others. `lens` is the capture's
  // one lens, and each set is read through it turned to its own frame's shape (`LensForFrame`,
  // ADR 0082).
  //
  //   RegistrationFailed  the frames do not go together: too few matches, too few that agree on one
  //                       rotation, or a rotation too far from the poses. The detail says which
  //   InvalidArgument     an empty set, one another engine extracted (ADR 0058), descriptors of two
  //                       widths, a keypoint outside its frame, rows that do not fit their bytes, a
  //                       pose that is no rotation, or a lens that cannot be read for a set's
  //                       frame
  //   Internal            the compute library threw
  //
  // Otherwise the store's own status, where it would not pin a frame.
  virtual Result<PairwiseResult> EstimatePairwise(const FeatureSet& a, const FeatureSet& b,
                                                  const Quat& poseA, const Quat& poseB,
                                                  const Intrinsics& lens) = 0;

  // One consistent set of absolute rotations. The accepted pairs decide how the frames sit beside
  // each other, and the sensor priors which way the whole faces. Neighbours that no chain of pairs
  // joins, or that the pairs leave far from what the sensor says, are held by the turn between their
  // priors as well, which is degrees out (ADR 0110, `GlobalSolution::pieces`).
  //
  // A pair counts for how many its matches are and how far they spread, up to a limit. One that the
  // others contradict is left out, unless the sensor speaks for it, and one that nothing checks is
  // kept, however wrong (ADR 0095). The focal length is scaled to what the loops close best under,
  // and left as given where they do not say to within 3% (ADR 0066).
  //
  // The priors are the frame set. One of zero confidence is no prior, and its frame is placed
  // through its pairs or named in `droppedFrames`.
  //
  //   InvalidArgument     no priors, a frame that is invalid or named twice, a prior with a
  //                       `PoseSampleDefect`, a lens that cannot be read for a frame's shape
  //                       (ADR 0082), a pair of a frame with itself or with one that has no prior,
  //                       or an accepted pair whose rotation, counts or `inlierMatches` no engine
  //                       answers with
  //   FailedPrecondition  every prior has zero confidence, so nothing says which way the answer
  //                       faces
  //   Internal            the compute library threw
  virtual Result<GlobalSolution> Refine(std::span<const PairwiseResult> pairs,
                                        std::span<const FramePrior> priors,
                                        const Intrinsics& initial) = 0;
};

}  // namespace sphanorama
