#pragma once
#include <array>

#include "sphanorama/engines/registration_engine.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

// Which detector finds the features. Chosen where the engine is made, so no caller above it learns that
// detectors exist: `bridge/runtime.h` picks ORB and says why (ADR 0071), and the tests pick each in turn.
//
// `Count` is not a detector and `ExtractFeatures` refuses it. It is what the list below is checked
// against, because a test run over a list that a new detector is missing from passes without it.
enum class FeatureDetector { Orb, Akaze, Sift, Count };

inline constexpr std::array<FeatureDetector, 3> kAllFeatureDetectors{
    FeatureDetector::Orb, FeatureDetector::Akaze, FeatureDetector::Sift};
static_assert(kAllFeatureDetectors.size() == static_cast<size_t>(FeatureDetector::Count),
              "a detector was added to FeatureDetector and not to kAllFeatureDetectors, so the "
              "parameterised tests would silently go on covering the old ones");

// The most features any detector may return for one frame. It bounds what a frame costs, and it makes
// the detectors comparable: left alone, SIFT and AKAZE keep everything they find. With 500, too few of a
// furnished room's were found again in the next photo (ADR 0112). In the header because
// a test that checks this engine against a detector has to ask it for as many.
inline constexpr int kMaxFeaturesPerFrame = 1250;

/**
 * Whether bearings span a plane, given the two largest singular values of the covariance a rotation is
 * fitted from. Where they do not, they are all on one line, and the turn about it is anybody's guess.
 *
 * Here so that it can be tested at the size of a drawn pair and at the size of a refit, whose singular
 * values are sixty times as large.
 */
bool BearingsSpanAPlane(double largest, double second);

/**
 * How many pairs of matches the search draws, for a set in which `agreeing` of the matches are right.
 *
 * Here so that it can be tested: too small a budget refuses a pair the pixels could have registered,
 * and nothing downstream can tell that from a pair with no answer.
 */
int RansacSampleBudget(double agreeing);

// V7 — feature extraction, matching and global refinement over OpenCV.
//
// It reads pixels and allocates frames, so it holds `IFrameStoreAccess` — the one resource access an
// engine may touch.
//
// `Refine` solves for rotations through `utilities/rotation_averaging` (ADR 0065). It needs OpenCV for the
// focal length, since each trial refits the pairs by Kabsch, which here is `cv::SVD` (ADR 0066).
//
// `EstimatePairwise` reads both sets of keypoints as directions through the lens (ADR 0054), matches by Lowe's
// ratio test, both ways, those that the poses put near each other, and fits the rotation that most of the
// matches agree on, near things and far (ADR 0112).
class FeatureRegistrationEngine final : public IRegistrationEngine {
 public:
  FeatureRegistrationEngine(IFrameStoreAccess& frames, FeatureDetector detector)
      : frames_(frames), detector_(detector) {}

  Result<FeatureSet> ExtractFeatures(const FrameRef& frame) override;
  Result<PairwiseResult> EstimatePairwise(const FeatureSet& a, const FeatureSet& b,
                                          const Quat& poseA, const Quat& poseB,
                                          const Intrinsics& lens) override;
  Result<GlobalSolution> Refine(std::span<const PairwiseResult> pairs,
                                std::span<const FramePrior> priors,
                                const Intrinsics& initial) override;

 private:
  // Extraction and refinement as if exceptions did not exist. The public methods catch what OpenCV
  // throws (ADR 0052).
  Result<FeatureSet> Extract(const FrameRef& frame);
  Result<GlobalSolution> Solve(std::span<const PairwiseResult> pairs,
                               std::span<const FramePrior> priors, const Intrinsics& initial);

  IFrameStoreAccess& frames_;
  FeatureDetector detector_;
};

}  // namespace sphanorama
