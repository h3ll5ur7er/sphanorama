#include "engines/frame_quality_engine/sharpness_frame_quality_engine.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <tuple>
#include <utility>

#include "utilities/pixel_format.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "SharpnessFrameQualityEngine";

// The long edge the luma plane is reduced to before the Laplacian runs.
//
// Downscaling is not an optimisation here, or not only one. A Laplacian on a full-resolution
// frame responds to sensor noise as readily as to edges, and noise is what a *dark* frame has
// most of — so the unscaled measure would rank the noisiest frame of a burst highest, which is
// the opposite of the answer. Averaging into larger pixels first suppresses that and leaves the
// structure, and it makes the cost independent of what the camera happened to hand over.
constexpr int32_t kMeasureEdge = 256;

// How dark a frame may be, as a share of the brightest beside it, and still have its sharpness taken
// for its brightness. Below this the division would count noise as detail. A share rather than a
// level, because in a dim room every frame is dark and the smeared one is still the bright one.
constexpr double kDarkestShare = 0.5;

// The turn that slides the picture by one of `Measure`'s pixels, a 256th of a phone's 66 degrees,
// while a shutter is open for 1/60 s. The exposure time is a guess, because the camera port does not
// report one. What ADR 0066 takes for hand shake, 3 to 10 degrees a second, is below this.
constexpr double kSmearingTurnRadPerS = 0.27;

/** How a format carries its luma. The one list of formats, so that no two readers can disagree. */
enum class LumaKind { None, Planar, FourChannel };

LumaKind LumaKindOf(PixelFormat format) {
  switch (format) {
    case PixelFormat::Gray8:
    case PixelFormat::NV12:
    case PixelFormat::I420:
      return LumaKind::Planar;
    case PixelFormat::RGBA8:
    case PixelFormat::BGRA8:
      return LumaKind::FourChannel;
    default:
      return LumaKind::None;
  }
}

/**
 * Bytes one pixel occupies in the row this engine reads. From `LumaKindOf` rather than from
 * `BytesPerPixel`, which answers 0 for a planar format, so that the bounds are worked out from the
 * step the read takes.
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

/** Luma at (x, y) for the formats a camera port can currently produce. */
double LumaAt(std::span<const uint8_t> bytes, PixelFormat format, int64_t stride, int64_t x,
              int64_t y) {
  // int64 arithmetic, then one conversion to the span's index type. A 4K frame's last row is
  // past 2^31 bytes in at four bytes a pixel, so the multiply has to be wide even though the
  // result always fits a size_t on the platforms this runs on.
  const int64_t row = y * stride;
  switch (LumaKindOf(format)) {
    case LumaKind::FourChannel: {
      const size_t at = static_cast<size_t>(row + x * 4);
      // Rec. 601 luma, in the frame's own channel order. Red and blue carry very different
      // weights — 0.299 against 0.114 — so reading BGRA as RGBA makes a blue frame look two and a
      // half times brighter than it is.
      const bool bgra = format == PixelFormat::BGRA8;
      const double red = bytes[at + (bgra ? 2 : 0)];
      const double blue = bytes[at + (bgra ? 0 : 2)];
      return 0.299 * red + 0.587 * bytes[at + 1] + 0.114 * blue;
    }
    case LumaKind::Planar:
      // The luma plane comes first in both planar layouts and is the whole of Gray8, so the
      // chroma that follows is simply never read.
      return bytes[static_cast<size_t>(row + x)];
    case LumaKind::None:
      // `Measure` refuses this format before pinning, so this arm is how the switch stays total
      // rather than a state anything reaches. It answers a number rather than a refusal, which is
      // why it must stay unreachable: a `0.0` here would be indistinguishable from a flat frame.
      break;
  }
  return 0.0;
}

bool HasReadableLuma(PixelFormat format) { return LumaKindOf(format) != LumaKind::None; }

/**
 * 1 for a frame as bright as the `others` it was compared with, falling by its mean difference from
 * them over the 0 to 255 range. 1 with nothing to compare it with.
 */
double ExposureAgreement(double totalDifference, size_t others) {
  if (others == 0) return 1.0;
  return std::max(0.0, 1.0 - totalDifference / static_cast<double>(others) / 255.0);
}

/**
 * The readings, with each one nobody took filled in as the average of the rest: such a frame then ranks
 * by what is known about it, neither ahead for the gap nor behind.
 */
std::vector<double> FilledIn(const std::vector<std::optional<double>>& readings) {
  double total = 0.0;
  size_t taken = 0;
  for (const std::optional<double>& reading : readings) {
    if (!reading) continue;
    total += *reading;
    ++taken;
  }
  const double usual = taken > 0 ? total / static_cast<double>(taken) : 1.0;
  std::vector<double> filled;
  filled.reserve(readings.size());
  for (const std::optional<double>& reading : readings) filled.push_back(reading.value_or(usual));
  return filled;
}

/**
 * Between 0 and 1: 1 for a phone held still, a half at `kSmearingTurnRadPerS`. The pose engine says a
 * rate of exactly zero where none was measured, which no gyroscope in a hand reads.
 */
