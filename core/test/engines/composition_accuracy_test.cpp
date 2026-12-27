// Frames rendered from a photograph, composed with the rotations they were rendered at, and
// compared with the photograph sampled where each pixel of the preview looks (ADR 0068).
//
// The reference comes from the generator and nothing in C++: one drawn through the code under test
// would share its mistakes (ADR 0050). Frames are rendered here and skipped without `uv` (ADR
// 0055).
//
// A turn common to every frame moves the whole preview against the reference, so a registered
// solution is aligned with the truth before it is composed.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <vector>

#include "engines/composition_engine/nearest_centre_composition_engine.h"
#include "engines/registration_engine/feature_registration_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/rendered_dataset.h"
#include "support/rotation_scoring.h"
#include "support/synthetic_dataset.h"
#include "support/whole_preview.h"
#include "support/wrong_priors.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

using test::Rendered;
using test::World;

constexpr int kFrames = 12;
// The photograph's own width.
constexpr int32_t kPreviewWidth = 1024;
// A pixel of the preview is the mean of what it covers, so its reference is too: the photograph
// sampled this many times as finely each way and averaged.
constexpr int32_t kFiner = 4;

// Mean absolute error over every covered colour component, in bytes. 0.515 with the true rotations, a
// fifth of a byte of it from evening out frames that were even, and 1.88 with alternate frames turned a
// tenth of a degree either way, a fifth of what registration may be out by. A preview that takes one
// sample for a pixel reads 1.79 (ADR 0101).
constexpr double kMeanErrorBound = 1.2;
// The tail, where the photograph's edges are. 2.3 with the true rotations.
constexpr double kP99ErrorBound = 2.5;
// 8.1 for ORB, whose worst frame is a sixth of a degree out.
constexpr double kRegisteredP99ErrorBound = 10.0;

struct Comparison {
  double covered = 0.0;
  double equatorCovered = 0.0;
  bool poleCovered = false;
  double meanError = 0.0;
  double p99Error = 0.0;
};

class CompositionAccuracy : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    rendered_ =
        std::make_unique<Rendered>(kFrames, 640, 480, World::Photograph, kPreviewWidth * kFiner);
  }
  static void TearDownTestSuite() { rendered_.reset(); }

  void SetUp() override {
    if (!test::CanMeasure(*rendered_)) return;
    Result<SyntheticDataset> dataset = LoadSyntheticDataset(store_, rendered_->path());
    ASSERT_TRUE(dataset.ok()) << dataset.status.detail;
    for (const SyntheticFrame& frame : dataset.value.frames) owned_.push_back(frame.frame);
    ASSERT_EQ(dataset.value.frames.size(), static_cast<size_t>(kFrames));
    ReadReference();
    truth_.intrinsics = dataset.value.lens;
    for (const SyntheticFrame& frame : dataset.value.frames) {
      frames_.push_back(frame.frame);
      truth_.frames.push_back(frame.frame.id);
      truth_.rotations.push_back(frame.trueRotation);
    }
  }

  void ReadReference() {
    constexpr int32_t kHeight = kPreviewWidth / 2;
    Result<FrameRef> fine =
        LoadSyntheticReference(store_, rendered_->path(), kPreviewWidth * kFiner, kHeight * kFiner);
    ASSERT_TRUE(fine.ok()) << fine.status.detail;
    owned_.push_back(fine.value);
    Result<std::span<uint8_t>> bytes = store_.Pin(fine.value);
    ASSERT_TRUE(bytes.ok()) << bytes.status.detail;
    reference_.clear();
    for (int32_t y = 0; y < kHeight; ++y) {
      for (int32_t x = 0; x < kPreviewWidth; ++x) {
        for (int c = 0; c < 3; ++c) {
          int sum = 0;
          for (int32_t j = 0; j < kFiner; ++j) {
            for (int32_t k = 0; k < kFiner; ++k) {
              sum += bytes.value[static_cast<size_t>(y * kFiner + j) * fine.value.stride +
                                 static_cast<size_t>(x * kFiner + k) * 4 + c];
            }
          }
          reference_.push_back(static_cast<double>(sum) / (kFiner * kFiner));
        }
      }
    }
    EXPECT_TRUE(store_.Release(fine.value).ok());
  }

  // Also after a failed assertion. An empty store shows that no preview was left behind.
  void TearDown() override {
    for (const FrameRef& frame : owned_) {
      // A pin left behind and a handle the store never gave both refuse, and only the detail tells
      // them apart.
      const Status forgotten = store_.Forget(frame);
      EXPECT_TRUE(forgotten.ok()) << "frame " << frame.id.value << ": " << forgotten.detail;
    }
    Result<FrameStoreBudget> budget = store_.Budget();
    ASSERT_TRUE(budget.ok());
    EXPECT_EQ(budget.value.heapUsedBytes, 0);
  }

  Comparison Compose(const GlobalSolution& solution) {
    Comparison result;
    Result<FrameRef> preview = WholePreview(engine_, store_, solution, frames_, kPreviewWidth);
    EXPECT_TRUE(preview.ok()) << preview.status.detail;
    if (!preview.ok()) return result;
    owned_.push_back(preview.value);
    const FrameRef& drawn = preview.value;
    EXPECT_EQ(drawn.width, kPreviewWidth);
    EXPECT_EQ(drawn.height, kPreviewWidth / 2);
    if (drawn.width != kPreviewWidth || drawn.height != kPreviewWidth / 2) return result;
    Result<std::span<uint8_t>> a = store_.Pin(drawn);
    EXPECT_TRUE(a.ok());
    if (a.ok()) {
      std::vector<double> errors;
      int64_t covered = 0;
      int64_t equator = 0;
      for (int32_t y = 0; y < drawn.height; ++y) {
        for (int32_t x = 0; x < drawn.width; ++x) {
          const uint8_t* p = a.value.data() + static_cast<size_t>(y) * drawn.stride + x * 4;
          const double* r = reference_.data() + (static_cast<size_t>(y) * kPreviewWidth + x) * 3;
          if (p[3] != 255) continue;
          ++covered;
          if (y == drawn.height / 2) ++equator;
          if (y == 0 || y == drawn.height - 1) result.poleCovered = true;
          for (int c = 0; c < 3; ++c) errors.push_back(std::abs(p[c] - r[c]));
        }
      }
      result.covered = static_cast<double>(covered) / (drawn.width * drawn.height);
      result.equatorCovered = static_cast<double>(equator) / drawn.width;
      if (!errors.empty()) {
        double sum = 0.0;
        for (const double error : errors) sum += error;
        result.meanError = sum / static_cast<double>(errors.size());
        std::sort(errors.begin(), errors.end());
        result.p99Error = errors[errors.size() * 99 / 100];
      }
    }
    if (a.ok()) {
      EXPECT_TRUE(store_.Release(drawn).ok());
    }
    return result;
  }

  static std::unique_ptr<Rendered> rendered_;
  MemoryFrameStoreAccess store_{1 << 28};
  NearestCentreCompositionEngine engine_{store_};
  std::vector<FrameRef> owned_;
  std::vector<FrameRef> frames_;
  std::vector<double> reference_;  // three to a pixel, row by row
  GlobalSolution truth_;
};

