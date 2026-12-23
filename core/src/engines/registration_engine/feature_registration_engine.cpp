#include "engines/registration_engine/feature_registration_engine.h"

#include <opencv2/core.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <exception>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <numbers>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "utilities/camera_model.h"
#include "utilities/pixel_format.h"
#include "utilities/quaternion.h"
#include "utilities/rotation_averaging.h"

namespace sphanorama {
namespace {

// Offset by one so that a `FeatureSet` nobody stamped keeps `extractor == 0` and is refused rather
// than colliding with the first enumerator.
constexpr int32_t ExtractorIdentity(FeatureDetector detector) {
  return static_cast<int32_t>(detector) + 1;
}

// Zero means unstamped, and nothing where the enumerators are declared says they start at zero.
static_assert([] {
  for (const FeatureDetector detector : kAllFeatureDetectors) {
    if (ExtractorIdentity(detector) == 0) return false;
  }
  return true;
}(), "a detector's identity came out zero, which types.h reserves for a set nobody stamped");

constexpr const char* kComponent = "FeatureRegistrationEngine";

// x and y as two float32s. The smallest thing a matcher needs, and the reason the keypoint frame
// exists separately from the descriptor frame: their row widths differ per detector.
constexpr int32_t kKeypointBytes = 8;

// How a format carries its luma, and the one place that is decided.
enum class LumaKind { None, Planar, FourChannel };

LumaKind LumaKindOf(PixelFormat format) {
  switch (format) {
    case PixelFormat::Gray8:
    case PixelFormat::NV12:
    case PixelFormat::I420:
      // All three lead with a full-resolution luma plane, which is all a detector reads.
      return LumaKind::Planar;
    case PixelFormat::RGBA8:
    case PixelFormat::BGRA8:
      return LumaKind::FourChannel;
    default:
      return LumaKind::None;
  }
}

bool HasReadableLuma(PixelFormat format) { return LumaKindOf(format) != LumaKind::None; }

// How many grey levels a corner has to stand out by. OpenCV's own 20 finds nothing on a carpet or a
// painted wall, whose marks are about ten levels apart; a frame's noise is about two.
constexpr int kOrbFastThreshold = 7;
// How many corners ORB is asked for, of which `SpreadOverTheFrame` keeps the cap. ORB cuts every
// level of its pyramid by strength alone, so a faint corner has to outlast that cut to be there to
// choose. A bare office places 24 of its 32 frames at four times the cap, 29 at ten and 29 at forty.
constexpr int kOrbCandidates = 10 * kMaxFeaturesPerFrame;

cv::Ptr<cv::Feature2D> Make(FeatureDetector detector) {
  switch (detector) {
    case FeatureDetector::Orb: {
      cv::Ptr<cv::ORB> orb = cv::ORB::create(kOrbCandidates);
      orb->setFastThreshold(kOrbFastThreshold);
      return orb;
    }
    case FeatureDetector::Sift:
      return cv::SIFT::create(kMaxFeaturesPerFrame);
    case FeatureDetector::Akaze:
      // The cap is AKAZE's last parameter, so every default before it has to be restated. They are
      // OpenCV's own, copied from the declaration rather than chosen here.
      return cv::AKAZE::create(cv::AKAZE::DESCRIPTOR_MLDB, 0, 3, 0.001f, 4, 4, cv::KAZE::DIFF_PM_G2,
                               kMaxFeaturesPerFrame);
    case FeatureDetector::Count:
      // Not a detector — the header says why it exists. Answering null here sends it down the
      // "no such detector" refusal that already existed, rather than inventing a second one.
      break;
  }
  return {};
}

// Bytes one pixel takes in the row this engine reads: from `LumaKindOf`, so that the bounds are checked
// at the width the read steps by.
int64_t LumaRowBytesPerPixel(PixelFormat format) {
  switch (LumaKindOf(format)) {
    case LumaKind::FourChannel:
      return 4;
    case LumaKind::Planar:
      return 1;
    case LumaKind::None:
      break;
  }
  return 0;
}

// The luma plane as a single-channel Mat, without copying where the layout already allows it.
cv::Mat LumaOf(const FrameRef& frame, std::span<uint8_t> bytes, size_t stride) {
  switch (LumaKindOf(frame.format)) {
    case LumaKind::Planar:
      return cv::Mat(frame.height, frame.width, CV_8UC1, bytes.data(), stride);
    case LumaKind::FourChannel: {
      const cv::Mat colour(frame.height, frame.width, CV_8UC4, bytes.data(), stride);
      cv::Mat grey;
      cv::cvtColor(colour, grey,
                   frame.format == PixelFormat::RGBA8 ? cv::COLOR_RGBA2GRAY : cv::COLOR_BGRA2GRAY);
      return grey;
    }
    case LumaKind::None:
      // Refused by `Extract` before the frame is pinned.
      break;
  }
  return {};
}

// A frame this engine allocated, forgotten again unless the extraction commits it. A destructor, because
// OpenCV throws past every `return` an error path is made of.
class OwnedFrame {
 public:
  OwnedFrame(IFrameStoreAccess& frames, const FrameRef& frame) : frames_(frames), frame_(frame) {}
  ~OwnedFrame() {
    if (pinned_) (void)frames_.Release(frame_);
    if (!committed_) (void)frames_.Forget(frame_);
  }
  OwnedFrame(const OwnedFrame&) = delete;
  OwnedFrame& operator=(const OwnedFrame&) = delete;

  Result<std::span<uint8_t>> Pin() {
    Result<std::span<uint8_t>> pinned = frames_.Pin(frame_);
    if (pinned.ok()) pinned_ = true;
    return pinned;
  }

  /** Keep it: the caller owns it from here, and is the one that must `Forget` it. */
  void Commit() { committed_ = true; }

  const FrameRef& ref() const { return frame_; }