std::optional<double> Stillness(const Candidate& candidate) {
  const Vec3& rate = candidate.pose.angularVelocity;
  const double turn = std::hypot(rate.x, rate.y, rate.z) / kSmearingTurnRadPerS;
  if (turn == 0.0) return std::nullopt;
  return 1.0 / (1.0 + turn * turn);
}

/**
 * The mean luma. A candidate written down before brightness was measured holds a zero, and so does a
 * black frame, whose darkness says nothing about how bright the others ought to be.
 */
std::optional<double> Brightness(const Candidate& candidate) {
  if (candidate.quality.meanLuma <= 0.0) return std::nullopt;
  return candidate.quality.meanLuma;
}

/** Nothing is in it: no light and no detail. */
bool IsBlack(const Candidate& candidate) {
  return candidate.quality.meanLuma <= 0.0 && candidate.quality.sharpness <= 0.0;
}

std::vector<double> Readings(std::span<const Candidate> candidates,
                             std::optional<double> (*read)(const Candidate&)) {
  std::vector<std::optional<double>> readings;
  readings.reserve(candidates.size());
  for (const Candidate& candidate : candidates) readings.push_back(read(candidate));
  return FilledIn(readings);
}

}  // namespace

Result<SharpnessFrameQualityEngine::Measured> SharpnessFrameQualityEngine::Measure(
    const FrameRef& frame) {
  if (!HasReadableLuma(frame.format)) {
    return Err<Measured>(StatusCode::Unsupported, kComponent,
                         "this frame has no luma plane to read; an encoded frame needs decoding "
                         "before it can be scored");
  }
  if (frame.width <= 0 || frame.height <= 0) {
    return Err<Measured>(StatusCode::InvalidArgument, kComponent, "a frame with no pixels");
  }

  auto pinned = frames_.Pin(frame);
  if (!pinned.ok()) return pinned.status;

  // Undone on every path out, including the failures below: Pin promises the mapping until
  // Release, and an engine that kept one would pin a frame per burst until the session ended.
  struct Unpin {
    IFrameStoreAccess& frames;
    const FrameRef& frame;
    ~Unpin() { (void)frames.Release(frame); }
  } unpin{frames_, frame};

  // In int64: a width near the top of an int32 times four bytes a pixel overflows one.
  const int64_t bytesPerPixel = LumaRowBytesPerPixel(frame.format);
  const int64_t rowBytes = static_cast<int64_t>(frame.width) * bytesPerPixel;
  const int64_t stride = frame.stride > 0 ? frame.stride : rowBytes;

  // A `FrameRef` is the caller's account of a frame, and one from a resumed session is only what its
  // document says, so it is held to the bytes the store has. Rows that overlap read inside those, and
  // are refused because what they would score is a shear of the picture.
  if (stride < rowBytes) {
    return Err<Measured>(StatusCode::InvalidArgument, kComponent,
                         "this frame's stride is narrower than one row of it");
  }
  // `rows * stride + rowBytes <= held`, asked by division: the product wraps negative for the largest
  // claims, and a negative is smaller than any size.
  const int64_t held = static_cast<int64_t>(pinned.value.size());
  const int64_t claimedRows = static_cast<int64_t>(frame.height) - 1;
  if (claimedRows > 0) {
    if (stride > (held - rowBytes) / claimedRows) {
      return Err<Measured>(StatusCode::InvalidArgument, kComponent,
                           "this frame claims more pixels than the store is holding for it");
    }
  } else if (rowBytes > held) {
    // Unreachable while a frame of fewer than three rows is refused below. Kept so that no read
    // depends on a rule about grid sizes.
    return Err<Measured>(StatusCode::InvalidArgument, kComponent,
                         "this frame claims more pixels than the store is holding for it");
  }

  // A planar buffer holds chroma after the luma, so a claim of more rows is in bounds and scores
  // chroma as picture. The rows have to be packed as well, or a narrower width buys room for more.
  if (BytesPerPixel(frame.format) <= 0) {
    if (stride != rowBytes) {
      return Err<Measured>(StatusCode::InvalidArgument, kComponent,
                           "a planar frame's rows must be packed; this one claims a stride wider "
                           "than its width, which would hide chroma behind the claim");
    }
    const int64_t whole = FrameByteSize(frame.width, frame.height, frame.format);
    if (whole <= 0 || whole > held) {
      return Err<Measured>(StatusCode::InvalidArgument, kComponent,
                           "this frame claims more rows of picture than the store is holding for "
                           "it; the bytes past the luma plane are chroma");
    }
  }

  // Box-averaged into a grid no larger than kMeasureEdge on its long side. Integer block sizes
  // rather than interpolation: this is a noise filter that happens to shrink the image, and a
  // resampler would be a second thing to get wrong.
  const int64_t longest = std::max(frame.width, frame.height);
  const int64_t block = std::max<int64_t>(1, (longest + kMeasureEdge - 1) / kMeasureEdge);
  const int64_t cols = frame.width / block;
  const int64_t rows = frame.height / block;
  if (cols < 3 || rows < 3) {
    // A Laplacian needs a neighbour on every side. A frame this small is not a photograph, and
    // reporting a sharpness for it would be reporting the value of an empty sum.
    return Err<Measured>(StatusCode::InvalidArgument, kComponent,
                         "frame is too small to measure sharpness");
  }

  const size_t width = static_cast<size_t>(cols);
  std::vector<double> small(width * static_cast<size_t>(rows), 0.0);
  double total = 0.0;
  for (int64_t row = 0; row < rows; ++row) {
    for (int64_t col = 0; col < cols; ++col) {
      double sum = 0.0;
      for (int64_t dy = 0; dy < block; ++dy) {
        for (int64_t dx = 0; dx < block; ++dx) {
          sum += LumaAt(pinned.value, frame.format, stride, col * block + dx, row * block + dy);
        }
      }
      const double mean = sum / (static_cast<double>(block) * static_cast<double>(block));
      small[static_cast<size_t>(row) * width + static_cast<size_t>(col)] = mean;
      total += mean;
    }
  }

  // The four-neighbour Laplacian, and its variance over the interior. Variance rather than mean
  // magnitude because a smooth gradient — a wall, a sky — has a large first derivative and almost
  // no second one, so the mean would rank a photograph of a gradient above a photograph of a
  // texture. It grows with the square of the exposure, which `Rank` takes out again.
  double sum = 0.0;
  double sumSquares = 0.0;
  int64_t count = 0;
  for (int64_t row = 1; row + 1 < rows; ++row) {
    for (int64_t col = 1; col + 1 < cols; ++col) {
      const size_t at = static_cast<size_t>(row) * width + static_cast<size_t>(col);
      const double response = small[at - width] + small[at + width] + small[at - 1] +
                              small[at + 1] - 4.0 * small[at];
      sum += response;
      sumSquares += response * response;
      ++count;
    }
  }

  Measured measured;
  const double mean = sum / static_cast<double>(count);
  // Clamped at zero: the algebraic form can go a hair negative on a perfectly flat frame through
  // floating-point cancellation alone, and a negative sharpness would sort below every real one
  // while meaning nothing.
  measured.sharpness = std::max(0.0, sumSquares / static_cast<double>(count) - mean * mean);
  measured.meanLuma = total / (static_cast<double>(cols) * static_cast<double>(rows));
  return Ok(measured);
}

