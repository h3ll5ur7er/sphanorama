// Feature extraction and what `EstimatePairwise` does with its inputs. How many features a detector
// finds depends on its tuning, so these assert invariants: a floor, a refusal, an order, that
// nothing is found where there is nothing.
#include <gtest/gtest.h>

#include <opencv2/core.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <utility>
#include <vector>

#include "engines/registration_engine/feature_registration_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/fake_spill_sink.h"
#include "utilities/pixel_format.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr int32_t kWidth = 128;
constexpr int32_t kHeight = 128;
constexpr int32_t kTile = 16;
// The second frame of a pair, held level: what the sensor says of the first is then its word on the turn
// between them.
constexpr Quat kLevel{1, 0, 0, 0};

// A checkerboard with a quadratic ramp on top: corners for a corner detector, gradients for a blob
// detector, and no two tiles alike. Quadratic, because a ramp in `x + y` is constant along an
// anti-diagonal and makes tiles that face each other across one equal.
uint8_t TexturedLuma(int32_t x, int32_t y) {
  const int32_t tile = ((x / kTile) + (y / kTile)) % 2 == 0 ? 40 : 210;
  return static_cast<uint8_t>((tile + (x * x + y * y * 3) / 16) % 256);
}

// A frame store that hands back another shape than it was asked for, as the contract permits and
// ours never does. The engine checks that after pinning both of its frames, so this also reaches
// the one rollback that has to release before it forgets.
class PaddingFrameStore : public IFrameStoreAccess {
 public:
  enum class Lie {
    PadRows,    // more bytes a row than asked for, so `stride != width`
    ShortRows,  // a row fewer than asked for, and nothing said of it
  };

  explicit PaddingFrameStore(int64_t ceiling, Lie lie = Lie::PadRows)
      : inner_(ceiling), lie_(lie) {}

  Result<FrameRef> Allocate(int32_t width, int32_t height, PixelFormat format) override {
    // Only to the engine's own allocations, which are `Gray8`: a frame painted by a test would be
    // refused as input, before what these are here for. Each lie fails one half of the engine's
    // check: padded rows are always large enough in all, and a missing row keeps the stride.
    const bool engineOwn = format == PixelFormat::Gray8;
    const int32_t realWidth = (engineOwn && lie_ == Lie::PadRows) ? width + kPad : width;
    const int32_t realHeight =
        (engineOwn && lie_ == Lie::ShortRows) ? std::max(1, height - 1) : height;
    Result<FrameRef> allocated = inner_.Allocate(realWidth, realHeight, format);
    if (!allocated.ok()) return allocated;
    padded_.push_back(allocated.value);
    FrameRef reported = allocated.value;
    reported.width = width;
    reported.height = height;
    if (engineOwn && lie_ == Lie::ShortRows) {
      reported.stride = width * std::max(BytesPerPixel(format), 1);
    }
    return Ok(reported);
  }

  Result<std::span<uint8_t>> Pin(const FrameRef& frame) override { return inner_.Pin(Real(frame)); }
  Status Release(const FrameRef& frame) override { return inner_.Release(Real(frame)); }
  Status Forget(const FrameRef& frame) override { return inner_.Forget(Real(frame)); }
  Result<FrameStoreBudget> Budget() { return inner_.Budget(); }
  Result<Residency> ResidencyOf(const FrameRef& f) override { return inner_.ResidencyOf(Real(f)); }
  Result<bool> Has(const FrameRef& f) override { return inner_.Has(Real(f)); }
  Status Demote(const FrameRef& f, Residency t) override { return inner_.Demote(Real(f), t); }
  Status Adopt(const FrameRef& f) override { return inner_.Adopt(Real(f)); }
  Status Open(ProjectId project) override { return inner_.Open(project); }
  Status Remove(ProjectId project) override { return inner_.Remove(project); }
  Result<bool> HasPhotosOf(ProjectId project) override { return inner_.HasPhotosOf(project); }

 private:
  static constexpr int32_t kPad = 8;

  // The entry as the inner store knows it.
  FrameRef Real(const FrameRef& frame) const {
    for (const FrameRef& padded : padded_) {
      if (padded.id.value == frame.id.value) return padded;
    }
    return frame;
  }

  MemoryFrameStoreAccess inner_;
  Lie lie_;
  std::vector<FrameRef> padded_;
};

class Extraction : public ::testing::TestWithParam<FeatureDetector> {
 protected:
  MemoryFrameStoreAccess store{1 << 24};

  FeatureRegistrationEngine Engine() { return FeatureRegistrationEngine{store, GetParam()}; }

  // Square, centred and undistorted, so that a failure is about the matching. Distortion is
  // `camera_model_test.cpp`'s.
  static Intrinsics Lens(int32_t edge = kWidth) {
    Intrinsics lens{};
    lens.fx = lens.fy = static_cast<double>(edge);
    lens.cx = lens.cy = static_cast<double>(edge) / 2.0;
    lens.width = lens.height = edge;
    return lens;
  }

  // A frame of `edge` square whose RGBA8 luma at (x, y) is what `paint` says. Void, because
  // `ASSERT_*` returns nothing: with `EXPECT_*` a refused `Allocate` would go on to write through a
  // null span.
  template <typename Painter>
  void Paint(FrameRef* out, Painter paint, int32_t edge = kWidth) {
    ASSERT_NE(out, nullptr);
    const Result<FrameRef> allocated = store.Allocate(edge, edge, PixelFormat::RGBA8);
    ASSERT_TRUE(allocated.ok()) << allocated.status.detail;
    const FrameRef frame = allocated.value;
    // Given back on every path out, the `ASSERT_*` below included.
    struct GiveBack {
      IFrameStoreAccess& frames;
      FrameRef frame;
      bool keep = false;
      bool held = false;
      ~GiveBack() {
        if (keep) return;
        // The pin comes off first: `Forget` refuses a pinned frame.
        if (held) {
          EXPECT_TRUE(frames.Release(frame).ok()) << "a pin this helper took would not come off";
        }
        EXPECT_TRUE(frames.Forget(frame).ok()) << "the store refused to forget a frame this helper "
                                                  "allocated, which is what it does while a pin is "
                                                  "still outstanding";
      }
    } giveBack{store, frame};
    const Result<std::span<uint8_t>> pinned = store.Pin(frame);
    ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
    giveBack.held = true;
    ASSERT_NE(pinned.value.data(), nullptr);
    for (int32_t y = 0; y < edge; ++y) {
      for (int32_t x = 0; x < edge; ++x) {
        const uint8_t v = paint(x, y);
        uint8_t* px = pinned.value.data() + static_cast<size_t>(y) * frame.stride + x * 4;
        px[0] = px[1] = px[2] = v;
        px[3] = 255;
      }
    }
    EXPECT_TRUE(store.Release(frame).ok());
    giveBack.held = false;
    giveBack.keep = true;
    *out = frame;
  }

  /** Both frames a successful extraction hands over, forgotten as the contract says they must be. */
  void ForgetOutputs(const FeatureSet& features) {
    if (features.count == 0) return;
    EXPECT_TRUE(store.Forget(features.descriptors).ok());
    EXPECT_TRUE(store.Forget(features.keypoints).ok());
  }

  int64_t HeapUsed() {
    const Result<FrameStoreBudget> budget = store.Budget();
    EXPECT_TRUE(budget.ok()) << budget.status.detail;
    return budget.value.heapUsedBytes;
  }

  FrameRef Textured(int32_t edge = kWidth) {
    FrameRef frame;
    Paint(&frame, TexturedLuma, edge);
    // A failed `ASSERT_*` in `Paint` returns from `Paint` only, so without this the caller would
    // extract from a handle that names nothing.
    EXPECT_NE(frame.id.value, 0U) << "the painter did not produce a frame";
    return frame;
  }

  // A frame ruled into eight-pixel squares, on which SIFT answers 740 features for a request of 500
  // and AKAZE exactly 500.
  FrameRef Ruled(int32_t edge) {
    FrameRef frame;
    Paint(
        &frame,
        [](int32_t x, int32_t y) -> uint8_t { return (x % 8 == 0 || y % 8 == 0) ? 255 : 0; }, edge);
    EXPECT_NE(frame.id.value, 0U) << "the painter did not produce a frame";
    return frame;
  }

  // The same detector as the engine's, made apart from its `Make()`, so that a wrong mapping, order
  // or coordinate shows. With the engine's cap, because a detector asked for 500 does not answer
  // with the first 500 of an uncapped one's list.
  static cv::Ptr<cv::Feature2D> OpenCvDetector(FeatureDetector detector) {
    switch (detector) {
      case FeatureDetector::Orb: {
        // More than any frame here holds, because which of them the engine keeps is `SpreadKept`'s
        // subject.
        cv::Ptr<cv::ORB> orb = cv::ORB::create(100 * kMaxFeaturesPerFrame);
        orb->setFastThreshold(7);
        return orb;
      }
      case FeatureDetector::Sift:
        return cv::SIFT::create(kMaxFeaturesPerFrame);
      case FeatureDetector::Akaze: {
        // OpenCV's defaults as OpenCV has them. The engine restates them, and this must not.
        cv::Ptr<cv::AKAZE> akaze = cv::AKAZE::create();
        akaze->setMaxPoints(kMaxFeaturesPerFrame);
        return akaze;
      }
      case FeatureDetector::Count:
        break;  // not a detector, and the engine refuses it
    }
    return {};
  }

