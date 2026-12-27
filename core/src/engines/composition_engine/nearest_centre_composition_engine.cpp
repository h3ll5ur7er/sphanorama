#include "engines/composition_engine/nearest_centre_composition_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "engines/composition_engine/exposures.h"
#include "engines/composition_engine/frame_view.h"
#include "engines/composition_engine/shared_places.h"
#include "engines/composition_engine/tone.h"
#include "resource_access/frame_store_access/pinned_frame.h"
#include "utilities/camera_model.h"
#include "utilities/equirect.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "NearestCentreCompositionEngine";
constexpr int32_t kChannels = 4;
// A corner of the mesh names its frame in fifteen bits, counted from one, and the sixteenth is `kSplit`.
constexpr uint16_t kSplit = 0x8000;
constexpr size_t kMostFrames = kSplit - 1;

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

// Squares laid over the picture, for everything about it that changes slower than its pixels do: that
// is worked out at their corners and read in between. The last ones across and down are narrower where
// the picture is no whole number of them.
class Mesh {
 public:
  // Two frames change over within two squares or so. That has to be few pixels, or two views of one
  // thing that do not quite meet are both seen.
  static constexpr int32_t kSide = 4;

  Mesh(int32_t width, int32_t height)
      : width_(width),
        height_(height),
        columns_((width + kSide - 1) / kSide),
        rows_((height + kSide - 1) / kSide) {
    // A column's longitude is read on the horizon, and a row's latitude straight ahead, so the sines
    // are worked out once for each and not once a corner.
    for (int32_t column = 0; column < columns_; ++column) {
      around_.push_back(Towards(Left(column), height / 2.0));
    }
    for (int32_t row = 0; row <= rows_; ++row) up_.push_back(Towards(width / 2.0, Top(row)));
  }

  int32_t columns() const { return columns_; }
  int32_t rows() const { return rows_; }
  int32_t Left(int32_t column) const { return std::min(column * kSide, width_); }
  int32_t Top(int32_t row) const { return std::min(row * kSide, height_); }

  // As many across as the squares, because the picture closes on itself, and one more down.
  size_t Corners() const { return static_cast<size_t>(columns_) * static_cast<size_t>(rows_ + 1); }
  // A column past either side comes in again at the other. A row past a pole is the pole.
  size_t Corner(int32_t column, int32_t row) const {
    return static_cast<size_t>(std::clamp(row, 0, rows_)) * static_cast<size_t>(columns_) +
           static_cast<size_t>((column + 2 * columns_) % columns_);
  }
  Vec3 Way(int32_t column, int32_t row) const {
    const Vec3& around = around_[static_cast<size_t>(column % columns_)];
    const Vec3& up = up_[static_cast<size_t>(row)];
    return Vec3{-up.z * around.x, up.y, -up.z * around.z};
  }

 private:
  Vec3 Towards(double x, double y) const {
    return EquirectDirection(Pixel{x, y}, width_, height_).value_or(Vec3{});
  }
  int32_t width_, height_, columns_, rows_;
  std::vector<Vec3> around_, up_;
};

double RadiansOfAPixel(int32_t width) {
  return 2.0 * std::numbers::pi / width;
}