 private:
  IFrameStoreAccess& frames_;
  FrameRef frame_;
  bool pinned_ = false;
  bool committed_ = false;
};

// Rows of `found`, strongest first; equal responses keep the order the detector found them in, which
// `FeatureSet` promises.
std::vector<size_t> StrongestFirst(const std::vector<cv::KeyPoint>& found) {
  std::vector<size_t> order(found.size());
  std::iota(order.begin(), order.end(), size_t{0});
  std::stable_sort(order.begin(), order.end(),
                   [&found](size_t a, size_t b) { return found[a].response > found[b].response; });
  return order;
}

// The frame is dealt out as this many cells each way. A cell is then five to eight degrees of a
// phone's frame, which is smaller than the bare stretches between the things in a room.
constexpr int kSpreadCells = 8;

/**
 * At most the cap out of `found`: the strongest corner of every cell of the frame, then the second
 * strongest of every cell, and so on.
 *
 * The strongest corners of a frame crowd onto whatever in it has the most contrast. A neighbour that
 * does not hold that one thing shares nothing with the frame, and a rotation fitted to one crowded
 * patch is loose about the patch.
 */
std::vector<cv::KeyPoint> SpreadOverTheFrame(const std::vector<cv::KeyPoint>& found,
                                             cv::Size frame) {
  const auto cellAlong = [](float at, int length) {
    return std::clamp(static_cast<int>(at * kSpreadCells / static_cast<float>(length)), 0,
                      kSpreadCells - 1);
  };
  const std::vector<size_t> strongest = StrongestFirst(found);
  std::array<int, kSpreadCells * kSpreadCells> dealt{};
  // A corner's place in its own cell, then its place in the frame.
  std::vector<std::pair<int, size_t>> turns;
  turns.reserve(strongest.size());
  for (size_t place = 0; place < strongest.size(); ++place) {
    const cv::Point2f at = found[strongest[place]].pt;
    const int cell = cellAlong(at.y, frame.height) * kSpreadCells + cellAlong(at.x, frame.width);
    turns.emplace_back(dealt[static_cast<size_t>(cell)]++, place);
  }
  std::sort(turns.begin(), turns.end());
  turns.resize(std::min(turns.size(), static_cast<size_t>(kMaxFeaturesPerFrame)));

  // Back in the order they were found in, which is what decides between equal responses.
  std::vector<size_t> kept;
  kept.reserve(turns.size());
  for (const auto& [turn, place] : turns) kept.push_back(strongest[place]);
  std::sort(kept.begin(), kept.end());
  std::vector<cv::KeyPoint> spread;
  spread.reserve(kept.size());
  for (const size_t at : kept) spread.push_back(found[at]);
  return spread;
}

}  // namespace

Result<FeatureSet> FeatureRegistrationEngine::Extract(const FrameRef& frame) {
  if (!HasReadableLuma(frame.format)) {
    return Err<FeatureSet>(StatusCode::Unsupported, kComponent,
                           "this frame has no luma plane to read; an encoded frame needs decoding "
                           "before features can be found in it");
  }
  if (frame.width <= 0 || frame.height <= 0) {
    return Err<FeatureSet>(StatusCode::InvalidArgument, kComponent, "a frame with no pixels");
  }

  Result<std::span<uint8_t>> pinned = frames_.Pin(frame);
  if (!pinned.ok()) return pinned.status;

  // Released on every path out, failures and exceptions included. Pin promises the mapping until
  // Release, and an engine that kept one would pin a frame per extraction until the session ended.
  struct Unpin {
    IFrameStoreAccess& frames;
    const FrameRef& frame;
    ~Unpin() { (void)frames.Release(frame); }
  } unpin{frames_, frame};

  // A `FrameRef` is the caller's account of a frame, and the store finds the frame by its id alone. So
  // what the handle claims is checked against what the store handed over, in int64, since an int32
  // width times four can overflow.
  const int64_t bytesPerPixel = LumaRowBytesPerPixel(frame.format);
  const int64_t rowBytes = static_cast<int64_t>(frame.width) * bytesPerPixel;
  const int64_t stride = frame.stride > 0 ? frame.stride : rowBytes;
  if (stride < rowBytes) {
    // In bounds, but rows that overlap are not a frame anybody allocated.
    return Err<FeatureSet>(StatusCode::InvalidArgument, kComponent,
                           "this frame's stride is narrower than one row of it");
  }
  const int64_t held = static_cast<int64_t>(pinned.value.size());
  // Asked by division, because it is the product that can overflow.
  const int64_t rows = static_cast<int64_t>(frame.height) - 1;
  if (rows > 0) {
    // `rows * stride + rowBytes <= held`, without forming the product. A row wider than the whole frame
    // makes the right side negative, and is refused by it too.
    if (stride > (held - rowBytes) / rows) {
      return Err<FeatureSet>(StatusCode::InvalidArgument, kComponent,
                             "this frame claims more pixels than the store is holding for it");
    }
  } else if (rowBytes > held) {
    return Err<FeatureSet>(StatusCode::InvalidArgument, kComponent,
                           "this frame claims more pixels than the store is holding for it");
  }
  // A planar frame holds chroma after its luma, so rows that fit the bytes can still run past the picture.
  if (BytesPerPixel(frame.format) <= 0) {
    // `FrameByteSize` counts packed bytes, so a stride wider than the width would buy room for rows of
    // chroma. No store pads planar rows, but a stride can be read from a saved session.
    if (stride != rowBytes) {
      return Err<FeatureSet>(StatusCode::InvalidArgument, kComponent,
                             "a planar frame's rows must be packed; this one claims a stride wider "
                             "than its width, which would hide chroma behind the claim");
    }
    const int64_t whole = FrameByteSize(frame.width, frame.height, frame.format);
    if (whole <= 0 || whole > held) {
      return Err<FeatureSet>(StatusCode::InvalidArgument, kComponent,
                             "this frame claims more rows of picture than the store is holding for "
                             "it; the bytes past the luma plane are chroma");
    }
  }

  const cv::Mat luma = LumaOf(frame, pinned.value, static_cast<size_t>(stride));

  cv::Ptr<cv::Feature2D> detector = Make(detector_);
  if (!detector) {
    return Err<FeatureSet>(StatusCode::Unsupported, kComponent, "no such detector");
  }

  std::vector<cv::KeyPoint> keypoints;
  cv::Mat descriptors;
  if (detector_ == FeatureDetector::Orb) {
    // Described after the cut, so the corners it drops are not paid for.
    detector->detect(luma, keypoints);
    keypoints = SpreadOverTheFrame(keypoints, luma.size());
    detector->compute(luma, keypoints, descriptors);
  } else {
    detector->detectAndCompute(luma, cv::noArray(), keypoints, descriptors);
  }

  // Cut here as well as asked for, because no detector keeps to what it is asked: `retainBest` keeps
  // everything tied with the last of its selection, and SIFT answers 740 on a ruled frame for 500.
  std::vector<size_t> order = StrongestFirst(keypoints);
  if (order.size() > static_cast<size_t>(kMaxFeaturesPerFrame)) {
    order.resize(static_cast<size_t>(kMaxFeaturesPerFrame));
  }

  FeatureSet features;
  features.frame = frame.id;
  features.width = frame.width;
  features.height = frame.height;
  features.count = static_cast<int32_t>(order.size());
  features.extractor = ExtractorIdentity(detector_);

  // Nothing is allocated for nothing, so there is nothing for the caller to forget.
  if (features.count == 0) return Ok(features);

  // `cv::Mat::ptr` checks its row in a debug build only, and the loop below asks for one a keypoint.
  if (descriptors.rows < static_cast<int>(keypoints.size())) {
    return Err<FeatureSet>(StatusCode::Internal, kComponent,
                           "the detector returned fewer descriptors than keypoints");
  }

  const int32_t descriptorBytes =
      static_cast<int32_t>(static_cast<size_t>(descriptors.cols) * descriptors.elemSize());

  Result<FrameRef> descriptorAllocation =
      frames_.Allocate(descriptorBytes, features.count, PixelFormat::Gray8);
  if (!descriptorAllocation.ok()) return descriptorAllocation.status;
  OwnedFrame descriptorFrame{frames_, descriptorAllocation.value};

  Result<FrameRef> keypointAllocation =
      frames_.Allocate(kKeypointBytes, features.count, PixelFormat::Gray8);
  if (!keypointAllocation.ok()) return keypointAllocation.status;
  OwnedFrame keypointFrame{frames_, keypointAllocation.value};

  Result<std::span<uint8_t>> descriptorSpan = descriptorFrame.Pin();
  if (!descriptorSpan.ok()) return descriptorSpan.status;
  Result<std::span<uint8_t>> keypointSpan = keypointFrame.Pin();
  if (!keypointSpan.ok()) return keypointSpan.status;

  // The store promises neither the size nor the packing asked for, and the loop below writes by both.
  const size_t descriptorNeeded =
      static_cast<size_t>(features.count) * static_cast<size_t>(descriptorBytes);
  const size_t keypointNeeded = static_cast<size_t>(features.count) * kKeypointBytes;
  if (descriptorSpan.value.size() < descriptorNeeded ||
      keypointSpan.value.size() < keypointNeeded) {
    return Err<FeatureSet>(StatusCode::Internal, kComponent,
                           "the store returned a frame smaller than the one asked for");
  }
  if (descriptorFrame.ref().stride != descriptorBytes ||
      keypointFrame.ref().stride != kKeypointBytes) {
    return Err<FeatureSet>(StatusCode::Internal, kComponent,
                           "the store padded the rows of a frame these descriptors must be packed "
                           "into");
  }

  for (int32_t row = 0; row < features.count; ++row) {
    // Through `order`, so a descriptor stays with its keypoint.
    const size_t from = order[static_cast<size_t>(row)];
    const size_t descriptorRowBytes = static_cast<size_t>(descriptorBytes);
    std::memcpy(descriptorSpan.value.data() + static_cast<size_t>(row) * descriptorRowBytes,
                descriptors.ptr(static_cast<int>(from)), descriptorRowBytes);
    const float xy[2] = {keypoints[from].pt.x, keypoints[from].pt.y};
    std::memcpy(keypointSpan.value.data() + static_cast<size_t>(row) * kKeypointBytes, xy,
                sizeof(xy));
  }

  features.descriptors = descriptorFrame.ref();
  features.keypoints = keypointFrame.ref();
  descriptorFrame.Commit();
  keypointFrame.Commit();
  return Ok(features);
}

Result<FeatureSet> FeatureRegistrationEngine::ExtractFeatures(const FrameRef& frame) {
  // OpenCV reports what it will not do by throwing, and this is the one file of the core built to catch
  // it (ADR 0047). `Extract` refuses what is known with a reason. This is for the rest, which can only
  // be `Internal`. A throw that is not a `std::exception` is left to crash, since nothing can be said of
  // it.
  try {
    return Extract(frame);
  } catch (const cv::Exception& e) {
    return Err<FeatureSet>(StatusCode::Internal, kComponent,
                           std::string("OpenCV refused this frame: ") + e.what());
  } catch (const std::exception& e) {
    return Err<FeatureSet>(StatusCode::Internal, kComponent,
                           std::string("feature extraction failed: ") + e.what());
  }
}

namespace {

// A frame this call was handed, pinned for the length of it and given back, and never forgotten: it is
// the caller's, who may estimate the same pair again.
class BorrowedFrame {
 public:
  BorrowedFrame(IFrameStoreAccess& frames, const FrameRef& frame) : frames_(frames), frame_(frame) {}
  ~BorrowedFrame() {
    if (pinned_) (void)frames_.Release(frame_);
  }
  BorrowedFrame(const BorrowedFrame&) = delete;
  BorrowedFrame& operator=(const BorrowedFrame&) = delete;

  Result<std::span<uint8_t>> Pin() {
    Result<std::span<uint8_t>> pinned = frames_.Pin(frame_);
    if (pinned.ok()) pinned_ = true;
    return pinned;
  }

 private:
  IFrameStoreAccess& frames_;
  FrameRef frame_;
  bool pinned_ = false;
};

/**
 * The direction a keypoint names, or none: `Unproject` refuses rather than guessing (ADR 0046).
 *
 * A refused row is marked and not left out, because the matcher indexes these by descriptor row. One left
 * out moves every match after it onto another feature. It happens under a real lens: one of 78 degrees
 * with `k1 = -0.20` refuses 4.5% of its own frame's pixels, and one of 100 degrees with `k1 = -0.35`
 * refuses 66.8%.
 *
 * OpenCV's keypoints and this camera model differ by half a pixel in each axis, which is left as it is.
 * ADR 0061 has what correcting it does to every accuracy figure.
 */
struct Bearing {
  Vec3 direction;
  Pixel pixel;
  bool usable = false;
};

/** A rotation as a matrix, so the prior can be scored by the same code path as a sampled one. */
cv::Matx33d RotationMatrix(const Quat& q) {
  // Through `Normalize` rather than a sum of squares written here: the prior was admitted by
  // `IsUsableRotation`, which reads `Norm`, and a second norm spelled differently disagrees with it
  // just below the ceiling. A plain sum overflowed there, the seed became exactly the identity, and
  // a prior far outside the bound was answered instead of refused.
  const Quat unit = Normalize(q);
  const double w = unit.w, x = unit.x, y = unit.y, z = unit.z;
  return cv::Matx33d(1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w),
                     2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
                     2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y));
}

Quat FromMatrix(const cv::Matx33d& r) {
  // Shepperd's method by the largest denominator, rather than the textbook `w`-first form: taking
  // the square root of a near-zero `1 + trace` loses most of the mantissa for rotations near a half
  // turn, which a ring of frames reaches.
  const double trace = r(0, 0) + r(1, 1) + r(2, 2);
  Quat q{};
  if (trace > 0.0) {
    const double s = std::sqrt(trace + 1.0) * 2.0;
    q.w = 0.25 * s;
    q.x = (r(2, 1) - r(1, 2)) / s;
    q.y = (r(0, 2) - r(2, 0)) / s;
    q.z = (r(1, 0) - r(0, 1)) / s;
  } else if (r(0, 0) > r(1, 1) && r(0, 0) > r(2, 2)) {
    const double s = std::sqrt(1.0 + r(0, 0) - r(1, 1) - r(2, 2)) * 2.0;
    q.w = (r(2, 1) - r(1, 2)) / s;
    q.x = 0.25 * s;
    q.y = (r(0, 1) + r(1, 0)) / s;
    q.z = (r(0, 2) + r(2, 0)) / s;
  } else if (r(1, 1) > r(2, 2)) {
    const double s = std::sqrt(1.0 + r(1, 1) - r(0, 0) - r(2, 2)) * 2.0;
    q.w = (r(0, 2) - r(2, 0)) / s;
    q.x = (r(0, 1) + r(1, 0)) / s;
    q.y = 0.25 * s;
    q.z = (r(1, 2) + r(2, 1)) / s;
  } else {
    const double s = std::sqrt(1.0 + r(2, 2) - r(0, 0) - r(1, 1)) * 2.0;
    q.w = (r(1, 0) - r(0, 1)) / s;
    q.x = (r(0, 2) + r(2, 0)) / s;
    q.y = (r(1, 2) + r(2, 1)) / s;
    q.z = 0.25 * s;
  }
  return q;
}