  FrameRef Blank() {
    FrameRef frame;
    Paint(&frame, [](int32_t, int32_t) -> uint8_t { return 128; });
    return frame;
  }
};

TEST_P(Extraction, FindsFeaturesOnTexturedContent) {
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> features = engine.ExtractFeatures(Textured());

  ASSERT_TRUE(features.ok()) << features.status.detail;
  EXPECT_GT(features.value.count, 0) << "a checkerboard has corners; a detector that finds none "
                                        "cannot register anything";
  ForgetOutputs(features.value);
}

TEST_P(Extraction, ASetSaysTheShapeOfTheFrameItWasFoundIn) {
  // Not square, so a set that swapped the two would be read through the lens turned (ADR 0082).
  FeatureRegistrationEngine engine = Engine();
  const Result<FrameRef> allocated = store.Allocate(kWidth, kHeight / 2, PixelFormat::RGBA8);
  ASSERT_TRUE(allocated.ok()) << allocated.status.detail;
  const Result<std::span<uint8_t>> bytes = store.Pin(allocated.value);
  ASSERT_TRUE(bytes.ok());
  for (int32_t y = 0; y < allocated.value.height; ++y) {
    for (int32_t x = 0; x < allocated.value.width; ++x) {
      uint8_t* pixel = bytes.value.data() + static_cast<size_t>(y) * allocated.value.stride +
                       static_cast<size_t>(x) * 4;
      pixel[0] = pixel[1] = pixel[2] = TexturedLuma(x, y);
      pixel[3] = 255;
    }
  }
  ASSERT_TRUE(store.Release(allocated.value).ok());
  const Result<FeatureSet> features = engine.ExtractFeatures(allocated.value);
  ASSERT_TRUE(features.ok()) << features.status.detail;
  EXPECT_EQ(features.value.width, kWidth);
  EXPECT_EQ(features.value.height, kHeight / 2);
  if (features.value.count > 0) ForgetOutputs(features.value);
  EXPECT_TRUE(store.Forget(allocated.value).ok());
}

TEST_P(Extraction, FindsNothingOnAFlatFrame) {
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> features = engine.ExtractFeatures(Blank());

  ASSERT_TRUE(features.ok()) << features.status.detail;
  EXPECT_EQ(features.value.count, 0);
  // `count == 0` promises that there is nothing to forget.
  EXPECT_EQ(features.value.descriptors.id.value, 0U) << "count == 0 must mean no frame was taken";
  EXPECT_EQ(features.value.keypoints.id.value, 0U);
  EXPECT_EQ(store.Forget(features.value.descriptors).code, StatusCode::NotFound);
  // Stamped even with nothing in it: `EstimatePairwise` then refuses it for being empty and not as
  // another extractor's.
  EXPECT_NE(features.value.extractor, 0)
      << "a set with nothing in it is still this engine's, and the guards downstream rely on it";
}

TEST_P(Extraction, IsDeterministic) {
  // Without this no accuracy figure could be made twice.
  FeatureRegistrationEngine engine = Engine();
  const FrameRef frame = Textured();

  const Result<FeatureSet> first = engine.ExtractFeatures(frame);
  const Result<FeatureSet> second = engine.ExtractFeatures(frame);
  ASSERT_TRUE(first.ok()) << first.status.detail;
  ASSERT_TRUE(second.ok()) << second.status.detail;
  ASSERT_EQ(first.value.count, second.value.count);

  const Result<std::span<uint8_t>> a = store.Pin(first.value.descriptors);
  const Result<std::span<uint8_t>> b = store.Pin(second.value.descriptors);
  ASSERT_TRUE(a.ok()) << a.status.detail;
  ASSERT_TRUE(b.ok()) << b.status.detail;
  ASSERT_EQ(a.value.size(), b.value.size());
  EXPECT_TRUE(std::equal(a.value.begin(), a.value.end(), b.value.begin()));
  EXPECT_TRUE(store.Release(first.value.descriptors).ok());
  EXPECT_TRUE(store.Release(second.value.descriptors).ok());
  ForgetOutputs(first.value);
  ForgetOutputs(second.value);
}

TEST_P(Extraction, TheDescriptorFrameHoldsExactlyTheDescriptorsItClaims) {
  // ADR 0051's shape. A caller has only `count` and the frame to go on.
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> features = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(features.ok()) << features.status.detail;
  ASSERT_GT(features.value.count, 0);

  const FrameRef descriptors = features.value.descriptors;
  EXPECT_EQ(descriptors.height, features.value.count);
  EXPECT_EQ(descriptors.format, PixelFormat::Gray8);
  EXPECT_EQ(descriptors.stride, descriptors.width) << "tightly packed, per ADR 0051";

  // Asked of OpenCV, because any width that agrees with itself would pass: SIFT's rows are 128
  // floats and not 128 bytes.
  const cv::Ptr<cv::Feature2D> reference = OpenCvDetector(GetParam());
  ASSERT_TRUE(reference) << "no reference detector for this parameter";
  EXPECT_EQ(descriptors.width, static_cast<int32_t>(reference->descriptorSize()) *
                                   static_cast<int32_t>(CV_ELEM_SIZE(reference->descriptorType())));

  const Result<std::span<uint8_t>> pinned = store.Pin(descriptors);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  EXPECT_EQ(pinned.value.size(), static_cast<size_t>(descriptors.width) * descriptors.height);
  EXPECT_TRUE(store.Release(descriptors).ok());
  ForgetOutputs(features.value);
}

TEST_P(Extraction, EachDescriptorStaysWithItsKeypoint) {
  // A descriptor filed against another keypoint is a matcher that confidently pairs the wrong
  // features. Against the detector run on its own, in the order `FeatureSet` promises.
  FeatureRegistrationEngine engine = Engine();
  const FrameRef source = Textured();
  const Result<FeatureSet> features = engine.ExtractFeatures(source);
  ASSERT_TRUE(features.ok()) << features.status.detail;
  ASSERT_GT(features.value.count, 0);

  const cv::Ptr<cv::Feature2D> oracle = OpenCvDetector(GetParam());
  ASSERT_TRUE(oracle);
  const Result<std::span<uint8_t>> sourceBytes = store.Pin(source);
  ASSERT_TRUE(sourceBytes.ok()) << sourceBytes.status.detail;
  const cv::Mat colour(kHeight, kWidth, CV_8UC4, sourceBytes.value.data(), source.stride);
  cv::Mat grey;
  cv::cvtColor(colour, grey, cv::COLOR_RGBA2GRAY);
  std::vector<cv::KeyPoint> expected;
  cv::Mat expectedDescriptors;
  oracle->detectAndCompute(grey, cv::noArray(), expected, expectedDescriptors);
  EXPECT_TRUE(store.Release(source).ok());

  std::vector<int> order(expected.size());
  for (size_t at = 0; at < order.size(); ++at) order[at] = static_cast<int>(at);
  std::stable_sort(order.begin(), order.end(), [&expected](int a, int b) {
    return expected[static_cast<size_t>(a)].response > expected[static_cast<size_t>(b)].response;
  });
  ASSERT_GE(static_cast<int32_t>(order.size()), features.value.count);

  const Result<std::span<uint8_t>> keypointBytes = store.Pin(features.value.keypoints);
  const Result<std::span<uint8_t>> descriptorBytes = store.Pin(features.value.descriptors);
  ASSERT_TRUE(keypointBytes.ok() && descriptorBytes.ok());
  const size_t width = static_cast<size_t>(features.value.descriptors.width);

  for (int32_t row = 0; row < features.value.count; ++row) {
    const int from = order[static_cast<size_t>(row)];
    float xy[2] = {0.0F, 0.0F};
    std::memcpy(xy, keypointBytes.value.data() + static_cast<size_t>(row) * 8, sizeof(xy));
    ASSERT_FLOAT_EQ(xy[0], expected[static_cast<size_t>(from)].pt.x) << "row " << row;
    ASSERT_FLOAT_EQ(xy[1], expected[static_cast<size_t>(from)].pt.y) << "row " << row;
    EXPECT_EQ(0, std::memcmp(descriptorBytes.value.data() + static_cast<size_t>(row) * width,
                             expectedDescriptors.ptr(from), width))
        << "row " << row << ": this descriptor belongs to a different keypoint";
  }

  EXPECT_TRUE(store.Release(features.value.keypoints).ok());
  EXPECT_TRUE(store.Release(features.value.descriptors).ok());
  ForgetOutputs(features.value);
}

