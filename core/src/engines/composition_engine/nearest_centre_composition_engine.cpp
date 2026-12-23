#include "engines/composition_engine/nearest_centre_composition_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "utilities/camera_model.h"
#include "utilities/equirect.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "NearestCentreCompositionEngine";
constexpr int32_t kChannels = 4;
// Each preview pixel records the frame that colours it in two of its own bytes, and this value
// means none, so the last frame a solution may name is the one before it.
constexpr uint16_t kNoFrame = std::numeric_limits<uint16_t>::max();

// The tier a caller is told to put a frame back in, in the words `Residency` spells.
const char* TierName(Residency tier) {
  switch (tier) {
    case Residency::HeapPinned: return "HeapPinned";
    case Residency::HeapEncoded: return "HeapEncoded";
    case Residency::GpuTexture: return "GpuTexture";
    case Residency::Spilled: return "Spilled";
  }
  return "an unnamed tier";
}

// Whether `rows` rows of `rowBytes`, `stride` apart, lie inside `held` bytes. By subtraction, as the
// dataset loader asks it, and without the last row's padding: nothing reads it, and a store may end
// a padded frame's span where its last row ends.
bool RowsFit(int64_t stride, int64_t rowBytes, int32_t rows, size_t held) {
  const int64_t bytes = static_cast<int64_t>(held);
  if (stride < rowBytes || bytes < rowBytes) return false;
  return rows <= 1 || stride <= (bytes - rowBytes) / (rows - 1);
}

// One frame of the caller's, pinned while its pixels are painted and then given back: released, and
// demoted to the tier it was found in. Frames are borrowed one at a time so that the preview of a
// sphere larger than the heap can still be made, and the demotion is what keeps it true — a pin
// faults a spilled frame in (the rule `CandidatePreview` follows, and for the same reason). A frame
// found pinned was pinned by somebody whose pin outlives this call, so it is where it was once the
// release is done, and demoting it would be refused.
//
// Every path that pinned calls `GiveBack` and reports what it answers, and nothing retries it: a
// release the store declines leaves the frame exactly as the refusal says — pinned by this call,
// for the caller that holds its handle to release — rather than half given back by a retry nobody
// hears about.
class Borrowed {
 public:
  Borrowed(IFrameStoreAccess& store, const FrameRef& frame, size_t index)
      : store_(store),
        frame_(frame),
        before_(store.ResidencyOf(frame)),
        name_("frame " + std::to_string(index) + " of the solution (id " +
              std::to_string(frame.id.value) + ")") {}
  Borrowed(const Borrowed&) = delete;
  Borrowed& operator=(const Borrowed&) = delete;
  const Result<Residency>& before() const { return before_; }
  Result<std::span<uint8_t>> Pin() { return store_.Pin(frame_); }
  Status GiveBack() {
    if (Status released = store_.Release(frame_); !released.ok()) {
      // A frame found pinned was never out of its tier, and a demotion to `HeapPinned` is one the
      // store refuses, so only the pin is the caller's to undo.
      const std::string undo = before_.value == Residency::HeapPinned
                                   ? "release, beside the pin it already held"
                                   : std::string("release and put back in ") +
                                         TierName(before_.value);
      return Fail(released.code, kComponent,
                  "the store declined to release " + name_ +
                      ", which is still pinned by this call for its caller to " + undo + ": " +
                      released.detail);
    }
    if (before_.value == Residency::HeapPinned) return Status::Ok();
    if (Status demoted = store_.Demote(frame_, before_.value); !demoted.ok()) {
      return Fail(demoted.code, kComponent,
                  name_ + " could not be put back in the tier it was found in, " +
                      TierName(before_.value) + ": " + demoted.detail);
    }
    return Status::Ok();
  }

 private:
  IFrameStoreAccess& store_;
  FrameRef frame_;
  Result<Residency> before_;
  std::string name_;
};

// How much of a frame one pixel of the preview covers, in the frame's own pixels.
struct Extent {
  double across = 1.0;
  double down = 1.0;
};

