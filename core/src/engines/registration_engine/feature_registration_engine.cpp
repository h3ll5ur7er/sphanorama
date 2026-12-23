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

// **Checked rather than relied on.** `types.h` promises that zero means unstamped, and the whole of
// what keeps that promise is the offset above — over enumerators that live in another header, where
// nothing says they start at zero. A `FeatureDetector` renumbered to include zero's preimage would
// make an engine stamp 0, and then two sets nobody stamped would match each other under whatever
// metric that engine happened to have. At compile time, so it costs nothing to run and cannot be
// forgotten.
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

// `kMaxFeaturesPerFrame` is in the header, because a test has to build the same detector with the
// same cap to check this engine against. Measured on this repository's own test texture at
// 2048x2048, uncapped: SIFT returns 7,567 (3.87 MB of descriptors for one frame, 232 MB over the
// sixty a sphere plans) and AKAZE returns 14,656 — decimal megabytes, as ADR 0051 counts them. A
// capture frame is several times that again in pixels.
//
// ORB used to be listed beside them as "flatlines at 500", which was its own default being reported
// back as though it were a measurement: there is no uncapped ORB to take. `cv::ORB::create()`
// defaults `nfeatures` to 500 and `create(0)` means *zero* rather than unlimited, so the only way to
// ask is to name a big number — and the number you get back depends on how big. Asked for a million
// it answers 622,433 on that texture; the count is still climbing there, and saturates at 693,641
// from two million upward. The first version of this line quoted the 622,433 alone as though it
// were the ceiling, which is the same mistake one step out from the one this paragraph exists to
// correct: a figure that is an artefact of what was asked, reported as a property of the detector.

/**
 * How a format carries its luma, and the one place that is decided.
 *
 * There were three copies of this fact: this list, `LumaOf`'s switch over the same five formats,
 * and a `luma.empty()` check after the call. A reviewer showed the third could never fire — the
 * only way `LumaOf` answers empty is a format this function has already refused — which is what a
 * fact held in three places looks like just before one of them drifts. Deriving the other two from
 * this leaves one list to get wrong.
 */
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

/**
 * Bytes one pixel occupies in the row this engine reads.
 *
 * Derived from `LumaKindOf` rather than from `BytesPerPixel`, so the width the bounds below are
 * computed from and the width the read actually steps come from **one** authority. They agreed
 * before — 4 for the two four-channel formats, and 1 for the three planar ones, where
 * `BytesPerPixel` answers 0 and a `std::max(..., 1)` floor rescued it — but nothing made them, and
 * a reviewer named the shape that breaks it: a packed 4:2:2 format handled here as a new kind
 * stepping two bytes, while `BytesPerPixel` goes on answering 0 and the floor makes it 1. Every
 * guard would then pass on a span half the size the read needs.
 */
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
      // `Extract` refuses this format before pinning, so this arm is how the switch stays total
      // rather than a state anything reaches.
      break;
  }
  return {};
}