Result<QualityScore> SharpnessFrameQualityEngine::Score(const FrameRef& frame, const PoseSample&,
                                                        const NodeContext& context) {
  auto measured = Measure(frame);
  if (!measured.ok()) return measured.status;

  QualityScore score;
  score.sharpness = measured.value.sharpness;
  score.meanLuma = measured.value.meanLuma;

  double difference = 0.0;
  size_t compared = 0;
  for (const Candidate& sibling : context.siblings) {
    if (sibling.frame.id.value == frame.id.value || sibling.quality.meanLuma <= 0) continue;
    difference += std::abs(score.meanLuma - sibling.quality.meanLuma);
    ++compared;
  }
  score.exposureAgreement = ExposureAgreement(difference, compared);
  return Ok(score);
}

Result<std::vector<CandidateId>> SharpnessFrameQualityEngine::Rank(
    std::span<const Candidate> candidates, const SelectionPolicy& policy) {
  // Every reading is brought to between 0 and 1 before it is weighed. Sharpness runs into the
  // thousands on no scale of its own, so weighed as it comes it would let the units decide.
  const std::vector<double> brightness = Readings(candidates, Brightness);
  const std::vector<double> stillness = Readings(candidates, Stillness);
  double brightest = 0.0;
  for (const double meanLuma : brightness) brightest = std::max(brightest, meanLuma);

  std::vector<double> sharpness;
  sharpness.reserve(candidates.size());
  double sharpest = 0.0;
  for (size_t at = 0; at < candidates.size(); ++at) {
    const double divisor = std::max(brightness[at], kDarkestShare * brightest);
    sharpness.push_back(candidates[at].quality.sharpness / (divisor * divisor));
    sharpest = std::max(sharpest, sharpness.back());
  }

  // A black frame comes last however it was held, so that is no share of its merit.
  std::vector<std::tuple<bool, double, uint64_t>> order;
  order.reserve(candidates.size());
  for (size_t at = 0; at < candidates.size(); ++at) {
    double difference = 0.0;
    for (const double other : brightness) difference += std::abs(brightness[at] - other);
    const double merit =
        policy.weightSharpness * (sharpest > 0.0 ? sharpness[at] / sharpest : 0.0) +
        policy.weightExposure * ExposureAgreement(difference, candidates.size() - 1) +
        policy.weightStillness * stillness[at];
    order.emplace_back(IsBlack(candidates[at]), -merit, candidates[at].id.value);
  }
  // Best first, and equal merit falls back to the identity, so that the same candidates always make
  // the same choice.
  std::sort(order.begin(), order.end());

  std::vector<CandidateId> ranked;
  ranked.reserve(order.size());
  for (const auto& [black, badness, id] : order) ranked.push_back(CandidateId{id});
  return Ok(std::move(ranked));
}

}  // namespace sphanorama