// One frame as the preview asks about it for every pixel: how squarely it looks a way, and where
// that way lands in it. Its rotation is kept as the camera's axes in the world, so that turning a
// direction into the camera is three dot products.
class View {
 public:
  View(const Quat& rotation, const Intrinsics& lens)
      : lens_(lens),
        right_(Rotate(rotation, Vec3{1.0, 0.0, 0.0})),
        up_(Rotate(rotation, Vec3{0.0, 1.0, 0.0})),
        forward_(Rotate(rotation, Vec3{0.0, 0.0, -1.0})),
        leastFacing_(std::cos(WidestAngleRad(lens)) - kRounding) {}
  // The cosine of the angle between the way the frame looks and `direction`, a unit vector.
  double Facing(const Vec3& direction) const { return Dot(forward_, direction); }
  // Whether a direction faced so might land in the frame: most of a sphere's frames face away from
  // any one direction, and this spares projecting through them.
  bool MightSee(double facing) const { return facing >= leastFacing_; }
  std::optional<Pixel> Landing(const Vec3& direction) const {
    const ProjectedPixel at = Image(direction);
    if (!at.valid || at.pixel.x < 0.0 || at.pixel.y < 0.0 || at.pixel.x > lens_.width ||
        at.pixel.y > lens_.height) {
      return std::nullopt;
    }
    return at.pixel;
  }
  // What pixel (x, y) of the preview covers, never less than one pixel each way. Read off a grid
  // twice as fine as the preview's, half a pixel along and half a pixel down. A pixel lying aslant in
  // the frame counts as one of its size lying square, and one with a part no direction lands on as
  // the smallest.
  Extent Covered(const EquirectGrid& twiceAsFine, int32_t x, int32_t y) const {
    const ProjectedPixel at = Image(twiceAsFine.At(2 * x, 2 * y));
    const ProjectedPixel along = Image(twiceAsFine.At(2 * x + 1, 2 * y));
    const ProjectedPixel down = Image(twiceAsFine.At(2 * x, 2 * y + 1));
    if (!at.valid || !along.valid || !down.valid) return Extent{};
    const auto whole = [](double a, double b) {
      return std::max(1.0, 2.0 * std::sqrt(a * a + b * b));
    };
    return Extent{whole(along.pixel.x - at.pixel.x, down.pixel.x - at.pixel.x),
                  whole(along.pixel.y - at.pixel.y, down.pixel.y - at.pixel.y)};
  }

 private:
  ProjectedPixel Image(const Vec3& direction) const {
    return Project(lens_,
                   Vec3{Dot(right_, direction), Dot(up_, direction), -Dot(forward_, direction)});
  }
  // More than the cosines' rounding, so that a direction landing on the very corner is asked about.
  static constexpr double kRounding = 1e-9;
  Intrinsics lens_;
  Vec3 right_, up_, forward_;
  double leastFacing_;
};

// A stretch of a frame's row or column: the pixels it touches, and how much of each is inside it.
struct Stretch {
  double from, to;
  int32_t first, last;
  Stretch(double middle, double length, int32_t size)
      : from(std::max(middle - length / 2.0, 0.0)),
        to(std::min(middle + length / 2.0, static_cast<double>(size))),
        first(static_cast<int32_t>(from)),
        last(std::min(static_cast<int32_t>(to), size - 1)) {}
  double Of(int32_t pixel) const {
    return std::min(to, pixel + 1.0) - std::max(from, static_cast<double>(pixel));
  }
};

// The mean colour of what one pixel of the preview covers of a frame, `covered` of its pixels about
// `at`, each counted for as much of it as is inside. Picking one instead draws patterns the room does
// not have and keeps all of the sensor's noise. Where exactly one is covered this is bilinear
// interpolation, and what falls off the frame's edge is not counted.
std::array<double, 3> MeanOf(std::span<const uint8_t> bytes, const FrameRef& frame, const Pixel& at,
                             const Extent& covered) {
  const Stretch across(at.x, covered.across, frame.width);
  const Stretch down(at.y, covered.down, frame.height);
  std::array<double, 3> sum{};
  for (int32_t y = down.first; y <= down.last; ++y) {
    const uint8_t* row = bytes.data() + static_cast<size_t>(y) * static_cast<size_t>(frame.stride);
    for (int32_t x = across.first; x <= across.last; ++x) {
      const double inside = down.Of(y) * across.Of(x);
      const uint8_t* pixel = row + static_cast<size_t>(x) * kChannels;
      for (size_t c = 0; c < 3; ++c) sum[c] += inside * pixel[c];
    }
  }
  const double area = (across.to - across.from) * (down.to - down.from);
  for (double& c : sum) c /= area;
  return sum;
}

}  // namespace