/**
 * The rotation carrying `from` onto `to`, in the least-squares sense — Kabsch by SVD.
 *
 * Returns false when the set is degenerate: fewer than two bearings, or bearings so nearly parallel
 * that the covariance is rank-deficient and the rotation about their common axis is unconstrained.
 * A rotation fitted to a degenerate set is not a bad estimate, it is an arbitrary one, and the
 * difference matters because the caller cannot tell them apart from the quaternion.
 */
bool KabschRotation(const std::vector<Vec3>& from, const std::vector<Vec3>& to, cv::Matx33d* out) {
  if (from.size() < 2 || from.size() != to.size()) return false;
  cv::Matx33d covariance = cv::Matx33d::zeros();
  for (size_t at = 0; at < from.size(); ++at) {
    const Vec3& f = from[at];
    const Vec3& t = to[at];
    covariance += cv::Matx33d(t.x * f.x, t.x * f.y, t.x * f.z,
                              t.y * f.x, t.y * f.y, t.y * f.z,
                              t.z * f.x, t.z * f.y, t.z * f.z);
  }
  cv::Matx33d u, vt;
  cv::Matx31d w;
  cv::SVD::compute(covariance, w, u, vt);
  // Two bearings span a plane, so the third singular value is legitimately zero there; it is the
  // *second* going to zero that means the bearings are parallel and the fit is unconstrained.
  if (!BearingsSpanAPlane(w(0, 0), w(1, 0))) return false;
  cv::Matx33d r = u * vt;
  if (cv::determinant(r) < 0) {
    // A reflection fits the points as well as a rotation does and is not one. Flipping the sign of
    // the column matched to the smallest singular value is the least-damaging repair.
    cv::Matx33d flip = cv::Matx33d::eye();
    flip(2, 2) = -1;
    r = u * flip * vt;
  }
  *out = r;
  return true;
}

Vec3 Rotate(const cv::Matx33d& r, const Vec3& v) {
  return Vec3{r(0, 0) * v.x + r(0, 1) * v.y + r(0, 2) * v.z,
              r(1, 0) * v.x + r(1, 1) * v.y + r(1, 2) * v.z,
              r(2, 0) * v.x + r(2, 1) * v.y + r(2, 2) * v.z};
}

// Lowe's own. Tuned here, it would be fitted to a few synthetic scenes.
constexpr double kLoweRatio = 0.75;
// Two matches determine a rotation, and any two agree with the one they determine. This is how many have
// to agree before that says anything, and so also the fewest worth searching.
constexpr size_t kMinimumCorrespondences = 8;
// More than a fit needs to settle. A match going back and forth across the gate could keep one from it.
constexpr int kMostRefits = 10;
// How far from where a rotation puts it a match may lie and still agree with it. In degrees, because a
// thing a little too near, a lens a little wrong and a detector's own scatter are all angles: a gate
// in pixels is twice as tight on a frame with twice the pixels. This is three pixels of a frame 640
// across.
constexpr double kInlierDeg = 0.35;
/**
 * The share of correspondences that must agree before an answer is `accepted` (ADR 0056).
 *
 * A wrong match lands within the gate by chance once in ten thousand, so any share at all is structure
 * and not luck. The right rotation of a ring's pairs draws between 0.08 and 0.38 of them, by detector.
 * A fifth lets by the pairs a detector registers well and declines the ones where nine matches in ten
 * are wrong. It is not what stops a lookalike, which can gather a majority: the prior's bound is.
 *
 * It is also the floor of the search's budget, so lowering it makes every hard pair slower: see
 * `RansacSampleBudget`.
 */
constexpr double kInlierFraction = 0.2;
// How sure the search is of having drawn two matches that are both right, for a pair at the gate.
constexpr double kRansacConfidence = 0.99;
// How far the pixels may turn a pair from what the sensor said. Two things that look alike are often a
// planned cell apart, about 36 degrees, and a frame matched from one to the other fits its pixels as
// well as the right turn does, so only the sensor can tell them apart.
//
// What has to be let by is less than half of that. Over the few seconds between two neighbouring
// cells the fused heading follows a quarter of what a bent compass says, five degrees of twenty. A
// lens guessed a tenth short adds four, and a phone swung 20 cm out in a small room four to seven. All
// of it at once can lose a pair, which leaves a seam where a wrong pair bends the sphere.
constexpr double kPriorBoundDeg = 15.0;

// The keypoint rows of a set as directions, one for every row.
Result<std::vector<Bearing>> ReadBearings(const FeatureSet& set, std::span<uint8_t> rows,
                                          const Intrinsics& lens) {
  // The frame's own stride, since a store may pad its rows.
  const int64_t pitch = set.keypoints.stride > 0 ? set.keypoints.stride : kKeypointBytes;
  if (pitch < kKeypointBytes) {
    return Err<std::vector<Bearing>>(StatusCode::InvalidArgument, kComponent,
                                     "the keypoint frame's stride is narrower than one row");
  }
  // By division, because the product can wrap where `size_t` is 32 bits.
  if (set.count > 0 && static_cast<int64_t>(rows.size()) / pitch < set.count) {
    return Err<std::vector<Bearing>>(StatusCode::InvalidArgument, kComponent,
                                     "the keypoint frame holds fewer bytes than its own row count "
                                     "needs");
  }
  std::vector<Bearing> bearings(static_cast<size_t>(set.count));
  for (int32_t row = 0; row < set.count; ++row) {
    float xy[2] = {0, 0};
    std::memcpy(xy, rows.data() + static_cast<size_t>(row) * static_cast<size_t>(pitch),
                sizeof(xy));
    const Pixel pixel{static_cast<double>(xy[0]), static_cast<double>(xy[1])};
    // The shape the set names decides which way round the lens reads it (ADR 0082), so a keypoint
    // past that frame's edge was found in another frame, read the wrong way round.
    if (!(pixel.x >= 0.0 && pixel.x <= set.width && pixel.y >= 0.0 && pixel.y <= set.height)) {
      return Err<std::vector<Bearing>>(StatusCode::InvalidArgument, kComponent,
                                       "a keypoint lies outside the frame its set names");
    }
    const UnprojectedDirection unprojected = Unproject(lens, pixel);
    bearings[static_cast<size_t>(row)] =
        Bearing{unprojected.direction, pixel, unprojected.valid};
  }
  return Ok(std::move(bearings));
}

// What one descriptor element is. Said of the detector and not read off the row's width, which does not
// tell: KAZE writes 256 bytes of floats. Right only for sets this engine wrote, and `extractor` refuses
// the rest (ADR 0058).
int DescriptorType(FeatureDetector detector) {
  switch (detector) {
    case FeatureDetector::Sift:
      return CV_32F;
    case FeatureDetector::Orb:
    case FeatureDetector::Akaze:
    case FeatureDetector::Count:
      break;
  }
  return CV_8U;
}

/** The descriptor rows as a `cv::Mat` over the pinned bytes — a view, copied by nothing. */
Result<cv::Mat> ReadDescriptors(const FeatureSet& set, std::span<uint8_t> rows, int type) {
  if (set.count <= 0 || rows.empty()) {
    return Err<cv::Mat>(StatusCode::InvalidArgument, kComponent, "no descriptor rows to read");
  }
  // The frame's own stride, since a set may name fewer rows than its frame holds. The division is for
  // a store that leaves the stride unset.
  const int64_t pitch = set.descriptors.stride > 0
                            ? set.descriptors.stride
                            : static_cast<int64_t>(rows.size() / static_cast<size_t>(set.count));
  if (pitch <= 0) {
    return Err<cv::Mat>(StatusCode::InvalidArgument, kComponent,
                        "the descriptor frame holds fewer bytes than one row per feature");
  }
  if (pitch < set.descriptors.width) {
    return Err<cv::Mat>(StatusCode::InvalidArgument, kComponent,
                        "the descriptor frame's stride is narrower than one row");
  }
  // By division, because the product can wrap where `size_t` is 32 bits.
  if (static_cast<int64_t>(rows.size()) / pitch < set.count) {
    return Err<cv::Mat>(StatusCode::InvalidArgument, kComponent,
                        "the descriptor frame holds fewer bytes than its own row count needs");
  }
  const int64_t element = static_cast<int64_t>(CV_ELEM_SIZE(type));
  if (pitch % element != 0) {
    return Err<cv::Mat>(StatusCode::InvalidArgument, kComponent,
                        "the descriptor rows are not a whole number of elements wide for the "
                        "detector that wrote them");
  }
  const int64_t columns = pitch / element;
  if (columns > std::numeric_limits<int>::max()) {
    return Err<cv::Mat>(StatusCode::InvalidArgument, kComponent,
                        "the descriptor rows are wider than OpenCV can describe");
  }
  return Ok(cv::Mat(set.count, static_cast<int>(columns), type, rows.data(),
                    static_cast<size_t>(pitch)));
}

/**
 * The rotation most of the correspondences agree on, found by RANSAC and refitted on its inliers.
 *
 * The prior is scored as one hypothesis among the sampled ones, and not descended from. So a sensor that
 * is right wins at once, and one that is wrong loses to the pixels.
 */
