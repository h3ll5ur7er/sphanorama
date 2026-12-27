#include "engines/registration_engine/feature_registration_engine.h"

#include <opencv2/core.hpp>
#include <opencv2/core/hal/hal.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "resource_access/frame_store_access/pinned_frame.h"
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
static_assert(
    [] {
      for (const FeatureDetector detector : kAllFeatureDetectors) {
        if (ExtractorIdentity(detector) == 0) return false;
      }
      return true;
    }(),
    "a detector's identity came out zero, which types.h reserves for a set nobody stamped");

constexpr const char* kComponent = "FeatureRegistrationEngine";

// x and y as two float32s. The smallest thing a matcher needs, and the reason the keypoint frame
// exists separately from the descriptor frame: their row widths differ per detector.
constexpr int32_t kKeypointBytes = 8;

// How many grey levels a corner has to stand out by. OpenCV's own 20 finds nothing on a carpet or a
// painted wall, whose marks are about ten levels apart; a frame's noise is about two.
constexpr int kOrbFastThreshold = 7;
// How many corners ORB is asked for, of which `SpreadOverTheFrame` keeps the cap. ORB cuts every
// level of its pyramid by strength alone, so a faint corner has to outlast that cut to be there to
// choose. In a real room the same thing lies 0.6 degrees apart where two photos meet at ten times the cap, 0.9
// at six and 1.3 at four.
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
      // Not a detector, and refused where a null is.
      break;
  }
  return {};
}

// The luma plane as a single-channel Mat, without copying where the frame leads with one.
cv::Mat LumaOf(const FrameRef& frame, const PinnedFrame& pixels) {
  const size_t stride = static_cast<size_t>(frame.stride);
  if (BytesPerPixel(frame.format) != 4) {
    return cv::Mat(frame.height, frame.width, CV_8UC1, pixels.Row(0), stride);
  }
  const cv::Mat colour(frame.height, frame.width, CV_8UC4, pixels.Row(0), stride);
  cv::Mat grey;
  cv::cvtColor(colour, grey,
               frame.format == PixelFormat::RGBA8 ? cv::COLOR_RGBA2GRAY : cv::COLOR_BGRA2GRAY);
  return grey;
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
  SPH_TRY(const PinnedFrame pixels, PinnedFrame::Open(frames_, frame));
  const cv::Mat luma = LumaOf(frame, pixels);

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
  // OpenCV reports what it will not do by throwing, and this is the one file of the core built to
  // catch it (ADR 0052). `Extract` refuses what is known with a reason, and the rest can only be
  // `Internal`. A throw that is not a `std::exception` is left to crash, since nothing can be said
  // of it.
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
  // Through `Normalize`, because the prior was admitted by `IsUsableRotation`, which reads `Norm`.
  // A second norm, spelled differently, disagrees with it just below the ceiling.
  const Quat unit = Normalize(q);
  const double w = unit.w, x = unit.x, y = unit.y, z = unit.z;
  return cv::Matx33d(1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),
                     2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
                     2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y));
}