Result<FrameRef> NearestCentreCompositionEngine::RenderPreview(const GlobalSolution& solution,
                                                               std::span<const FrameRef> frames,
                                                               int32_t maxWidth) {
  if (maxWidth < 2) {
    return Err<FrameRef>(StatusCode::InvalidArgument, kComponent,
                         "a panorama narrower than two pixels has no half to be high");
  }
  const size_t count = solution.frames.size();
  if (count > kNoFrame) {
    return Err<FrameRef>(StatusCode::InvalidArgument, kComponent,
                         "more frames than a preview can tell apart");
  }
  if (solution.rotations.size() != count || frames.size() != count) {
    return Err<FrameRef>(StatusCode::InvalidArgument, kComponent,
                         "the frames and rotations are not the solution's, one each");
  }
  const Intrinsics& lens = solution.intrinsics;
  if (count > 0 && !IsUsableLens(lens)) {
    return Err<FrameRef>(StatusCode::InvalidArgument, kComponent, "the lens cannot project");
  }
  // Each frame through the lens as it was held: a frame the other way round is the same lens
  // turned a quarter (`LensForFrame`).
  std::vector<View> views;
  views.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    if (!(frames[i].id == solution.frames[i])) {
      return Err<FrameRef>(StatusCode::InvalidArgument, kComponent,
                           "the frames are not the solution's, in its order");
    }
    if (!IsUsableRotation(solution.rotations[i])) {
      return Err<FrameRef>(StatusCode::InvalidArgument, kComponent, "a rotation is not one");
    }
    if (frames[i].format != PixelFormat::RGBA8) {
      return Err<FrameRef>(StatusCode::Unsupported, kComponent, "a frame is not RGBA8");
    }
    const Intrinsics held = LensForFrame(lens, frames[i].width, frames[i].height);
    if (!IsUsableLens(held)) {
      return Err<FrameRef>(StatusCode::InvalidArgument, kComponent,
                           "a frame is another size than the lens, turned or not");
    }
    // Knowable from the handle, so asked before a spilled frame is faulted in to be turned away.
    if (frames[i].stride < static_cast<int64_t>(frames[i].width) * kChannels) {
      return Err<FrameRef>(StatusCode::InvalidArgument, kComponent,
                           "a frame's stride is shorter than its row");
    }
    views.emplace_back(solution.rotations[i], held);
  }
  const int32_t width = maxWidth & ~1;
  const int32_t height = width / 2;
  Result<FrameRef> answer = frames_.Allocate(width, height, PixelFormat::RGBA8);
  if (!answer.ok()) return answer.status;

  // Gives the answer back on a refusal. When the store will not take it, the refusal hands it to
  // the caller instead, since nothing else can name it to the store again.
  auto abandon = [&](StatusCode code, std::string detail, bool pinned) -> Result<FrameRef> {
    if (pinned && !frames_.Release(answer.value).ok()) {
      detail += "; and the store would not release the preview, so its bytes are still charged "
                "and it is handed back to be released and forgotten";
    } else if (!frames_.Forget(answer.value).ok()) {
      detail += "; and the store would not forget the preview, so its bytes are still charged "
                "and it is handed back to be forgotten";
    } else {
      return Err<FrameRef>(code, kComponent, std::move(detail));
    }
    return Result<FrameRef>{Fail(code, kComponent, std::move(detail)), answer.value};
  };

  // A handle naming an id the store had not issued is not a frame, and would otherwise be read as
  // the preview, which has just been issued it.
  for (const FrameRef& frame : frames) {
    if (frame.id == answer.value.id) {
      return abandon(StatusCode::InvalidArgument,
                     "a frame handed in names the preview itself, so it is not one the store held",
                     false);
    }
  }
  Result<std::span<uint8_t>> out = frames_.Pin(answer.value);
  if (!out.ok()) return abandon(out.status.code, out.status.detail, false);
  // The rows are written through the handle, and `Allocate` promises nothing about stride, so the
  // handle is held to the bytes — and to the format its caller will read them as — before anything
  // is written through it.
  const FrameRef& drawn = answer.value;
  if (drawn.format != PixelFormat::RGBA8 || drawn.width != width || drawn.height != height ||
      !RowsFit(drawn.stride, static_cast<int64_t>(width) * kChannels, height, out.value.size())) {
    return abandon(StatusCode::Internal,
                   "the store described the preview's frame as another shape than was asked for",
                   true);
  }
  std::memset(out.value.data(), 0, out.value.size());

  // Which frame colours each pixel is a question of geometry alone, so it is answered for the
  // whole preview before any frame is pinned.
  const EquirectGrid grid{width, height};
  const EquirectGrid twiceAsFine{width * 2, height * 2};
  // The index is kept in the answer's own bytes until the pixel is painted — red and green hold
  // the frame, alpha 0 says not yet painted — so nothing that grows with the preview is held
  // outside the store.
  auto pixelAt = [&](int32_t x, int32_t y) {
    return out.value.data() + static_cast<size_t>(y) * static_cast<size_t>(drawn.stride) +
           static_cast<size_t>(x) * kChannels;
  };
  auto indexAt = [&](const uint8_t* pixel) {
    return static_cast<uint16_t>(pixel[0] | (pixel[1] << 8));
  };
  // The rows a frame colours, so that painting it need not look through the others.
  struct Rows {
    int32_t first = 0;
    int32_t last = -1;
  };
  std::vector<Rows> rows(count);
  for (int32_t y = 0; y < height; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      uint16_t chosen = kNoFrame;
      const Vec3 direction = grid.At(x, y);
      double squarest = -std::numeric_limits<double>::infinity();
      for (size_t i = 0; i < count; ++i) {
        const double facing = views[i].Facing(direction);
        if (facing <= squarest || !views[i].MightSee(facing)) continue;
        if (!views[i].Landing(direction).has_value()) continue;
        squarest = facing;
        chosen = static_cast<uint16_t>(i);
      }
      if (chosen != kNoFrame) {
        Rows& coloured = rows[chosen];
        if (coloured.last < 0) coloured.first = y;
        coloured.last = y;
      }
      uint8_t* pixel = pixelAt(x, y);
      pixel[0] = static_cast<uint8_t>(chosen & 0xFF);
      pixel[1] = static_cast<uint8_t>(chosen >> 8);
    }
  }

  for (size_t i = 0; i < count; ++i) {
    if (rows[i].last < 0) continue;
    const FrameRef& frame = frames[i];
    Borrowed borrowed(frames_, frame, i);
    if (!borrowed.before().ok()) {
      return abandon(borrowed.before().status.code,
                     "the store could not say which tier a frame handed in is in, so it cannot be "
                     "read and put back: " + borrowed.before().status.detail, true);
    }
    Result<std::span<uint8_t>> pinned = borrowed.Pin();
    if (!pinned.ok()) return abandon(pinned.status.code, pinned.status.detail, true);
    // A frame is a value the caller hands in; the pinned span is what the store really holds.
    if (!RowsFit(frame.stride, static_cast<int64_t>(frame.width) * kChannels, frame.height,
                 pinned.value.size())) {
      std::string detail = "a frame's rows run past what the store holds";
      if (Status given = borrowed.GiveBack(); !given.ok()) detail += "; and " + given.detail;
      return abandon(StatusCode::InvalidArgument, std::move(detail), true);
    }
    for (int32_t y = rows[i].first; y <= rows[i].last; ++y) {
      for (int32_t x = 0; x < width; ++x) {
        uint8_t* pixel = pixelAt(x, y);
        if (pixel[3] != 0 || indexAt(pixel) != i) continue;
        // Chosen above only where it lands, so this is an answer here.
        const std::optional<Pixel> at = views[i].Landing(grid.At(x, y));
        const std::array<double, 3> rgb =
            MeanOf(pinned.value, frame, *at, views[i].Covered(twiceAsFine, x, y));
        for (size_t c = 0; c < 3; ++c) {
          pixel[c] = static_cast<uint8_t>(std::round(rgb[c]));
        }
        pixel[3] = 255;
      }
    }
    if (Status given = borrowed.GiveBack(); !given.ok()) {
      return abandon(given.code, given.detail, true);
    }
  }
  // What no frame sees is transparent black, not the index it was left holding; blue was never
  // written after the memset.
  for (int32_t y = 0; y < height; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      uint8_t* pixel = pixelAt(x, y);
      if (pixel[3] == 0) pixel[0] = pixel[1] = 0;
    }
  }

  if (Status released = frames_.Release(answer.value); !released.ok()) {
    return Result<FrameRef>{
        Fail(released.code, kComponent,
             "the preview could not be released: " + released.detail +
                 "; it is still pinned and its bytes are still charged, so it is handed back to "
                 "be released and forgotten"),
        answer.value};
  }
  return answer;
}

}  // namespace sphanorama