// Every frame of the solution as the preview asks about it, or why there is none to be made of them.
Result<std::vector<FrameView>> ViewsOf(const GlobalSolution& solution,
                                       std::span<const FrameRef> frames) {
  using Views = std::vector<FrameView>;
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

// What was glanced of each frame, in the solution's order.
Result<std::vector<const FrameGlance*>> GlancesOf(std::span<const FrameRef> frames,
                                                  const PreviewDraft& draft) {
  std::vector<const FrameGlance*> glances;
  glances.reserve(frames.size());
  for (const FrameRef& frame : frames) {
    const auto found = std::ranges::find(draft.glances, frame.id, &FrameGlance::frame);
    if (found == draft.glances.end()) {
      return Err<std::vector<const FrameGlance*>>(StatusCode::InvalidArgument, kComponent,
                                                  "a frame was not glanced at");
    }
    glances.push_back(&*found);
  }
  return Ok(std::move(glances));
}

// The frame that looks this way most squarely of those that see it, counted from one, and zero where none
// does.
size_t Squarest(const std::vector<FrameView>& views, const Vec3& way) {
  size_t chosen = 0;
  double squarest = -std::numeric_limits<double>::infinity();
  for (size_t i = 0; i < views.size(); ++i) {
    const double facing = views[i].Facing(way);
    if (facing <= squarest || !views[i].MightSee(facing) || !views[i].Landing(way)) continue;
    squarest = facing;
    chosen = i + 1;
  }
  return chosen;
}

// Which frame gives the picture its detail where. A question of geometry alone, so no frame is read
// for it.
//
// At a corner it is the squarest of the frames that see well past it, so that a frame which fades into
// another does not end on the way. Where no frame does, along the outline of what was photographed, a
// square is split: each of its pixels is all the squarest frame's.
void Settle(const std::vector<FrameView>& views, const Mesh& mesh, PreviewDraft& draft) {
  const int32_t width = draft.preview.width;
  // From a corner to the furthest pixel that its frame has a share in: two squares across and two down.
  const double reach = 2.0 * std::numbers::sqrt2 * Mesh::kSide * RadiansOfAPixel(width);
  // Outweighs any difference in how squarely two frames look.
  constexpr double kSeeingWell = 10.0;
  std::vector<uint16_t> owners(mesh.Corners(), 0);
  std::vector<bool> well(mesh.Corners(), false);
  for (int32_t row = 0; row <= mesh.rows(); ++row) {
    for (int32_t column = 0; column < mesh.columns(); ++column) {
      const Vec3 way = mesh.Way(column, row);
      const size_t corner = mesh.Corner(column, row);
      double best = -std::numeric_limits<double>::infinity();
      for (size_t i = 0; i < views.size(); ++i) {
        const double facing = views[i].Facing(way);
        if (kSeeingWell + facing <= best || !views[i].MightSee(facing, reach)) continue;
        const std::optional<Pixel> at = views[i].Image(way);
        if (!at) continue;
        const double past = std::min(views[i].Inside(*at) / (views[i].lens().fx * reach), 1.0);
        // One that ends just short of the corner counts too, or a pixel that it sees beside the corner
        // would be nobody's.
        if (past < -1.0) continue;
        const double score = kSeeingWell * past + facing;
        if (score <= best) continue;
        best = score;
        owners[corner] = static_cast<uint16_t>(i + 1);
        well[corner] = past >= 1.0;
      }
    }
  }

  const EquirectGrid grid{width, draft.preview.height};
  draft.owners = owners;
  draft.coloured.assign(views.size(), PreviewDraft::Rows{});
  const auto colours = [&](size_t frame, int32_t row) {
    PreviewDraft::Rows& rows = draft.coloured[frame - 1];
    if (rows.last < 0) rows.first = row;
    rows.last = row;
  };
  for (int32_t row = 0; row < mesh.rows(); ++row) {
    for (int32_t column = 0; column < mesh.columns(); ++column) {
      // The corners whose frames have a share in this square. Well seen by them all, there is no pixel of
      // it that none of them sees.
      bool any = false;
      bool whole = true;
      for (int32_t down = -1; down <= 2; ++down) {
        for (int32_t across = -1; across <= 2; ++across) {
          const size_t corner = mesh.Corner(column + across, row + down);
          any = any || owners[corner] != 0;
          whole = whole && well[corner];
        }
      }
      if (!any) continue;
      if (whole) {
        for (int32_t down = -1; down <= 2; ++down) {
          for (int32_t across = -1; across <= 2; ++across) {
            colours(owners[mesh.Corner(column + across, row + down)], row);
          }
        }
        continue;
      }
      draft.owners[mesh.Corner(column, row)] |= kSplit;
      for (int32_t y = mesh.Top(row); y < mesh.Top(row + 1); ++y) {
        for (int32_t x = mesh.Left(column); x < mesh.Left(column + 1); ++x) {
          if (const size_t frame = Squarest(views, grid.At(x, y)); frame != 0) colours(frame, row);
        }
      }
    }
  }
}

// A stretch of a frame's row or column: the pixels it touches, and how much of the first and the last
// is inside it.
struct Stretch {
  int32_t first, last;
  float ofFirst, ofLast;
  float length;
  Stretch(double middle, double wanted, int32_t size) {
    const double from = std::max(middle - wanted / 2.0, 0.0);
    const double to = std::min(middle + wanted / 2.0, static_cast<double>(size));
    first = std::min(static_cast<int32_t>(from), size - 1);
    last = std::min(static_cast<int32_t>(to), size - 1);
    length = static_cast<float>(to - from);
    ofFirst = first == last ? length : static_cast<float>(first + 1 - from);
    ofLast = first == last ? 0.0F : static_cast<float>(to - last);
  }
  float Of(int32_t pixel) const { return pixel == first ? ofFirst : pixel == last ? ofLast : 1.0F; }
};

// The mean colour of what one pixel of the preview covers of a frame, `across` by `down` of its pixels
// about `at`, each counted for as much of it as is inside. Picking one instead draws patterns the room
// does not have and keeps all of the sensor's noise. Where exactly one is covered this is bilinear
// interpolation, and what falls off the frame's edge is not counted.
std::array<float, 3> MeanOf(const PinnedFrame& pixels, const FrameRef& frame, const Pixel& at,
                            double across, double down) {
  const Stretch columns(at.x, across, frame.width);
  const Stretch rows(at.y, down, frame.height);
  std::array<float, 3> sum{};
  for (int32_t y = rows.first; y <= rows.last; ++y) {
    const uint8_t* const row = pixels.Row(y);
    const uint8_t* const first = row + static_cast<size_t>(columns.first) * kChannels;
    const uint8_t* const last = row + static_cast<size_t>(columns.last) * kChannels;
    // Those wholly inside are most of them, and adding whole numbers is far less work than weighing.
    uint32_t red = 0, green = 0, blue = 0;
    for (const uint8_t* pixel = first + kChannels; pixel < last; pixel += kChannels) {
      red += pixel[0];
      green += pixel[1];
      blue += pixel[2];
    }
    const float inside = rows.Of(y);
    const auto add = [&](size_t c, uint32_t between) {
      sum[c] +=
          inside * (columns.ofFirst * static_cast<float>(first[c]) + static_cast<float>(between) +
                    columns.ofLast * static_cast<float>(last[c]));
    };
    add(0, red);
    add(1, green);
    add(2, blue);
  }
  const float area = columns.length * rows.length;
  for (float& c : sum) c /= area;
  return sum;
}

// What a frame being painted has at a corner of the mesh.
struct AtCorner {
  float share = 0;     // of the detail there, one where it is all this frame's
  bool known = false;  // whether the rest is worked out, which it is where a square is painted
  SharedLight::Gain gain{};
  // How much of the frame a pixel of the picture covers, in the frame's pixels.
  float across = 1, down = 1;
  Vec3 shift{0, 0, 0};  // see `SharedPlaces`
};

class Painter {
 public:
  Painter(const std::vector<FrameView>& views, std::span<const FrameGlance* const> glances,
          const SharedPlaces& places, const ToneTable& tones, const PreviewDraft& draft,
          const PinnedFrame& picture)
      : views_(views),
        places_(places),
        light_(views, glances, draft.exposures),
        tones_(tones),
        draft_(draft),
        picture_(picture),
        mesh_(draft.preview.width, draft.preview.height),
        grid_(draft.preview.width, draft.preview.height) {}

  // Everything that frame `index` gives to the picture.
  void Paint(size_t index, const FrameRef& frame, const PinnedFrame& pixels) const {
    std::vector<AtCorner> upper(static_cast<size_t>(mesh_.columns()));
    std::vector<AtCorner> lower = upper;
    const PreviewDraft::Rows rows = draft_.coloured[index];
    Share(index, rows.first, upper);
    for (int32_t row = rows.first; row <= rows.last; ++row, upper.swap(lower)) {
      Share(index, row + 1, lower);
      for (int32_t column = 0; column < mesh_.columns(); ++column) {
        const auto here = static_cast<size_t>(column);
        const size_t next = here + 1 < upper.size() ? here + 1 : 0;
        const bool split = (draft_.owners[mesh_.Corner(column, row)] & kSplit) != 0;
        std::array<AtCorner*, 4> corners = {&upper[here], &upper[next], &lower[here], &lower[next]};
        if (!split &&
            std::ranges::all_of(corners, [](const AtCorner* c) { return c->share == 0; })) {
          continue;
        }
        for (size_t c = 0; c < corners.size(); ++c) {
          const auto side = static_cast<int32_t>(c);
          if (!corners[c]->known) WorkOut(index, column + side % 2, row + side / 2, *corners[c]);
        }
        PaintSquare(index, frame, pixels, column, row, split, corners);
      }
    }
  }

 private:
  // How much of the detail is the frame's at each corner of a row. The mean over the corners about it of
  // whose they are, so that two frames fade into each other and all shares add up to one.
  void Share(size_t index, int32_t row, std::vector<AtCorner>& corners) const {
    const auto owned = [&](int32_t column, int32_t line) {
      return static_cast<size_t>(draft_.owners[mesh_.Corner(column, line)] & ~kSplit) == index + 1
                 ? 1.0F
                 : 0.0F;
    };
    for (int32_t column = 0; column < mesh_.columns(); ++column) {
      float share = 0;
      for (int32_t line = row - 1; line <= row + 1; ++line) {
        const float three =
            owned(column - 1, line) + 2 * owned(column, line) + owned(column + 1, line);
        share += (line == row ? 2.0F : 1.0F) * three / 16.0F;
      }
      corners[static_cast<size_t>(column)] = AtCorner{.share = share};
    }
  }

  void WorkOut(size_t index, int32_t column, int32_t row, AtCorner& corner) const {
    corner.known = true;
    const FrameView& view = views_[index];
    const Vec3 way = mesh_.Way(column, row);
    const std::optional<Pixel> at = view.Image(way);
    // Outside what the lens sees at all. The square has pixels that it does see, or it would not be
    // asked about, and those take the colour under their middle.
    if (!at) return;
    corner.shift = places_.ShiftOf(index, way);
    corner.gain = light_.GainOf(index, way, *at);

    // Half a pixel along the row, and half a pixel down.
    const double half = RadiansOfAPixel(draft_.preview.width) / 2.0;
    const double level = std::hypot(way.x, way.z);
    const Vec3 along{-way.z, 0.0, way.x};
    const Vec3 down{way.x * way.y / level, -level, way.z * way.y / level};
    const auto beside = [&](const Vec3& step) {
      return view.Image(Vec3{way.x + half * step.x, way.y + half * step.y, way.z + half * step.z});
    };
    const std::optional<Pixel> right = beside(along);
    const std::optional<Pixel> below = beside(down);
    if (!right || !below) return;
    // A pixel lying aslant in the frame counts as one of its size lying square. No more than the frame,
    // which a focal length that nothing bounds would otherwise pass.
    const double most = std::max(view.lens().width, view.lens().height);
    const auto whole = [most](double a, double b) {
      return static_cast<float>(std::clamp(2.0 * std::hypot(a, b), 1.0, 2.0 * most));
    };
    corner.across = whole(right->x - at->x, below->x - at->x);
    corner.down = whole(right->y - at->y, below->y - at->y);
  }

  void PaintSquare(size_t index, const FrameRef& frame, const PinnedFrame& pixels, int32_t column,
                   int32_t row, bool split, const std::array<AtCorner*, 4>& corners) const {
    const FrameView& view = views_[index];
    const int32_t left = mesh_.Left(column), right = mesh_.Left(column + 1);
    const int32_t top = mesh_.Top(row), bottom = mesh_.Top(row + 1);
    // Where nothing is to be evened out a frame is painted as it is, to the bit.
    const bool plain =
        draft_.exposures.brightest <= 0.0 && std::ranges::all_of(corners, [](const AtCorner* c) {
          return std::ranges::all_of(c->gain.light, [](float g) { return std::abs(g) < 1e-6F; });
        });
    for (int32_t y = top; y < bottom; ++y) {
      const float down = (static_cast<float>(y - top) + 0.5F) / static_cast<float>(bottom - top);
      uint8_t* pixel = picture_.Row(y) + static_cast<size_t>(left) * kChannels;
      for (int32_t x = left; x < right; ++x, pixel += kChannels) {
        const Vec3 way = grid_.At(x, y);
        const float along =
            (static_cast<float>(x - left) + 0.5F) / static_cast<float>(right - left);
        const auto between = [&](auto value) {
          const float upper =
              value(*corners[0]) + (value(*corners[1]) - value(*corners[0])) * along;
          const float lower =
              value(*corners[2]) + (value(*corners[3]) - value(*corners[2])) * along;
          return upper + (lower - upper) * down;
        };
        const Vec3 shift{between([](const AtCorner& c) { return static_cast<float>(c.shift.x); }),
                         between([](const AtCorner& c) { return static_cast<float>(c.shift.y); }),
                         between([](const AtCorner& c) { return static_cast<float>(c.shift.z); })};
        const std::optional<Pixel> at = SharedPlaces::Landing(view, way, shift);
        if (!at) continue;
        float share = 1.0F;
        if (split) {
          if (Squarest(views_, way) != index + 1) continue;
        } else {
          share = between([](const AtCorner& c) { return c.share; });
        }
        std::array<float, 3> colour =
            MeanOf(pixels, frame, *at, between([](const AtCorner& c) { return c.across; }),
                   between([](const AtCorner& c) { return c.down; }));
        if (!plain) {
          std::array<float, 3> gain;
          for (size_t c = 0; c < 3; ++c) {
            gain[c] = between([c](const AtCorner& corner) { return corner.gain.light[c]; });
          }
          colour = tones_.Lit(colour, gain,
                              between([](const AtCorner& corner) { return corner.gain.white; }));
        }
        Lay(colour, share, pixel);
      }
    }
  }

  // Lays a frame's share of a pixel over those that are there. Until the picture is finished alpha
  // says how much of it that is.
  static void Lay(const std::array<float, 3>& colour, float share, uint8_t* pixel) {
    const float there = static_cast<float>(pixel[3]) / 255.0F;
    const float part = share / (there + share);
    for (size_t c = 0; c < 3; ++c) {
      const float before = pixel[c];
      pixel[c] = static_cast<uint8_t>(before + (colour[c] - before) * part + 0.5F);
    }
    pixel[3] = static_cast<uint8_t>(std::clamp((there + share) * 255.0F + 0.5F, 1.0F, 255.0F));
  }

  const std::vector<FrameView>& views_;
  const SharedPlaces& places_;
  const SharedLight light_;
  const ToneTable& tones_;
  const PreviewDraft& draft_;
  const PinnedFrame& picture_;
  const Mesh mesh_;
  const EquirectGrid grid_;
};

}  // namespace