Quat FromMatrix(const cv::Matx33d& r) {
  // Shepperd's method by the largest denominator: the square root of a near-zero `1 + trace` loses
  // most of the mantissa near a half turn, which a ring of frames reaches.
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
 * The rotation carrying `from` onto `to`, in the least-squares sense: Kabsch by SVD.
 *
 * False for fewer than two bearings, and for bearings so nearly parallel that the turn about them
 * is free. What would be fitted there is arbitrary, and the caller cannot tell it from a poor
 * estimate.
 */
bool KabschRotation(const std::vector<Vec3>& from, const std::vector<Vec3>& to, cv::Matx33d* out) {
  if (from.size() < 2 || from.size() != to.size()) return false;
  cv::Matx33d covariance = cv::Matx33d::zeros();
  for (size_t at = 0; at < from.size(); ++at) {
    const Vec3& f = from[at];
    const Vec3& t = to[at];
    covariance += cv::Matx33d(t.x * f.x, t.x * f.y, t.x * f.z, t.y * f.x, t.y * f.y, t.y * f.z,
                              t.z * f.x, t.z * f.y, t.z * f.z);
  }
  cv::Matx33d u, vt;
  cv::Matx31d w;
  cv::SVD::compute(covariance, w, u, vt);
  // Two bearings span a plane, so the third singular value is zero there. The second going to zero
  // means that the bearings are parallel.
  if (!BearingsSpanAPlane(w(0, 0), w(1, 0))) return false;
  cv::Matx33d r = u * vt;
  if (cv::determinant(r) < 0) {
    // A reflection fits the points as well as a rotation does. Flipping the sign of the column
    // matched to the smallest singular value harms the fit least.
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

// How much nearer the nearest descriptor has to be than the second. Lowe's own is 0.75, for a search over
// a whole frame; where the sensor has already said where to look, fewer others can be mistaken for it.
constexpr double kLoweRatio = 0.8;
// Two matches determine a rotation, and any two agree with the one they determine. This is how many have
// to agree before that says anything, and so also the fewest worth searching.
constexpr size_t kMinimumCorrespondences = 8;
// More than a fit needs to settle. A match going back and forth across the gate could keep one from it.
constexpr int kMostRefits = 10;
// How far from where a rotation puts it a match may lie and still agree with it. A phone in a hand does not
// turn about its lens: between two photos of a room most things move by one to three degrees beside each
// other, the near ones furthest, and all of them are right. A tenth of this fits a camera on a tripod, and
// of a real room it kept the few things that lie at one distance (ADR 0112).
constexpr double kInlierDeg = 3.0;
// Where the matches agree with each other more closely than that, only so many times their usual distance is
// let by, and never less than what a tripod needs: a wrong match two degrees out is no near thing in a
// picture that is otherwise a tenth of a degree out.
constexpr double kTimesTheUsual = 6.0;
constexpr double kLeastInlierDeg = 0.35;
/**
 * The share of correspondences that must agree before an answer is `accepted` (ADR 0056).
 *
 * Wrong matches agree by chance too. The gate is wide, and what is matched wrongly in a picture with one
 * busy spot lies close together: a quarter of the matches did so between two pictures that had nothing in
 * common. Of the right pairs of a real room the worst has two in five (ADR 0112). It is not what stops a
 * lookalike, which can gather a majority: the prior's bound is.
 *
 * It is also the floor of the search's budget, so lowering it makes every hard pair slower: see
 * `RansacSampleBudget`.
 */
constexpr double kInlierFraction = 1.0 / 3.0;
// How sure the search is of having drawn two matches that are both right, for a pair at the gate.
constexpr double kRansacConfidence = 0.99;
// How far the pixels may turn a pair from what the sensor said. Two things that look alike are often a
// planned cell apart, about 36 degrees, and a frame matched from one to the other fits its pixels as
// well as the right turn does, so only the sensor can tell them apart.
//
// Its heading and its tilt are wrong by different amounts. Steel in a room bends a compass by tens of
// degrees, differently in each direction, so two neighbours can be that far out against each other. At
// 28 degrees the two pictures a cell apart begin to be taken for each other. Gravity is right within a
// degree or two, but a lens guessed a tenth short adds four, and a phone swung 20 cm out in a small room
// four to seven.
constexpr double kHeadingBoundDeg = 22.0;
constexpr double kTiltBoundDeg = 15.0;
// How far from where the sensor has a thing its match is looked for: as far as the two bounds together turn a
// direction. Further, and more things look alike.
constexpr double kSearchedDeg = 27.0;

// What the sensor says of a pair: the turn that carries a direction in `a` to `b`, and which way is up
// in `b`.
struct SensorWord {
  Quat turn;
  Vec3 up;

  // Whether the sensor could have been so wrong that this is the turn.
  bool Allows(const Quat& found) const {
    const Quat off = Multiply(found, Conjugate(turn));
    const double along = Dot(Vec3{off.x, off.y, off.z}, up);
    const Quat heading = Normalize(Quat{off.w, up.x * along, up.y * along, up.z * along});
    const Quat tilt = Normalize(Multiply(Conjugate(heading), off));
    return AngleBetween(heading, Quat{}) <= Radians(kHeadingBoundDeg) &&
           AngleBetween(tilt, Quat{}) <= Radians(kTiltBoundDeg);
  }

 private:
  static constexpr double Radians(double degrees) { return degrees * std::numbers::pi / 180.0; }
};

// What of the rows a set counts its frames do not have, or null: a set is a value its caller fills in.
const char* RowsMissing(const FeatureSet& set) {
  if (set.keypoints.width < kKeypointBytes) return "a keypoint frame's rows are too short for one";
  if (set.keypoints.height < set.count)
    return "a keypoint frame has fewer rows than its set counts";
  if (set.descriptors.height < set.count) {
    return "a descriptor frame has fewer rows than its set counts";
  }
  return nullptr;
}

// The keypoint rows of a set as directions, one for every row.
Result<std::vector<Bearing>> ReadBearings(const FeatureSet& set, const PinnedFrame& rows,
                                          const Intrinsics& lens) {
  std::vector<Bearing> bearings(static_cast<size_t>(set.count));
  for (int32_t row = 0; row < set.count; ++row) {
    float xy[2] = {0, 0};
    std::memcpy(xy, rows.Row(row), sizeof(xy));
    const Pixel pixel{static_cast<double>(xy[0]), static_cast<double>(xy[1])};
    // The shape the set names decides which way round the lens reads it (ADR 0082), so a keypoint
    // past that frame's edge was found in another frame, read the wrong way round.
    if (!(pixel.x >= 0.0 && pixel.x <= set.width && pixel.y >= 0.0 && pixel.y <= set.height)) {
      return Err<std::vector<Bearing>>(StatusCode::InvalidArgument, kComponent,
                                       "a keypoint lies outside the frame its set names");
    }
    const UnprojectedDirection unprojected = Unproject(lens, pixel);
    bearings[static_cast<size_t>(row)] = Bearing{unprojected.direction, pixel, unprojected.valid};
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
Result<cv::Mat> ReadDescriptors(const FeatureSet& set, const PinnedFrame& rows, int type) {
  const int32_t element = CV_ELEM_SIZE(type);
  if (set.descriptors.width % element != 0 || set.descriptors.stride % element != 0) {
    return Err<cv::Mat>(
        StatusCode::InvalidArgument, kComponent,
        "the descriptor rows are not a whole number of elements wide, or apart, for "
        "the detector that wrote them");
  }
  return Ok(cv::Mat(set.count, set.descriptors.width / element, type, rows.Row(0),
                    static_cast<size_t>(set.descriptors.stride)));
}

// How far apart two descriptors are: the bits in which they differ, or the square of the distance between
// two rows of floats.
float DescriptorDistance(const uint8_t* a, const uint8_t* b, int columns, int type) {
  if (type == CV_32F) {
    return static_cast<float>(cv::hal::normL2Sqr_(reinterpret_cast<const float*>(a),
                                                  reinterpret_cast<const float*>(b), columns));
  }
  // Eight bytes at a time, which WebAssembly counts in one instruction. OpenCV's own looks each byte up there.
  int differ = 0;
  int at = 0;
  for (; at + 8 <= columns; at += 8) {
    uint64_t left = 0, right = 0;
    std::memcpy(&left, a + at, 8);
    std::memcpy(&right, b + at, 8);
    differ += std::popcount(left ^ right);
  }
  for (; at < columns; ++at) differ += std::popcount(static_cast<uint8_t>(a[at] ^ b[at]));
  return static_cast<float>(differ);
}

// The row of `rows` most like `descriptor` among those that lie within the sensor's bound of `expected`,
// or -1 where none is clearly more like it than the next (Lowe's ratio test). There is always a nearest
// one, so without the test two frames of different things would match in full.
int NearestRow(const uint8_t* descriptor, const Vec3& expected, const cv::Mat& rows,
               const std::vector<Bearing>& bearings) {
  static const double near = std::cos(kSearchedDeg * std::numbers::pi / 180.0);
  constexpr float kNone = std::numeric_limits<float>::infinity();
  float first = kNone, second = kNone;
  int nearest = -1;
  for (int row = 0; row < rows.rows; ++row) {
    const Bearing& at = bearings[static_cast<size_t>(row)];
    if (Dot(at.direction, expected) < near || !at.usable) continue;
    const float apart = DescriptorDistance(descriptor, rows.ptr(row), rows.cols, rows.type());
    if (apart < first) {
      second = first;
      first = apart;
      nearest = row;
    } else {
      second = std::min(second, apart);
    }
  }
  const float ratio =
      static_cast<float>(rows.type() == CV_32F ? kLoweRatio * kLoweRatio : kLoweRatio);
  return second < kNone && first < ratio * second ? nearest : -1;
}

// The rows of `a` and `b` that are each other's nearest, `turn` carrying a direction in `a` to `b` as the
// sensor has it. Looked for only as far from there as the pair may turn at all, since a match further out
// can only be a wrong one, and a room is full of things that look alike (ADR 0112).
std::vector<std::pair<int, int>> MatchRows(const cv::Mat& a, const std::vector<Bearing>& bearingsA,
                                           const cv::Mat& b, const std::vector<Bearing>& bearingsB,
                                           const cv::Matx33d& turn) {
  std::vector<std::pair<int, int>> matches;
  for (int row = 0; row < a.rows; ++row) {
    const Bearing& at = bearingsA[static_cast<size_t>(row)];
    if (!at.usable) continue;
    const int found = NearestRow(a.ptr(row), Rotate(turn, at.direction), b, bearingsB);
    if (found < 0) continue;
    const Vec3& back = bearingsB[static_cast<size_t>(found)].direction;
    if (NearestRow(b.ptr(found), Rotate(turn.t(), back), a, bearingsA) == row) {
      matches.emplace_back(row, found);
    }
  }
  return matches;
}

// How near matches have to be to `turn` to agree with it, as a cosine, where those `among` usually are as near
// as they are.
double GateFor(const cv::Matx33d& turn, const std::vector<Vec3>& from, const std::vector<Vec3>& to,
               const std::vector<size_t>& among) {
  std::vector<double> near;
  near.reserve(among.size());
  for (const size_t at : among) near.push_back(Dot(Rotate(turn, from[at]), to[at]));
  const auto middle = near.begin() + static_cast<std::ptrdiff_t>(near.size() / 2);
  std::ranges::nth_element(near, middle);
  const double usual = std::acos(std::clamp(*middle, -1.0, 1.0));
  constexpr double kRadPerDeg = std::numbers::pi / 180.0;
  return std::cos(
      std::clamp(kTimesTheUsual * usual, kLeastInlierDeg * kRadPerDeg, kInlierDeg * kRadPerDeg));
}

/**
 * The rotation most of the correspondences agree on, found by RANSAC and refitted on its inliers.
 *
 * The prior is scored as one hypothesis among the sampled ones, and not descended from. So a sensor that
 * is right wins at once, and one that is wrong loses to the pixels.
 */
Result<PairwiseResult> FitRotation(const std::vector<Vec3>& from, const std::vector<Vec3>& to,
                                   const std::vector<Pixel>& source,
                                   const std::vector<Pixel>& observed, const SensorWord& sensor,
                                   const Intrinsics& lens) {
  const auto residualPx = [&](const cv::Matx33d& r, size_t at) -> double {
    const ProjectedPixel landed = Project(lens, Rotate(r, from[at]));
    if (!landed.valid) return std::numeric_limits<double>::infinity();
    const double dx = landed.pixel.x - observed[at].x;
    const double dy = landed.pixel.y - observed[at].y;
    return std::sqrt(dx * dx + dy * dy);
  };
  double near = std::cos(kInlierDeg * std::numbers::pi / 180.0);
  // Answers with what they count for: one that is a degree and a half off for half of an exact one. So the
  // search ends where most matches lie close together, and not half way between those and wrong ones beside
  // them.
  const auto countInliers = [&](const cv::Matx33d& r, std::vector<size_t>* keep) {
    keep->clear();
    double worth = 0.0;
    for (size_t at = 0; at < from.size(); ++at) {
      const double facing = Dot(Rotate(r, from[at]), to[at]);
      if (facing < near) continue;
      keep->push_back(at);
      constexpr double kHalf = 1.5 * std::numbers::pi / 180.0;
      worth += 1.0 / (1.0 + 2.0 * (1.0 - facing) / (kHalf * kHalf));
    }
    return worth;
  };

  // Not scored and then out-voted, because what lies past the bound can win on inliers.
  const auto withinBound = [&](const cv::Matx33d& r) { return sensor.Allows(FromMatrix(r)); };

  cv::Matx33d best = RotationMatrix(sensor.turn);
  std::vector<size_t> bestInliers;
  double most = countInliers(best, &bestInliers);

  // The same matches and the same prior give the same rotation, so the seed is fixed. The constants are
  // Knuth's MMIX.
  uint64_t seed = 0x9E3779B97F4A7C15ULL;
  const auto next = [&seed](size_t bound) {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<size_t>((seed >> 33) % bound);
  };
  // Shrinks as the search succeeds: with a consensus of some size in hand, fewer draws are needed
  // to be sure of having seen one that large.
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
    const double worth = countInliers(sampled, &candidate);
    if (worth > most) {
      most = worth;
      best = sampled;
      bestInliers = candidate;
      // By how many they are and not by what they count for. So it can end at a turn that lets by right matches
      // and wrong ones beside them, a degree out. Going on until the best was found cost more draws, and of 84
      // drawn captures the pictures came out no better.
      budget = std::min(budget, RansacSampleBudget(static_cast<double>(bestInliers.size()) /
                                                   static_cast<double>(from.size())));
    }
  }

  const auto tooFew = [&] {
    return Err<PairwiseResult>(
        StatusCode::RegistrationFailed, kComponent,
        "no rotation was agreed on by enough correspondences: the best had " +
            std::to_string(bestInliers.size()));
  };
  if (bestInliers.size() < kMinimumCorrespondences) return tooFew();

  // The least-squares fit to everything that agrees, made again until the same matches agree with it.
  // Taken even where a match at the edge of the gate falls out: what the search found carries all of
  // the scatter of the few matches it was drawn from. The gate is as narrow as those that agree allow.
  near = std::max(near, GateFor(best, from, to, bestInliers));
  countInliers(best, &bestInliers);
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
      return Err<PairwiseResult>(
          StatusCode::RegistrationFailed, kComponent,
          "the matches that agree turn the pair too far from what the sensor says");
    }
    countInliers(refined, &candidate);
    if (candidate.size() < kMinimumCorrespondences) break;
    best = refined;
    if (candidate == bestInliers) {
      const double narrower = std::max(GateFor(best, from, to, bestInliers), near);
      if (narrower == near) break;
      near = narrower;
      countInliers(best, &candidate);
    }
    std::swap(bestInliers, candidate);
  }
  // Once more, since a narrower gate may have let enough of them by no longer.
  if (bestInliers.size() < kMinimumCorrespondences) return tooFew();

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
      from.empty() ? 0.0
                   : static_cast<double>(bestInliers.size()) / static_cast<double>(from.size());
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
 * log(1 - w^2)` draws reach confidence `p` of having drawn such a pair at least once: 40 at the gate.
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
                                                                   const Quat& poseA,
                                                                   const Quat& poseB,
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
  for (const FeatureSet* set : {&a, &b}) {
    if (const char* missing = RowsMissing(*set)) {
      return Err<PairwiseResult>(StatusCode::InvalidArgument, kComponent, missing);
    }
  }
  // Refused and not read as the identity, which is a rotation: it says the phone did not turn.
  if (!IsUsableRotation(poseA) || !IsUsableRotation(poseB)) {
    return Err<PairwiseResult>(StatusCode::InvalidArgument, kComponent,
                               "a pose of the sensor is not a usable rotation");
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
    // A store's own refusal says that it was the store that refused.
    SPH_TRY(const PinnedFrame keypointsA, PinnedFrame::Open(frames_, a.keypoints));
    SPH_TRY(const PinnedFrame descriptorsA, PinnedFrame::Open(frames_, a.descriptors));
    SPH_TRY(const PinnedFrame keypointsB, PinnedFrame::Open(frames_, b.keypoints));
    SPH_TRY(const PinnedFrame descriptorsB, PinnedFrame::Open(frames_, b.descriptors));

    SPH_TRY(const std::vector<Bearing> bearingsA, ReadBearings(a, keypointsA, lensA));
    SPH_TRY(const std::vector<Bearing> bearingsB, ReadBearings(b, keypointsB, lensB));

    const int type = DescriptorType(detector_);
    SPH_TRY(const cv::Mat matA, ReadDescriptors(a, descriptorsA, type));
    SPH_TRY(const cv::Mat matB, ReadDescriptors(b, descriptorsB, type));
    // A caller that sets a width itself can still make them differ.
    if (matA.cols != matB.cols) {
      return Err<PairwiseResult>(StatusCode::InvalidArgument, kComponent,
                                 "the two feature sets have different descriptor widths");
    }

    const Quat unitB = Normalize(poseB);
    const SensorWord sensor{Normalize(Multiply(Conjugate(unitB), Normalize(poseA))),
                            Rotate(Conjugate(unitB), Vec3{0, 1, 0})};

    const std::vector<std::pair<int, int>> matches =
        MatchRows(matA, bearingsA, matB, bearingsB, RotationMatrix(sensor.turn));

    std::vector<Vec3> fromAll;
    std::vector<Vec3> toAll;
    std::vector<Pixel> source;
    std::vector<Pixel> observed;
    for (const auto& [rowA, rowB] : matches) {
      const size_t ia = static_cast<size_t>(rowA);
      const size_t ib = static_cast<size_t>(rowB);
      fromAll.push_back(bearingsA[ia].direction);
      toAll.push_back(bearingsB[ib].direction);
      source.push_back(bearingsA[ia].pixel);
      observed.push_back(bearingsB[ib].pixel);
    }

    if (fromAll.size() < kMinimumCorrespondences) {
      return Err<PairwiseResult>(StatusCode::RegistrationFailed, kComponent,
                                 "too few correspondences survived the ratio test to fit a "
                                 "rotation: " +
                                     std::to_string(fromAll.size()));
    }

    const Result<PairwiseResult> fitted =
        FitRotation(fromAll, toAll, source, observed, sensor, lensB);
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

// What a prior counts for beside a pair. It is there to say which way the whole answer faces, and must
// not bend its shape. The priors of a part drift together, and all of them pull against the few pairs that
// join it to the next, which can count for as little as a ten-thousandth.
constexpr double kPriorWeight = 1e-9;

namespace {

// What the sensor's turn between two neighbours counts for beside a pair, where no pair joins them: a fifth of
// the best. It is degrees out, but a frame that matches nothing has nothing better, and a ring with one link
// missing is held closed by it. With twice as much the rooms of things that look alike come out better, and
// a compass that is bent by 30 degrees tears a ring open.
constexpr double kSensedCounts = 0.5;
// How far from where the rest puts two frames the sensor's turn between them counts for a quarter of
// that, in degrees. A bent compass puts some of them tens of degrees out, and those are not to bend
// frames that the pixels hold.
constexpr double kSensedDoubtDeg = 5.0;
// How far the pairs may leave two neighbours from what the sensor says before it is heard, in degrees. It
// is that far out itself, so under it there is nothing to choose between the two, and it could only bend
// what the pixels hold.
constexpr double kSensedSilentDeg = 6.0;
// How far out a pair is where nothing shows it, in degrees: a phone on an arm, in a room.
constexpr double kPairUsuallyOutDeg = 1.5;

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
// How precise a least has to be to be taken, in log scale. The scale it is taken instead of is a guess:
// nobody measured the lens, and a phone on an arm reads as one up to a sixth longer. So a least this
// unsure is still the better of the two (ADR 0110). Read from the pairs' own residuals, which no loop
// absorbs, and not from how far the loops fail to close at the least: that says nothing of how far noise
// has moved the least (ADR 0066).
constexpr double kFocalPrecision = 0.03;
// The step either side of the least that the precision is measured across: wide enough that the
// solver's stopping rule is small beside the change it makes, narrow enough that the cost is still
// the parabola it is near the least.
constexpr double kPrecisionStep = 0.005;

// Every match of a pair is out by the same amount where the lens is a little wrong, or the phone moved
// as it turned. No number of matches averages that away, so no pair counts for more than this many. Not
// many more, or in a bare room the few pairs with most matches say how long the lens is (ADR 0112).
constexpr double kMostAPairCounts = 2.5;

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

Quat Between(const std::vector<Quat>& rotations, const RelativeRotation& edge) {
  return Normalize(Multiply(Conjugate(rotations[static_cast<size_t>(edge.to)]),
                            rotations[static_cast<size_t>(edge.from)]));
}

double DegreesFrom(const std::vector<Quat>& rotations, const RelativeRotation& edge) {
  return AngleBetween(Between(rotations, edge), edge.rotation) * 180.0 / std::numbers::pi;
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

// How far out a pair is, in degrees, as the loops show it: what they fail to close by, for each loop there
// is. One loop says little, so to begin with a pair is taken to be as far out as a phone on an arm puts it.
double PairsOutDeg(const std::vector<RelativeRotation>& pairs, const AveragedRotations& averaged) {
  double misfit = 0.0;
  double weight = 0.0;
  for (const RelativeRotation& pair : pairs) {
    if (std::binary_search(averaged.unplaced.begin(), averaged.unplaced.end(), pair.from)) continue;
    const double out = DegreesFrom(averaged.rotations, pair);
    misfit += pair.weight * out * out;
    weight += pair.weight;
  }
  const int placed = static_cast<int>(averaged.rotations.size() - averaged.unplaced.size());
  const int loops = averaged.edgesUsed - (placed - averaged.pieces);
  if (loops <= 0) return kPairUsuallyOutDeg;
  // What all the loops fail to close by together, for a pair of the usual weight. A loop is out about three
  // axes, so it says as much as three guesses.
  const double shown = misfit * averaged.edgesUsed / weight;
  return std::sqrt((kPairUsuallyOutDeg * kPairUsuallyOutDeg + 3.0 * shown) / (1.0 + 3.0 * loops));
}

// The turn the sensor reports between every two neighbours that no chain of pairs joins, or that the pairs
// leave far from it, as `averaged` has them. Between the two and not from north, because what is wrong with
// one is mostly wrong with the other too. It counts for less the more exact the pairs are.
std::vector<RelativeRotation> SensedBetween(const std::vector<Quat>& anchors,
                                            const std::vector<RelativeRotation>& pairs,
                                            const AveragedRotations& averaged,
                                            const Intrinsics& lens) {
  const double exact = PairsOutDeg(pairs, averaged) / kPairUsuallyOutDeg;
  const double counts = kSensedCounts * std::min(1.0, exact * exact);
  Joined joined(anchors.size());
  for (const RelativeRotation& pair : pairs) joined.Join(pair);
  // Neighbours are frames that look within the narrower field of view of each other.
  const double reach = 2.0 * std::atan(std::min(lens.width / lens.fx, lens.height / lens.fy) / 2.0);
  std::vector<RelativeRotation> sensed;
  for (int32_t a = 0; a < static_cast<int32_t>(anchors.size()); ++a) {
    const Quat& first = anchors[static_cast<size_t>(a)];
    if (!IsUsableRotation(first)) continue;
    for (int32_t b = a + 1; b < static_cast<int32_t>(anchors.size()); ++b) {
      const Quat& second = anchors[static_cast<size_t>(b)];
      if (!IsUsableRotation(second)) continue;
      if (AngleBetweenDirections(Direction(first), Direction(second)) >= reach) continue;
      RelativeRotation turn{a, b, {}, counts};
      turn.rotation = Between(anchors, turn);
      if (joined.Root(a) == joined.Root(b) &&
          DegreesFrom(averaged.rotations, turn) < kSensedSilentDeg) {
        continue;
      }
      sensed.push_back(turn);
    }
  }
  return sensed;
}

// The pairs, and what the sensor says beside them, solved together, and then again with each of the
// sensor's turns counting for less the further the first answer leaves it. `sensed` is left with what each
// then counted for.
AveragedRotations SolveWithSensor(const std::vector<RelativeRotation>& pairs,
                                  const std::vector<Quat>& anchors,
                                  std::vector<RelativeRotation>* sensed) {
  std::vector<RelativeRotation> all = pairs;
  all.insert(all.end(), sensed->begin(), sensed->end());
  AveragedRotations averaged = AverageRotations(all, anchors, kPriorWeight);
  if (!averaged.valid || sensed->empty()) return averaged;
  for (size_t e = 0; e < sensed->size(); ++e) {
    RelativeRotation& turn = (*sensed)[e];
    const double out = DegreesFrom(averaged.rotations, turn) / kSensedDoubtDeg;
    turn.weight /= (1.0 + out * out) * (1.0 + out * out);
    all[pairs.size() + e] = turn;
  }
  return AverageRotations(all, anchors, kPriorWeight);
}

// The solve under one focal scale, and how far it leaves the pairs refitted under it.
struct FocalTrial {
  double costDeg2 = std::numeric_limits<double>::infinity();
  // Each scored edge's error as a rotation vector in degrees, then each of the sensor's turns', and the
  // inverse of each pair's information about its own rotation: what the precision of a least is read
  // from.
  std::vector<cv::Vec3d> errorsDeg;
  std::vector<cv::Matx33d> spreads;
  // The pairs' own residual per match and axis, in square degrees, after each Kabsch fit.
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
                         std::vector<RelativeRotation> edges, const std::vector<ScoredEdge>& scored,
                         const std::vector<RelativeRotation>& sensed,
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
    for (size_t i = 0; i < from.size(); ++i) {
      const cv::Vec3d seen(to[i].x, to[i].y, to[i].z);
      const cv::Vec3d moved = fitted * cv::Vec3d(from[i].x, from[i].y, from[i].z);
      const double deg =
          std::acos(std::clamp(moved.dot(seen), -1.0, 1.0)) * 180.0 / std::numbers::pi;
      squares += deg * deg;
      information += cv::Matx33d::eye() - seen * seen.t();
    }
    freedoms += 2.0 * static_cast<double>(from.size()) - 3.0;
    trial.spreads.push_back(information.inv());
  }
  trial.residualDeg2 = squares / freedoms;
  std::vector<RelativeRotation> judged;
  for (const ScoredEdge& at : scored) judged.push_back(edges[at.edge]);
  judged.insert(judged.end(), sensed.begin(), sensed.end());
  edges.insert(edges.end(), sensed.begin(), sensed.end());
  const AveragedRotations averaged = AverageRotations(edges, anchors, kPriorWeight);
  if (!averaged.valid) return trial;
  double sum = 0.0;
  double weights = 0.0;
  for (const RelativeRotation& edge : judged) {
    const Quat solved = Between(averaged.rotations, edge);
    const double deg = AngleBetween(solved, edge.rotation) * 180.0 / std::numbers::pi;
    sum += edge.weight * deg * deg;
    weights += edge.weight;
    // In the pair's second frame, where its information was gathered.
    Quat off = Normalize(Multiply(edge.rotation, Conjugate(solved)));
    if (off.w < 0.0) off = Quat{-off.w, -off.x, -off.y, -off.z};
    const double half = std::sqrt(off.x * off.x + off.y * off.y + off.z * off.z);
    const double perUnit = half > 0.0 ? 2.0 * std::atan2(half, off.w) / half : 2.0;
    trial.errorsDeg.push_back(cv::Vec3d(off.x, off.y, off.z) *
                              (perUnit * 180.0 / std::numbers::pi));
  }
  trial.costDeg2 = sum / weights;
  return trial;
}

// How far noise could have moved the least, as a standard deviation in log scale: the matches' noise,
// through what each pair's matches say of its rotation, over how fast the errors move with the scale. The
// sensor's turns have no matches to read a noise from, and are taken to be out by what they are doubted at.
double FocalScaleSpread(const FocalTrial& best, const FocalTrial& shorter, const FocalTrial& longer,
                        const std::vector<RelativeRotation>& judged) {
  double noise = 0.0;
  double signal = 0.0;
  for (size_t e = 0; e < judged.size(); ++e) {
    const double weight = judged[e].weight;
    const cv::Vec3d moves =
        (longer.errorsDeg.at(e) - shorter.errorsDeg.at(e)) * (1.0 / (2.0 * kPrecisionStep));
    const double through = e < best.spreads.size()
                               ? best.residualDeg2 * moves.dot(best.spreads[e] * moves)
                               : kSensedDoubtDeg * kSensedDoubtDeg * moves.dot(moves);
    noise += weight * weight * through;
    signal += weight * moves.dot(moves);
  }
  if (!(signal > 0.0)) return std::numeric_limits<double>::infinity();
  return std::sqrt(noise) / signal;
}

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
// than they usually are from each other, is about something else. Both, because a lens or an arm that puts
// every pair degrees out leaves one of them no wronger than the rest. On an arm the errors of a ring add
// up at the link that is judged: at three times, 28 right pairs were left out of 63 drawn captures, and each
// time the ring opened there.
constexpr double kWrongPairDeg = 1.0;
constexpr double kWrongPairTimes = 4.0;
// At most one pair in this many is left out. Past that they are not the exception.
constexpr size_t kPairsToOneWrong = 10;
// Below this share of a pair's own weight, what the others say of its two frames is no check on it.
constexpr double kChecked = 0.01;
// The share of what one wrong pair does to all the others that another pair could be the cause of as
// well. In a loop no other pair crosses it is all of it, between any two, and nothing says which is
// wrong. Past this share the two are taken to be such a pair.
constexpr double kAsLikelyAnother = 0.9;

// How far each pair is from what the others say of its two frames, in degrees, and the share of the say in it
// that they have: none where they are no check, and for a pair of frames that nothing places.
struct Disagreements {
  cv::Mat_<double> give;
  std::vector<double> apartDeg;
  std::vector<double> othersShare;
};

/**
 * A solve shares a wrong pair's error out, and a heavy one hands most of it to its lighter neighbours. So a
 * pair is judged by how far it would be from a solve made without it, which near a solution is what it is
 * left over the share of the say the others have.
 */
Disagreements DisagreementsOf(const std::vector<RelativeRotation>& edges,
                              const AveragedRotations& averaged) {
  Disagreements found{Give(edges, averaged.rotations.size()),
                      std::vector<double>(edges.size(), 0.0),
                      std::vector<double>(edges.size(), 0.0)};
  if (found.give.empty()) return found;
  std::vector<bool> unplaced(averaged.rotations.size(), false);
  for (const int32_t i : averaged.unplaced) unplaced[static_cast<size_t>(i)] = true;
  for (size_t e = 0; e < edges.size(); ++e) {
    // One end answers for both, since the pair joins them.
    if (unplaced[static_cast<size_t>(edges[e].from)]) continue;
    const double share = 1.0 - edges[e].weight * Parted(found.give, edges[e], edges[e]);
    if (share < kChecked) continue;
    found.othersShare[e] = share;
    found.apartDeg[e] = DegreesFrom(averaged.rotations, edges[e]) / share;
  }
  return found;
}

// How far a pair usually is from what the others say, in degrees, and none where no pair is checked.
double UsuallyApartDeg(const std::vector<RelativeRotation>& edges,
                       const AveragedRotations& averaged) {
  const Disagreements all = DisagreementsOf(edges, averaged);
  std::vector<double> checked;
  for (size_t e = 0; e < edges.size(); ++e) {
    if (all.othersShare[e] > 0.0) checked.push_back(all.apartDeg[e]);
  }
  if (checked.empty()) return 0.0;
  const auto middle = checked.begin() + static_cast<std::ptrdiff_t>(checked.size() / 2);
  std::nth_element(checked.begin(), middle, checked.end());
  return *middle;
}

// A pair the others contradict, as an index among the edges, by how much, and whether another could as well be
// the one that is wrong.
struct Contradicted {
  size_t edge = 0;
  double apartDeg = 0;
  bool orAnother = false;
};

// The pair the others contradict most: the one that taking out takes most out of the error of the whole
// solve. One that is `cleared` is still counted among the others, and never the answer.
std::optional<Contradicted> MostContradicted(const std::vector<RelativeRotation>& edges,
                                             const std::vector<bool>& cleared,
                                             const AveragedRotations& averaged) {
  const Disagreements all = DisagreementsOf(edges, averaged);
  std::optional<Contradicted> worst;
  double relief = 0.0;
  for (size_t e = 0; e < edges.size(); ++e) {
    if (cleared[e]) continue;
    const double relieved =
        edges[e].weight * all.apartDeg[e] * all.apartDeg[e] * all.othersShare[e];
    if (relieved <= relief) continue;
    relief = relieved;
    worst = Contradicted{e, all.apartDeg[e], false};
  }
  if (!worst || worst->apartDeg <= kWrongPairDeg) return std::nullopt;
  for (size_t e = 0; e < edges.size(); ++e) {
    if (e == worst->edge || all.othersShare[e] == 0.0) continue;
    const double parted = Parted(all.give, edges[e], edges[worst->edge]);
    const double alike = edges[e].weight * edges[worst->edge].weight * parted * parted /
                         (all.othersShare[e] * all.othersShare[worst->edge]);
    if (alike > kAsLikelyAnother) worst->orAnother = true;
  }
  return worst;
}

// The focal scale the pairs close best under, or none where they do not say it precisely. A pair alone
// cannot: its pixels fit as well within a few percent of the truth, where a ring fails to close by three
// degrees a percent. So the search is over the solve and not over any pair (ADR 0066). What the sensor
// says of neighbours that no pair joins closes the rings that have a gap: coarsely, but a pair that
// spans the wrong angle under a wrong lens does so a tenth out (ADR 0110).
//
// Scored on the pairs whose frames the solve placed, and on the matches with a direction at the
// shortest focal length searched, so every scale is scored on the same evidence. A pair left with
// fewer than three has nothing to check its rotation against, and then there is no fit.
std::optional<double> FitFocalScale(const Intrinsics& initial,
                                    const std::vector<RelativeRotation>& edges,
                                    const std::vector<const PairwiseResult*>& sources,
                                    const std::vector<Shape>& shapes,
                                    const std::vector<Quat>& anchors,
                                    const std::vector<RelativeRotation>& sensed,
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
    if (unplaced[static_cast<size_t>(edges[e].from)] ||
        unplaced[static_cast<size_t>(edges[e].to)]) {
      continue;
    }
    ScoredEdge at{e,
                  {},
                  shapes[static_cast<size_t>(edges[e].from)],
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
  if (scored.empty()) return std::nullopt;
  std::vector<RelativeRotation> judged = std::move(scoredEdges);
  judged.insert(judged.end(), sensed.begin(), sensed.end());
  if (!ClosesALoop(judged, anchors.size())) return std::nullopt;

  // One trial that cannot be scored is no answer: tangential distortion can take a match's direction
  // at one scale and give it back at the next, and the search would settle at the edge of that gap.
  bool everyTrialScored = true;
  const auto trial = [&](double logScale, const Intrinsics& under) {
    FocalTrial scoredTrial =
        TryFocalScale(std::exp(logScale), under, edges, scored, sensed, anchors);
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
  if (!everyTrialScored) return std::nullopt;
  // Rising on both sides, so an end of the bracket with the cost lower still past it is no least.
  const bool least = shorter.costDeg2 > best.costDeg2 && longer.costDeg2 > best.costDeg2;
  const double unsure = FocalScaleSpread(best, shorter, longer, judged);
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
    if (!read.indexOf.emplace(prior.frame.value, static_cast<int32_t>(read.anchors.size()))
             .second) {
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
  if (pair.inliers < 1 || pair.correspondences < pair.inliers)
    return "has counts no engine fills in";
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
  std::vector<bool>
      cleared;  // parallel too: contradicted by the others, and borne out by the sensor
  size_t leftOut = 0;

  void Add(const RelativeRotation& edge, const PairwiseResult* source) {
    edges.push_back(edge);
    sources.push_back(source);
    cleared.push_back(false);
  }

  void Remove(size_t at) {
    const auto place = static_cast<std::ptrdiff_t>(at);
    edges.erase(edges.begin() + place);
    sources.erase(sources.begin() + place);
    cleared.erase(cleared.begin() + place);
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
BelievedPairs PairsUnder(const Intrinsics& lens, BelievedPairs pairs,
                         const std::vector<Shape>& shapes) {
  for (size_t e = 0; e < pairs.edges.size(); ++e) {
    RelativeRotation& edge = pairs.edges[e];
    const MatchedDirections read = DirectionsUnder(lens, pairs.sources[e]->inlierMatches,
                                                   shapes[static_cast<size_t>(edge.from)],
                                                   shapes[static_cast<size_t>(edge.to)]);
    if (read.turned) edge.rotation = FromMatrix(read.turn);
  }
  return pairs;
}

// Whether the sensor is clearly nearer to what a pair says than to what the others make of its two frames
// without it. All of a ring's small errors meet at the one link that is taken away, so a right pair can look as
// far out as a wrong one, and leaving it out tears the ring open there. The sensor is out by degrees and
// not by the sum of a ring's.
bool SensorBearsOut(const RelativeRotation& pair, const AveragedRotations& others,
                    const std::vector<Quat>& anchors) {
  if (!IsUsableRotation(anchors[static_cast<size_t>(pair.from)]) ||
      !IsUsableRotation(anchors[static_cast<size_t>(pair.to)])) {
    return false;
  }
  const Quat sensed = Between(anchors, pair);
  return AngleBetween(Between(others.rotations, pair), sensed) -
             AngleBetween(pair.rotation, sensed) >
         kSensedSilentDeg * std::numbers::pi / 180.0;
}

// Leaves out the pairs that the others contradict, and the sensor too where it is a `witness`, and solves
// again without them. One at a time, because the worst wrong pair bends what the others are judged against.
//
// Where nothing says which of several is wrong, all of them stay. But one of those is set aside until the
// rest are judged, since what the wrong one bends would hide the next.
void LeaveOutContradicted(const std::vector<Quat>& anchors, bool witness, BelievedPairs* pairs,
                          AveragedRotations* averaged) {
  const size_t most = pairs->edges.size() / kPairsToOneWrong;
  BelievedPairs setAside;
  while (averaged->valid && pairs->leftOut < most) {
    const std::optional<Contradicted> worst =
        MostContradicted(pairs->edges, pairs->cleared, *averaged);
    if (!worst) break;
    const size_t at = worst->edge;
    BelievedPairs others = *pairs;
    others.Remove(at);
    AveragedRotations without = AverageRotations(others.edges, anchors, kPriorWeight);
    // Against how well the others agree once it is gone. A wrong pair puts out every pair that shares a loop
    // with it, and two of them would hide behind what they do.
    if (worst->apartDeg <= kWrongPairTimes * UsuallyApartDeg(others.edges, without)) break;
    if (witness && without.valid && SensorBearsOut(pairs->edges[at], without, anchors)) {
      pairs->cleared[at] = true;
      continue;
    }
    if (worst->orAnother) {
      setAside.Add(pairs->edges[at], pairs->sources[at]);
    } else {
      ++others.leftOut;
    }
    *pairs = std::move(others);
    *averaged = std::move(without);
  }
  for (size_t i = 0; i < setAside.edges.size(); ++i) {
    pairs->Add(setAside.edges[i], setAside.sources[i]);
  }
  if (!setAside.edges.empty()) *averaged = AverageRotations(pairs->edges, anchors, kPriorWeight);
}

// Leaves out the pairs that are wrong. The sensor can be out as well, and then it speaks for a wrong pair
// and the right ones round that go one after the other. So where it kept a pair and others went, they are
// judged again without it, and of the two answers the one that calls fewer pairs wrong is taken.
void LeaveOutWrongPairs(const std::vector<Quat>& anchors, BelievedPairs* pairs,
                        AveragedRotations* averaged) {
  BelievedPairs heard = *pairs;
  AveragedRotations heardAs = *averaged;
  LeaveOutContradicted(anchors, true, &heard, &heardAs);
  const bool kept =
      std::find(heard.cleared.begin(), heard.cleared.end(), true) != heard.cleared.end();
  if (kept && heard.leftOut > 0) {
    LeaveOutContradicted(anchors, false, pairs, averaged);
    if (averaged->valid && pairs->leftOut < heard.leftOut) return;
  }
  *pairs = std::move(heard);
  *averaged = std::move(heardAs);
}

// The answer to `pairs` with what the sensor says of the neighbours they do not join. What is reported of
// it is what the pairs alone came to, `averaged`: the sensor holds pieces beside each other and does not
// make one of them, and an error is a pair's.
AveragedRotations HeldBySensor(const std::vector<RelativeRotation>& pairs,
                               const std::vector<Quat>& anchors, const Intrinsics& lens,
                               AveragedRotations averaged) {
  std::vector<RelativeRotation> sensed = SensedBetween(anchors, pairs, averaged, lens);
  if (sensed.empty()) return averaged;
  AveragedRotations held = SolveWithSensor(pairs, anchors, &sensed);
  if (!held.valid) return averaged;
  averaged.rotations = std::move(held.rotations);
  averaged.converged = held.converged;
  std::vector<double> errors;
  for (const RelativeRotation& pair : pairs) {
    const auto placed = [&](int32_t i) {
      return !std::binary_search(averaged.unplaced.begin(), averaged.unplaced.end(), i);
    };
    if (placed(pair.from)) errors.push_back(DegreesFrom(averaged.rotations, pair));
  }
  if (!errors.empty()) {
    std::sort(errors.begin(), errors.end());
    averaged.medianEdgeErrorDeg = errors[errors.size() / 2];
    averaged.maxEdgeErrorDeg = errors.back();
  }
  return averaged;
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
    return Err<GlobalSolution>(
        StatusCode::Internal, kComponent,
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
  AveragedRotations averaged = AverageRotations(believed.edges, frames.anchors, kPriorWeight);

  // The lens before the pairs. Under one a tenth out a ring's pairs do not add up to a full turn, and the
  // ones that close it look wrong. So it is fitted to all of them, they are judged under it, and where that
  // leaves one out it is fitted once more.
  constexpr int kMostFits = 2;
  std::optional<double> scale;
  for (int round = 0; round < kMostFits; ++round) {
    std::vector<RelativeRotation> sensed =
        SensedBetween(frames.anchors, believed.edges, averaged, initial);
    (void)SolveWithSensor(believed.edges, frames.anchors, &sensed);
    const std::optional<double> fitted = FitFocalScale(
        initial, believed.edges, believed.sources, frames.shapes, frames.anchors, sensed, averaged);
    if (!fitted) break;
    scale = fitted;
    const std::vector<const PairwiseResult*> fittedOn = std::move(believed.sources);
    believed = PairsUnder(ScaledLens(initial, *scale), accepted.value, frames.shapes);
    averaged = AverageRotations(believed.edges, frames.anchors, kPriorWeight);
    LeaveOutWrongPairs(frames.anchors, &believed, &averaged);
    if (std::is_permutation(fittedOn.begin(), fittedOn.end(), believed.sources.begin(),
                            believed.sources.end())) {
      break;
    }
  }
  if (!scale) LeaveOutWrongPairs(frames.anchors, &believed, &averaged);
  // Everything the solver refuses is refused above with its reason.
  if (!averaged.valid) {
    return Err<GlobalSolution>(StatusCode::Internal, kComponent,
                               "the rotation solver refused input this engine had checked");
  }

  averaged = HeldBySensor(believed.edges, frames.anchors, initial, std::move(averaged));

  GlobalSolution solution = NameFrames(averaged, priors);
  for (size_t e = 0; e < believed.edges.size(); ++e) {
    const PairwiseResult& pair = *believed.sources[e];
    const bool placed = !std::ranges::binary_search(averaged.unplaced, believed.edges[e].from);
    if (placed && !pair.inlierMatches.empty()) {
      solution.matched.push_back(MatchedFrames{pair.a, pair.b, pair.inlierMatches});
    }
  }
  solution.pairsLeftOut = static_cast<int32_t>(believed.leftOut);
  solution.focalScale = scale.value_or(1.0);
  solution.intrinsics = scale ? ScaledLens(initial, *scale) : initial;
  return Ok(std::move(solution));
}

}  // namespace sphanorama