Result<PairwiseResult> FitRotation(const std::vector<Vec3>& from, const std::vector<Vec3>& to,
                                   const std::vector<Pixel>& source,
                                   const std::vector<Pixel>& observed, const Quat& prior,
                                   const Intrinsics& lens) {
  const auto residualPx = [&](const cv::Matx33d& r, size_t at) -> double {
    const ProjectedPixel landed = Project(lens, Rotate(r, from[at]));
    if (!landed.valid) return std::numeric_limits<double>::infinity();
    const double dx = landed.pixel.x - observed[at].x;
    const double dy = landed.pixel.y - observed[at].y;
    return std::sqrt(dx * dx + dy * dy);
  };
  const double near = std::cos(kInlierDeg * std::numbers::pi / 180.0);
  const auto countInliers = [&](const cv::Matx33d& r, std::vector<size_t>* keep) {
    keep->clear();
    for (size_t at = 0; at < from.size(); ++at) {
      const Vec3 landed = Rotate(r, from[at]);
      if (landed.x * to[at].x + landed.y * to[at].y + landed.z * to[at].z >= near) {
        keep->push_back(at);
      }
    }
  };

  // A hypothesis further from the prior than the bound is not considered at all — not scored and
  // then out-voted, because the whole difficulty is that these *win* on inliers.
  const auto withinBound = [&](const cv::Matx33d& r) {
    return AngleBetween(FromMatrix(r), prior) * 180.0 / std::numbers::pi <= kPriorBoundDeg;
  };

  cv::Matx33d best = RotationMatrix(prior);
  std::vector<size_t> bestInliers;
  countInliers(best, &bestInliers);

  // The same matches and the same prior give the same rotation, so the seed is fixed. The constants are
  // Knuth's MMIX.
  uint64_t seed = 0x9E3779B97F4A7C15ULL;
  const auto next = [&seed](size_t bound) {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<size_t>((seed >> 33) % bound);
  };
  // Shrinks as the search succeeds: once a consensus of a given size is in hand, the draws needed
  // to be confident of having seen one that large are fewer, so a clean pair stops early and a
  // hard one is given the full budget the gate implies.
  int budget = RansacSampleBudget(0.0);
  std::vector<size_t> candidate;
  for (int iteration = 0; iteration < budget; ++iteration) {
    // Two different ones, so that no draw is spent on nothing.
    const size_t i = next(from.size());
    size_t j = next(from.size() - 1);
    if (j >= i) ++j;
    cv::Matx33d sampled;
    if (!KabschRotation({from[i], from[j]}, {to[i], to[j]}, &sampled)) continue;
    if (!withinBound(sampled)) continue;
    countInliers(sampled, &candidate);
    if (candidate.size() > bestInliers.size()) {
      best = sampled;
      bestInliers = candidate;
      budget = std::min(budget, RansacSampleBudget(static_cast<double>(bestInliers.size()) /
                                             static_cast<double>(from.size())));
    }
  }

  if (bestInliers.size() < kMinimumCorrespondences) {
    return Err<PairwiseResult>(StatusCode::RegistrationFailed, kComponent,
                               "no rotation was agreed on by enough correspondences: the best had " +
                                   std::to_string(bestInliers.size()));
  }

  // The least-squares fit to everything that agrees, made again until the same matches agree with it.
  // Taken even where a match at the edge of the gate falls out: what the search found carries all of
  // the scatter of the few matches it was drawn from.
  for (int again = 0; again < kMostRefits; ++again) {
    std::vector<Vec3> inFrom;
    std::vector<Vec3> inTo;
    for (const size_t at : bestInliers) {
      inFrom.push_back(from[at]);
      inTo.push_back(to[at]);
    }
    cv::Matx33d refined;
    if (!KabschRotation(inFrom, inTo, &refined)) break;
    // The pixels put the pair past the bound. What the search found is inside it only by the noise of the
    // two matches it was drawn from, and would answer with a turn that nothing says.
    if (!withinBound(refined)) {
      return Err<PairwiseResult>(StatusCode::RegistrationFailed, kComponent,
                                 "the matches that agree turn the pair too far from its prior");
    }
    countInliers(refined, &candidate);
    if (candidate.size() < kMinimumCorrespondences) break;
    best = refined;
    if (candidate == bestInliers) break;
    std::swap(bestInliers, candidate);
  }

  // Over the inliers: how tightly the rotation fits what backs it, and nothing of how much that is. Over
  // every correspondence it would be a wrong match's error, since most of them are wrong.
  std::vector<double> residuals;
  residuals.reserve(bestInliers.size());
  for (size_t at : bestInliers) residuals.push_back(residualPx(best, at));
  std::sort(residuals.begin(), residuals.end());
  const double median = residuals.empty() ? 0.0 : residuals[residuals.size() / 2];

  PairwiseResult answer{};
  answer.relativeRotation = FromMatrix(best);
  answer.inliers = static_cast<int32_t>(bestInliers.size());
  answer.correspondences = static_cast<int32_t>(from.size());
  answer.medianResidualPx = median;
  const double agreeing =
      from.empty() ? 0.0 : static_cast<double>(bestInliers.size()) / static_cast<double>(from.size());
  // The share and not the count, which the refusals above have already seen to (ADR 0056).
  answer.accepted = agreeing >= kInlierFraction;
  // The same rows `inliers` counts, so the two cannot disagree on an engine's answer (ADR 0066).
  answer.inlierMatches.reserve(bestInliers.size());
  for (size_t at : bestInliers) {
    answer.inlierMatches.push_back(
        PixelMatch{static_cast<float>(source[at].x), static_cast<float>(source[at].y),
                   static_cast<float>(observed[at].x), static_cast<float>(observed[at].y)});
  }
  return Ok(answer);
}

}  // namespace

bool BearingsSpanAPlane(double largest, double second) {
  // Relative, because both are sums over the matches. Only bearings on one line are refused. A fit to a
  // set that is merely narrow wins few inliers, and loses to a better one.
  return second > 1e-9 * largest;
}

/**
 * How many pairs of matches to draw, where `agreeing` of all the matches are right.
 *
 * Two drawn from a share `w` that agree are both right with probability `w^2`, so `log(1 - p) /
 * log(1 - w^2)` draws reach confidence `p` of having drawn such a pair at least once: 113 at the gate.
 *
 * Never fewer than nothing, and never more than at the gate. A share under the gate can still be found
 * and answered with, unaccepted, but it is not searched for: at a hundredth it would take 46,000 draws.
 */
int RansacSampleBudget(double agreeing) {
  const double share = std::max(agreeing, kInlierFraction);
  if (share >= 1.0) return 0;
  return static_cast<int>(
      std::ceil(std::log(1.0 - kRansacConfidence) / std::log(1.0 - share * share)));
}

Result<PairwiseResult> FeatureRegistrationEngine::EstimatePairwise(const FeatureSet& a,
                                                                  const FeatureSet& b,
                                                                  const Quat& prior,
                                                                  const Intrinsics& lens) {
  if (a.count <= 0 || b.count <= 0) {
    return Err<PairwiseResult>(StatusCode::InvalidArgument, kComponent,
                               "a feature set with no rows cannot be matched against anything");
  }
  // Before the pins, because this is a fact about the handles and not about the pixels.
  const int32_t mine = ExtractorIdentity(detector_);
  if (a.extractor != mine || b.extractor != mine) {
    return Err<PairwiseResult>(
        StatusCode::InvalidArgument, kComponent,
        "these feature sets were not produced by this engine's extractor, and their descriptors "
        "carry no record of the metric they want: matching them here would answer confidently "
        "under the wrong one");
  }
  // Refused and not read as the identity, which is a rotation: it says the phone did not turn.
  if (!IsUsableRotation(prior)) {
    return Err<PairwiseResult>(StatusCode::InvalidArgument, kComponent,
                               "the sensor prior is not a usable rotation");
  }
  if (!IsUsableLens(lens)) {
    return Err<PairwiseResult>(StatusCode::InvalidArgument, kComponent,
                               "the lens cannot project, so no rotation can be recovered from "
                               "pixels (ADR 0054)");
  }
  // Each set through the lens as its frame was held: a frame the other way round is the same lens
  // turned a quarter (ADR 0082).
  const Intrinsics lensA = LensForFrame(lens, a.width, a.height);
  const Intrinsics lensB = LensForFrame(lens, b.width, b.height);
  if (!IsUsableLens(lensA) || !IsUsableLens(lensB)) {
    return Err<PairwiseResult>(StatusCode::InvalidArgument, kComponent,
                               "a feature set's frame is another shape than the lens, turned or "
                               "not, so its pixels have no directions");
  }

  try {
    BorrowedFrame keypointsA(frames_, a.keypoints);
    BorrowedFrame descriptorsA(frames_, a.descriptors);
    BorrowedFrame keypointsB(frames_, b.keypoints);
    BorrowedFrame descriptorsB(frames_, b.descriptors);

    const Result<std::span<uint8_t>> kaSpan = keypointsA.Pin();
    const Result<std::span<uint8_t>> daSpan = descriptorsA.Pin();
    const Result<std::span<uint8_t>> kbSpan = keypointsB.Pin();
    const Result<std::span<uint8_t>> dbSpan = descriptorsB.Pin();
    for (const Result<std::span<uint8_t>>* pinned : {&kaSpan, &daSpan, &kbSpan, &dbSpan}) {
      // The store's own status, which says that it was the store that refused.
      if (!pinned->ok()) return pinned->status;
    }

    const Result<std::vector<Bearing>> bearingsA = ReadBearings(a, kaSpan.value, lensA);
    if (!bearingsA.ok()) {
      return Err<PairwiseResult>(bearingsA.status.code, kComponent, bearingsA.status.detail);
    }
    const Result<std::vector<Bearing>> bearingsB = ReadBearings(b, kbSpan.value, lensB);
    if (!bearingsB.ok()) {
      return Err<PairwiseResult>(bearingsB.status.code, kComponent, bearingsB.status.detail);
    }

    const int type = DescriptorType(detector_);
    const Result<cv::Mat> matA = ReadDescriptors(a, daSpan.value, type);
    if (!matA.ok()) return Err<PairwiseResult>(matA.status.code, kComponent, matA.status.detail);
    const Result<cv::Mat> matB = ReadDescriptors(b, dbSpan.value, type);
    if (!matB.ok()) return Err<PairwiseResult>(matB.status.code, kComponent, matB.status.detail);
    // A caller that set a stride itself can still make them differ.
    if (matA.value.cols != matB.value.cols) {
      return Err<PairwiseResult>(StatusCode::InvalidArgument, kComponent,
                                 "the two feature sets have different descriptor widths");
    }

    // The two nearest, for Lowe's ratio test. There is always a nearest one, so without the test two
    // frames of different things would match in full.
    const int norm = type == CV_8U ? cv::NORM_HAMMING : cv::NORM_L2;
    cv::BFMatcher matcher(norm);
    std::vector<std::vector<cv::DMatch>> knn;
    matcher.knnMatch(matA.value, matB.value, knn, 2);

    std::vector<Vec3> fromAll;
    std::vector<Vec3> toAll;
    std::vector<Pixel> source;
    std::vector<Pixel> observed;
    for (const std::vector<cv::DMatch>& pair : knn) {
      if (pair.size() < 2) continue;
      if (pair[0].distance > kLoweRatio * pair[1].distance) continue;
      // Both in range, since `knnMatch` answers with rows of the two matrices, and the bearings are as
      // many. A guard here would only hide a fault from the sanitizer.
      const size_t ia = static_cast<size_t>(pair[0].queryIdx);
      const size_t ib = static_cast<size_t>(pair[0].trainIdx);
      if (!bearingsA.value[ia].usable || !bearingsB.value[ib].usable) continue;
      fromAll.push_back(bearingsA.value[ia].direction);
      toAll.push_back(bearingsB.value[ib].direction);
      source.push_back(bearingsA.value[ia].pixel);
      observed.push_back(bearingsB.value[ib].pixel);
    }

    if (fromAll.size() < kMinimumCorrespondences) {
      return Err<PairwiseResult>(StatusCode::RegistrationFailed, kComponent,
                                 "too few correspondences survived the ratio test to fit a "
                                 "rotation: " + std::to_string(fromAll.size()));
    }

    const Result<PairwiseResult> fitted =
        FitRotation(fromAll, toAll, source, observed, prior, lensB);
    if (!fitted.ok()) return fitted;

    PairwiseResult answer = fitted.value;
    answer.a = a.frame;
    answer.b = b.frame;
    return Ok(answer);
  } catch (const cv::Exception& thrown) {
    return Err<PairwiseResult>(StatusCode::Internal, kComponent,
                               std::string("OpenCV refused during matching: ") + thrown.what());
  } catch (const std::exception& thrown) {
    return Err<PairwiseResult>(StatusCode::Internal, kComponent,
                               std::string("matching failed: ") + thrown.what());
  }
}