TEST_P(Extraction, TheKeypointFrameHoldsACoordinatePairPerFeature) {
  FeatureRegistrationEngine engine = Engine();
  const FrameRef source = Textured();
  const Result<FeatureSet> features = engine.ExtractFeatures(source);
  ASSERT_TRUE(features.ok()) << features.status.detail;
  ASSERT_GT(features.value.count, 0);
  EXPECT_EQ(features.value.frame.value, source.id.value)
      << "a FeatureSet that does not name the frame it came from cannot be matched against another";

  const FrameRef keypoints = features.value.keypoints;
  EXPECT_NE(keypoints.id.value, 0U) << "a handle nobody can resolve is not an answer";
  EXPECT_EQ(keypoints.height, features.value.count);
  EXPECT_EQ(keypoints.width, 8) << "two float32s, x then y";
  EXPECT_EQ(keypoints.stride, keypoints.width) << "tightly packed, per ADR 0051";
  EXPECT_EQ(keypoints.format, PixelFormat::Gray8);
  EXPECT_NE(keypoints.id.value, features.value.descriptors.id.value)
      << "two frames, not the same one twice";

  const Result<std::span<uint8_t>> pinned = store.Pin(keypoints);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  ASSERT_EQ(pinned.value.size(), static_cast<size_t>(features.value.count) * 8);

  // Row for row against OpenCV: the frame is square, so rows in another order, or `x` and `y`
  // swapped, would still look like coordinates.
  const cv::Ptr<cv::Feature2D> oracle = OpenCvDetector(GetParam());
  ASSERT_TRUE(oracle);
  const Result<std::span<uint8_t>> sourceBytes = store.Pin(source);
  ASSERT_TRUE(sourceBytes.ok()) << sourceBytes.status.detail;
  const cv::Mat colour(kHeight, kWidth, CV_8UC4, sourceBytes.value.data(), source.stride);
  cv::Mat grey;
  cv::cvtColor(colour, grey, cv::COLOR_RGBA2GRAY);
  std::vector<cv::KeyPoint> expected;
  cv::Mat ignored;
  oracle->detectAndCompute(grey, cv::noArray(), expected, ignored);
  EXPECT_TRUE(store.Release(source).ok());
  // In the order `FeatureSet` promises: best first, ties as the detector found them. Two of the
  // three detectors return an unsorted list.
  std::stable_sort(
      expected.begin(), expected.end(),
      [](const cv::KeyPoint& a, const cv::KeyPoint& b) { return a.response > b.response; });
  if (expected.size() > static_cast<size_t>(features.value.count)) {
    expected.resize(static_cast<size_t>(features.value.count));
  }
  ASSERT_EQ(static_cast<int32_t>(expected.size()), features.value.count);

  for (int32_t row = 0; row < features.value.count; ++row) {
    float xy[2] = {0.0F, 0.0F};
    std::memcpy(xy, pinned.value.data() + static_cast<size_t>(row) * 8, sizeof(xy));
    EXPECT_FLOAT_EQ(xy[0], expected[row].pt.x) << "row " << row << ": x is not this row's x";
    EXPECT_FLOAT_EQ(xy[1], expected[row].pt.y) << "row " << row << ": y is not this row's y";
  }

  EXPECT_TRUE(store.Release(keypoints).ok());
  ForgetOutputs(features.value);
}

// The detectors whose own choice of the strongest is the one kept. ORB's is spread over the frame.
class StrongestKept : public Extraction {};

TEST_P(StrongestKept, TheCapIsAskedForAndNotOnlyTruncatedTo) {
  // An uncapped detector is not a prefix of a capped one: `retainBest` selects across the whole set,
  // so a cap dropped from `Make` and left to the truncation gives other rows from the first one on.
  FeatureRegistrationEngine engine = Engine();
  const FrameRef source = Textured(768);
  const Result<FeatureSet> features = engine.ExtractFeatures(source);
  ASSERT_TRUE(features.ok()) << features.status.detail;
  ASSERT_EQ(features.value.count, kMaxFeaturesPerFrame)
      << "this frame is meant to be big enough that the cap binds; if it no longer does, this test "
         "has stopped asking anything and the size is what to fix";

  const cv::Ptr<cv::Feature2D> oracle = OpenCvDetector(GetParam());
  ASSERT_TRUE(oracle);
  const Result<std::span<uint8_t>> sourceBytes = store.Pin(source);
  ASSERT_TRUE(sourceBytes.ok()) << sourceBytes.status.detail;
  const cv::Mat colour(768, 768, CV_8UC4, sourceBytes.value.data(), source.stride);
  cv::Mat grey;
  cv::cvtColor(colour, grey, cv::COLOR_RGBA2GRAY);
  std::vector<cv::KeyPoint> expected;
  cv::Mat ignored;
  oracle->detectAndCompute(grey, cv::noArray(), expected, ignored);
  EXPECT_TRUE(store.Release(source).ok());
  std::stable_sort(
      expected.begin(), expected.end(),
      [](const cv::KeyPoint& a, const cv::KeyPoint& b) { return a.response > b.response; });
  if (expected.size() > static_cast<size_t>(features.value.count)) {
    expected.resize(static_cast<size_t>(features.value.count));
  }
  ASSERT_EQ(static_cast<int32_t>(expected.size()), features.value.count);

  const Result<std::span<uint8_t>> pinned = store.Pin(features.value.keypoints);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  int32_t disagreements = 0;
  for (int32_t row = 0; row < features.value.count; ++row) {
    float xy[2] = {0.0F, 0.0F};
    std::memcpy(xy, pinned.value.data() + static_cast<size_t>(row) * 8, sizeof(xy));
    if (xy[0] != expected[row].pt.x || xy[1] != expected[row].pt.y) ++disagreements;
  }
  EXPECT_EQ(disagreements, 0)
      << disagreements << " of " << features.value.count
      << " rows differ from a detector built with the same cap — this engine's detector was not";
  EXPECT_TRUE(store.Release(features.value.keypoints).ok());
  ForgetOutputs(features.value);
}

TEST_P(StrongestKept, KeepsTheBestRowsWhenTheDetectorOverrunsTheCapOutright) {
  // `Ruled` makes SIFT answer 740 for a request of 500. Any 500 would satisfy a count, so these
  // have to be the 500 strongest.
  FeatureRegistrationEngine engine = Engine();
  const FrameRef source = Ruled(768);
  const Result<FeatureSet> features = engine.ExtractFeatures(source);
  ASSERT_TRUE(features.ok()) << features.status.detail;
  ASSERT_EQ(features.value.count, kMaxFeaturesPerFrame);

  const cv::Ptr<cv::Feature2D> oracle = OpenCvDetector(GetParam());
  ASSERT_TRUE(oracle);
  const Result<std::span<uint8_t>> sourceBytes = store.Pin(source);
  ASSERT_TRUE(sourceBytes.ok()) << sourceBytes.status.detail;
  const cv::Mat colour(768, 768, CV_8UC4, sourceBytes.value.data(), source.stride);
  cv::Mat grey;
  cv::cvtColor(colour, grey, cv::COLOR_RGBA2GRAY);
  std::vector<cv::KeyPoint> expected;
  cv::Mat ignored;
  oracle->detectAndCompute(grey, cv::noArray(), expected, ignored);
  EXPECT_TRUE(store.Release(source).ok());

  // AKAZE answers exactly the cap here.
  if (GetParam() != FeatureDetector::Akaze) {
    ASSERT_GT(static_cast<int32_t>(expected.size()), kMaxFeaturesPerFrame)
        << "this fixture exists to overrun the cap and no longer does";
  }

  // Stable, because `FeatureSet` promises ties in the order they were found, and on this frame many
  // tie.
  std::stable_sort(
      expected.begin(), expected.end(),
      [](const cv::KeyPoint& a, const cv::KeyPoint& b) { return a.response > b.response; });
  expected.resize(static_cast<size_t>(kMaxFeaturesPerFrame));

  const Result<std::span<uint8_t>> pinned = store.Pin(features.value.keypoints);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  int32_t disagreements = 0;
  for (int32_t row = 0; row < features.value.count; ++row) {
    float xy[2] = {0.0F, 0.0F};
    std::memcpy(xy, pinned.value.data() + static_cast<size_t>(row) * 8, sizeof(xy));
    if (xy[0] != expected[row].pt.x || xy[1] != expected[row].pt.y) ++disagreements;
  }
  EXPECT_EQ(disagreements, 0)
      << disagreements << " of " << features.value.count
      << " rows are not the strongest the detector returned — the cap kept the first rows, not the "
         "best ones";
  EXPECT_TRUE(store.Release(features.value.keypoints).ok());
  ForgetOutputs(features.value);
}

class SpreadKept : public Extraction {};