Status NearestCentreCompositionEngine::Glance(const FrameRef& frame, PreviewDraft& draft) {
  if (frame.format != PixelFormat::RGBA8) {
    return Fail(StatusCode::Unsupported, kComponent, "a frame is not RGBA8");
  }
  return Borrow(frames_, frame, [&](const PinnedFrame& pixels) {
    draft.glances.push_back(GlanceAt(pixels, frame));
  });
}

Status NearestCentreCompositionEngine::PaintPreview(const GlobalSolution& solution,
                                                    std::span<const FrameRef> frames,
                                                    int32_t maxWidth, PreviewDraft& draft) {
  if (draft.finished) return Status::Ok();
  if (maxWidth < 2) {
    return Fail(StatusCode::InvalidArgument, kComponent,
                "a panorama narrower than two pixels has no half to be high");
  }
  SPH_TRY(const std::vector<FrameView> views, ViewsOf(solution, frames));
  SPH_TRY(const std::vector<const FrameGlance*> glances, GlancesOf(frames, draft));

  const int32_t width = maxWidth & ~1;
  const int32_t height = width / 2;
  if (!draft.preview.id.valid()) {
    SPH_TRY(draft.preview, frames_.Allocate(width, height, PixelFormat::RGBA8));
  }
  const bool begun = !draft.owners.empty();
  if (draft.preview.format != PixelFormat::RGBA8 || draft.preview.width != width ||
      draft.preview.height != height || (begun && draft.coloured.size() != frames.size())) {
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
  const Mesh mesh{width, height};
  if (!begun) {
    for (int32_t y = 0; y < height; ++y) {
      std::fill_n(picture.Row(y), static_cast<size_t>(width) * kChannels, uint8_t{0});
    }
    draft.exposures = EvenedOut(views, glances);
    Settle(views, mesh, draft);
  } else if (draft.framesPainted < frames.size()) {
    const ToneTable tones{draft.exposures.brightest};
    const SharedPlaces places{solution, views};
    const size_t index = draft.framesPainted;
    const Status painted = Borrow(frames_, frames[index], [&](const PinnedFrame& pixels) {
      Painter{views, glances, places, tones, draft, picture}.Paint(index, frames[index], pixels);
      ++draft.framesPainted;
    });
    if (!painted.ok()) {
      return Status{painted.code, painted.component,
                    "frame " + std::to_string(index) + " of the solution (id " +
                        std::to_string(frames[index].id.value) + "): " + painted.detail};
    }
  }
  // One that colours nothing is not read again. Before the release, because a caller can go on after a
  // refused one.
  while (draft.framesPainted < frames.size() && draft.coloured[draft.framesPainted].last < 0) {
    ++draft.framesPainted;
  }
  const bool done = draft.framesPainted == frames.size();
  if (done) {
    for (int32_t y = 0; y < height; ++y) {
      uint8_t* pixel = picture.Row(y);
      for (int32_t x = 0; x < width; ++x, pixel += kChannels) {
        if (pixel[3] != 0) pixel[3] = 255;
      }
    }
  }
  if (Status released = picture.Release(); !released.ok()) return released;
  draft.finished = done;
  return Status::Ok();
}

}  // namespace sphanorama