// What a prior counts for, where the pairs hold any two frames they join by one at the least. It is there
// to say which way the whole answer faces and must not bend its shape, which it begins to do at a
// hundredth.
constexpr double kPriorWeight = 1e-3;

namespace {

// What is fitted here is a scale, and not the camera's focal length (ADR 0095). Pairs round a loop
// agree under one focal length only, so a lens guessed wrong is put right. But a phone held out turns
// about the person and not about its lens, and that moves near things between two frames much as a
// longer lens would: 20 cm in a furnished room reads as 1.12 times the true one. It is worth taking
// either way, because it is the scale these rotations close under.
//
// The scales searched. A guess out by more than this leaves the matches chosen under it too far from
// the truth to refit; every pair of the photograph ring is still accepted at a tenth out (ADR 0066).
constexpr double kFocalScaleLow = 0.7;
constexpr double kFocalScaleHigh = 1.4;
// The search stops when the bracket is this narrow in log scale. A hundredth of a percent of focal
// length moves a ring's closure by about 0.03 degrees, under every median the accuracy table holds.
constexpr double kFocalScaleTolerance = 1e-4;
// How precise a least has to be to be taken, in log scale: about a twentieth of a degree of a ring's
// worst frame. Read from each pair's own residual, which no loop absorbs, and not from how far the
// loops fail to close at the least: that says nothing of how far noise has moved the least (ADR 0066).
constexpr double kFocalPrecision = 0.002;
// And no lens model is trusted to better than this, as a fraction of the focal length at the frame's
// corner. A weak loop reads the scale through the same curve of the tangent that distortion bends, so
// a lens this far wrong moves its least by 0.3 percent, and a ring's by 0.05. The error is the same on
// every match, so more of them do not average it away. Chosen, not measured: a scale that tells weak
// loops from strong ones, and not a bound on every lens (ADR 0066).
constexpr double kLensModel = 1e-3;
// The step either side of the least that the precision is measured across: wide enough that the
// solver's stopping rule is small beside the change it makes, narrow enough that the cost is still
// the parabola it is near the least.
constexpr double kPrecisionStep = 0.005;

// Every match of a pair is out by the same amount where the lens is a little wrong, or the phone moved
// as it turned. No number of matches averages that away, so no pair counts for more than this many.
constexpr double kMostAPairCounts = 5.0;

/**
 * What a pair counts for in the solve: how well its matches fix its rotation, as the number of matches
 * that would fix it as well if each one fixed all three axes.
 *
 * A match says nothing of a turn about its own direction. So matches crowded together, however many,
 * leave the turn about them loose, and a few spread over the frame do not. A pair that carries no
 * matches counts for as many as it says it has.
 */
double WhatAPairCounts(const PairwiseResult& pair, const Intrinsics& lensB) {
  double fixed = static_cast<double>(pair.inliers);
  if (!pair.inlierMatches.empty()) {
    // A trace of every axis to begin with. Matches all in one place fix nothing of the turn about it, and
    // without the trace rounding would decide what the inverse is, or its sign.
    cv::Matx33d information = 1e-6 * cv::Matx33d::eye();
    for (const PixelMatch& match : pair.inlierMatches) {
      const UnprojectedDirection at = Unproject(lensB, Pixel{match.bx, match.by});
      if (!at.valid) continue;
      const cv::Vec3d seen(at.direction.x, at.direction.y, at.direction.z);
      information += cv::Matx33d::eye() - seen * seen.t();
    }
    fixed = 3.0 / cv::trace(information.inv());
  }
  return fixed / (1.0 + fixed / kMostAPairCounts);
}

// The solve under one focal scale, and how far it leaves the pairs refitted under it.
struct FocalTrial {
  double costDeg2 = std::numeric_limits<double>::infinity();
  // Each scored edge's error as a rotation vector in degrees, and the inverse of its pair's
  // information about its own rotation: what the precision of a least is read from.
  std::vector<cv::Vec3d> errorsDeg;
  std::vector<cv::Matx33d> spreads;
  // The pairs' own residual per match and axis, in square degrees, after each Kabsch fit: each
  // scored pair's, and all of them pooled.
  std::vector<double> residualsDeg2;
  double residualDeg2 = std::numeric_limits<double>::infinity();
};

Intrinsics ScaledLens(const Intrinsics& initial, double scale) {
  Intrinsics lens = initial;
  lens.fx *= scale;
  lens.fy *= scale;
  return lens;
}

// A frame's shape, which says which way round the lens reads its pixels (`LensForFrame`).
struct Shape {
  int32_t width = 0, height = 0;

  bool Holds(double x, double y) const {
    return x >= 0.0 && x <= static_cast<double>(width) && y >= 0.0 &&
           y <= static_cast<double>(height);
  }
};

// A pair's matches as directions under a lens, and the turn that takes those in its first frame nearest
// to those in its second.
struct MatchedDirections {
  std::vector<Vec3> from, to;  // of the matches that have a direction in both
  cv::Matx33d turn;
  bool turned = false;  // false where they fix no turn
};

MatchedDirections DirectionsUnder(const Intrinsics& lens, const std::vector<PixelMatch>& matches,
                                  const Shape& a, const Shape& b) {
  const Intrinsics lensA = LensForFrame(lens, a.width, a.height);
  const Intrinsics lensB = LensForFrame(lens, b.width, b.height);
  MatchedDirections read;
  for (const PixelMatch& match : matches) {
    const UnprojectedDirection from = Unproject(lensA, Pixel{match.ax, match.ay});
    const UnprojectedDirection to = Unproject(lensB, Pixel{match.bx, match.by});
    if (!from.valid || !to.valid) continue;
    read.from.push_back(from.direction);
    read.to.push_back(to.direction);
  }
  read.turned = KabschRotation(read.from, read.to, &read.turn);
  return read;
}

// An edge the focal search scores, with the matches it scores it on.
struct ScoredEdge {
  size_t edge = 0;
  std::vector<PixelMatch> matches;
  Shape a, b;
};

// Every scored pair refitted from its matches under the scaled lens, then solved as `Refine` solves.
// Scored by the weighted mean square of the pairs' errors: a median steps as one pair overtakes
// another, and a search over it stalls on the steps. On the same pairs and matches at every scale, so
// that no scale is cheap for having lost some.
FocalTrial TryFocalScale(double scale, const Intrinsics& initial,
                         std::vector<RelativeRotation> edges,
                         const std::vector<ScoredEdge>& scored,
                         const std::vector<Quat>& anchors) {
  const Intrinsics lens = ScaledLens(initial, scale);
  FocalTrial trial;
  double squares = 0.0;
  double freedoms = 0.0;
  for (const ScoredEdge& at : scored) {
    const MatchedDirections read = DirectionsUnder(lens, at.matches, at.a, at.b);
    if (!read.turned || read.from.size() != at.matches.size()) return trial;
    const auto& [from, to, fitted, turned] = read;
    edges[at.edge].rotation = FromMatrix(fitted);
    // Two coordinates a match, three spent on the rotation.
    cv::Matx33d information = cv::Matx33d::zeros();
    double own = 0.0;
    for (size_t i = 0; i < from.size(); ++i) {
      const cv::Vec3d seen(to[i].x, to[i].y, to[i].z);
      const cv::Vec3d moved = fitted * cv::Vec3d(from[i].x, from[i].y, from[i].z);
      const double deg = std::acos(std::clamp(moved.dot(seen), -1.0, 1.0)) * 180.0 / std::numbers::pi;
      own += deg * deg;
      information += cv::Matx33d::eye() - seen * seen.t();
    }
    squares += own;
    freedoms += 2.0 * static_cast<double>(from.size()) - 3.0;
    trial.residualsDeg2.push_back(own / (2.0 * static_cast<double>(from.size()) - 3.0));
    trial.spreads.push_back(information.inv());
  }
  trial.residualDeg2 = squares / freedoms;
  const AveragedRotations averaged = AverageRotations(edges, anchors, kPriorWeight);
  if (!averaged.valid) return trial;
  double sum = 0.0;
  double weights = 0.0;
  for (const ScoredEdge& at : scored) {
    const RelativeRotation& edge = edges[at.edge];
    const Quat solved =
        Normalize(Multiply(Conjugate(averaged.rotations[static_cast<size_t>(edge.to)]),
                           averaged.rotations[static_cast<size_t>(edge.from)]));
    const double deg = AngleBetween(solved, edge.rotation) * 180.0 / std::numbers::pi;
    sum += edge.weight * deg * deg;
    weights += edge.weight;
    // In the pair's second frame, where its information was gathered.
    Quat off = Normalize(Multiply(edge.rotation, Conjugate(solved)));
    if (off.w < 0.0) off = Quat{-off.w, -off.x, -off.y, -off.z};
    const double half = std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z);
    const double perUnit = half > 0.0 ? 2.0 * std::atan2(half, off.w) / half : 2.0;
    trial.errorsDeg.push_back(cv::Vec3d(off.x, off.y, off.z) * (perUnit * 180.0 / std::numbers::pi));
  }
  trial.costDeg2 = sum / weights;
  return trial;
}