/**
 * A frame this engine allocated, forgotten again unless the extraction commits it.
 *
 * The manual rollback this replaces was correct for the two failures it was written for and could
 * not be correct for a third: a `cv::Exception` unwinds past every `return` an error path is made
 * of. Ownership of a half-built answer is what a destructor is for, and the distinction that makes
 * it safe is unchanged — these frames are *this call's*, created here and seen by nobody, so
 * forgetting them drops nothing a caller could still want. A frame handed *in* is never forgotten.
 */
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

  // **What the handle claims, against what the store actually handed over.** A `FrameRef` is a
  // plain value the caller passes in and `Find` keys on `id` alone, so nothing upstream makes its
  // geometry describe the allocation: the width, height and stride are the *caller's* account of a
  // frame, and `Pin` returns the entry's real span regardless. Without this, every read below
  // indexed that span with that account — a frame allocated honestly at 128x128 and then extracted
  // under a handle claiming one row more gives `heap-buffer-overflow READ of size 128` inside
  // `detectAndCompute`, which a reviewer reproduced here under AddressSanitizer.
  //
  // `SharpnessFrameQualityEngine::Measure` carries the same two checks, added after the same
  // overflow was reproduced there. This engine was written from that one — its `HasReadableLuma`,
  // its `Unpin`, its width and height line — and stopped one guard short, which is how a copied
  // function loses the part that is not about what it obviously does.
  //
  // In int64 and narrowed once: the obvious form is int32 * int32, and a width near the top of the
  // range times four bytes a pixel overflows before the comparison that would have refused it.
  // One byte per pixel for the planar formats, which is all `LumaOf` reads of them.
  const int64_t bytesPerPixel = LumaRowBytesPerPixel(frame.format);
  const int64_t rowBytes = static_cast<int64_t>(frame.width) * bytesPerPixel;
  const int64_t stride = frame.stride > 0 ? frame.stride : rowBytes;
  if (stride < rowBytes) {
    // Not because it reads out of bounds — it does not. Rows that overlap are not a frame anybody
    // allocated. Refusing it here rather than letting `cv::Mat` assert also keeps the answer a
    // refusal a caller can branch on, instead of an `Internal` carrying OpenCV's text.
    return Err<FeatureSet>(StatusCode::InvalidArgument, kComponent,
                           "this frame's stride is narrower than one row of it");
  }
  const int64_t held = static_cast<int64_t>(pinned.value.size());
  // **Asked by division, because the multiply is the thing that overflows.** An earlier version of
  // this guard widened `width * bytesPerPixel` into int64 and then multiplied again without asking
  // the same question of the second product: with `stride <= 0` the fallback is `rowBytes`, which is
  // bounded by 2^33 rather than by `int32_t`, so `INT32_MAX` rows of it reached ~1.8e19 and wrapped
  // negative — and a negative total is smaller than any size, so the guard passed exactly the handle
  // it exists to refuse.
  //
  // Which of the two checks actually refuses that handle is worth being exact about, because the
  // test above passes either way and it would be easy to credit the wrong one. It is the row-bytes
  // check: a width big enough to overflow the product is a width whose single row already exceeds
  // anything the store is holding. That in turn bounds the fallback stride, so with both checks
  // present the product below cannot reach the top of `int64_t` from any allocation that fits in
  // memory. The division form is kept anyway — not as a second guard, but because it is how this
  // one is written so that nobody has to redo that argument when a caller or a format changes.
  const int64_t rows = static_cast<int64_t>(frame.height) - 1;
  if (rows > 0) {
    // Exact, and the only check for a frame of more than one row: `stride <= (held - rowBytes) /
    // rows` is `rows * stride + rowBytes <= held` for positive `rows`, without ever forming the
    // product. A claim wider than the whole allocation makes the numerator negative, and every
    // stride is greater than a negative, so it is refused by the same line rather than a second one.
    if (stride > (held - rowBytes) / rows) {
      return Err<FeatureSet>(StatusCode::InvalidArgument, kComponent,
                             "this frame claims more pixels than the store is holding for it");
    }
  } else if (rowBytes > held) {
    // One row, so there is no product to bound and the division above is skipped. This is the only
    // thing standing between a single enormous row and the span it would be read from.
    return Err<FeatureSet>(StatusCode::InvalidArgument, kComponent,
                           "this frame claims more pixels than the store is holding for it");
  }
  // A planar frame's buffer holds chroma after the luma plane, so the rows above bound the *bytes*
  // and not the *picture*: a real I420 128x128 is 24,576 bytes, and a handle claiming 192 rows needs
  // exactly that by luma arithmetic alone. The whole-frame size is what says how much of it is
  // picture, and it is in bounds either way — so ASan never had anything to say about it.
  if (BytesPerPixel(frame.format) <= 0) {
    // `FrameByteSize` counts *packed* bytes while the rows above are counted in *strided* ones, so
    // a claim whose stride exceeds its width satisfies both at once: narrowing the claimed width
    // buys packed budget to pay for extra rows. On a real packed I420 640x480, the handle
    // {width 400, height 720, stride 640} passes every other check here and hands a detector 240
    // rows of chroma as picture. Requiring the rows to be packed is what closes it, and it refuses
    // nothing real: `MemoryFrameStoreAccess::Allocate` packs planar rows.
    //
    // Besides `Allocate`, a stride is written by the generated wire decoder — in both halves,
    // `codec.h` and `shell/src/bridge/codec.generated.ts` — and by `utilities/session_document`'s
    // `DecodeSessionDocument`, which reads one out of a persisted project document with
    // `operator>>` and hands the result to an engine. That last one is why this is a guard and not an assertion: a
    // stride can arrive from a file written by an older build.
    //
    // The count has been wrong in four successive drafts of this comment — one writer, then two,
    // then three, now four — each corrected by someone who read further than the last. It is left
    // unstated on purpose now: an exhaustive count in a comment is a claim that rots the next time
    // anyone adds a decoder, and the reason for the guard does not depend on the total.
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

  // No `empty()` check: `HasReadableLuma` above and this call now read the same list, so the only
  // format that could produce an empty `Mat` is one that was refused before the frame was pinned.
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

  // A frame with nothing in it is answered with nothing, rather than with two empty allocations
  // the caller would then have to remember to forget. `count == 0` is the whole answer.
  if (features.count == 0) return Ok(features);

  // The detector's two outputs against each other, before `count` is used to index either. The
  // loop below reads `descriptors.ptr(row)` for every row it copies, and `cv::Mat::ptr(int)` only
  // `CV_DbgAssert`s its argument — so a detector returning fewer descriptor rows than keypoints
  // would read past the Mat with no diagnostic in a release build. No detector here disagrees
  // today; this is the same assumption the code below explicitly refuses to make about the store,
  // and it costs one comparison to stop making it here too.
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

  // The store returned frames of the shape asked for, and this checks rather than assumes it. A
  // `memcpy` loop sized by `count` into a span sized by whatever came back is the shape that
  // overflows silently — found by a sabotage that shrank the allocation by one row and killed the
  // test binary outright, which under a harness reading gtest's summary looks exactly like a
  // sabotage that changed nothing.
  //
  // Both dimensions, not just the total. `IFrameStoreAccess::Allocate` promises nothing about
  // stride and the shared contract suite asserts nothing about packing — tight rows are
  // `MemoryFrameStoreAccess`'s arithmetic, not the contract's. The loop below uses `descriptorBytes`
  // as its row pitch, so a store that padded rows would write every row at the wrong offset while
  // the total size still fit, which a size check alone cannot see. `FeatureSet` promises its
  // callers `stride == width`; this is where that promise is kept rather than hoped for.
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
    // Through `order`, so a descriptor stays with its keypoint. The two are row-aligned as the
    // detector produced them, and selecting the best `n` reorders both or neither.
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
  // **The exception boundary ADR 0047 named and left for the ADR introducing the first such engine
  // to build.** OpenCV reports ordinary failure by throwing `cv::Exception` — `cv::Mat` asserts its
  // step against the row, and every `CV_Assert` in `features2d` behaves the same way — while the
  // core is compiled `-fno-exceptions` and every contract here promises a `Result`. This one
  // translation unit takes `-fexceptions` back (see `core/CMakeLists.txt`) and converts at its own
  // edge, which is what the layer rules already ask of a component adapting something foreign.
  //
  // The guards in `Extract` are not made redundant by this and are not a duplicate of it. They
  // answer the cases we know about with `InvalidArgument` and a sentence naming what was wrong; this
  // answers OpenCV's own refusals, and can only say `Internal` and repeat its text. A refusal a
  // caller can branch on is worth more than a catch-all — and the catch-all is worth having because
  // the list of things OpenCV asserts is not ours to know.
  //
  // "The ones we do not know about" would be claiming more than these handlers do. They catch what
  // derives from `std::exception`, which is what OpenCV throws; a `catch (...)` would cover the rest
  // and is deliberately absent, because there is nothing useful to say about a throw of unknown type
  // and swallowing it would hide a fault this engine cannot describe.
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
 * A frame this call was *handed*, pinned for the length of the call and given back — never
 * forgotten.
 *
 * `OwnedFrame` above is the wrong shape here and the difference is the whole reason this exists:
 * that one forgets unless committed, which is right for a frame the engine allocated and is about
 * to hand over. The four frames reaching `EstimatePairwise` belong to the caller, who may estimate
 * the same pair twice or one set against several others, so an implementation that tidied up after
 * itself would destroy the second call's input. The contract says so in as many words, and it says
 * so because a reviewer noticed the ownership rule had been written for the frames coming *out* of
 * `ExtractFeatures` with nothing said about the four going in.
 */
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
 * The bearing a keypoint names, or nothing — `Unproject` refuses rather than guessing (ADR 0046).
 *
 * **`usable` rather than omitting the row, and this is a correctness fix rather than a style.** The
 * first version of `ReadBearings` skipped a refused row with `continue`, so the k-th element was the
 * k-th *accepted* keypoint while the matcher indexes this vector with *descriptor row* numbers. One
 * refused row at the top silently shifted every correspondence after it. A reviewer measured what
 * that costs: a perfect registration of sixty exact correspondences went from 0.0000 to 8.2257
 * degrees, reported with 43 inliers, a 1.62-pixel median, and `accepted` true.
 *
 * It was invisible here because every lens in these tests is distortion-free, so `Unproject` never
 * refuses. It is reachable in life: a 78-degree lens with `k1 = -0.20` refuses **4.5%** of its own
 * frame's pixels, and a 100-degree one with `k1 = -0.35` refuses **66.8%**. Both are asserted by
 * `Unproject.TheTwoLensesTheEngineCitesRefuseTheFractionsItCites`, to within half a percentage
 * point — so a rewrite of the solver that moved either of them a whole point would be caught, and
 * a rounding of the prose would not. The second figure was published here as 38.8% and is
 * retracted by ADR 0060, which records that producing that retraction generated three more
 * uncomputed figures of its own; a test is a bound on drift, not an end to it.
 *
 * It is *not* reachable from a rendered dataset as things stand: `tools/synth_dataset.py` refuses
 * to render a frame with a rayless pixel in it, so the lens of every dataset this repository
 * produces answers every pixel *centre* of its own frame. That is the second half of the same test.
 *
 * Centres, not keypoints, and the gap is real rather than rhetorical. `ReadBearings` passes
 * OpenCV keypoint coordinates through unchanged, and the two conventions differ by half a pixel in
 * each axis — `camera_model.h` states it exactly, as the `cx`/`cy` shift it is. So every bearing
 * this engine computes is the bearing of a point **translated by (-0.5, -0.5) pixels**: a constant
 * offset, absorbed by the optical centre rather than by the focal length, and not a radial one —
 * while every frame is held one way round. A frame held a quarter turn from another reads it in
 * another direction of the lens's axes, and nothing absorbs that (ADR 0082). It reads outward from
 * the axis across the top-left of the frame and *inward* across the bottom-right — measured on a
 * 66x50 lens, 0.700 px outward at keypoint (0, 0) and 0.700 px inward at (319, 239).
 *
 * That is a systematic error in the measurement rather than a reachability question, and it is the
 * larger half of what this paragraph found. It is not corrected here: doing so moves every
 * published accuracy figure. **ADR 0061 is that measurement and that decision** — including the
 * list of what a correction has to move in one commit, since any subset of it is a tree that
 * contradicts itself.
 *
 * **Which direction it moves them is the part worth knowing before anyone tries, because it is the
 * opposite of the obvious one.** The correction is geometrically exact: on the lens the accuracy
 * dataset is rendered through, a Kabsch fit over every pixel centre of the frame recovers the
 * rotation exactly at `+ 0.5`, and the error is linear in the shift between there and here.
 *
 * **The size of it is ADR 0061's and is deliberately not repeated here**, which is that ADR's own
 * rule about where its shift table lives, and which two earlier versions of this sentence broke in
 * different ways — one quoted a rig that recorded no correspondence set, the next measured it on a
 * square lens no generator in this repository builds, and a third wrote the figure into this
 * docblock after the ADR had said it would not.
 * `CameraModelAgainstOpenCV.TheHalfPixelShiftCostsTheAngleADR0061Publishes` asserts the table, so
 * the number has somewhere to live that cannot drift.
 *
 * And yet applying `+ 0.5` to the line
 * below turns this suite **red** — measured, by patching that one line and re-running:
 *
 *     detector   median today -> with + 0.5    max today -> with + 0.5
 *     ORB        0.1009 -> 0.2929              0.1551 -> 0.4713
 *     AKAZE      0.0612 -> 0.0562              0.1330 -> 0.2566
 *     SIFT       0.0239 -> 0.0626              0.0435 -> 0.1062
 *
 * ORB fails both bounds — `EXPECT_LT(medianDeg, 0.2)` and `EXPECT_LT(maxDeg, 0.4)`, on 0.2929 and
 * 0.4713. Note AKAZE's median, which *improves* by 0.005
 * while its worst frame nearly doubles — so "every figure gets worse" would be the wrong summary
 * and five of the six is the right one. The one that moves against the trend is the reason to read
 * the max column as well as the median, which is what that column is there for.
 *
 * So the table is green partly by **cancellation**: this model error runs against the detectors'
 * own localisation bias, and removing one of the two leaves the other. OpenCV says as much in
 * passing while the suite runs — "SIFT_Impl precise upscale disabled, this is now deprecated as it
 * was found to induce a location bias".
 *
 * The consequence for whoever picks this up: a red ORB after the correction is **not** an estimator
 * regression, and must not be read as one. It is this engine becoming honest about its own geometry
 * while the bound above it still encodes the cancelled number. The bound and the figures move
 * together with the fix, or not at all, which is the ADR that owes this its own measurement.
 *
 * The reachability curiosity is that the two conventions also disagree at the fold. On that lens
 * the last k1 every pixel centre survives is -0.23340 and the last the frame corner survives is
 * -0.23178, so a narrow band of lenses exists that the renderer accepts and this refuses a corner
 * keypoint on — at `k1 = -0.2325`, measured, no centre is refused and the corner is.
 *
 * No dataset is in the band today and none is distorted at all.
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

// Lowe's 0.75. The value is his and the reason it is not tuned here is that tuning it against one
// synthetic dataset would fit it to a checkerboard.
constexpr double kLoweRatio = 0.75;
// Two bearings determine a rotation, so this is not the algebraic minimum — it is the point below
// which RANSAC has no outlier to reject and the answer is whatever the two points say.
//
// **It is also a correctness floor, not only a tuning choice, and lowering it past three is a
// crash.** The sampler draws three distinct indices by shifting past the ones already taken, which
// takes a modulus against `from.size() - 2`: at two that divides by zero and below two the
// subtraction wraps `size_t`. Nothing in `FitRotation` asserts the size — the guarantee is
// `EstimatePairwise`'s own `fromAll.size() < kMinimumCorrespondences` refusal — so whoever
// lowers this to admit the algebraic minimum gets a SIGFPE in the search rather than a worse
// estimate. Said here because this is the line they will edit; the draw says it too.
constexpr size_t kMinimumCorrespondences = 8;
// The inlier gate, in pixels of reprojection error. Generous on purpose, per the skill's advice for
// a first bound: a bound that exists and is loose beats a precise one that does not.
constexpr double kInlierPx = 3.0;
/**
 * The share of correspondences that must agree before an answer is `accepted`.
 *
 * **Set by the gap it has to straddle, not by what was measured.** A wrong correspondence lands
 * within `kInlierPx` of the right pixel by chance with probability about `pi * 3^2 / (640 * 480)`,
 * which is one in ten thousand — so agreement at any percentage at all is *structure* rather than
 * luck, and the question is how much structure to demand.
 *
 * The measurement it is checked against, taken by counting inliers under the *truth* rotation
 * rather than the estimated one: on a twelve-frame ring the correct rotation draws between 0.08 and
 * 0.38 of the correspondences, detector depending. (An earlier version of this paragraph said 0.31
 * to 0.46 and was quoting the arrangement that handed the estimator the exact truth as its prior —
 * so those were inlier counts of a rotation that had been given to it, on the pairs where it
 * answered at all. The low end is what that arrangement hid.)
 *
 * A fifth therefore sits inside the spread rather than below it, and that is the honest position:
 * it accepts the pairs a detector registers well and declines the ones where nine matches in ten
 * are wrong, which on this dataset is three of eleven ORB pairs — two of them answered and declined,
 * the third refused for want of any consensus at all. They are not a failure of the estimator: on
 * the two that answer, RANSAC returns as many inliers as the truth rotation itself does. Their
 * support really is a minority, and saying so is what `accepted` is for.
 *
 * **It is also the RANSAC search budget's floor**, so lowering it costs cubically: see
 * `RansacSampleBudget`. At 0.2 a call is about twenty milliseconds and at 0.01 it is fifteen
 * seconds.
 *
 * It is deliberately not set to the middle of the measured spread: a threshold set to the
 * observation is a threshold the next dataset moves. And it is not the gate that catches a
 * half-turn alias — those gather a real minority following, and the prior's bound is what excludes
 * them. Different failures, different gates.
 */
constexpr double kInlierFraction = 0.2;
/**
 * The confidence that the sampling loop draws at least one all-inlier triple.
 *
 * Turned into a number of draws by `RansacSampleBudget`, which is defined below the anonymous
 * namespace rather than "below" here — the name and the place in an earlier version of this line
 * were both wrong, which is a small thing that costs a reader a search.
 *
 * It is the real confidence rather than a nominal one: the loop draws its three indices without
 * replacement, so every iteration is a sample. While it drew independently and skipped collisions,
 * this said 0.99 and delivered 0.9515 at eight correspondences.
 */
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

/**
 * The keypoint rows of a set, as directions.
 *
 * Eight bytes a row, two little-endian `float32`s, x then y — the contract spells that out because
 * it used to be a constant in this file's anonymous namespace and nowhere a caller could read it.
 * **A row `Unproject` refuses is marked, not dropped — and this sentence used to say the opposite.**
 * The refusals it can answer are a direction past the fold or one that does not land back where it
 * started, and skipping such a row shortens this vector while the descriptor rows the matcher
 * indexes it with stay where they are, so every bearing above the gap names a different feature —
 * and that feature's `pixel` too, which keeps the residual small and the wrong answer plausible.
 * Measured at 8.2257 degrees, reported with 43 inliers and `accepted` set. So the row stays in
 * place with `usable` false and the matcher skips the correspondence instead.
 *
 * The comment outlived the fix by a commit, which is its own lesson: a paragraph arguing for the
 * behaviour that was just removed is worse than no paragraph, because the next reader takes it as
 * the design and restores the bug.
 */
Result<std::vector<Bearing>> ReadBearings(const FeatureSet& set, std::span<uint8_t> rows,
                                          const Intrinsics& lens) {
  // **The frame's own stride, not the row size.** `Allocate` promises nothing about stride, which
  // is the argument `Extract` already makes when it refuses a padded keypoint frame — this read
  // assumed 8 and would have walked a padded frame diagonally.
  const int64_t pitch = set.keypoints.stride > 0 ? set.keypoints.stride : kKeypointBytes;
  if (pitch < kKeypointBytes) {
    return Err<std::vector<Bearing>>(StatusCode::InvalidArgument, kComponent,
                                     "the keypoint frame's stride is narrower than one row");
  }
  // Asked by division so the product cannot wrap before the check that would have refused it —
  // `size_t` is 32 bits on wasm32, where `count * pitch` overflows at a plausible count.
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
    // Kept in place whether or not it is usable, so this vector stays parallel to the descriptor
    // rows the matcher will index it with. See `Bearing`.
    bearings[static_cast<size_t>(row)] =
        Bearing{unprojected.direction, pixel, unprojected.valid};
  }
  return Ok(std::move(bearings));
}

