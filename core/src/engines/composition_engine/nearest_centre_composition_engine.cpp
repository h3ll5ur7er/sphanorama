#include "engines/composition_engine/nearest_centre_composition_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "resource_access/frame_store_access/pinned_frame.h"
#include "utilities/camera_model.h"
#include "utilities/equirect.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "NearestCentreCompositionEngine";
constexpr int32_t kChannels = 4;
// Until it is painted a pixel says which frame colours it, in two of its own bytes: nothing that grows
// with the picture is then held outside the store. Counted from one, so that a pixel no frame sees is
// the transparent black it is to be, and no more frames than two bytes tell apart.
constexpr size_t kMostFrames = std::numeric_limits<uint16_t>::max();

// Reads one frame and leaves it where it was, whichever way that goes. A pin faults a spilled frame in,
// and a sphere is larger than the heap, so each is put back before the next is read. One found pinned is
// somebody else's to let go.
template <typename Read>
Status Borrow(IFrameStoreAccess& store, const FrameRef& frame, Read read) {
  SPH_TRY(const Residency found, store.ResidencyOf(frame));
  Result<PinnedFrame> pixels = PinnedFrame::Open(store, frame);
  Status borrowed = pixels.status;
  if (pixels.ok()) {
    read(pixels.value);
    borrowed = pixels.value.Release();
  }
  if (found == Residency::HeapPinned) return borrowed;
  Status back = store.Demote(frame, found);
  return borrowed.ok() ? back : borrowed;
}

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
std::array<double, 3> MeanOf(const PinnedFrame& pixels, const FrameRef& frame, const Pixel& at,
                             const Extent& covered) {
  const Stretch across(at.x, covered.across, frame.width);
  const Stretch down(at.y, covered.down, frame.height);
  std::array<double, 3> sum{};
  for (int32_t y = down.first; y <= down.last; ++y) {
    const uint8_t* row = pixels.Row(y);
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

// Every frame of the solution as the preview asks about it, or why there is none to be made of them.
Result<std::vector<View>> ViewsOf(const GlobalSolution& solution,
                                  std::span<const FrameRef> frames) {
  using Views = std::vector<View>;
  const size_t count = solution.frames.size();
  if (count > kMostFrames) {
    return Err<Views>(StatusCode::InvalidArgument, kComponent,
                      "more frames than a preview can tell apart");
  }
  if (solution.rotations.size() != count || frames.size() != count) {
    return Err<Views>(StatusCode::InvalidArgument, kComponent,
                      "the frames and rotations are not the solution's, one each");
  }
  const Intrinsics& lens = solution.intrinsics;
  if (count > 0 && !IsUsableLens(lens)) {
    return Err<Views>(StatusCode::InvalidArgument, kComponent, "the lens cannot project");
  }
  Views views;
  views.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    if (!(frames[i].id == solution.frames[i])) {
      return Err<Views>(StatusCode::InvalidArgument, kComponent,
                        "the frames are not the solution's, in its order");
    }
    if (!IsUsableRotation(solution.rotations[i])) {
      return Err<Views>(StatusCode::InvalidArgument, kComponent, "a rotation is not one");
    }
    if (frames[i].format != PixelFormat::RGBA8) {
      return Err<Views>(StatusCode::Unsupported, kComponent, "a frame is not RGBA8");
    }
    // Each frame through the lens as it was held: a frame the other way round is the same lens
    // turned a quarter (`LensForFrame`).
    const Intrinsics held = LensForFrame(lens, frames[i].width, frames[i].height);
    if (!IsUsableLens(held)) {
      return Err<Views>(StatusCode::InvalidArgument, kComponent,
                        "a frame is another size than the lens, turned or not");
    }
    views.emplace_back(solution.rotations[i], held);
  }
  return Ok(std::move(views));
}

// Which frame colours each pixel of the next `rows` rows: the one that looks at it most squarely of
// those that see it. A question of geometry alone, so no frame is read for it.
void Settle(const std::vector<View>& views, const PinnedFrame& picture, int32_t rows,
            PreviewDraft& draft) {
  const int32_t width = draft.preview.width;
  const EquirectGrid grid{width, draft.preview.height};
  const int32_t end = draft.rowsSettled + std::min(rows, draft.preview.height - draft.rowsSettled);
  for (int32_t y = draft.rowsSettled; y < end; ++y) {
    uint8_t* pixel = picture.Row(y);
    for (int32_t x = 0; x < width; ++x, pixel += kChannels) {
      size_t chosen = 0;
      const Vec3 direction = grid.At(x, y);
      double squarest = -std::numeric_limits<double>::infinity();
      for (size_t i = 0; i < views.size(); ++i) {
        const double facing = views[i].Facing(direction);
        if (facing <= squarest || !views[i].MightSee(facing)) continue;
        if (!views[i].Landing(direction).has_value()) continue;
        squarest = facing;
        chosen = i + 1;
      }
      if (chosen != 0) {
        PreviewDraft::Rows& coloured = draft.coloured[chosen - 1];
        if (coloured.last < 0) coloured.first = y;
        coloured.last = y;
      }
      pixel[0] = static_cast<uint8_t>(chosen & 0xFF);
      pixel[1] = static_cast<uint8_t>(chosen >> 8);
      pixel[2] = pixel[3] = 0;
    }
  }
  draft.rowsSettled = end;
}

// Every pixel that was settled on frame `index`, from that frame.
void Paint(const View& view, const FrameRef& frame, const PinnedFrame& pixels, size_t index,
           const PreviewDraft& draft, const PinnedFrame& picture) {
  const int32_t width = draft.preview.width;
  const EquirectGrid grid{width, draft.preview.height};
  const EquirectGrid twiceAsFine{width * 2, draft.preview.height * 2};
  const PreviewDraft::Rows rows = draft.coloured[index];
  for (int32_t y = rows.first; y <= rows.last; ++y) {
    uint8_t* pixel = picture.Row(y);
    for (int32_t x = 0; x < width; ++x, pixel += kChannels) {
      // Alpha says that a pixel is painted, and its colour is then no longer a frame's number.
      if (pixel[3] != 0 || static_cast<size_t>(pixel[0] | (pixel[1] << 8)) != index + 1) continue;
      // It was settled where the frame lands, by an earlier call. A caller who has turned the frame since
      // then gets a hole here.
      const std::optional<Pixel> at = view.Landing(grid.At(x, y));
      if (!at) continue;
      const std::array<double, 3> rgb = MeanOf(pixels, frame, *at, view.Covered(twiceAsFine, x, y));
      for (size_t c = 0; c < 3; ++c) pixel[c] = static_cast<uint8_t>(std::round(rgb[c]));
      pixel[3] = 255;
    }
  }
}

}  // namespace