// How far noise could have moved the least, as a standard deviation in log scale: each pair's noise,
// through what its matches say of its rotation, over how fast the pairs' errors move with the scale.
//
// Each pair's own noise, because the solve pushes a loop's misfit onto its lightest pair and a pool
// would hide that pair's. Never below the pool, because three matches can agree by luck. A pair
// measured twice counts once: the two share their matches, so their noise is one noise.
double FocalScaleSpread(const FocalTrial& best, const FocalTrial& shorter,
                        const FocalTrial& longer, const std::vector<RelativeRotation>& edges,
                        const std::vector<ScoredEdge>& scored) {
  std::map<std::pair<int32_t, int32_t>, int> measured;
  for (const ScoredEdge& at : scored) {
    ++measured[std::minmax(edges[at.edge].from, edges[at.edge].to)];
  }
  double noise = 0.0;
  double signal = 0.0;
  for (size_t e = 0; e < scored.size(); ++e) {
    const RelativeRotation& edge = edges[scored[e].edge];
    const double weight = edge.weight;
    const double variance =
        std::max(best.residualsDeg2.at(e), best.residualDeg2) *
        static_cast<double>(measured[std::minmax(edge.from, edge.to)]);
    // Checked access: a trial that was not scored stopped before it had an error for every edge,
    // and is refused before this is reached; reaching it anyway is `Internal`, not a stray read.
    const cv::Vec3d moves =
        (longer.errorsDeg.at(e) - shorter.errorsDeg.at(e)) * (1.0 / (2.0 * kPrecisionStep));
    noise += weight * weight * variance * moves.dot(best.spreads.at(e) * moves);
    signal += weight * moves.dot(moves);
  }
  if (!(signal > 0.0)) return std::numeric_limits<double>::infinity();
  return std::sqrt(noise) / signal;
}

// How far the least moves, in log scale, when every pair is refitted under `misread`: the change in
// each pair's error, projected on how the errors move with the scale.
double FocalScaleShift(const FocalTrial& best, const FocalTrial& misread, const FocalTrial& shorter,
                       const FocalTrial& longer, const std::vector<RelativeRotation>& edges,
                       const std::vector<ScoredEdge>& scored) {
  double pull = 0.0;
  double signal = 0.0;
  for (size_t e = 0; e < scored.size(); ++e) {
    const double weight = edges[scored[e].edge].weight;
    const cv::Vec3d moves =
        (longer.errorsDeg.at(e) - shorter.errorsDeg.at(e)) * (1.0 / (2.0 * kPrecisionStep));
    pull += weight * moves.dot(misread.errorsDeg.at(e) - best.errorsDeg.at(e));
    signal += weight * moves.dot(moves);
  }
  if (!(signal > 0.0)) return std::numeric_limits<double>::infinity();
  return std::abs(pull) / signal;
}

// Which frames the pairs seen so far join.
class Joined {
 public:
  explicit Joined(size_t frames) : parent_(frames) {
    for (size_t i = 0; i < frames; ++i) parent_[i] = static_cast<int32_t>(i);
  }

  // The frame that stands for all of those joined to this one.
  int32_t Root(int32_t i) const {
    while (parent_[static_cast<size_t>(i)] != i) i = parent_[static_cast<size_t>(i)];
    return i;
  }

  // Whether the pair joins two frames that nothing had joined.
  bool Join(const RelativeRotation& edge) {
    const int32_t from = Root(edge.from);
    const int32_t to = Root(edge.to);
    parent_[static_cast<size_t>(from)] = to;
    return from != to;
  }

 private:
  std::vector<int32_t> parent_;
};

// Whether the pairs close a loop, counting two between the same frames once. On an open chain the
// priors' pull alone gives the cost a least, and it sits where their errors put it.
bool ClosesALoop(const std::vector<RelativeRotation>& edges, size_t frames) {
  Joined joined(frames);
  std::set<std::pair<int32_t, int32_t>> seen;
  for (const RelativeRotation& edge : edges) {
    if (!seen.insert(std::minmax(edge.from, edge.to)).second) continue;
    if (!joined.Join(edge)) return true;
  }
  return false;
}

// Where a solve put the frames, as anchors for another. Weighing nothing, they are where it starts and
// no more.
std::vector<Quat> PlacesOf(const AveragedRotations& averaged) {
  std::vector<Quat> places = averaged.rotations;
  for (const int32_t i : averaged.unplaced) places[static_cast<size_t>(i)] = Quat{0, 0, 0, 0};
  return places;
}

// The pairs as a network of springs, each as stiff as its pair weighs: entry `(i, j)` is how far frame
// `i` moves when frame `j` is pulled. Empty where the springs have no such answer.
//
// One frame of each piece is held, or the whole piece would move. Which one makes no difference between
// two frames of the same piece, and nothing here joins one piece to another.
cv::Mat_<double> Give(const std::vector<RelativeRotation>& edges, size_t frames) {
  cv::Mat_<double> stiffness(static_cast<int>(frames), static_cast<int>(frames), 0.0);
  Joined joined(frames);
  for (const RelativeRotation& edge : edges) {
    stiffness(edge.from, edge.from) += edge.weight;
    stiffness(edge.to, edge.to) += edge.weight;
    stiffness(edge.from, edge.to) -= edge.weight;
    stiffness(edge.to, edge.from) -= edge.weight;
    joined.Join(edge);
  }
  for (int i = 0; i < stiffness.rows; ++i) {
    if (joined.Root(i) == i) stiffness(i, i) += 1.0;
  }
  cv::Mat_<double> give;
  if (cv::invert(stiffness, give, cv::DECOMP_CHOLESKY) == 0.0) return {};
  return give;
}

// How far the frames of `one` part when those of `other` are pulled apart.
double Parted(const cv::Mat_<double>& give, const RelativeRotation& one,
              const RelativeRotation& other) {
  return give(one.from, other.from) - give(one.from, other.to) - give(one.to, other.from) +
         give(one.to, other.to);
}

// A pair this many degrees from what the others say of its two frames, and this many times further
// than the middle one of them, is about something else. Both, because a lens or an arm that puts
// every pair degrees out leaves one of them no wronger than the rest. Of a hundred errors of one kind
// the largest is two and a half times the middle one.
constexpr double kWrongPairDeg = 1.0;
constexpr double kWrongPairTimes = 3.0;
// At most one pair in this many is left out. Past that they are not the exception.
constexpr size_t kPairsToOneWrong = 10;
// Below this share of a pair's own weight, what the others say of its two frames is no check on it.
constexpr double kChecked = 0.01;
// The share of what one wrong pair does to all the others that another pair could be the cause of as
// well. In a loop no other pair crosses it is all of it, between any two, and nothing says which is
// wrong. Past this share the two are taken to be such a pair.
constexpr double kAsLikelyAnother = 0.9;

double DegreesFromSolved(const RelativeRotation& edge, const AveragedRotations& averaged) {
  const Quat solved = Multiply(Conjugate(averaged.rotations[static_cast<size_t>(edge.to)]),
                               averaged.rotations[static_cast<size_t>(edge.from)]);
  return AngleBetween(Normalize(solved), edge.rotation) * 180.0 / std::numbers::pi;
}

// A pair the others contradict, as an index among the edges, and whether another could as well be the one
// that is wrong.
struct Contradicted {
  size_t edge = 0;
  bool orAnother = false;
};

/**
 * The pair the others contradict most, or none.
 *
 * Not the pair the solve leaves worst: a solve shares a wrong pair's error out, and a heavy one hands
 * most of it to its lighter neighbours. A pair is judged by how far it would be from a solve made
 * without it, which near a solution is what it is left over the share of the say the others have.
 * They have none where it is all that joins two pieces. The one to leave out is the one whose loss
 * takes most out of the error of the whole solve.
 */
std::optional<Contradicted> MostContradicted(const std::vector<RelativeRotation>& edges,
                                             const AveragedRotations& averaged) {
  const cv::Mat_<double> give = Give(edges, averaged.rotations.size());
  if (give.empty()) return std::nullopt;
  std::vector<bool> unplaced(averaged.rotations.size(), false);
  for (const int32_t i : averaged.unplaced) unplaced[static_cast<size_t>(i)] = true;

  std::vector<double> disagreements;
  std::vector<double> othersShare(edges.size(), 0.0);  // zero where they are no check
  std::optional<size_t> worst;
  double worstDeg = 0.0;
  double relief = 0.0;
  for (size_t e = 0; e < edges.size(); ++e) {
    const RelativeRotation& edge = edges[e];
    // One end answers for both, since the pair joins them.
    if (unplaced[static_cast<size_t>(edge.from)]) continue;
    const double share = 1.0 - edge.weight * Parted(give, edge, edge);
    if (share < kChecked) continue;
    othersShare[e] = share;
    const double leftDeg = DegreesFromSolved(edge, averaged);
    const double apartDeg = leftDeg / share;
    disagreements.push_back(apartDeg);
    const double relieved = edge.weight * leftDeg * apartDeg;
    if (relieved > relief) {
      relief = relieved;
      worst = e;
      worstDeg = apartDeg;
    }
  }
  if (!worst) return std::nullopt;
  const auto middle = disagreements.begin() + static_cast<std::ptrdiff_t>(disagreements.size() / 2);
  std::nth_element(disagreements.begin(), middle, disagreements.end());
  if (worstDeg <= std::max(kWrongPairDeg, kWrongPairTimes * *middle)) return std::nullopt;

  Contradicted found{*worst, false};
  for (size_t e = 0; e < edges.size(); ++e) {
    if (e == *worst || othersShare[e] == 0.0) continue;
    const double parted = Parted(give, edges[e], edges[*worst]);
    const double alike = edges[e].weight * edges[*worst].weight * parted * parted /
                         (othersShare[e] * othersShare[*worst]);
    if (alike > kAsLikelyAnother) found.orAnother = true;
  }
  return found;
}