/**
 * What one descriptor element is, for the detector that wrote it.
 *
 * **Asked of the detector rather than guessed from the width**, which is what the first version did:
 * `width % 4 == 0 && width >= 512` reads a 512-byte row as 128 floats. A reviewer pointed out that
 * `AKAZE::DESCRIPTOR_KAZE` and `KAZE` write 256-byte `CV_32F` rows, which that heuristic calls
 * Hamming bytes — and that `ExtractFeatures` had the real `type()` in hand and threw it away.
 *
 * This engine only ever builds the three defaults, so keying off the detector is exact for anything
 * it produced. It is still a second copy of a fact: the type is decided where the descriptors are
 * written and re-derived here, and it stays one. `FeatureSet::extractor` was the field this comment
 * once expected to remove the copy, and ADR 0058 deliberately made it an opaque producer identity
 * instead — a contract that named a descriptor type would be naming OpenCV's taxonomy, and two
 * detectors sharing a type would still be indistinguishable. The copy is a cost that decision
 * accepted; it is safe only because `extractor` refuses any set this engine did not write.
 */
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
  // **The frame's own stride, for the reason `ReadBearings` takes the keypoint frame's.** This
  // divided the whole pinned span by the row count, which is the row width only when the pin hands
  // back exactly the rows the set claims — and `FeatureSet` is a value its caller fills in, so the
  // two can disagree. A set naming half the rows its frame holds made every descriptor twice as
  // wide, assembled from the bytes of two, and the only thing that noticed was the width comparison
  // against the other set. Falling back to the division is still right when a store leaves the
  // stride unset, which is what `MemoryFrameStoreAccess` did before it carried one.
  const int64_t pitch = set.descriptors.stride > 0
                            ? set.descriptors.stride
                            : static_cast<int64_t>(rows.size() / static_cast<size_t>(set.count));
  if (pitch <= 0) {
    return Err<cv::Mat>(StatusCode::InvalidArgument, kComponent,
                        "the descriptor frame holds fewer bytes than one row per feature");
  }
  // By division, so the product cannot wrap before the check that would have refused it — `size_t`
  // is 32 bits on wasm32, where `count * pitch` overflows at a plausible count and a wrapped
  // product would pass a comparison against the span it has already run past.
  if (static_cast<int64_t>(rows.size()) / pitch < set.count) {
    return Err<cv::Mat>(StatusCode::InvalidArgument, kComponent,
                        "the descriptor frame holds fewer bytes than its own row count needs");
  }
  // `CV_ELEM_SIZE` rather than a second table of our own: a `switch` here would be a copy of what
  // OpenCV already knows about its own type constants, and the two would drift the first time a
  // detector with a different element type arrived — which is the coupling `LumaRowBytesPerPixel`
  // exists in this file to remove, met again.
  const int64_t element = static_cast<int64_t>(CV_ELEM_SIZE(type));
  if (pitch % element != 0) {
    return Err<cv::Mat>(StatusCode::InvalidArgument, kComponent,
                        "the descriptor rows are not a whole number of elements wide for the "
                        "detector that wrote them");
  }
  // `cv::Mat` takes its dimensions as `int`. A row wider than that cannot be described to OpenCV,
  // and narrowing it would be undefined rather than wrong — so it is refused here, where the number
  // is still 64 bits wide.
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
 * The prior is a hypothesis rather than a starting point to descend from: it is scored alongside the
 * sampled ones, so a sensor that is right wins immediately and a sensor that is wrong loses to the
 * pixels. That is what "seeds and bounds, never truth" has to mean for the estimate to be able to
 * disagree with the sensor.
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
  const auto countInliers = [&](const cv::Matx33d& r, std::vector<size_t>* keep) {
    keep->clear();
    for (size_t at = 0; at < from.size(); ++at) {
      if (residualPx(r, at) <= kInlierPx) keep->push_back(at);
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

  // **Deterministic *and* spread, which the first version was not.** It drew
  // `(7t+1, 13t+5, 23t+11) mod n`, so all 200 triples lay on one line in index space: about 200
  // distinct triples out of 4.4 million at 300 features, and at `n = 8` only four of the 56
  // possible. Theory wants ~34 *independent* triples for 99% confidence at a half-inlier ratio, and
  // correlated ones do not substitute — a reviewer perturbed the prior by one degree and ORB
  // refused three steps of eleven with "the best had 0", because no sampled triple was all-inlier.
  // The truth-shaped prior in the harness had been covering for it.
  //
  // A fixed-seed 64-bit LCG keeps the determinism the selection tests elsewhere in this core rely
  // on — same correspondences and same prior, same rotation — while drawing triples that are
  // independent of each other. The constants are Knuth's MMIX.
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
    // **Drawn without replacement, so the confidence above is the confidence.** The first version
    // drew three independent indices and `continue`d on a collision — which spends a draw on
    // nothing. At `kMinimumCorrespondences = 8` the three are distinct only `8*7*6 / 8^3` of the
    // time, so 574 draws were 377 samples and the 0.99 that `kRansacConfidence` names was really
    // 0.9515. Shifting past the indices already taken costs two comparisons and makes every
    // iteration a sample.
    //
    // **`from.size() >= 3` is a precondition of the draw below**, held by
    // `EstimatePairwise`'s `fromAll.size() < kMinimumCorrespondences` refusal and by nothing in
    // this function. `kMinimumCorrespondences`
    // carries the explanation; this is a pointer to it rather than a second copy, because the
    // first version of this note *was* a second copy and had both failure modes backwards within
    // one round — it said the subtraction underflows at a size of two, when two is the modulus by
    // zero, and it credited an early return in this function that does not exist. Swept over every
    // size in [3, 512] under UBSan, 200k draws each: all distinct, all in range, all 56 triples
    // reached at n = 8.
    const size_t i = next(from.size());
    size_t j = next(from.size() - 1);
    if (j >= i) ++j;
    size_t k = next(from.size() - 2);
    if (k >= std::min(i, j)) ++k;
    if (k >= std::max(i, j)) ++k;
    cv::Matx33d sampled;
    if (!KabschRotation({from[i], from[j], from[k]}, {to[i], to[j], to[k]}, &sampled)) continue;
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
    // **`RegistrationFailed`, not `NotFound`.** The closed enum has carried this code since the
    // architecture was written and nothing had ever returned it; meanwhile both of this method's
    // registration failures returned `NotFound`, which `IFrameStoreAccess` uses for a handle naming
    // no frame. One code meaning "the pixels did not agree" and "that frame does not exist" is a
    // code a caller cannot branch on, which is the whole reason the enum is closed. It also let a
    // test assert the refusal by substring-matching `status.detail`, which the contract says is
    // never parsed.
    return Err<PairwiseResult>(StatusCode::RegistrationFailed, kComponent,
                               "no rotation was agreed on by enough correspondences: the best had " +
                                   std::to_string(bestInliers.size()));
  }

  // Refit on every inlier, which is what makes the answer better than the three points that found
  // it, and re-gate: the refit moves the rotation, so its inlier set is not the one it was fitted
  // from and reporting the old count would overstate the agreement.
  std::vector<Vec3> inFrom;
  std::vector<Vec3> inTo;
  for (size_t at : bestInliers) {
    inFrom.push_back(from[at]);
    inTo.push_back(to[at]);
  }
  cv::Matx33d refined = best;
  if (KabschRotation(inFrom, inTo, &refined) && withinBound(refined)) {
    std::vector<size_t> after;
    countInliers(refined, &after);
    if (after.size() >= bestInliers.size()) {
      best = refined;
      bestInliers = after;
    }
  }

  // **Over the inliers, and bounded by `kInlierPx` by construction** — they are exactly the rows at
  // or under it. So this describes how *tightly* the accepted model fits its own support, which is
  // worth reporting, and it says nothing about whether that support is large enough, which is why
  // it is no longer part of `accepted` below.
  //
  // Taking it over *every* correspondence was the first attempt at fixing that and was worse: the
  // matcher leaves a majority of junk matches by design — measured at 181 correspondences to 60
  // inliers on a clean pair — so the all-correspondence median is an outlier's residual, around 300
  // pixels, and gating on it refused every step of a ring that registers perfectly well.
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
  // **A fraction, because that is the conjunct that can be false.** A reviewer showed the previous
  // gate could not be: the count was guaranteed by the early return above, and the median was
  // guaranteed by being taken over the rows that gate selected. Injected noise from zero to four
  // pixels produced `accepted = true` at every level. What varies with the quality of the answer is
  // how much of the evidence stands behind it.
  const double agreeing =
      from.empty() ? 0.0 : static_cast<double>(bestInliers.size()) / static_cast<double>(from.size());
  // **One conjunct, because only one can be false.** ADR 0056 defines `accepted` as the count *and*
  // the fraction, and the count is already guaranteed here: the early return above refused anything
  // below `kMinimumCorrespondences`, and the refit replaces `bestInliers` only when the new set is
  // at least as large, so it never shrinks. Writing it out again would put an unfalsifiable
  // conjunct in the very line that exists because the previous gate was two unfalsifiable
  // conjuncts — which is what a reviewer pointed out when the first fix carried it across.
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
  // **There is no zero guard, and that is deliberate.** One stood here saying it was what "lets the
  // ratio below be a division that cannot be by zero" — describing a division this body has not
  // contained since it became a comparison against `1e-9 * largest`. A reviewer then showed the
  // guard was unreachable as well as misdescribed: deleting it left every test green, including the
  // one that names it. `cv::SVD` orders the singular values, so `second <= largest`; an all-zero
  // covariance gives `0 > 0`, false, and a NaN gives false through the same comparison. Keeping an
  // untested branch because it feels safer is the thing this repository has a rule against.
  // **Relative, and deliberately still permissive.** This is the degeneracy that makes the fit
  // *unconstrained* — bearings all on one line, where the rotation about that line is free — and
  // not a general conditioning test. Bearings a ten-thousandth of a radian apart are badly
  // conditioned and this will pass them; what rejects those is that the rotation they produce wins
  // no inliers and loses the sample. Tightening this would be choosing a number with no measurement
  // behind it, and the search already has a gate that is measured.
  return second > 1e-9 * largest;
}