std::unique_ptr<Rendered> CompositionAccuracy::rendered_;

TEST_F(CompositionAccuracy, TheTruthComposesToThePhotograph) {
  const Comparison drawn = Compose(truth_);
  std::printf("[composition] frames=%d width=%d covered=%.4f mean=%.3f p99=%.1f\n", kFrames,
              kPreviewWidth, drawn.covered, drawn.meanError, drawn.p99Error);

  // A ring at the horizon sees all of it and neither pole: 50 of 180 degrees of latitude, less
  // where a frame's corners reach less far than its middle.
  EXPECT_EQ(drawn.equatorCovered, 1.0);
  EXPECT_FALSE(drawn.poleCovered);
  EXPECT_NEAR(drawn.covered, 50.0 / 180.0, 0.01);

  EXPECT_LE(drawn.meanError, kMeanErrorBound);
  EXPECT_LE(drawn.p99Error, kP99ErrorBound);
}

// The bound is worth something only if an error registration is allowed fails it.
TEST_F(CompositionAccuracy, ATenthOfADegreeIsVisible) {
  GlobalSolution misregistered = truth_;
  for (size_t i = 0; i < misregistered.rotations.size(); ++i) {
    const double radians = (i % 2 == 0 ? 0.1 : -0.1) * std::numbers::pi / 180.0;
    misregistered.rotations[i] = Normalize(
        Multiply(FromAxisAngle(Vec3{0.0, 1.0, 0.0}, radians), misregistered.rotations[i]));
  }
  const Comparison drawn = Compose(misregistered);
  std::printf("[composition] a tenth of a degree out: mean=%.3f\n", drawn.meanError);
  EXPECT_EQ(drawn.equatorCovered, 1.0) << "the premise: the same sphere is drawn";
  EXPECT_GT(drawn.meanError, kMeanErrorBound);
}

class RegisteredComposition : public CompositionAccuracy,
                              public ::testing::WithParamInterface<FeatureDetector> {};