// The focal scale the pairs close best under, or none where they do not say it precisely. A pair alone
// cannot: its pixels fit as well within a few percent of the truth, where a ring fails to close by three
// degrees a percent. So the search is over the solve and not over any pair (ADR 0066).
//
// Scored on the pairs whose frames the solve placed, and on the matches with a direction at the
// shortest focal length searched, so every scale is scored on the same evidence. A pair left with
// fewer than three has nothing to check its rotation against, and then there is no fit.
std::optional<double> FitFocalScale(const Intrinsics& initial,
                                    const std::vector<RelativeRotation>& edges,
                                    const std::vector<const PairwiseResult*>& sources,
                                    const std::vector<Shape>& shapes, const std::vector<Quat>& anchors,
                                    const AveragedRotations& averaged) {
  std::vector<bool> unplaced(anchors.size(), false);
  for (const int32_t i : averaged.unplaced) unplaced[static_cast<size_t>(i)] = true;
  // At the shortest, where a lens that folds loses the most.
  const Intrinsics lowest = ScaledLens(initial, kFocalScaleLow);
  const auto directed = [&](const Shape& shape, float x, float y) {
    return Unproject(LensForFrame(lowest, shape.width, shape.height), Pixel{x, y}).valid;
  };
  std::vector<ScoredEdge> scored;
  std::vector<RelativeRotation> scoredEdges;
  for (size_t e = 0; e < edges.size(); ++e) {
    if (unplaced[static_cast<size_t>(edges[e].from)] || unplaced[static_cast<size_t>(edges[e].to)]) {
      continue;
    }
    ScoredEdge at{e, {}, shapes[static_cast<size_t>(edges[e].from)],
                  shapes[static_cast<size_t>(edges[e].to)]};
    for (const PixelMatch& match : sources[e]->inlierMatches) {
      if (directed(at.a, match.ax, match.ay) && directed(at.b, match.bx, match.by)) {
        at.matches.push_back(match);
      }
    }
    if (at.matches.size() < 3) return std::nullopt;
    scoredEdges.push_back(edges[e]);
    scored.push_back(std::move(at));
  }
  if (!ClosesALoop(scoredEdges, anchors.size())) return std::nullopt;

  // One trial that cannot be scored is no answer: tangential distortion can take a match's direction
  // at one scale and give it back at the next, and the search would settle at the edge of that gap.
  bool everyTrialScored = true;
  const auto trial = [&](double logScale, const Intrinsics& under) {
    FocalTrial scoredTrial = TryFocalScale(std::exp(logScale), under, edges, scored, anchors);
    if (!std::isfinite(scoredTrial.costDeg2)) everyTrialScored = false;
    return scoredTrial;
  };
  const double golden = (std::sqrt(5.0) - 1.0) / 2.0;
  double lo = std::log(kFocalScaleLow);
  double hi = std::log(kFocalScaleHigh);
  double x1 = hi - golden * (hi - lo);
  double x2 = lo + golden * (hi - lo);
  FocalTrial f1 = trial(x1, initial);
  FocalTrial f2 = trial(x2, initial);
  while (hi - lo > kFocalScaleTolerance) {
    if (f1.costDeg2 <= f2.costDeg2) {
      hi = x2;
      x2 = x1;
      f2 = std::move(f1);
      x1 = hi - golden * (hi - lo);
      f1 = trial(x1, initial);
    } else {
      lo = x1;
      x1 = x2;
      f1 = std::move(f2);
      x2 = lo + golden * (hi - lo);
      f2 = trial(x2, initial);
    }
  }
  const bool firstIsBest = f1.costDeg2 <= f2.costDeg2;
  const FocalTrial& best = firstIsBest ? f1 : f2;
  const double bestLog = firstIsBest ? x1 : x2;
  const double bestScale = std::exp(bestLog);
  const FocalTrial shorter = trial(bestLog - kPrecisionStep, initial);
  const FocalTrial longer = trial(bestLog + kPrecisionStep, initial);
  // The lens misread at the frame's furthest corner, by a k1 it does not carry. Furthest out as a
  // direction, which under tangential distortion is not always the furthest in pixels.
  const Intrinsics found = ScaledLens(initial, bestScale);
  double corner = 0.0;
  for (const double x : {0.0, static_cast<double>(found.width)}) {
    for (const double y : {0.0, static_cast<double>(found.height)}) {
      const UnprojectedDirection at = Unproject(found, Pixel{x, y});
      // Camera space looks down -Z.
      if (at.valid) corner = std::max(corner, std::hypot(at.direction.x, at.direction.y) / -at.direction.z);
    }
  }
  if (corner == 0.0) return std::nullopt;
  Intrinsics misreadLens = initial;
  misreadLens.k1 += kLensModel / (corner * corner * corner);
  const FocalTrial misread = trial(bestLog, misreadLens);
  if (!everyTrialScored) return std::nullopt;
  // Rising on both sides, so an end of the bracket with the cost lower still past it is no least.
  const bool least = shorter.costDeg2 > best.costDeg2 && longer.costDeg2 > best.costDeg2;
  const double unsure = std::hypot(FocalScaleSpread(best, shorter, longer, edges, scored),
                                   FocalScaleShift(best, misread, shorter, longer, edges, scored));
  if (!least || !(unsure <= kFocalPrecision)) return std::nullopt;
  return bestScale;
}

// The frames the priors name, by the number the solver knows each by: its place among the priors.
struct PriorFrames {
  std::map<uint64_t, int32_t> indexOf;
  std::vector<Quat> anchors;  // which way each faces, and the zero quaternion where nothing says
  std::vector<Shape> shapes;
  int32_t used = 0;
};

Result<PriorFrames> ReadPriors(std::span<const FramePrior> priors, const Intrinsics& initial) {
  PriorFrames read;
  for (const FramePrior& prior : priors) {
    if (!prior.frame.valid()) {
      return Err<PriorFrames>(StatusCode::InvalidArgument, kComponent, "a prior names no frame");
    }
    const std::string frame = "frame " + std::to_string(prior.frame.value);
    if (!read.indexOf.emplace(prior.frame.value, static_cast<int32_t>(read.anchors.size())).second) {
      return Err<PriorFrames>(StatusCode::InvalidArgument, kComponent, frame + " has two priors");
    }
    // A confidence of zero is the one way to say there is no prior. Anything else that is not a
    // rotation is refused, since read as no prior it would only make the answer rest on less.
    if (const std::optional<std::string_view> defect = PoseSampleDefect(prior.pose)) {
      return Err<PriorFrames>(StatusCode::InvalidArgument, kComponent,
                              "the prior for " + frame + " has " + std::string(*defect));
    }
    // Its pairs' matches are pixels of it, read through the lens as it was held (ADR 0082).
    if (!IsUsableLens(LensForFrame(initial, prior.width, prior.height))) {
      return Err<PriorFrames>(StatusCode::InvalidArgument, kComponent,
                              frame + " is another shape than the lens, turned or not");
    }
    read.shapes.push_back(Shape{prior.width, prior.height});
    // At a confidence of zero the direction is relative to wherever the sensor started (ADR 0041), and
    // averaged in it would turn the whole answer toward that accident.
    const bool anchored = prior.pose.confidence > 0.0;
    read.anchors.push_back(anchored ? prior.pose.orientation : Quat{0, 0, 0, 0});
    if (anchored) ++read.used;
  }
  return Ok(std::move(read));
}

// What makes an accepted pair one that no engine answers with, or none.
std::optional<std::string_view> AcceptedPairDefect(const PairwiseResult& pair, const Shape& a,
                                                   const Shape& b) {
  if (!IsUsableRotation(pair.relativeRotation)) return "carries no rotation";
  // Being accepted is having a share of its correspondences behind it (ADR 0056).
  if (pair.inliers < 1 || pair.correspondences < pair.inliers) return "has counts no engine fills in";
  // The matches are the inliers counted, and where the two differ nothing here can say which is wrong.
  // None at all is a pair made without them, which is allowed.
  if (pair.inlierMatches.empty()) return std::nullopt;
  if (pair.inlierMatches.size() != static_cast<size_t>(pair.inliers)) {
    return "carries matches its inlier count disagrees with";
  }
  for (const PixelMatch& match : pair.inlierMatches) {
    if (!std::isfinite(match.ax) || !std::isfinite(match.ay) || !std::isfinite(match.bx) ||
        !std::isfinite(match.by)) {
      return "carries matches that are not pixels";
    }
    // One past the edge was measured in a frame of another shape, and would be read the wrong way round.
    if (!a.Holds(match.ax, match.ay) || !b.Holds(match.bx, match.by)) {
      return "carries matches outside the frame its prior names";
    }
  }
  return std::nullopt;
}

// The accepted pairs that are still believed.
struct BelievedPairs {
  std::vector<RelativeRotation> edges;
  std::vector<const PairwiseResult*> sources;  // parallel to `edges`: what each was read from
  size_t leftOut = 0;

  void Add(const RelativeRotation& edge, const PairwiseResult* source) {
    edges.push_back(edge);
    sources.push_back(source);
  }

  void Remove(size_t at) {
    const auto place = static_cast<std::ptrdiff_t>(at);
    edges.erase(edges.begin() + place);
    sources.erase(sources.begin() + place);
  }
};