/**
 * How many triples to draw before giving up, for correspondences of which `agreeing` are inliers.
 *
 * **The budget is the acceptance gate turned into a number of draws, rather than a second knob.**
 * A triple drawn from a set in which a fraction `w` agree is all-inlier with probability `w^3`, so
 * `log(1 - p) / log(1 - w^3)` draws reach confidence `p` that at least one was. The first version
 * of this loop wrote 200 — the textbook figure for `w = 0.5` — and on a rendered ring the measured
 * ratios are a third of that, because a checkerboard panorama hands ORB hundreds of corners that
 * all look alike and the ratio test cannot separate them. At `w = 0.15` those 200 draws find an
 * all-inlier triple about half the time, and ORB refused three steps of eleven for exactly that
 * reason: `the best had 0`, `the best had 2`, and one consensus of 19 out of 141 that was fitted
 * well (0.82 px) and still under the gate. Nothing about the geometry was wrong; the search gave
 * up early and the harness could not tell the two apart.
 *
 * **Lowering `kInlierFraction` costs cubically, and that is worth knowing before anyone does it.**
 * The gate is this function's floor, so the budget is `log(1-p)/log(1-gate^3)`: at 0.2 it is 574
 * draws and a call takes about twenty milliseconds, and at 0.01 it is 4.6 *million* and the same
 * call takes fifteen seconds. Measured, by lowering the constant and watching a twenty-millisecond
 * test become a fifteen-second one. That is the honest arithmetic rather than a defect — accepting
 * a one-percent consensus means searching hard enough to find one — but the cost lives here while
 * the knob is `kInlierFraction`, up with the other tuning constants, and the target device is a
 * phone.
 *
 * A ratio below `kInlierFraction` is raised to it, and that is the whole of the clamping: a
 * consensus smaller than the gate would be *refused* even if it were found, so the draws that
 * would find one buy nothing. It also makes this total — `ratio >= 0.2` puts `w^3` in
 * `[0.008, 1)`, where the logarithm is finite and negative — which is what lets the loop hand it
 * the two-in-a-hundred-and-fifty it is currently sitting on without special-casing.
 */