TEST_P(SpreadKept, AFaintHalfOfTheFrameKeepsItsCorners) {
  // A square mark in every tile, 150 grey levels brighter than its wall on the left and 12 on the
  // right. By strength alone all 500 are on the left, and a neighbour that overlaps only the right
  // is lost.
  constexpr int32_t kEdge = 768;
  FeatureRegistrationEngine engine = Engine();
  FrameRef source;
  Paint(
      &source,
      [](int32_t x, int32_t y) {
        const bool marked = x % 24 >= 8 && x % 24 < 17 && y % 24 >= 8 && y % 24 < 17;
        return static_cast<uint8_t>(100 + (!marked ? 0 : x < kEdge / 2 ? 150 : 12));
      },
      kEdge);
  const Result<FeatureSet> features = engine.ExtractFeatures(source);
  ASSERT_TRUE(features.ok()) << features.status.detail;
  ASSERT_EQ(features.value.count, kMaxFeaturesPerFrame) << "the cap has to bind to choose anything";

  const Result<std::span<uint8_t>> sourceBytes = store.Pin(source);
  ASSERT_TRUE(sourceBytes.ok()) << sourceBytes.status.detail;
  const cv::Mat colour(kEdge, kEdge, CV_8UC4, sourceBytes.value.data(), source.stride);
  cv::Mat grey;
  cv::cvtColor(colour, grey, cv::COLOR_RGBA2GRAY);
  std::vector<cv::KeyPoint> found;
  OpenCvDetector(GetParam())->detect(grey, found);
  EXPECT_TRUE(store.Release(source).ok());

  const Result<std::span<uint8_t>> pinned = store.Pin(features.value.keypoints);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
  int32_t faint = 0;
  float previous = std::numeric_limits<float>::infinity();
  for (int32_t row = 0; row < features.value.count; ++row) {
    float xy[2] = {0.0F, 0.0F};
    std::memcpy(xy, pinned.value.data() + static_cast<size_t>(row) * 8, sizeof(xy));
    if (xy[0] >= kEdge / 2) ++faint;
    // Best first among the ones kept, which `FeatureSet` promises. Two levels of the pyramid can
    // find a corner in the same place, so the row has to be one of those there.
    float response = -std::numeric_limits<float>::infinity();
    for (const cv::KeyPoint& at : found) {
      if (at.pt.x == xy[0] && at.pt.y == xy[1] && at.response <= previous) {
        response = std::max(response, at.response);
      }
    }
    ASSERT_GT(response, -std::numeric_limits<float>::infinity())
        << "row " << row << " is no corner of this frame, or is stronger than the row before it";
    previous = response;
  }
  EXPECT_GT(faint, kMaxFeaturesPerFrame / 3) << "the strong half crowded the faint one out";
  EXPECT_TRUE(store.Release(features.value.keypoints).ok());
  ForgetOutputs(features.value);
}

TEST_P(Extraction, NoDetectorReturnsMoreFeaturesThanTheBudget) {
  // Left to themselves SIFT and AKAZE return everything they find. At 768 square that is 1,328 and
  // 2,547 here; at 128 it is 99 and 107, which no cap would touch.
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> features = engine.ExtractFeatures(Textured(768));
  ASSERT_TRUE(features.ok()) << features.status.detail;
  EXPECT_LE(features.value.count, kMaxFeaturesPerFrame);
  // OpenCV's ORB reads a cap of 0 as no features, and the others as no limit.
  EXPECT_GT(features.value.count, 0) << "a frame this size has features; a zero here means the cap "
                                        "was applied as a floor rather than a ceiling";
  ForgetOutputs(features.value);
}

TEST_P(Extraction, ARefusedExtractionGivesBackEveryByteItTook) {
  // The ceiling is set so that the descriptors fit and the keypoints do not, so the second
  // allocation fails and the first has to be unwound.
  const FrameRef frame = Textured();
  const Result<FeatureSet> sized = Engine().ExtractFeatures(frame);
  ASSERT_TRUE(sized.ok()) << sized.status.detail;
  ASSERT_GT(sized.value.count, 0);
  const int64_t descriptorBytes =
      static_cast<int64_t>(sized.value.descriptors.width) * sized.value.descriptors.height;
  const int64_t keypointBytes =
      static_cast<int64_t>(sized.value.keypoints.width) * sized.value.keypoints.height;
  ForgetOutputs(sized.value);

  const int64_t frameBytes = HeapUsed();
  MemoryFrameStoreAccess tight{frameBytes + descriptorBytes + keypointBytes - 1};
  const Result<FrameRef> copied = tight.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(copied.ok()) << copied.status.detail;
  {
    const Result<std::span<uint8_t>> from = store.Pin(frame);
    const Result<std::span<uint8_t>> to = tight.Pin(copied.value);
    ASSERT_TRUE(from.ok() && to.ok());
    ASSERT_EQ(from.value.size(), to.value.size());
    std::memcpy(to.value.data(), from.value.data(), from.value.size());
    EXPECT_TRUE(store.Release(frame).ok());
    EXPECT_TRUE(tight.Release(copied.value).ok());
  }

  const Result<FrameStoreBudget> before = tight.Budget();
  ASSERT_TRUE(before.ok());
  FeatureRegistrationEngine engine{tight, GetParam()};
  const Result<FeatureSet> refused = engine.ExtractFeatures(copied.value);
  ASSERT_FALSE(refused.ok()) << "the ceiling was meant to be one byte short of the second frame";
  const Result<FrameStoreBudget> after = tight.Budget();
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value.heapUsedBytes, before.value.heapUsedBytes)
      << "a refused extraction kept bytes nobody holds a handle to";
}

TEST_P(Extraction, AnswersADegenerateFrameRatherThanLettingOpenCvThrowThroughIt) {
  // A one-pixel frame passes every guard of the engine, and then ORB and AKAZE throw (ADR 0052).
  // SIFT finds nothing and does not.
  FeatureRegistrationEngine engine = Engine();
  const FrameRef onePixel = Textured(1);

  const Result<FeatureSet> features = engine.ExtractFeatures(onePixel);

  // Told apart by detector, because a throw swallowed into an empty answer would pass a check that
  // took either.
  if (GetParam() == FeatureDetector::Sift) {
    ASSERT_TRUE(features.ok()) << features.status.detail;
    EXPECT_EQ(features.value.count, 0) << "one pixel has no features in it";
    ForgetOutputs(features.value);
  } else {
    ASSERT_FALSE(features.ok()) << "a throw was swallowed into a successful empty answer";
    EXPECT_EQ(features.status.code, StatusCode::Internal) << features.status.detail;
    EXPECT_NE(features.status.detail.find("OpenCV"), std::string::npos)
        << "a converted OpenCV exception should carry its message: " << features.status.detail;
  }
  EXPECT_EQ(store.Release(onePixel).code, StatusCode::FailedPrecondition)
      << "the pin was not released on the way out of a throwing call";
}

// Counts what is forgotten and what is pinned. The frames of a `FeatureSet` belong to the caller,
// who may estimate the same pair twice, so an `EstimatePairwise` that tidied up would destroy the
// next call's input.
class CountingForgets final : public IFrameStoreAccess {
 public:
  explicit CountingForgets(IFrameStoreAccess& inner) : inner_(inner) {}

  int forgets = 0;
  // Tells a refusal made before anything is touched from one made after: both carry the same
  // status.
  int pins = 0;

  Status Forget(const FrameRef& f) override {
    ++forgets;
    return inner_.Forget(f);
  }

  Result<FrameRef> Allocate(int32_t w, int32_t h, PixelFormat f) override {
    return inner_.Allocate(w, h, f);
  }
  Result<std::span<uint8_t>> Pin(const FrameRef& f) override {
    ++pins;
    return inner_.Pin(f);
  }
  Status Release(const FrameRef& f) override { return inner_.Release(f); }
  Result<Residency> ResidencyOf(const FrameRef& f) override { return inner_.ResidencyOf(f); }
  Result<bool> Has(const FrameRef& f) override { return inner_.Has(f); }
  Status Demote(const FrameRef& f, Residency t) override { return inner_.Demote(f, t); }
  Status Adopt(const FrameRef& f) override { return inner_.Adopt(f); }
  Status Open(ProjectId project) override { return inner_.Open(project); }
  Status Remove(ProjectId project) override { return inner_.Remove(project); }
  Result<bool> HasPhotosOf(ProjectId project) override { return inner_.HasPhotosOf(project); }

 private:
  IFrameStoreAccess& inner_;
};

TEST_P(Extraction, ThePriorBoundsTheSearchAndTheAnswerStaysInsideIt) {
  // Two identical frames, so the pixels say identity, and a sensor that says a half turn. The
  // answer has to be near the sensor and agreed on by the pixels, and nothing here is both.
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> a = engine.ExtractFeatures(Textured());
  const Result<FeatureSet> b = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(a.ok() && b.ok());

  const Quat halfTurn = FromAxisAngle(Vec3{0, 0, 1}, std::numbers::pi);
  const Result<PairwiseResult> pair =
      engine.EstimatePairwise(a.value, b.value, halfTurn, kLevel, Lens());

  ASSERT_FALSE(pair.ok()) << "the sensor and the pixels disagree by a half turn and this answered "
                             "anyway, with "
                          << pair.value.inliers << " inliers";
  EXPECT_EQ(pair.status.code, StatusCode::RegistrationFailed)
      << "refused, but not for the reason this test is about: " << pair.status.detail;

  ForgetOutputs(a.value);
  ForgetOutputs(b.value);
}