Result<BelievedPairs> ReadPairs(std::span<const PairwiseResult> pairs, const PriorFrames& frames,
                                const Intrinsics& initial) {
  BelievedPairs read;
  for (const PairwiseResult& pair : pairs) {
    // Checked on every pair, accepted or not: a frame nobody gave a prior is not a measurement to
    // disbelieve, it is a caller and a capture disagreeing about which frames exist.
    const auto from = frames.indexOf.find(pair.a.value);
    const auto to = frames.indexOf.find(pair.b.value);
    if (from == frames.indexOf.end() || to == frames.indexOf.end()) {
      return Err<BelievedPairs>(StatusCode::InvalidArgument, kComponent,
                                "a pair names a frame with no prior");
    }
    if (from->second == to->second) {
      return Err<BelievedPairs>(
          StatusCode::InvalidArgument, kComponent,
          "a pair joins frame " + std::to_string(pair.a.value) + " to itself");
    }
    if (!pair.accepted) continue;
    const Shape& a = frames.shapes[static_cast<size_t>(from->second)];
    const Shape& b = frames.shapes[static_cast<size_t>(to->second)];
    if (const std::optional<std::string_view> defect = AcceptedPairDefect(pair, a, b)) {
      return Err<BelievedPairs>(StatusCode::InvalidArgument, kComponent,
                                "an accepted pair " + std::string(*defect));
    }
    const double count = WhatAPairCounts(pair, LensForFrame(initial, b.width, b.height));
    read.Add(RelativeRotation{from->second, to->second, pair.relativeRotation, count}, &pair);
  }
  return Ok(std::move(read));
}

// The pairs as a lens reads their matches. One whose matches fix no turn keeps the one it came with.
BelievedPairs PairsUnder(const Intrinsics& lens, BelievedPairs pairs, const std::vector<Shape>& shapes) {
  for (size_t e = 0; e < pairs.edges.size(); ++e) {
    RelativeRotation& edge = pairs.edges[e];
    const MatchedDirections read =
        DirectionsUnder(lens, pairs.sources[e]->inlierMatches, shapes[static_cast<size_t>(edge.from)],
                        shapes[static_cast<size_t>(edge.to)]);
    if (read.turned) edge.rotation = FromMatrix(read.turn);
  }
  return pairs;
}

// The least that the pairs together hold any two paired frames by while the frames are placed, on the
// scale of what one pair counts for.
constexpr double kLeastHold = 1.0;
// What a prior counts for meanwhile. The priors of a whole part pull at the few pairs that join it, and
// the solve that follows has too few sweeps to let go of what `kPriorWeight` would move it by.
constexpr double kPlacingPriorWeight = 1e-4;

// Solves for the frames, each pair weighing what it counts for.
//
// A few light pairs that alone join two parts turn them by so little a sweep that the solver runs out of
// sweeps with the parts still where the sensor had them. So such pairs are made heavier to place the
// frames, and only for that: two so heavy that disagreed would bend the parts they join.
AveragedRotations SolvePairs(const std::vector<RelativeRotation>& edges,
                             const std::vector<Quat>& anchors) {
  std::vector<RelativeRotation> held = edges;
  bool heavier = false;
  if (const cv::Mat_<double> give = Give(edges, anchors.size()); !give.empty()) {
    for (RelativeRotation& edge : held) {
      const double times = kLeastHold * Parted(give, edge, edge);
      if (!(times > 1.0)) continue;
      edge.weight *= times;
      heavier = true;
    }
  }
  if (!heavier) return AverageRotations(edges, anchors, kPriorWeight);

  AveragedRotations placed = AverageRotations(held, anchors, kPlacingPriorWeight);
  if (!placed.valid) return placed;
  AveragedRotations averaged = AverageRotations(edges, PlacesOf(placed), 0.0);
  averaged.anchorsUsed = placed.anchorsUsed;
  averaged.ambiguous = std::move(placed.ambiguous);
  averaged.converged = averaged.converged && placed.converged;
  return averaged;
}

// Leaves out the pairs the others contradict, and solves again without them. One at a time, because the
// worst wrong pair bends what the others are judged against.
//
// Where nothing says which of several is wrong, all of them stay. But one of those is set aside until the
// rest are judged, since what the wrong one bends would hide the next.
void LeaveOutWrongPairs(const std::vector<Quat>& anchors, BelievedPairs* pairs,
                        AveragedRotations* averaged) {
  const size_t most = pairs->edges.size() / kPairsToOneWrong;
  BelievedPairs setAside;
  while (averaged->valid && pairs->leftOut + setAside.edges.size() < most) {
    const std::optional<Contradicted> worst = MostContradicted(pairs->edges, *averaged);
    if (!worst) break;
    const size_t at = worst->edge;
    if (worst->orAnother) {
      setAside.Add(pairs->edges[at], pairs->sources[at]);
    } else {
      ++pairs->leftOut;
    }
    pairs->Remove(at);
    *averaged = SolvePairs(pairs->edges, anchors);
  }
  for (size_t i = 0; i < setAside.edges.size(); ++i) {
    pairs->Add(setAside.edges[i], setAside.sources[i]);
  }
  if (!setAside.edges.empty()) *averaged = SolvePairs(pairs->edges, anchors);
}

// The solver's answer with each frame called by its name.
GlobalSolution NameFrames(const AveragedRotations& averaged, std::span<const FramePrior> priors) {
  GlobalSolution solution;
  solution.medianEdgeErrorDeg = averaged.medianEdgeErrorDeg;
  solution.maxEdgeErrorDeg = averaged.maxEdgeErrorDeg;
  solution.edgesUsed = averaged.edgesUsed;
  solution.priorsUsed = averaged.anchorsUsed;
  solution.pieces = averaged.pieces;
  solution.converged = averaged.converged;
  const auto frameOf = [&](int32_t i) { return priors[static_cast<size_t>(i)].frame; };
  for (const int32_t i : averaged.unplaced) solution.droppedFrames.push_back(frameOf(i));
  for (const int32_t i : averaged.priorOnly) solution.priorOnlyFrames.push_back(frameOf(i));
  for (const int32_t i : averaged.ambiguous) solution.ambiguousFrames.push_back(frameOf(i));

  // `unplaced` is ascending, so one pass leaves each dropped frame out.
  size_t next = 0;
  for (int32_t i = 0; i < static_cast<int32_t>(priors.size()); ++i) {
    if (next < averaged.unplaced.size() && averaged.unplaced[next] == i) {
      ++next;
      continue;
    }
    solution.frames.push_back(frameOf(i));
    solution.rotations.push_back(averaged.rotations[static_cast<size_t>(i)]);
  }
  return solution;
}

}  // namespace

Result<GlobalSolution> FeatureRegistrationEngine::Refine(std::span<const PairwiseResult> pairs,
                                                        std::span<const FramePrior> priors,
                                                        const Intrinsics& initial) {
  // As in `ExtractFeatures`: the focal search's Kabsch is `cv::SVD`.
  try {
    return Solve(pairs, priors, initial);
  } catch (const cv::Exception& thrown) {
    return Err<GlobalSolution>(StatusCode::Internal, kComponent,
                               std::string("OpenCV refused during the focal fit: ") + thrown.what());
  } catch (const std::exception& thrown) {
    return Err<GlobalSolution>(StatusCode::Internal, kComponent,
                               std::string("refinement failed: ") + thrown.what());
  }
}

Result<GlobalSolution> FeatureRegistrationEngine::Solve(std::span<const PairwiseResult> pairs,
                                                       std::span<const FramePrior> priors,
                                                       const Intrinsics& initial) {
  if (priors.empty()) {
    return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                               "no priors, so no frames to solve for");
  }
  // Whether or not it is fitted, the answer is expressed under it.
  if (!IsUsableLens(initial)) {
    return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                               "the lens given is not a usable lens");
  }
  const Result<PriorFrames> read = ReadPriors(priors, initial);
  if (!read.ok()) return read.status;
  const PriorFrames& frames = read.value;
  const Result<BelievedPairs> accepted = ReadPairs(pairs, frames, initial);
  if (!accepted.ok()) return accepted.status;
  // After the pairs, so that a malformed one is refused as such whatever the priors say. The remedy is
  // the sensor, where `RegistrationFailed` would send a caller back to the pixels.
  if (frames.used == 0) {
    return Err<GlobalSolution>(StatusCode::FailedPrecondition, kComponent,
                               "no prior is an anchored rotation, so nothing fixes which way the "
                               "reconstruction faces");
  }

  BelievedPairs believed = accepted.value;
  AveragedRotations averaged = SolvePairs(believed.edges, frames.anchors);
  LeaveOutWrongPairs(frames.anchors, &believed, &averaged);

  // Every accepted pair is judged again under the lens fitted, and those left out before are too. Under a
  // guess a few percent out, the right pairs of a capture that is not a whole sphere contradict each other
  // by a degree, and a wrong pair can look like the rest. Where that changes which are believed, the fit is
  // made once more.
  std::optional<double> scale;
  for (int round = 0; round < 2; ++round) {
    const std::optional<double> fitted = FitFocalScale(initial, believed.edges, believed.sources,
                                                       frames.shapes, frames.anchors, averaged);
    if (!fitted) break;
    scale = fitted;
    const std::vector<const PairwiseResult*> fittedOn = std::move(believed.sources);
    believed = PairsUnder(ScaledLens(initial, *scale), accepted.value, frames.shapes);
    averaged = SolvePairs(believed.edges, frames.anchors);
    LeaveOutWrongPairs(frames.anchors, &believed, &averaged);
    if (std::is_permutation(fittedOn.begin(), fittedOn.end(), believed.sources.begin(),
                            believed.sources.end())) {
      break;
    }
  }
  // Everything the solver refuses is refused above with its reason.
  if (!averaged.valid) {
    return Err<GlobalSolution>(StatusCode::Internal, kComponent,
                               "the rotation solver refused input this engine had checked");
  }

  GlobalSolution solution = NameFrames(averaged, priors);
  solution.pairsLeftOut = static_cast<int32_t>(believed.leftOut);
  solution.focalScale = scale.value_or(1.0);
  solution.intrinsics = scale ? ScaledLens(initial, *scale) : initial;
  return Ok(std::move(solution));
}

}  // namespace sphanorama