// The ring registered from its own pixels, with pairs and priors three degrees out and a lens 5%
// long, since no browser reports a field of view.
//
// The solve faces where the priors agree, 0.26 degrees from the truth. The turn that best carries
// it onto the truth is taken off every frame, which leaves what registration got wrong relative to
// itself.
TEST_P(RegisteredComposition, ARegisteredRingComposesToThePhotographOnceItsGaugeIsRemoved) {
  Intrinsics guess = truth_.intrinsics;
  guess.fx *= 1.05;
  guess.fy *= 1.05;

  FeatureRegistrationEngine registration{store_, GetParam()};
  std::vector<FeatureSet> sets;
  for (const FrameRef& frame : frames_) {
    const Result<FeatureSet> features = registration.ExtractFeatures(frame);
    ASSERT_TRUE(features.ok()) << features.status.detail;
    // A set with no features allocated nothing, and the store would refuse to forget its default
    // handles.
    if (features.value.count > 0) {
      owned_.push_back(features.value.keypoints);
      owned_.push_back(features.value.descriptors);
    }
    sets.push_back(features.value);
  }
  std::vector<PairwiseResult> pairs;
  for (size_t a = 0; a < sets.size(); ++a) {
    const size_t b = (a + 1) % sets.size();
    const Result<PairwiseResult> pair = registration.EstimatePairwise(
        sets[a], sets[b], test::PairPriorThreeDegreesOut(truth_.rotations[a], truth_.rotations[b]),
        Quat{}, guess);
    ASSERT_TRUE(pair.ok()) << "pair " << a << "-" << b << ": " << pair.status.detail;
    pairs.push_back(pair.value);
  }
  const Result<GlobalSolution> solved = registration.Refine(
      pairs, test::FramePriorsThreeDegreesOut(frames_, truth_.rotations), guess);
  ASSERT_TRUE(solved.ok()) << solved.status.detail;
  ASSERT_EQ(solved.value.frames, truth_.frames);
  EXPECT_EQ(solved.value.edgesUsed, kFrames) << "not every pair was accepted";
  EXPECT_NE(solved.value.focalScale, 1.0);

  const test::GaugeAlignment gauge =
      test::BestGaugeAlignment(solved.value.rotations, truth_.rotations);
  ASSERT_TRUE(gauge.valid && gauge.isUnique);
  // Without a gauge to leave on, the check below that leaving it on fails the bound would fail too,
  // and not because of the compositor.
  const double gaugeDeg = AngleBetween(gauge.rotation, Quat{}) * 180.0 / std::numbers::pi;
  ASSERT_GT(gaugeDeg, 0.15) << "the priors agree on the truth, so there is no gauge to take off";
  GlobalSolution aligned = solved.value;
  for (Quat& rotation : aligned.rotations) rotation = Normalize(Multiply(gauge.rotation, rotation));

  const Comparison drawn = Compose(aligned);
  // What the preview needs from the solve: its gauge taken off, and the lens it fitted rather than
  // the one it was handed.
  const Comparison facingThePriors = Compose(solved.value);
  GlobalSolution underTheGuess = aligned;
  underTheGuess.intrinsics = guess;
  const Comparison guessed = Compose(underTheGuess);

  const test::RotationScore score = test::ScoreRotations(solved.value.rotations, truth_.rotations);
  std::printf(
      "[registered] detector=%d fx=%+.4f%% gauge=%.4f deg median=%.4f max=%.4f mean=%.3f "
      "p99=%.1f unaligned=%.3f guessed=%.3f\n",
      static_cast<int>(GetParam()),
      100.0 * (solved.value.intrinsics.fx / truth_.intrinsics.fx - 1.0), gaugeDeg, score.medianDeg,
      score.maxDeg, drawn.meanError, drawn.p99Error, facingThePriors.meanError, guessed.meanError);

  // Measured for ORB, AKAZE and SIFT: mean 0.948, 0.785 and 0.565, p99 8.1, 5.1 and 2.8. With the
  // gauge left on 3.7 to 4.0, and under the guessed lens 12.2. `registration_accuracy_test.cpp`
  // bounds the rotations for each detector.
  EXPECT_EQ(drawn.equatorCovered, 1.0);
  EXPECT_LE(drawn.meanError, kMeanErrorBound);
  EXPECT_LE(drawn.p99Error, kRegisteredP99ErrorBound);
  EXPECT_GT(facingThePriors.meanError, kMeanErrorBound);
  EXPECT_GT(guessed.meanError, kMeanErrorBound);
}

INSTANTIATE_TEST_SUITE_P(EveryDetector, RegisteredComposition,
                         ::testing::ValuesIn(kAllFeatureDetectors));

}  // namespace
}  // namespace sphanorama