// The norm summed one rounding a step. Through a `volatile`, so that no compiler fuses or reorders
// it.
double PlainSumNorm(const Quat& q) {
  volatile double ww = q.w * q.w;
  volatile double xx = q.x * q.x;
  volatile double yy = q.y * q.y;
  volatile double zz = q.z * q.z;
  volatile double sum = ww;
  sum = sum + xx;
  sum = sum + yy;
  sum = sum + zz;
  return std::sqrt(sum);
}

// The same norm with every step fused: the other way a sum of squares is compiled.
double FusedNorm(const Quat& q) {
  return std::sqrt(std::fma(q.w, q.w, std::fma(q.x, q.x, std::fma(q.y, q.y, q.z * q.z))));
}

TEST_P(Extraction, APriorOnlyScaledFromAnotherGetsTheSameAnswer) {
  // A prior the gate admits is a rotation at any scale. A norm worked out again after the gate, and
  // rounded another way than `Norm`, overflows just below the ceiling, and the seed becomes the
  // identity (ADR 0102): on two identical frames, the answer the pixels want. The witness is
  // searched for, because which way of rounding differs from `Norm` is the build's.
  std::mt19937_64 rng(0x5eed);
  std::normal_distribution<double> gauss(0.0, 1.0);
  Quat unit{};
  Quat scaled{};
  bool found = false;
  for (int i = 0; i < 64 && !found; ++i) {
    unit = Normalize(Quat{gauss(rng), gauss(rng), gauss(rng), gauss(rng)});
    double scale = std::sqrt(std::numeric_limits<double>::max());
    for (int step = 0; step < 64; ++step) scale = std::nextafter(scale, 0.0);
    for (int step = 0; step < 128 && !found; ++step) {
      scaled = Quat{unit.w * scale, unit.x * scale, unit.y * scale, unit.z * scale};
      found = IsUsableRotation(scaled) &&
              !(std::isfinite(PlainSumNorm(scaled)) && std::isfinite(FusedNorm(scaled)));
      scale = std::nextafter(scale, std::numeric_limits<double>::infinity());
    }
  }
  ASSERT_TRUE(found) << "no scale the gate admits made another sum of squares overflow";

  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> a = engine.ExtractFeatures(Textured());
  const Result<FeatureSet> b = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(a.ok() && b.ok());

  const Result<PairwiseResult> fromUnit =
      engine.EstimatePairwise(a.value, b.value, unit, kLevel, Lens());
  // The premise: the prior is outside the bound and refused. Collapsed to the identity it would be
  // answered.
  ASSERT_EQ(fromUnit.status.code, StatusCode::RegistrationFailed) << fromUnit.status.detail;
  const Result<PairwiseResult> fromScaled =
      engine.EstimatePairwise(a.value, b.value, scaled, kLevel, Lens());
  EXPECT_EQ(fromScaled.status.code, StatusCode::RegistrationFailed)
      << "the unit prior was refused and the same prior scaled gave \"" << fromScaled.status.detail
      << "\"";

  ForgetOutputs(a.value);
  ForgetOutputs(b.value);
}

TEST_P(Extraction, APriorInsideTheBoundDoesNotOverrideThePixels) {
  // A prior inside the bound and wrong has to lose to the pixels, or the bound would have made the
  // sensor the answer.
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> a = engine.ExtractFeatures(Textured());
  const Result<FeatureSet> b = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(a.ok() && b.ok());

  const Quat wrongButPlausible = FromAxisAngle(Vec3{0, 1, 0}, 12.0 * std::numbers::pi / 180.0);
  const Result<PairwiseResult> pair =
      engine.EstimatePairwise(a.value, b.value, wrongButPlausible, kLevel, Lens());
  ASSERT_TRUE(pair.ok()) << pair.status.detail;

  const double fromIdentity =
      AngleBetween(pair.value.relativeRotation, Quat{1, 0, 0, 0}) * 180.0 / std::numbers::pi;
  EXPECT_LT(fromIdentity, 1.0)
      << "a twelve-degree prior moved the answer " << fromIdentity
      << " degrees off the identity the pixels show; the prior seeds and bounds, it is not truth";

  ForgetOutputs(a.value);
  ForgetOutputs(b.value);
}

TEST_P(Extraction, EstimatePairwiseForgetsNoneOfTheFourFramesItIsHanded) {
  // On a refusal either, where tidying up is the natural thing to write. The last refusal comes
  // after the four frames are pinned, where a rollback would live.
  CountingForgets counting{store};
  FeatureRegistrationEngine engine{counting, GetParam()};
  const Result<FeatureSet> a = engine.ExtractFeatures(Textured());
  const Result<FeatureSet> b = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(a.ok()) << a.status.detail;
  ASSERT_TRUE(b.ok()) << b.status.detail;
  const int afterExtraction = counting.forgets;

  const Result<PairwiseResult> ok =
      engine.EstimatePairwise(a.value, b.value, Quat{1, 0, 0, 0}, kLevel, Lens());
  EXPECT_TRUE(ok.ok()) << ok.status.detail;

  // Refused before a pin is taken, and as `InvalidArgument`: `Unsupported` would say that this
  // build cannot register at all. The zero quaternion is spelled out because `Quat{}` is the
  // identity, the commonest prior there is.
  const int pinsBeforeGuards = counting.pins;
  const Result<PairwiseResult> lensRefusal =
      engine.EstimatePairwise(a.value, b.value, Quat{1, 0, 0, 0}, kLevel, Intrinsics{});
  EXPECT_FALSE(lensRefusal.ok());
  EXPECT_EQ(lensRefusal.status.code, StatusCode::InvalidArgument) << lensRefusal.status.detail;
  EXPECT_EQ(counting.pins, pinsBeforeGuards)
      << "the lens guard pinned " << (counting.pins - pinsBeforeGuards)
      << " frames; an unusable lens is refused before the pixels are touched";
  const int pinsBeforePrior = counting.pins;
  const Result<PairwiseResult> priorRefusal =
      engine.EstimatePairwise(a.value, b.value, Quat{0, 0, 0, 0}, kLevel, Lens());
  EXPECT_FALSE(priorRefusal.ok());
  EXPECT_EQ(priorRefusal.status.code, StatusCode::InvalidArgument) << priorRefusal.status.detail;
  EXPECT_EQ(counting.pins, pinsBeforePrior)
      << "the prior guard pinned " << (counting.pins - pinsBeforePrior)
      << " frames; an unusable prior is refused before the pixels are touched";
  // A set with no rows, in either place. From a flat frame and not `FeatureSet{}`, which carries no
  // stamp and is refused for that first.
  const Result<FeatureSet> nothing = engine.ExtractFeatures(Blank());
  ASSERT_TRUE(nothing.ok()) << nothing.status.detail;
  ASSERT_EQ(nothing.value.count, 0);
  ASSERT_EQ(nothing.value.extractor, a.value.extractor)
      << "an empty extraction came back unstamped, so the provenance guard refuses it first and "
         "the count guard below is never reached";

  const int pinsBeforeEmpty = counting.pins;
  const Result<PairwiseResult> emptyA =
      engine.EstimatePairwise(nothing.value, b.value, Quat{1, 0, 0, 0}, kLevel, Lens());
  EXPECT_FALSE(emptyA.ok());
  EXPECT_EQ(emptyA.status.code, StatusCode::InvalidArgument) << emptyA.status.detail;
  EXPECT_EQ(emptyA.status.component, "FeatureRegistrationEngine")
      << "an empty first set reached the store instead of being refused here";
  const Result<PairwiseResult> emptyB =
      engine.EstimatePairwise(a.value, nothing.value, Quat{1, 0, 0, 0}, kLevel, Lens());
  EXPECT_FALSE(emptyB.ok());
  EXPECT_EQ(emptyB.status.code, StatusCode::InvalidArgument) << emptyB.status.detail;
  EXPECT_EQ(emptyB.status.component, "FeatureRegistrationEngine")
      << "an empty second set reached the store instead of being refused here";
  EXPECT_EQ(counting.pins, pinsBeforeEmpty)
      << "an empty set was refused after pinning " << (counting.pins - pinsBeforeEmpty)
      << " frames; the refusal is supposed to precede every `Pin`";

  // A set that says its frame was smaller than it was is found out by its keypoints, which have to
  // be read first: after the pins, before the matcher.
  FeatureSet smallerA = a.value;
  FeatureSet smallerB = b.value;
  for (FeatureSet* set : {&smallerA, &smallerB}) {
    set->width = kWidth / 2;
    set->height = kHeight / 2;
  }
  const int pinsBeforeMismatch = counting.pins;
  const Result<PairwiseResult> mismatched =
      engine.EstimatePairwise(smallerA, smallerB, Quat{1, 0, 0, 0}, kLevel, Lens(kWidth / 2));
  ASSERT_FALSE(mismatched.ok());
  EXPECT_EQ(mismatched.status.code, StatusCode::InvalidArgument) << mismatched.status.detail;
  EXPECT_EQ(counting.pins - pinsBeforeMismatch, 4)
      << "the mismatch was meant to refuse after the four frames were pinned, and took "
      << (counting.pins - pinsBeforeMismatch)
      << " pins rather than four: " << mismatched.status.detail;

  EXPECT_EQ(counting.forgets, afterExtraction)
      << "EstimatePairwise forgot " << (counting.forgets - afterExtraction)
      << " of the frames it was handed; they belong to the caller, refusal or not";

  // The counter itself: a dead one would satisfy the check above. Through `counting`, because
  // `ForgetOutputs` goes to the store underneath.
  const int beforeDeliberateForget = counting.forgets;
  const Result<FeatureSet> spare = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(spare.ok()) << spare.status.detail;
  EXPECT_TRUE(counting.Forget(spare.value.descriptors).ok());
  EXPECT_TRUE(counting.Forget(spare.value.keypoints).ok());
  EXPECT_EQ(counting.forgets - beforeDeliberateForget, 2)
      << "`CountingForgets` counted " << (counting.forgets - beforeDeliberateForget)
      << " of two `Forget`s it was asked to make, so the zero-delta assertion above proves nothing";

  // What the count stands for: the caller can estimate the same pair again.
  const Result<PairwiseResult> again =
      engine.EstimatePairwise(a.value, b.value, Quat{1, 0, 0, 0}, kLevel, Lens());
  EXPECT_TRUE(again.ok()) << "the second estimate of the same pair failed, so the first consumed "
                             "its input: "
                          << again.status.detail;

  ForgetOutputs(a.value);
  ForgetOutputs(b.value);
}