Status NearestCentreCompositionEngine::PaintPreview(const GlobalSolution& solution,
                                                    std::span<const FrameRef> frames,
                                                    int32_t maxWidth, int32_t rows,
                                                    PreviewDraft& draft) {
  if (draft.finished) return Status::Ok();
  if (maxWidth < 2) {
    return Fail(StatusCode::InvalidArgument, kComponent,
                "a panorama narrower than two pixels has no half to be high");
  }
  if (rows < 1) {
    return Fail(StatusCode::InvalidArgument, kComponent, "no rows at a time is never finished");
  }
  SPH_TRY(const std::vector<View> views, ViewsOf(solution, frames));

  const int32_t width = maxWidth & ~1;
  const int32_t height = width / 2;
  if (!draft.preview.id.valid()) {
    SPH_TRY(draft.preview, frames_.Allocate(width, height, PixelFormat::RGBA8));
    draft.coloured.assign(frames.size(), PreviewDraft::Rows{});
  }
  if (draft.preview.format != PixelFormat::RGBA8 || draft.preview.width != width ||
      draft.preview.height != height || draft.coloured.size() != frames.size()) {
    return Fail(StatusCode::InvalidArgument, kComponent,
                "the draft is of another picture than the one asked for");
  }
  // A handle naming an id the store had not issued is not a frame, and would otherwise be read as
  // the preview, which has just been issued it.
  for (const FrameRef& frame : frames) {
    if (frame.id == draft.preview.id) {
      return Fail(StatusCode::InvalidArgument, kComponent,
                  "a frame handed in names the preview itself, so it is not one the store held");
    }
  }

  SPH_TRY(PinnedFrame picture, PinnedFrame::Open(frames_, draft.preview));
  if (draft.rowsSettled < height) {
    Settle(views, picture, rows, draft);
  } else if (draft.framesPainted < frames.size()) {
    const size_t index = draft.framesPainted;
    const Status painted = Borrow(frames_, frames[index], [&](const PinnedFrame& pixels) {
      Paint(views[index], frames[index], pixels, index, draft, picture);
    });
    if (!painted.ok()) {
      return Status{painted.code, painted.component,
                    "frame " + std::to_string(index) + " of the solution (id " +
                        std::to_string(frames[index].id.value) + "): " + painted.detail};
    }
    ++draft.framesPainted;
  }
  // One that colours nothing is never read. Before the release, because a caller can go on after a
  // refused one.
  while (draft.rowsSettled == height && draft.framesPainted < frames.size() &&
         draft.coloured[draft.framesPainted].last < 0) {
    ++draft.framesPainted;
  }
  if (Status released = picture.Release(); !released.ok()) return released;
  draft.finished = draft.rowsSettled == height && draft.framesPainted == frames.size();
  return Status::Ok();
}

}  // namespace sphanorama