int RansacSampleBudget(double agreeing) {
  const double ratio = agreeing > kInlierFraction ? agreeing : kInlierFraction;
  const double all = ratio * ratio * ratio;
  if (all >= 1.0) return 0;  // every correspondence agrees; there is nothing left to search for
  return static_cast<int>(std::ceil(std::log(1.0 - kRansacConfidence) / std::log(1.0 - all)));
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
  // The prior seeds and bounds the search, so an unusable one is a refusal rather than a silent
  // fall back to identity — identity *is* a rotation, and a caller handed one would read a failed
  // seeding as a frame that had not moved.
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
    // Borrowed, not owned: pinned for the call and released by these destructors on every path out,
    // and never forgotten. See `BorrowedFrame`.
    BorrowedFrame keypointsA(frames_, a.keypoints);
    BorrowedFrame descriptorsA(frames_, a.descriptors);
    BorrowedFrame keypointsB(frames_, b.keypoints);
    BorrowedFrame descriptorsB(frames_, b.descriptors);

    const Result<std::span<uint8_t>> kaSpan = keypointsA.Pin();
    const Result<std::span<uint8_t>> daSpan = descriptorsA.Pin();
    const Result<std::span<uint8_t>> kbSpan = keypointsB.Pin();
    const Result<std::span<uint8_t>> dbSpan = descriptorsB.Pin();
    for (const Result<std::span<uint8_t>>* pinned : {&kaSpan, &daSpan, &kbSpan, &dbSpan}) {
      // The store's `Status` whole, component included, as `Extract` already does — `Extract`
      // being the pinning helper, not `ExtractFeatures`, which is the exception wrapper around it.
      // The previous version of this line said `ExtractFeatures`: a stale distance was traded for a
      // wrong name, which is the worse of the two, and it split a second copy that
      // `registration_engine_test.cpp` still spells correctly. The reason given for the restore was
      // an overstatement and is corrected here too — `ExtractFeatures` rebuilds with `kComponent`
      // only in its `catch` arms, so a failed `Pin` passes through it untouched. It is the wrong
      // name because it does no pinning, not because it mangles the status.
      //
      // Rebuilding it with `kComponent` kept the code and the detail and overwrote the field
      // that says *who reported it*, so a caller diagnosing a failed pin was told this engine did
      // when the store did. Two methods of one class disagreeing about that is the second-copies
      // failure in miniature.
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
    // Provenance is `extractor`'s job, checked before the pins. What is left here is a caller that
    // set a stride itself, which the two sets' own widths can still disagree about.
    if (matA.value.cols != matB.value.cols) {
      return Err<PairwiseResult>(StatusCode::InvalidArgument, kComponent,
                                 "the two feature sets have different descriptor widths");
    }

    // **Lowe's ratio test, two nearest neighbours.** A single nearest neighbour always exists, so
    // matching without the ratio produces a full set of correspondences for two frames of unrelated
    // scenery — the shape that makes a registration look successful and be nonsense.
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
      // **No guard on these indices, and that is a decision rather than an omission.** Three
      // versions of one have now been tried here and each was unreachable: a length comparison
      // between the two readers, a per-row bound, and a sign check. `ReadDescriptors` builds
      // `cv::Mat(set.count, …)` and `ReadBearings` a `vector(set.count)` from the same `count`, and
      // `knnMatch` bounds `queryIdx` by `matA.rows` and `trainIdx` by `matB.rows` — so nothing a
      // caller owns can separate the two, and no `FeatureSet`, stride or store gets there.
      // Instrumenting all three with `abort()` leaves 808 tests green and none of them printing; the
      // same instrumentation as `ia >= 1` aborts at exit 134, so the line is reached and the
      // condition is simply never true.
      //
      // The reason not to keep one anyway is sharper than the rule against untested guards. A
      // `continue` here would convert a would-be out-of-range read into "too few correspondences",
      // which is a *quieter* failure than the heap-buffer-overflow the sanitizer build would report
      // — and the sanitizer is how the seven bounds guards above were found in the first place. A
      // guard that cannot fire but can blunt the instrument that would have caught the thing it
      // guards against is worse than no guard.
      //
      // What the deleted length check was written against is real and stays here as prose: a reader
      // that dropped an unusable row instead of marking it would shift every index after it, which
      // is what `Bearing::usable` exists to prevent.
      const size_t ia = static_cast<size_t>(pair[0].queryIdx);
      const size_t ib = static_cast<size_t>(pair[0].trainIdx);
      // A row the lens could not turn into a direction is dropped *here*, where dropping it costs
      // one correspondence, rather than in `ReadBearings`, where it shifted every index after it.
      if (!bearingsA.value[ia].usable || !bearingsB.value[ib].usable) continue;
      fromAll.push_back(bearingsA.value[ia].direction);
      toAll.push_back(bearingsB.value[ib].direction);
      source.push_back(bearingsA.value[ia].pixel);
      observed.push_back(bearingsB.value[ib].pixel);
    }

    if (fromAll.size() < kMinimumCorrespondences) {
      // Registration failed for want of correspondences rather than for want of agreement among
      // them. Same code as the consensus failure above — both mean "these two frames did not
      // register" — and the detail says which, for a human rather than for a branch.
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

// What each registered frame's prior counts for against a pair's inlier count. Measured on the
// photograph ring with priors three degrees out: the solved shape is the same within 0.003 degrees
// for every detector from 1e-6 to 0.1 and starts to pay at 1, so this sits a decade inside that
// plateau from above and four from below (ADR 0064, ADR 0065).
constexpr double kPriorWeightPerInlier = 0.01;

namespace {

// The focal lengths searched, as a scale of the one `Refine` was handed. Chosen rather than
// measured: a field of view a page reports is a guess about the preview, and a guess out by more
// than this leaves the inlier sets — chosen under it — too far from the truth to refit. What was
// measured is that every pair of the photograph ring is still accepted at 10% out (ADR 0066).
constexpr double kFocalScaleLow = 0.7;
constexpr double kFocalScaleHigh = 1.4;
// The search stops when the bracket is this narrow in log scale. A hundredth of a percent of focal
// length moves a ring's closure by about 0.03 degrees, under every median the accuracy table holds.
constexpr double kFocalScaleTolerance = 1e-4;
// A least is an answer only where it is precise, and how precise is a property of the pairs' noise
// and of how sharply the loops see the focal length — not of how much the loops fail to close at
// the least, which is what the cost there is. That residual is a chi-square on the handful of
// degrees of freedom the loops leave, independent of the error that moves the least: judged by it,
// a ring with one skipping pair was fitted 2.2% out, and the photograph ring refused a fit within
// 0.25% (a reviewer's probes, rounds 3 and 4). So the precision is estimated from what cannot move
// with the least: each pair's own residual after its Kabsch fit, which no loop absorbs, through
// each pair's information about its rotation, and the change in each edge's error across a step
// either side of the least (ADR 0066).
//
// Measured over seeds 1 to 200 of noise at 0.4 to 2 px, the estimate's error in standard deviations
// has a root mean square of 0.83 to 0.95 on every shape fitted — a twelve-frame ring, a two-by-four
// grid, a ring of uneven pairs — and reached 2.8 at the most; a reviewer's seeds 9000 to 9099 put the
// ring's at 1.15, one of them at 4.1 (round 7), so it is good to about 15% either way. The spread itself barely moves between seeds,
// which is what makes it a threshold at all: 0.007 to 0.037% for the ring, 0.07 to 0.38% for the
// grid, 0.39 to 2.8% for a triangle or a ring whose one loop skips a frame, and 0.005 to 0.14% for
// the photograph ring's pairs, whichever detector, with up to 1.5 px of noise added to them.
//
// Taken when that spread and the model error below are together within `kFocalPrecision` — two
// tenths of a percent, about a twentieth of a degree of ORB's median — and not otherwise, however far
// the least lies from the lens handed in.
constexpr double kFocalPrecision = 0.002;
// **And no lens model is trusted to better than a thousandth of the focal length at the frame's
// corner** — half a pixel on the 640 x 480, 65-degree frames the tests use, a pixel at the 1280 the
// page grabs. Still a function of the field of view, through the corner's radius: at 104 degrees a
// weak loop reads 0.058% and a ring 0.025%, and weak loops there are fitted, a tenth of a degree
// worse than an exactly right lens left alone (round 9). ADR 0066 says why that stands.
// Chosen, not measured: what a phone's ISP leaves is not measured here. A fraction of the focal
// length rather than a count of pixels, because a lens's distortion does not change with the size of
// the frame it is read into; counted in pixels it halved at 1280, and the chords below were fitted
// 1.6% out again (round 8). The spread is the pairs' noise, and a lens model a little wrong moves the
// least as well — by the same on every match and every loop, so no number of either averages it
// away. So the lens is misread on purpose: its k1 moved until the furthest corner lands this far out,
// every pair refitted under that at the least, and the change in the edges' errors projected on how
// they move with the scale. A ring and a grid read 0.046 and 0.044%, and a real distortion four times
// that size moves their least four times as far, within 1.6%. A weak loop reads the focal length through the tangent's curve
// and distortion through the same curve, and reads 0.27 to 0.33%: a triangle, a ring whose loop
// skips a frame, and a ring open at one pair with a chord across every other frame — whose noise
// alone reads 0.15% at 0.4 px, and which a floor on each match's noise, this constant's first use,
// fitted 1.8% out under a k1 of -0.01, its rotations six times worse, because a floor per match
// shrinks as the matches and loops grow (round 7). A ring's least moves too, a k1 of -0.01 taking it
// 0.24% short, but its rotations stay within a hundredth of a degree: it has the loops to make the
// lens it fits consistent.
//
// A k1 is one shape of radial error. Others of the same size move the least by other amounts: a k2
// or a k3 that moves the corner as far, a half to a quarter as much; a mustache that peaks at this
// size inside the frame and is zero at the corner, two and a half to three times as much, on shapes
// that read 0.05% and fit their rotations regardless (a reviewer's probe, round 8). So the figure is
// a scale that separates weak loops from strong ones — six to one — not a bound on every lens error.
constexpr double kLensModel = 1e-3;
// The step either side of the least that the precision is measured across: wide enough that the
// solver's stopping rule is small beside the change it makes, narrow enough that the cost is still
// the parabola it is near the least.
constexpr double kPrecisionStep = 0.005;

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
  // The pairs as this scale reads them, and the solve they give.
  std::vector<RelativeRotation> edges;
  AveragedRotations averaged;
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

// An edge the focal search scores, with the matches it scores it on.
struct ScoredEdge {
  size_t edge = 0;
  std::vector<PixelMatch> matches;
  Shape a, b;
};

// Every scored pair refitted from its matches under the scaled lens, then solved as `Refine`
// solves. Scored by the inlier-weighted mean square of the edge errors, not their median: a median
// steps as one edge overtakes another and a search over it stalls on the steps.
//
// **Over the scored edges only, and on the same matches at every scale.** An edge between frames
// the solve leaves unplaced was scored against the identity it gives them, and its whole angle —
// which shrinks as the focal length grows — pulled the fit toward a longer lens. And a scale that
// lost a pair's matches through a fold was scored on fewer of them, or not at all, so an end of the
// bracket could cost infinity and pass for a cost that rose.
FocalTrial TryFocalScale(double scale, const Intrinsics& initial,
                         std::vector<RelativeRotation> edges,
                         const std::vector<ScoredEdge>& scored,
                         const std::vector<Quat>& anchors) {
  const Intrinsics lens = ScaledLens(initial, scale);
  FocalTrial trial;
  double squares = 0.0;
  double freedoms = 0.0;
  for (const ScoredEdge& at : scored) {
    const Intrinsics lensA = LensForFrame(lens, at.a.width, at.a.height);
    const Intrinsics lensB = LensForFrame(lens, at.b.width, at.b.height);
    std::vector<Vec3> from;
    std::vector<Vec3> to;
    for (const PixelMatch& match : at.matches) {
      const UnprojectedDirection a = Unproject(lensA, Pixel{match.ax, match.ay});
      const UnprojectedDirection b = Unproject(lensB, Pixel{match.bx, match.by});
      if (!a.valid || !b.valid) return trial;
      from.push_back(a.direction);
      to.push_back(b.direction);
    }
    cv::Matx33d fitted;
    if (!KabschRotation(from, to, &fitted)) return trial;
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
  trial.averaged = AverageRotations(edges, anchors, kPriorWeightPerInlier);
  if (!trial.averaged.valid) return trial;
  double sum = 0.0;
  double weights = 0.0;
  for (const ScoredEdge& at : scored) {
    const RelativeRotation& edge = edges[at.edge];
    const Quat solved =
        Normalize(Multiply(Conjugate(trial.averaged.rotations[static_cast<size_t>(edge.to)]),
                           trial.averaged.rotations[static_cast<size_t>(edge.from)]));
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
  trial.edges = std::move(edges);
  return trial;
}

// How far, in log focal scale, the least could be from where it is, as a standard deviation. Each
// edge's error moves with the scale by the change across the two trials either side; the least is
// where the weighted errors stop moving, and the pairs' own noise, through each pair's information
// about its rotation, is how far that point wanders. Infinite where the errors do not move at all,
// which is a cost with no least.
//
// **Each pair's own noise**, not the pairs' pooled: the solve pushes a loop's misfit onto its
// lightest edge, so a thin pair's noise counts for most exactly where a pool of the rest would dilute
// it. One pair of a ring thinned to fifteen matches at twenty times the others' noise was fitted in
// every seed from the pool, up to 0.8% out, and is refused from its own (round 7). Never below the
// pool, though: three matches leave a pair three degrees of freedom, and its own figure can read so
// quiet that, taken alone, it put a ring's least eight of its spreads out.
//
// **And a pair measured twice counts once**: the two share their correspondences, so their noise is
// one noise, and summing it as two independent ones read the spread √2 tight (round 5). Each edge's
// term is scaled by how many scored edges join its two frames, which is exact where they are copies
// and reads √2 wide where two measurements of one pair happen to be independent — the safe side.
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

// How far the least moves, in log focal scale, when every pair is refitted under `misread` instead
// of the lens the least was found under: the change in each edge's error, projected on how the errors
// move with the scale. Linear, which a half-pixel misreading is small enough for. Infinite where the
// errors do not move with the scale.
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

// Whether the accepted pairs close a loop, counting two pairs between the same frames once: a pair
// measured twice agrees with itself under any focal length, which is no loop at all.
//
// Not implied by the cost rising, and not by the precision, though that refuses the open eleven-pair
// chain of the refine test's ring today. The chain's priors, each three degrees out, pull hard
// enough to give the cost a minimum, and it sits where their error puts it rather than the pixels' —
// under an earlier rule, without this, the chain was fitted to 502.7 of 500. Neither the pairs' noise
// nor the lens model measures that pull: on exact matches they read 0.65 to 0.71% and 0.047%, so the
// precision refuses a chain only because its noise happens to exceed the threshold. This refuses it
// for what it is, and leaves its spread and model error infinite.
bool ClosesALoop(const std::vector<RelativeRotation>& edges, size_t frames) {
  std::vector<int32_t> parent(frames);
  for (size_t i = 0; i < frames; ++i) parent[i] = static_cast<int32_t>(i);
  const auto root = [&](int32_t i) {
    while (parent[static_cast<size_t>(i)] != i) i = parent[static_cast<size_t>(i)];
    return i;
  };
  std::set<std::pair<int32_t, int32_t>> seen;
  for (const RelativeRotation& edge : edges) {
    const auto key = std::minmax(edge.from, edge.to);
    if (!seen.insert(key).second) continue;
    const int32_t a = root(edge.from);
    const int32_t b = root(edge.to);
    if (a == b) return true;
    parent[static_cast<size_t>(a)] = b;
  }
  return false;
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
// The pairs of a loop no other pair crosses are all equally far from what the others say, so one of
// them is wrong and nothing says which. A runner-up this close to the worst is one of those.
constexpr double kAsLikelyAnother = 0.9;

double DegreesFromSolved(const RelativeRotation& edge, const AveragedRotations& averaged) {
  const Quat solved = Multiply(Conjugate(averaged.rotations[static_cast<size_t>(edge.to)]),
                               averaged.rotations[static_cast<size_t>(edge.from)]);
  return AngleBetween(Normalize(solved), edge.rotation) * 180.0 / std::numbers::pi;
}

/**
 * The pair the others show to be wrong, as an index into `edges`, or none.
 *
 * Not the pair the solve leaves worst: a solve shares a wrong pair's error out, and a heavy one hands
 * most of it to its lighter neighbours. A pair is judged by how far it would be from a solve made
 * without it, which near a solution is what it is left over the share of the say the others have,
 * read off the pairs as a network of springs. The one to leave out is the one whose loss takes most
 * out of the error of the whole solve.
 */
std::optional<size_t> WrongPair(const std::vector<RelativeRotation>& edges,
                                const AveragedRotations& averaged) {
  const int frames = static_cast<int>(averaged.rotations.size());
  cv::Mat_<double> stiffness(frames, frames, 0.0);
  double heaviest = 0.0;
  for (const RelativeRotation& edge : edges) {
    stiffness(edge.from, edge.from) += edge.weight;
    stiffness(edge.to, edge.to) += edge.weight;
    stiffness(edge.from, edge.to) -= edge.weight;
    stiffness(edge.to, edge.from) -= edge.weight;
    heaviest = std::max(heaviest, edge.weight);
  }
  // Every frame held to the ground a millionth as hard, so the matrix has an inverse, and a pair that
  // is all that joins two pieces has next to no say but its own and is never left out.
  for (int i = 0; i < frames; ++i) stiffness(i, i) += 1e-6 * heaviest;
  cv::Mat_<double> give;
  if (edges.empty() || cv::invert(stiffness, give, cv::DECOMP_CHOLESKY) == 0.0) return std::nullopt;

  std::vector<double> disagreements;
  std::optional<size_t> worst;
  double worstDeg = 0.0;
  double relief = 0.0;
  double runnerUp = 0.0;
  for (size_t e = 0; e < edges.size(); ++e) {
    const RelativeRotation& edge = edges[e];
    const double between =
        give(edge.from, edge.from) + give(edge.to, edge.to) - 2.0 * give(edge.from, edge.to);
    const double othersShare = 1.0 - edge.weight * between;
    if (othersShare < kChecked) continue;
    const double leftDeg = DegreesFromSolved(edge, averaged);
    const double apartDeg = leftDeg / othersShare;
    disagreements.push_back(apartDeg);
    const double relieved = edge.weight * leftDeg * apartDeg;
    if (relieved > relief) {
      runnerUp = relief;
      relief = relieved;
      worst = e;
      worstDeg = apartDeg;
    } else {
      runnerUp = std::max(runnerUp, relieved);
    }
  }
  if (!worst) return std::nullopt;
  const auto middle = disagreements.begin() + static_cast<std::ptrdiff_t>(disagreements.size() / 2);
  std::nth_element(disagreements.begin(), middle, disagreements.end());
  const bool outOfLine = worstDeg > std::max(kWrongPairDeg, kWrongPairTimes * *middle);
  if (!outOfLine || runnerUp > kAsLikelyAnother * relief) return std::nullopt;
  return worst;
}

// Where the pairs put the focal length, and the solve under it.
struct FocalFit {
  // Zero, which is never a scale, where the pairs do not say precisely enough.
  double scale = 0.0;
  double spread = std::numeric_limits<double>::infinity();
  double modelError = std::numeric_limits<double>::infinity();
  std::vector<RelativeRotation> edges;
  AveragedRotations averaged;
};

// The focal length, where a loop of pairs can see it (ADR 0066). A pair alone cannot: its pixel
// residual is flat within a few percent of the truth, while a ring fails to close by about three
// degrees a percent. So the search is over the solve, not over any pair.
//
// Scored only where the solve placed both frames — an edge inside a component nothing anchors is
// left out of the solve, and so out of the fit — and only on the matches that have a direction, in
// both frames, at the short end of the bracket, so every scale is scored on the same evidence. A
// pair left with fewer than three is not refitted — Kabsch takes two, with nothing to check them
// against — and then the lens is passed through: that is the answer for a pair built without
// matches, and for one whose matches a folding lens loses within the range searched.
FocalFit FitFocalLength(const Intrinsics& initial, const std::vector<RelativeRotation>& edges,
                        const std::vector<const PairwiseResult*>& sources,
                        const std::vector<Shape>& shapes, const std::vector<Quat>& anchors,
                        const AveragedRotations& averaged) {
  FocalFit fit;
  std::vector<bool> unplaced(anchors.size(), false);
  for (const int32_t i : averaged.unplaced) unplaced[static_cast<size_t>(i)] = true;
  // Filtered at the low end, where a folding lens loses the most: a longer focal length brings
  // every pixel nearer the centre. Not everywhere, though — under tangential distortion the pixels
  // `Unproject` takes are not a star about the centre, and a match can lose its direction partway
  // along — so the search below also refuses to answer if any trial could not be scored.
  const Intrinsics lowest = ScaledLens(initial, kFocalScaleLow);
  const auto directed = [&](const Shape& shape, float x, float y) {
    return Unproject(LensForFrame(lowest, shape.width, shape.height), Pixel{x, y}).valid;
  };
  std::vector<ScoredEdge> scored;
  std::vector<RelativeRotation> scoredEdges;
  bool refittable = true;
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
    if (at.matches.size() < 3) refittable = false;
    scoredEdges.push_back(edges[e]);
    scored.push_back(std::move(at));
  }
  if (refittable && ClosesALoop(scoredEdges, anchors.size())) {
    // Every trial scored, or no answer: a scale whose trial fails is a window the golden section
    // steps around and then settles at the edge of, and an end that fails costs infinity, which
    // passes for a cost that rose. One such match of ninety put a fit 3.2% out (ADR 0066).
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
    FocalTrial& best = firstIsBest ? f1 : f2;
    const double bestLog = firstIsBest ? x1 : x2;
    const double bestScale = std::exp(bestLog);
    const FocalTrial shorter = trial(bestLog - kPrecisionStep, initial);
    const FocalTrial longer = trial(bestLog + kPrecisionStep, initial);
    // The lens misread at the frame's furthest corner, as a radial distortion it does not carry, at
    // the corner's undistorted radius, which is the one the added k1 acts on — the largest of the
    // four, since under tangential distortion the furthest in pixels is not always the furthest out.
    // Outward, though either way reads the same shift to within a percent, and no scored match can
    // lose its direction to it: each has one at seven tenths of this focal length, where it sits
    // further out still. Of the corners that have a direction: a tangential lens can fold one and
    // not the others. A lens that gives no corner a direction is not one this can misread, and is
    // not fitted.
    const Intrinsics found = ScaledLens(initial, bestScale);
    double corner = 0.0;
    for (const double x : {0.0, static_cast<double>(found.width)}) {
      for (const double y : {0.0, static_cast<double>(found.height)}) {
        const UnprojectedDirection at = Unproject(found, Pixel{x, y});
        // Camera space looks down -Z.
        if (at.valid) corner = std::max(corner, std::hypot(at.direction.x, at.direction.y) / -at.direction.z);
      }
    }
    const bool cornerDirected = corner > 0.0;
    FocalTrial misread;
    if (cornerDirected) {
      Intrinsics misreadLens = initial;
      misreadLens.k1 += kLensModel / (corner * corner * corner);
      misread = trial(bestLog, misreadLens);
    }
    // A least with the cost rising on both sides, not one at an end of the bracket with the cost
    // past it lower still; and precise.
    const bool least = shorter.costDeg2 > best.costDeg2 && longer.costDeg2 > best.costDeg2;
    const double none = std::numeric_limits<double>::infinity();
    const double spread =
        everyTrialScored ? FocalScaleSpread(best, shorter, longer, edges, scored) : none;
    const double shift = everyTrialScored && cornerDirected
                             ? FocalScaleShift(best, misread, shorter, longer, edges, scored)
                             : none;
    // A least at an end of the bracket is no least, however sharply the cost falls toward it.
    fit.spread = least ? spread : none;
    fit.modelError = least ? shift : none;
    // And surer than the lens it would replace: a lens kept from earlier captures can be surer than
    // a weak loop's fit, and replacing it would trade a known lens for a worse one (ADR 0067).
    const double sure = std::hypot(spread, shift);
    const bool precise = least && sure <= kFocalPrecision;
    if (precise) {
      fit.scale = bestScale;
      fit.edges = std::move(best.edges);
      fit.averaged = std::move(best.averaged);
    }
  }
  return fit;
}

}  // namespace

Result<GlobalSolution> FeatureRegistrationEngine::Refine(std::span<const PairwiseResult> pairs,
                                                        std::span<const FramePrior> priors,
                                                        const Intrinsics& initial) {
  // The same boundary as `ExtractFeatures`', for the same reason: the focal search's Kabsch is
  // `cv::SVD`. Nothing here is known to make it throw — a 3x3 of finite doubles meets everything it
  // asserts — which is exactly the case the catch-all exists for.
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
  // Refused up front: the focal search scales it, and it comes back as the lens the answer is
  // expressed under, fitted or not — an answer under no lens is one nothing downstream can project.
  if (!IsUsableLens(initial)) {
    return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                               "the lens given is not a usable lens");
  }
  // A fit is weighed against it, so it has to be a figure: NaN compares false against everything and
  // would let every fit through, and a negative is surer than exact.
  if (!(initial.focalUncertainty >= 0.0)) {
    return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                               "the lens given has no focal uncertainty to weigh a fit against");
  }
  // Indexed with `int32_t` because the solver is. Past that the index wraps and the solver refuses
  // the size — as it does 2^31 accepted pairs — which comes back as `Internal`: a `FramePrior` is
  // 96 bytes on a 64-bit build, so that needs 206 GB of priors, and wasm32 cannot address it
  // at all.
  std::map<uint64_t, int32_t> indexOf;
  std::vector<Quat> anchors;
  anchors.reserve(priors.size());
  std::vector<Shape> shapes;
  shapes.reserve(priors.size());
  int32_t priorsUsed = 0;
  for (const FramePrior& prior : priors) {
    if (!prior.frame.valid()) {
      return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent, "a prior names no frame");
    }
    const auto [at, added] =
        indexOf.emplace(prior.frame.value, static_cast<int32_t>(anchors.size()));
    if (!added) {
      return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                 "frame " + std::to_string(prior.frame.value) + " has two priors");
    }
    // No prior is `confidence` zero and nothing else — a direction relative to wherever the sensor
    // started (ADR 0041), which averaged with anchored priors would turn the whole answer toward
    // that accident, so the frame is placed through its pairs or dropped. `ArmBurst` refuses to fire
    // on one, so a captured frame has confidence when it is taken; a restored one whose
    // pose `Resume` demoted may not. Any other way of looking absent is refused, by the predicate
    // every door into the capture asks: read as no prior, a NaN from upstream arithmetic would leave `priorsUsed` one short and name no frame, or, on every prior at once,
    // send its caller to the sensor.
    if (const std::optional<std::string_view> defect = PoseSampleDefect(prior.pose)) {
      return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                 "the prior for frame " + std::to_string(prior.frame.value) +
                                     " has " + std::string(*defect));
    }
    // Its pairs' matches are pixels of it, read through the lens as it was held (ADR 0082).
    if (!IsUsableLens(LensForFrame(initial, prior.width, prior.height))) {
      return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                 "frame " + std::to_string(prior.frame.value) +
                                     " is another shape than the lens, turned or not");
    }
    shapes.push_back(Shape{prior.width, prior.height});
    const bool anchoredPrior = prior.pose.confidence > 0.0;
    anchors.push_back(anchoredPrior ? prior.pose.orientation : Quat{0, 0, 0, 0});
    if (anchoredPrior) ++priorsUsed;
  }
  std::vector<RelativeRotation> edges;
  std::vector<const PairwiseResult*> sources;  // parallel to `edges`
  for (const PairwiseResult& pair : pairs) {
    const auto from = indexOf.find(pair.a.value);
    const auto to = indexOf.find(pair.b.value);
    // Checked on every pair, accepted or not: a frame nobody gave a prior is not a measurement to
    // disbelieve, it is a caller and a capture disagreeing about which frames exist.
    if (from == indexOf.end() || to == indexOf.end()) {
      return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                 "a pair names a frame with no prior");
    }
    if (from->second == to->second) {
      return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                 "a pair joins frame " + std::to_string(pair.a.value) + " to itself");
    }
    if (!pair.accepted) continue;
    if (!IsUsableRotation(pair.relativeRotation)) {
      return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                 "an accepted pair carries no rotation");
    }
    // Counts `EstimatePairwise` never answers with. An accepted pair has a share of its
    // correspondences behind it (ADR 0056), so with no inliers it contradicts itself — and weighed
    // at nothing it would be left out silently, its frames named prior-only or dropped although an
    // accepted pair touches them. Zero correspondences is `PairwiseResult`'s own word for a result
    // no engine filled in, and fewer correspondences than inliers is not a count at all.
    if (pair.inliers < 1 || pair.correspondences < pair.inliers) {
      return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                 "an accepted pair has counts no engine fills in");
    }
    // The matches are the inliers `inliers` counts, so a pair carrying both says one thing twice,
    // and where the two differ nothing here can tell which is wrong (ADR 0066). None at all is a
    // pair built without them, which is allowed and leaves the lens unfitted.
    if (!pair.inlierMatches.empty()) {
      if (pair.inlierMatches.size() != static_cast<size_t>(pair.inliers)) {
        return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                   "an accepted pair carries matches its inlier count disagrees "
                                   "with");
      }
      for (const PixelMatch& match : pair.inlierMatches) {
        if (!std::isfinite(match.ax) || !std::isfinite(match.ay) || !std::isfinite(match.bx) ||
            !std::isfinite(match.by)) {
          return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                     "an accepted pair carries matches that are not pixels");
        }
        // The prior names the shape the match is read by (ADR 0082), so one past that frame's
        // edge was measured in another, and would be read the wrong way round.
        if (!shapes[static_cast<size_t>(from->second)].Holds(match.ax, match.ay) ||
            !shapes[static_cast<size_t>(to->second)].Holds(match.bx, match.by)) {
          return Err<GlobalSolution>(StatusCode::InvalidArgument, kComponent,
                                     "an accepted pair carries matches outside the frame its "
                                     "prior names");
        }
      }
    }
    sources.push_back(&pair);
    edges.push_back(RelativeRotation{from->second, to->second, pair.relativeRotation,
                                     static_cast<double>(pair.inliers)});
  }

  // After the pairs are checked, so a malformed pair is refused as the caller's defect whatever
  // the priors say; before the solve, so the solver's refusal never has to be guessed at. The code
  // is `ArmBurst`'s for the same condition — nothing measured where the camera pointed — because
  // the remedy is the sensor, where `RegistrationFailed` would send a caller back to the pixels.
  if (priorsUsed == 0) {
    return Err<GlobalSolution>(StatusCode::FailedPrecondition, kComponent,
                               "no prior is an anchored rotation, so nothing fixes which way the "
                               "reconstruction faces");
  }

  AveragedRotations averaged = AverageRotations(edges, anchors, kPriorWeightPerInlier);
  // Whether any pair was left out, with the solve made again without it. One at a time, because the
  // worst wrong pair bends what the others are judged against.
  const size_t mostLeftOut = edges.size() / kPairsToOneWrong;
  size_t leftOut = 0;
  const auto leaveOutWrongPairs = [&] {
    const size_t before = leftOut;
    while (averaged.valid && leftOut < mostLeftOut) {
      const std::optional<size_t> wrong = WrongPair(edges, averaged);
      if (!wrong) break;
      edges.erase(edges.begin() + static_cast<std::ptrdiff_t>(*wrong));
      sources.erase(sources.begin() + static_cast<std::ptrdiff_t>(*wrong));
      averaged = AverageRotations(edges, anchors, kPriorWeightPerInlier);
      ++leftOut;
    }
    return leftOut > before;
  };
  leaveOutWrongPairs();
  // Everything the solver refuses is refused above with its reason, so this is a refusal that list
  // did not anticipate — reported as ours rather than guessed at as one of the caller's.
  if (!averaged.valid) {
    return Err<GlobalSolution>(StatusCode::Internal, kComponent,
                               "the rotation solver refused input this engine had checked");
  }

  GlobalSolution solution;
  solution.intrinsics = initial;

  // Twice at the most: a pair can look like the rest under a lens a tenth out and stand out under the
  // one fitted, and the fit made with it is then made again without it.
  for (int round = 0; round < 2; ++round) {
    FocalFit fit = FitFocalLength(initial, edges, sources, shapes, anchors, averaged);
    solution.focalSpread = fit.spread;
    solution.focalModelError = fit.modelError;
    if (fit.scale == 0.0) break;
    // And surer than the lens it would replace: a lens kept from earlier captures can be surer than
    // a weak loop's fit, and replacing it would trade a known lens for a worse one (ADR 0067).
    const double sure = std::hypot(fit.spread, fit.modelError);
    if (!(sure < initial.focalUncertainty)) {
      solution.focalScale = fit.scale;
      break;
    }
    edges = std::move(fit.edges);
    averaged = std::move(fit.averaged);
    solution.intrinsics = ScaledLens(initial, fit.scale);
    solution.intrinsics.estimated = true;
    solution.intrinsics.focalUncertainty = sure;
    solution.lensFitted = true;
    solution.focalScale = 1.0;
    if (!leaveOutWrongPairs()) break;
  }
  solution.medianEdgeErrorDeg = averaged.medianEdgeErrorDeg;
  solution.maxEdgeErrorDeg = averaged.maxEdgeErrorDeg;
  solution.edgesUsed = averaged.edgesUsed;
  solution.pairsLeftOut = static_cast<int32_t>(leftOut);
  // The solver's count rather than ours: the one the answer was actually made from.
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
  return Ok(std::move(solution));
}

}  // namespace sphanorama