// `Status::component` says which service refused. The handle names no frame, as one held past a
// `Forget` does.
TEST_P(Extraction, APinRefusalKeepsTheStoresOwnComponent) {
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> a = engine.ExtractFeatures(Textured());
  const Result<FeatureSet> b = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(a.ok() && b.ok());

  FeatureSet dangling = a.value;
  dangling.keypoints.id = FrameId{999999};

  const Result<PairwiseResult> pair =
      engine.EstimatePairwise(dangling, b.value, Quat{1, 0, 0, 0}, kLevel, Lens());
  ASSERT_FALSE(pair.ok());
  EXPECT_EQ(pair.status.code, StatusCode::NotFound) << pair.status.detail;
  EXPECT_NE(pair.status.component, "FeatureRegistrationEngine")
      << "the engine put its own name on a refusal the store issued";

  ForgetOutputs(a.value);
  ForgetOutputs(b.value);
}

// A `FeatureSet` is a value its caller fills in, so one that mislays a width or doubles a count
// reaches each of these guards. Without its guard most would be refused all the same, after reading
// past the frame, so each case asks for its guard's own sentence.
TEST_P(Extraction, EveryBoundsGuardRefusesRatherThanReadingPastTheFrame) {
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> a = engine.ExtractFeatures(Textured());
  const Result<FeatureSet> b = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(a.ok() && b.ok());
  ASSERT_GT(a.value.count, 3);

  const auto refuses = [&](FeatureSet doctored, const char* what) {
    const Result<PairwiseResult> pair =
        engine.EstimatePairwise(doctored, b.value, Quat{1, 0, 0, 0}, kLevel, Lens());
    EXPECT_FALSE(pair.ok()) << what << ": answered instead of refusing, with " << pair.value.inliers
                            << " inliers";
    return pair.status.detail;
  };

  // A frame the lens cannot be read through, turned or not (ADR 0082). Either set, so that neither
  // half of the check stands in for the other.
  {
    FeatureSet other = a.value;
    other.width = kWidth / 2;
    EXPECT_NE(refuses(other, "a set of another shape").find("another shape than the lens"),
              std::string::npos);
    FeatureSet unshaped = a.value;
    unshaped.width = 0;
    unshaped.height = 0;
    EXPECT_NE(refuses(unshaped, "a set of no shape").find("another shape than the lens"),
              std::string::npos);
    FeatureSet otherB = b.value;
    otherB.height = kHeight * 2;
    const Result<PairwiseResult> pair =
        engine.EstimatePairwise(a.value, otherB, Quat{1, 0, 0, 0}, kLevel, Lens());
    EXPECT_NE(pair.status.detail.find("another shape than the lens"), std::string::npos)
        << pair.status.detail;
  }
  // A shape the lens reads, but not the frame the keypoints were found in: they would be read the
  // wrong way round.
  {
    FeatureSet smaller = a.value;
    smaller.width = kWidth / 2;
    smaller.height = kHeight / 2;
    FeatureSet smallerB = b.value;
    smallerB.width = kWidth / 2;
    smallerB.height = kHeight / 2;
    const Result<PairwiseResult> pair =
        engine.EstimatePairwise(smaller, smallerB, Quat{1, 0, 0, 0}, kLevel, Lens(kWidth / 2));
    EXPECT_FALSE(pair.ok());
    EXPECT_NE(pair.status.detail.find("outside the frame"), std::string::npos)
        << pair.status.detail;
  }
  // Rows its frames do not have, in each set. A handle that lies about its own bytes is
  // `frame_readers_test.cpp`'s subject.
  const struct {
    const char* what;
    const char* said;
    std::function<void(FeatureSet&)> tell;
  } claims[] = {
      {"more rows than there are keypoints", "keypoint frame has fewer rows",
       [](FeatureSet& set) {
         set.count += 1;
         set.descriptors.height += 1;
       }},
      {"more rows than there are descriptors", "descriptor frame has fewer rows",
       [](FeatureSet& set) { set.descriptors.height = set.count - 1; }},
      {"a keypoint row too short for two floats", "too short for one",
       [](FeatureSet& set) { set.keypoints.width = 7; }},
  };
  for (const auto& claim : claims) {
    FeatureSet told = a.value;
    claim.tell(told);
    EXPECT_NE(refuses(told, claim.what).find(claim.said), std::string::npos) << claim.what;
    FeatureSet toldB = b.value;
    claim.tell(toldB);
    const Result<PairwiseResult> pair =
        engine.EstimatePairwise(a.value, toldB, Quat{1, 0, 0, 0}, kLevel, Lens());
    EXPECT_EQ(pair.status.code, StatusCode::InvalidArgument) << claim.what;
    EXPECT_NE(pair.status.detail.find(claim.said), std::string::npos)
        << claim.what << ": " << pair.status.detail;
  }

  // The matcher would throw at these.
  {
    FeatureSet narrow = a.value;
    narrow.descriptors.width -= 4;
    EXPECT_NE(refuses(narrow, "descriptors a word short").find("different descriptor widths"),
              std::string::npos);
  }
  // Only SIFT's elements are wider than a byte. Half the rows leave room for the two bytes more.
  if (GetParam() == FeatureDetector::Sift) {
    FeatureSet uneven = a.value;
    uneven.descriptors.width -= 2;
    EXPECT_NE(refuses(uneven, "a 510-byte row").find("whole number of elements"),
              std::string::npos);
    FeatureSet apart = a.value;
    apart.count /= 2;
    apart.descriptors.height /= 2;
    apart.descriptors.stride += 2;
    EXPECT_NE(refuses(apart, "rows 514 bytes apart").find("whole number of elements"),
              std::string::npos);
  }

  ForgetOutputs(a.value);
  ForgetOutputs(b.value);
}

// A set may count fewer rows than its frame holds, and its rows are then no wider for it.
TEST_P(Extraction, TheDescriptorWidthComesFromTheFrameAndNotFromTheByteCount) {
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> a = engine.ExtractFeatures(Textured());
  const Result<FeatureSet> b = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(a.ok() && b.ok());
  ASSERT_GT(a.value.count, 3) << "too few features to halve";

  FeatureSet halved = a.value;
  halved.count = a.value.count / 2;

  const Result<PairwiseResult> pair =
      engine.EstimatePairwise(halved, b.value, Quat{1, 0, 0, 0}, kLevel, Lens());
  ASSERT_TRUE(pair.ok()) << "the rows were read at the wrong width: " << pair.status.detail;
  EXPECT_TRUE(pair.value.accepted);
  EXPECT_LT(AngleBetween(pair.value.relativeRotation, Quat{1, 0, 0, 0}) * 180.0 / std::numbers::pi,
            0.5);

  ForgetOutputs(a.value);
  ForgetOutputs(b.value);
}

// Matched under this engine's metric they would answer confidently: SIFT's rows of floats, read as
// bits, were accepted (ADR 0058). Every other detector, because ORB and AKAZE share a metric and
// refusing each other's sets is a price that decision pays.
TEST_P(Extraction, TwoSetsFromAForeignExtractorAreRefused) {
  // Every refusal here is `InvalidArgument`, so the pins tell the guard's own, made before the
  // first, from a later one.
  CountingForgets counting{store};
  FeatureRegistrationEngine engine{counting, GetParam()};

  const auto refusedBeforePinning = [&](const FeatureSet& left, const FeatureSet& right,
                                        const char* what) {
    const int before = counting.pins;
    const Result<PairwiseResult> pair =
        engine.EstimatePairwise(left, right, Quat{1, 0, 0, 0}, kLevel, Lens());
    EXPECT_FALSE(pair.ok()) << what << " was matched under this engine's metric, answering with "
                            << pair.value.inliers << " inliers";
    EXPECT_EQ(pair.status.code, StatusCode::InvalidArgument) << pair.status.detail;
    EXPECT_EQ(counting.pins, before)
        << what << " was refused after " << (counting.pins - before)
        << " pins, so something past the provenance guard refused it and this case is not driving "
           "the guard it is named for";
  };

  const Result<FeatureSet> ours = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(ours.ok()) << ours.status.detail;
  // An empty set is refused by the guard before this one, and looks the same from here.
  ASSERT_GT(ours.value.count, 0);

  for (const FeatureDetector foreignDetector : kAllFeatureDetectors) {
    if (foreignDetector == GetParam()) continue;
    FeatureRegistrationEngine foreign{counting, foreignDetector};
    const Result<FeatureSet> a = foreign.ExtractFeatures(Textured());
    const Result<FeatureSet> b = foreign.ExtractFeatures(Textured());
    ASSERT_TRUE(a.ok() && b.ok());
    ASSERT_GT(a.value.count, 0);
    ASSERT_GT(b.value.count, 0);

    // Both places, because the check has two halves.
    refusedBeforePinning(a.value, b.value, "a pair from one foreign extractor");
    refusedBeforePinning(ours.value, a.value, "a foreign set in the second position");
    refusedBeforePinning(a.value, ours.value, "a foreign set in the first position");

    ForgetOutputs(a.value);
    ForgetOutputs(b.value);
  }

  // With a set of this engine's, or the other's stamp would be the reason.
  FeatureSet unstamped = ours.value;
  unstamped.extractor = 0;
  refusedBeforePinning(unstamped, ours.value, "a set no extractor stamped, in the first position");
  refusedBeforePinning(ours.value, unstamped, "a set no extractor stamped, in the second position");

  ForgetOutputs(ours.value);
}

TEST_P(Extraction, RegisteringAFrameAgainstItselfIsTheIdentity) {
  // Nothing has turned and every match is right, so this has to be exact. Two frames and not one
  // set twice, which an engine that mixed up its inputs would pass.
  FeatureRegistrationEngine engine = Engine();
  const Result<FeatureSet> a = engine.ExtractFeatures(Textured());
  const Result<FeatureSet> b = engine.ExtractFeatures(Textured());
  ASSERT_TRUE(a.ok()) << a.status.detail;
  ASSERT_TRUE(b.ok()) << b.status.detail;
  ASSERT_GT(a.value.count, 0);
  ASSERT_EQ(a.value.count, b.value.count);

  // A prior that is not the answer, because the search is seeded with it.
  const Quat offset = FromAxisAngle(Vec3{0.577, 0.577, 0.577}, 10.0 * std::numbers::pi / 180.0);
  const Result<PairwiseResult> pair =
      engine.EstimatePairwise(a.value, b.value, offset, kLevel, Lens());
  ASSERT_TRUE(pair.ok()) << pair.status.detail;

  // As an angle, because q and -q are the same rotation.
  const Quat& turn = pair.value.relativeRotation;
  const double norm =
      std::sqrt(turn.w * turn.w + turn.x * turn.x + turn.y * turn.y + turn.z * turn.z);
  ASSERT_GT(norm, 0.0) << "a zero quaternion is not a rotation";
  const double angleDeg =
      2.0 * std::acos(std::min(1.0, std::abs(turn.w) / norm)) * 180.0 / std::numbers::pi;
  EXPECT_LT(angleDeg, 1e-6) << "a frame against itself has turned by nothing, not " << angleDeg
                            << " degrees";

  EXPECT_TRUE(pair.value.accepted);
  EXPECT_EQ(pair.value.a.value, a.value.frame.value);
  EXPECT_EQ(pair.value.b.value, b.value.frame.value);
  EXPECT_EQ(a.value.width, kWidth);
  EXPECT_EQ(a.value.height, kHeight);
  EXPECT_GT(pair.value.inliers, 0);
  EXPECT_LT(pair.value.medianResidualPx, 1e-6)
      << "identical descriptors at identical keypoints leave no residual";

  ForgetOutputs(a.value);
  ForgetOutputs(b.value);
}

TEST_P(Extraction, ARollbackHoldingPinsGivesTheBytesBackBeforeItForgetsThem) {
  // The engine finds the padded rows after pinning both frames, and `Forget` refuses a pinned one,
  // so a rollback in the wrong order would leave their bytes in the store for good.
  const FrameRef source = Textured();
  const Result<std::span<uint8_t>> bytes = store.Pin(source);
  ASSERT_TRUE(bytes.ok()) << bytes.status.detail;

  PaddingFrameStore padding{1 << 24};
  const Result<FrameRef> copied = padding.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(copied.ok()) << copied.status.detail;
  {
    const Result<std::span<uint8_t>> into = padding.Pin(copied.value);
    ASSERT_TRUE(into.ok()) << into.status.detail;
    ASSERT_GE(into.value.size(), bytes.value.size());
    std::memcpy(into.value.data(), bytes.value.data(), bytes.value.size());
    EXPECT_TRUE(padding.Release(copied.value).ok());
  }
  EXPECT_TRUE(store.Release(source).ok());

  const Result<FrameStoreBudget> before = padding.Budget();
  ASSERT_TRUE(before.ok());
  FeatureRegistrationEngine engine{padding, GetParam()};
  const Result<FeatureSet> refused = engine.ExtractFeatures(copied.value);
  ASSERT_FALSE(refused.ok()) << "a padded store should have been refused by the packing guard";
  EXPECT_EQ(refused.status.code, StatusCode::Internal) << refused.status.detail;

  const Result<FrameStoreBudget> after = padding.Budget();
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value.heapUsedBytes, before.value.heapUsedBytes)
      << "the rollback forgot a frame while it was still pinned, so the store kept the bytes";
}

TEST_P(Extraction, LeavesThePixelsItReadExactlyAsItFoundThem) {
  // Both formats: RGBA8 is converted into a copy, and a `Gray8` frame is handed to the detector as
  // it is.
  for (const PixelFormat format : {PixelFormat::RGBA8, PixelFormat::Gray8}) {
    const Result<FrameRef> allocated = store.Allocate(kWidth, kHeight, format);
    ASSERT_TRUE(allocated.ok()) << allocated.status.detail;
    {
      const Result<std::span<uint8_t>> bytes = store.Pin(allocated.value);
      ASSERT_TRUE(bytes.ok()) << bytes.status.detail;
      for (int32_t y = 0; y < kHeight; ++y) {
        for (int32_t x = 0; x < kWidth; ++x) {
          const uint8_t v = TexturedLuma(x, y);
          uint8_t* px = bytes.value.data() + static_cast<size_t>(y) * allocated.value.stride +
                        static_cast<size_t>(x) * (format == PixelFormat::RGBA8 ? 4 : 1);
          px[0] = v;
          if (format == PixelFormat::RGBA8) {
            px[1] = v;
            px[2] = v;
            px[3] = 255;
          }
        }
      }
      EXPECT_TRUE(store.Release(allocated.value).ok());
    }

    const auto pixels = [&] {
      const Result<std::span<uint8_t>> bytes = store.Pin(allocated.value);
      EXPECT_TRUE(bytes.ok()) << bytes.status.detail;
      EXPECT_TRUE(store.Release(allocated.value).ok());
      return std::vector<uint8_t>(bytes.value.begin(), bytes.value.end());
    };
    const std::vector<uint8_t> before = pixels();
    const Result<FeatureSet> features = Engine().ExtractFeatures(allocated.value);
    ASSERT_TRUE(features.ok()) << features.status.detail;

    EXPECT_TRUE(before == pixels()) << "extraction wrote into the frame it was reading ("
                                    << (format == PixelFormat::RGBA8 ? "RGBA8" : "Gray8") << ")";
    ForgetOutputs(features.value);
    EXPECT_TRUE(store.Forget(allocated.value).ok());
  }
}

TEST_P(Extraction, ReadingASpilledFrameLeavesItInTheHeap) {
  // A pin brings a spilled frame back into the heap and it stays there, so extracting across a
  // sphere of cold frames fills the heap a frame at a time. Cooling it again is up to the caller,
  // who knows whether it is still wanted.
  FakeSpillSink sink;
  MemoryFrameStoreAccess spilling{1 << 24, &sink};
  const Result<FrameRef> frame = spilling.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(frame.ok()) << frame.status.detail;
  {
    const Result<std::span<uint8_t>> bytes = spilling.Pin(frame.value);
    ASSERT_TRUE(bytes.ok()) << bytes.status.detail;
    for (size_t at = 0; at < bytes.value.size(); ++at) {
      bytes.value[at] = static_cast<uint8_t>(TexturedLuma(static_cast<int32_t>(at / 4) % kWidth,
                                                          static_cast<int32_t>(at / 4) / kWidth));
    }
    EXPECT_TRUE(spilling.Release(frame.value).ok());
  }
  ASSERT_TRUE(spilling.Demote(frame.value, Residency::Spilled).ok());
  const Result<Residency> cold = spilling.ResidencyOf(frame.value);
  ASSERT_TRUE(cold.ok());
  ASSERT_EQ(cold.value, Residency::Spilled) << "the fixture did not manage to cool the frame";

  FeatureRegistrationEngine engine{spilling, GetParam()};
  const Result<FeatureSet> features = engine.ExtractFeatures(frame.value);
  ASSERT_TRUE(features.ok()) << features.status.detail;

  const Result<Residency> after = spilling.ResidencyOf(frame.value);
  ASSERT_TRUE(after.ok());
  // And not `HeapPinned`, which a leaked pin would leave.
  EXPECT_EQ(after.value, Residency::HeapUnpinned)
      << "if this ever comes back Spilled, the contract comment on FeatureSet is the thing to fix";
  if (features.value.count > 0) {
    EXPECT_TRUE(spilling.Forget(features.value.descriptors).ok());
    EXPECT_TRUE(spilling.Forget(features.value.keypoints).ok());
  }
}

TEST_P(Extraction, RefusesAStoreThatHandsBackFewerBytesThanItWasAskedFor) {
  // A store one row short keeps `stride == width`, so only the check of the size sees it. Without
  // that check the copy runs off the end of the frame.
  const FrameRef source = Textured();
  const Result<std::span<uint8_t>> bytes = store.Pin(source);
  ASSERT_TRUE(bytes.ok()) << bytes.status.detail;

  PaddingFrameStore shorting{1 << 24, PaddingFrameStore::Lie::ShortRows};
  const Result<FrameRef> copied = shorting.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(copied.ok()) << copied.status.detail;
  {
    const Result<std::span<uint8_t>> into = shorting.Pin(copied.value);
    ASSERT_TRUE(into.ok()) << into.status.detail;
    std::memcpy(into.value.data(), bytes.value.data(),
                std::min(into.value.size(), bytes.value.size()));
    EXPECT_TRUE(shorting.Release(copied.value).ok());
  }
  EXPECT_TRUE(store.Release(source).ok());

  const Result<FeatureSet> refused =
      FeatureRegistrationEngine{shorting, GetParam()}.ExtractFeatures(copied.value);
  ASSERT_FALSE(refused.ok()) << "a short frame was copied into as though it were the right size";
  EXPECT_EQ(refused.status.code, StatusCode::Internal) << refused.status.detail;
  // A failure here may be an abort with no `[ FAILED ]` line, and the tests after it do not run.
}

INSTANTIATE_TEST_SUITE_P(AkazeAndSift, StrongestKept,
                         ::testing::Values(FeatureDetector::Akaze, FeatureDetector::Sift));
INSTANTIATE_TEST_SUITE_P(Orb, SpreadKept, ::testing::Values(FeatureDetector::Orb));

INSTANTIATE_TEST_SUITE_P(EveryDetector, Extraction, ::testing::ValuesIn(kAllFeatureDetectors),
                         [](const ::testing::TestParamInfo<FeatureDetector>& info) {
                           switch (info.param) {
                             case FeatureDetector::Orb:
                               return "Orb";
                             case FeatureDetector::Akaze:
                               return "Akaze";
                             case FeatureDetector::Sift:
                               return "Sift";
                             case FeatureDetector::Count:
                               break;
                           }
                           return "Unknown";
                         });

TEST_P(Extraction, TheTexturedFrameHasNoTwoTilesAlike) {
  // What `Textured()` is for: on a texture that repeats, a wrong match scores as a right one. Read
  // from the frame it paints.
  const FrameRef frame = Textured();
  const Result<std::span<uint8_t>> pinned = store.Pin(frame);
  ASSERT_TRUE(pinned.ok()) << pinned.status.detail;

  std::vector<std::vector<uint8_t>> tiles;
  for (int32_t ty = 0; ty < kHeight / kTile; ++ty) {
    for (int32_t tx = 0; tx < kWidth / kTile; ++tx) {
      std::vector<uint8_t> tile;
      tile.reserve(static_cast<size_t>(kTile) * kTile);
      for (int32_t j = 0; j < kTile; ++j) {
        for (int32_t i = 0; i < kTile; ++i) {
          const size_t at = static_cast<size_t>(ty * kTile + j) * frame.stride +
                            static_cast<size_t>(tx * kTile + i) * 4;
          tile.push_back(
              pinned.value[at]);  // the red channel; the painter writes luma to all three
        }
      }
      for (const std::vector<uint8_t>& earlier : tiles) {
        EXPECT_NE(earlier, tile) << "tile (" << tx << ", " << ty << ") repeats an earlier tile";
      }
      tiles.push_back(std::move(tile));
    }
  }
  EXPECT_EQ(tiles.size(), static_cast<size_t>((kWidth / kTile) * (kHeight / kTile)));
  EXPECT_TRUE(store.Release(frame).ok());
}

// The singular values grow with the number of matches, and the shape they describe does not. The
// search fits both a drawn pair and a refit of many.
TEST(Degeneracy, ScalingEveryBearingSetTheSameWayDoesNotChangeTheAnswer) {
  // A few bearings a few degrees apart, and then twenty times as many.
  const double largest = 2.9;
  const double second = 0.04;
  EXPECT_TRUE(BearingsSpanAPlane(largest, second));
  EXPECT_TRUE(BearingsSpanAPlane(largest * 20.0, second * 20.0));

  // Bearings on one line, where the second axis is a rounding error and the turn about it is free.
  EXPECT_FALSE(BearingsSpanAPlane(3.0, 3.0 * 1e-12));
  EXPECT_FALSE(BearingsSpanAPlane(60.0, 60.0 * 1e-12));
  EXPECT_FALSE(BearingsSpanAPlane(60.0, 6e-9));

  // Nothing to fit.
  EXPECT_FALSE(BearingsSpanAPlane(0.0, 0.0));
}

// Worked by hand from `ceil(log(1 - 0.99) / log(1 - w^2))`, for two matches that both have to be right.
TEST(SampleBudget, TheDrawsAreTheOnesNinetyNinePercentConfidenceNeeds) {
  EXPECT_EQ(RansacSampleBudget(1.0 / 3.0), 40);
  EXPECT_EQ(RansacSampleBudget(0.4), 27);
  EXPECT_EQ(RansacSampleBudget(0.5), 17);
  EXPECT_EQ(RansacSampleBudget(0.9), 3);
}

// The two ends the search hands it: it opens with nothing found, and can end with everything agreeing.
TEST(SampleBudget, BelowTheGateItAsksForTheGateAndAboveEverythingItAsksForNothing) {
  EXPECT_EQ(RansacSampleBudget(0.0), RansacSampleBudget(1.0 / 3.0));
  EXPECT_EQ(RansacSampleBudget(2.0 / 150.0), RansacSampleBudget(1.0 / 3.0));
  EXPECT_EQ(RansacSampleBudget(1.0), 0);
}

TEST(DetectorCoverage, AValueThatIsNotADetectorIsRefusedRatherThanBuilt) {
  // `FeatureDetector::Count` is not a detector. It is there so that the list of them can be held to
  // the enum's size.
  MemoryFrameStoreAccess store{1 << 20};
  const Result<FrameRef> allocated = store.Allocate(64, 64, PixelFormat::RGBA8);
  ASSERT_TRUE(allocated.ok()) << allocated.status.detail;

  FeatureRegistrationEngine engine{store, FeatureDetector::Count};
  const Result<FeatureSet> features = engine.ExtractFeatures(allocated.value);
  EXPECT_FALSE(features.ok()) << "a value that names no detector must not produce features";
  EXPECT_EQ(features.status.code, StatusCode::Unsupported);

  const Result<Residency> residency = store.ResidencyOf(allocated.value);
  ASSERT_TRUE(residency.ok());
  EXPECT_EQ(residency.value, Residency::HeapUnpinned) << "the refused extraction left it pinned";
  EXPECT_TRUE(store.Forget(allocated.value).ok());
}

TEST(DetectorDefaults, TheAkazeParametersCopiedFromOpenCvAreStillOpenCvs) {
  // `Make()` restates these because the cap is AKAZE's last argument. If OpenCV changes a default,
  // this fails and names it. `max_points` is the one this project overrides.
  const cv::Ptr<cv::AKAZE> theirs = cv::AKAZE::create();
  ASSERT_TRUE(theirs);
  EXPECT_EQ(theirs->getDescriptorType(), cv::AKAZE::DESCRIPTOR_MLDB);
  EXPECT_EQ(theirs->getDescriptorSize(), 0);
  EXPECT_EQ(theirs->getDescriptorChannels(), 3);
  EXPECT_FLOAT_EQ(theirs->getThreshold(), 0.001F);
  EXPECT_EQ(theirs->getNOctaves(), 4);
  EXPECT_EQ(theirs->getNOctaveLayers(), 4);
  EXPECT_EQ(theirs->getDiffusivity(), cv::KAZE::DIFF_PM_G2);
}

}  // namespace
}  // namespace sphanorama
