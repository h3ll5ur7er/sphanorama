// The preview: where a direction lands, which frame its detail comes from, and what is left of the
// store on every way out. How close the picture is to the photograph is `composition_accuracy_test.cpp`'s,
// and what a person sees of the borders between photos is `whole_capture_preview_test.cpp`'s.
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "engines/composition_engine/nearest_centre_composition_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/fake_spill_sink.h"
#include "support/whole_preview.h"
#include "utilities/camera_model.h"
#include "utilities/equirect.h"
#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;
using Rgb = std::array<uint8_t, 3>;

// Counts pins for each frame, fills what it allocates with garbage, and gives the refusals and the
// handles the memory store never does.
class PinCountingStore final : public IFrameStoreAccess {
 public:
  enum class Whose { Nobody, Allocated, HandedIn };
  // A code of its own for each refusal, none of them one the engine writes, so the store's code
  // passed through is told from the engine's.
  static constexpr StatusCode kPinRefused = StatusCode::CodecFailure;
  static constexpr StatusCode kReleaseDeclined = StatusCode::FailedPrecondition;
  static constexpr StatusCode kTierUnknown = StatusCode::Cancelled;
  static constexpr StatusCode kDemoteRefused = StatusCode::SensorUnavailable;
  bool refusePinOfAllocated = false;
  bool refusePinOfHandedIn = false;
  // Allocates this many pixels more a row and says so only through the stride.
  int32_t padAllocatedPixels = 0;
  // Pins a span this many bytes short, as a padded layout whose span ends before the last row's
  // padding.
  int64_t trimTailOfAllocated = 0;
  int64_t trimTailOfHandedIn = 0;
  bool refuseResidency = false;
  // The memory store writes nothing to put back a frame it only lent, so a failing sink cannot
  // stand in for this.
  bool refuseDemote = false;
  // Declined `releaseRefusals` times and then allowed.
  Whose refuseRelease = Whose::Nobody;
  int releaseRefusals = 1;
  // When valid, only this frame's release is declined, so a refusal can be told which one it was.
  FrameId refuseReleaseOnlyOf;
  // Applied to the handle `Allocate` answers with; the allocation itself is the real store's.
  std::function<void(FrameRef&)> describeAllocated;
  explicit PinCountingStore(IFrameStoreAccess& real) : real_(real) {}
  int32_t outstanding() const {
    int32_t total = 0;
    for (const auto& [id, count] : pins_) total += count;
    return total;
  }
  Result<FrameRef> Allocate(int32_t w, int32_t h, PixelFormat f) override {
    Result<FrameRef> allocated = real_.Allocate(w + padAllocatedPixels, h, f);
    if (!allocated.ok()) return allocated;
    allocated.value.width = w;
    allocated_.push_back(allocated.value.buffer.value);
    // The contract does not promise zeroed bytes, and the memory store happens to give them.
    Result<std::span<uint8_t>> bytes = real_.Pin(allocated.value);
    if (bytes.ok()) {
      std::fill(bytes.value.begin(), bytes.value.end(), uint8_t{0xA5});
      (void)real_.Release(allocated.value);
    }
    if (describeAllocated) describeAllocated(allocated.value);
    return allocated;
  }
  bool Allocated(const FrameRef& frame) const {
    return std::find(allocated_.begin(), allocated_.end(), frame.buffer.value) != allocated_.end();
  }
  Result<std::span<uint8_t>> Pin(const FrameRef& frame) override {
    if ((refusePinOfAllocated && Allocated(frame)) || (refusePinOfHandedIn && !Allocated(frame))) {
      return Err<std::span<uint8_t>>(kPinRefused, "PinCountingStore", "refused");
    }
    Result<std::span<uint8_t>> pinned = real_.Pin(frame);
    if (pinned.ok()) {
      ++pins_[frame.buffer.value];
      ++pinnedEver_[frame.buffer.value];
      const int64_t trim = Allocated(frame) ? trimTailOfAllocated : trimTailOfHandedIn;
      pinned.value = pinned.value.first(pinned.value.size() - static_cast<size_t>(trim));
    }
    return pinned;
  }
  int32_t PinnedEver(const FrameRef& frame) const {
    const auto found = pinnedEver_.find(frame.buffer.value);
    return found == pinnedEver_.end() ? 0 : found->second;
  }
  Status Release(const FrameRef& frame) override {
    const Whose whose = Allocated(frame) ? Whose::Allocated : Whose::HandedIn;
    const bool named = !refuseReleaseOnlyOf.valid() || frame.id == refuseReleaseOnlyOf;
    if (refuseRelease == whose && named && releaseRefusals > 0) {
      --releaseRefusals;
      return Fail(kReleaseDeclined, "PinCountingStore", "declined to release");
    }
    Status released = real_.Release(frame);
    if (released.ok()) --pins_[frame.buffer.value];
    return released;
  }
  Result<Residency> ResidencyOf(const FrameRef& f) override {
    if (refuseResidency) return Err<Residency>(kTierUnknown, "PinCountingStore", "unsure");
    return real_.ResidencyOf(f);
  }
  Result<bool> Has(const FrameRef& f) override { return real_.Has(f); }
  Status Demote(const FrameRef& f, Residency t) override {
    if (refuseDemote) return Fail(kDemoteRefused, "PinCountingStore", "would not put it back");
    return real_.Demote(f, t);
  }
  Status Adopt(const FrameRef& f) override { return real_.Adopt(f); }
  Status Forget(const FrameRef& f) override { return real_.Forget(f); }
  Status Open(ProjectId project) override { return real_.Open(project); }
  Status Remove(ProjectId project) override { return real_.Remove(project); }
  Result<bool> HasPhotosOf(ProjectId project) override { return real_.HasPhotosOf(project); }

 private:
  IFrameStoreAccess& real_;
  std::map<uint64_t, int32_t> pins_;
  std::map<uint64_t, int32_t> pinnedEver_;
  std::vector<uint64_t> allocated_;
};

constexpr int32_t kWidth = 64;
constexpr int32_t kHeight = 48;

class NearestCentreComposition : public ::testing::Test {
 protected:
  MemoryFrameStoreAccess real{1 << 26};
  PinCountingStore store{real};
  NearestCentreCompositionEngine engine{store};
  const Intrinsics lens = LensFromFieldOfView(60.0, 46.8, kWidth, kHeight);
  GlobalSolution solution;
  std::vector<FrameRef> frames;

  void SetUp() override { solution.intrinsics = lens; }

  template <typename Painter>
  FrameRef Paint(PixelFormat format, Painter paint, int32_t width = kWidth,
                 int32_t height = kHeight) {
    Result<FrameRef> allocated = real.Allocate(width, height, format);
    EXPECT_TRUE(allocated.ok()) << allocated.status.detail;
    Result<std::span<uint8_t>> pinned = real.Pin(allocated.value);
    EXPECT_TRUE(pinned.ok()) << pinned.status.detail;
    for (int32_t y = 0; y < height; ++y) {
      for (int32_t x = 0; x < width; ++x) {
        const Rgb rgb = paint(x, y);
        const size_t channels = format == PixelFormat::Gray8 ? 1 : 4;
        const size_t at = (static_cast<size_t>(y) * static_cast<size_t>(allocated.value.stride)) +
                          static_cast<size_t>(x) * channels;
        pinned.value[at] = rgb[0];
        if (channels == 1) continue;
        pinned.value[at + 1] = rgb[1];
        pinned.value[at + 2] = rgb[2];
        pinned.value[at + 3] = 255;
      }
    }
    EXPECT_TRUE(real.Release(allocated.value).ok());
    return allocated.value;
  }

  // A frame looking along `rotation`, of one colour or painted by `paint`.
  template <typename P>
  void Look(const Quat& rotation, P paint) {
    const FrameRef frame = Paint(PixelFormat::RGBA8, paint);
    frames.push_back(frame);
    solution.frames.push_back(frame.id);
    solution.rotations.push_back(rotation);
  }
  void Look(const Quat& rotation, Rgb colour) {
    Look(rotation, [colour](int32_t, int32_t) { return colour; });
  }

  struct Preview {
    int32_t width = 0, height = 0;
    std::vector<uint8_t> bytes;
    std::array<uint8_t, 4> At(int32_t x, int32_t y) const {
      if (x < 0 || y < 0 || x >= width || y >= height) {
        ADD_FAILURE() << "(" << x << ", " << y << ") is outside a " << width << "x" << height
                      << " preview";
        return {};
      }
      const size_t at =
          (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4;
      return {bytes[at], bytes[at + 1], bytes[at + 2], bytes[at + 3]};
    }
  };

  // Renders, copies the answer out and forgets it, which is the caller's to do.
  Preview Render(int32_t maxWidth) {
    Result<FrameRef> answer = WholePreview(engine, store, solution, frames, maxWidth);
    EXPECT_TRUE(answer.ok()) << answer.status.detail;
    if (!answer.ok()) return {};
    EXPECT_EQ(answer.value.format, PixelFormat::RGBA8);
    EXPECT_EQ(store.outstanding(), 0) << "every pin is released";
    Result<std::span<uint8_t>> pinned = real.Pin(answer.value);
    EXPECT_TRUE(pinned.ok());
    Preview preview{answer.value.width, answer.value.height, {}};
    for (int32_t y = 0; y < preview.height; ++y) {
      const uint8_t* row =
          pinned.value.data() + static_cast<size_t>(y) * static_cast<size_t>(answer.value.stride);
      preview.bytes.insert(preview.bytes.end(), row, row + static_cast<size_t>(preview.width) * 4);
    }
    EXPECT_TRUE(real.Release(answer.value).ok());
    EXPECT_TRUE(real.Forget(answer.value).ok()) << "the answer is the caller's to forget";
    return preview;
  }

  // A draft of every frame glanced at.
  PreviewDraft Glanced() {
    PreviewDraft draft;
    for (const FrameRef& frame : frames) EXPECT_TRUE(engine.Glance(frame, draft).ok());
    return draft;
  }

  Status Refusal(int32_t maxWidth = 64) {
    Result<FrameRef> answer = WholePreview(engine, store, solution, frames, maxWidth);
    EXPECT_EQ(store.outstanding(), 0) << "every pin is released on a refusal too";
    if (answer.ok()) (void)real.Forget(answer.value);
    return answer.status;
  }
  StatusCode Refused(int32_t maxWidth = 64) { return Refusal(maxWidth).code; }
  // By a phrase only the engine's guard writes, since the store may refuse the same input later
  // with the same code.
  ::testing::AssertionResult RefusedSaying(const std::string& phrase, int32_t maxWidth = 64) {
    const Status status = Refusal(maxWidth);
    if (status.code == StatusCode::InvalidArgument &&
        status.detail.find(phrase) != std::string::npos) {
      return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure()
           << "refused with " << static_cast<int>(status.code) << ": " << status.detail;
  }
};

TEST_F(NearestCentreComposition, IsTwiceAsWideAsHighAndNoWiderThanAsked) {
  Look(Quat{}, Rgb{10, 20, 30});
  const Preview even = Render(256);
  EXPECT_EQ(even.width, 256);
  EXPECT_EQ(even.height, 128);
  const Preview odd = Render(257);
  EXPECT_EQ(odd.width, 256);
  EXPECT_EQ(odd.height, 128);
  const Preview smallest = Render(2);
  EXPECT_EQ(smallest.width, 2);
  EXPECT_EQ(smallest.height, 1);
}

// Forward is the centre of the panorama, and a direction no frame sees is transparent black.
TEST_F(NearestCentreComposition, AFrameLookingForwardCoversTheCentreAndNothingBehind) {
  Look(Quat{}, Rgb{10, 20, 30});
  const Preview preview = Render(256);
  EXPECT_EQ(preview.At(128, 64), (std::array<uint8_t, 4>{10, 20, 30, 255}));
  EXPECT_EQ(preview.At(127, 63), (std::array<uint8_t, 4>{10, 20, 30, 255}));
  EXPECT_EQ(preview.At(0, 64), (std::array<uint8_t, 4>{0, 0, 0, 0}));
  EXPECT_EQ(preview.At(128, 0), (std::array<uint8_t, 4>{0, 0, 0, 0}));

  // Of a 256-wide panorama, 60 degrees is 42.7 columns along the equator and 46.8 degrees is 33.3
  // rows down the middle. The slack is for both edges.
  int32_t covered = 0;
  for (int32_t x = 0; x < preview.width; ++x) covered += preview.At(x, 64)[3] == 255 ? 1 : 0;
  EXPECT_NEAR(covered, 256.0 * 60.0 / 360.0, 1.5);
  int32_t tall = 0;
  for (int32_t y = 0; y < preview.height; ++y) tall += preview.At(128, y)[3] == 255 ? 1 : 0;
  EXPECT_NEAR(tall, 128.0 * 46.8 / 180.0, 1.5);
}

// A direction half a source pixel past any edge is not covered, and one half a pixel inside it is.
TEST_F(NearestCentreComposition, AFrameCoversUpToItsEdgeAndNoFurther) {
  constexpr int32_t kPreview = 256;
  const Vec3 centre = *EquirectDirection(Pixel{128.5, 64.5}, kPreview, kPreview / 2);
  // The turn that lands the preview's centre pixel at `target` of the frame, found by bisection on
  // the projection, so it holds for any lens.
  const auto turnLanding = [&](double target, bool row) {
    const auto turn = [&](double degrees) {
      return row ? FromAzimuthElevation(0.0, degrees) : FromAzimuthElevation(degrees, 0.0);
    };
    const auto landed = [&](double degrees) {
      const Pixel at = Project(lens, Rotate(Conjugate(turn(degrees)), centre)).pixel;
      return row ? at.y : at.x;
    };
    double lo = -45.0, hi = 45.0;
    const bool rising = landed(hi) > landed(lo);
    for (int k = 0; k < 100; ++k) {
      const double mid = 0.5 * (lo + hi);
      ((landed(mid) < target) == rising ? lo : hi) = mid;
    }
    return turn(0.5 * (lo + hi));
  };
  struct Case {
    double target;
    bool row;
    uint8_t alpha;
  };
  const std::vector<Case> cases = {
      {-0.5, false, 0}, {0.5, false, 255}, {kWidth - 0.5, false, 255}, {kWidth + 0.5, false, 0},
      {-0.5, true, 0},  {0.5, true, 255},  {kHeight - 0.5, true, 255}, {kHeight + 0.5, true, 0}};
  for (const Case& c : cases) {
    frames.clear();
    solution.frames.clear();
    solution.rotations.clear();
    Look(turnLanding(c.target, c.row), Rgb{10, 20, 30});
    EXPECT_EQ(Render(kPreview).At(128, 64)[3], c.alpha)
        << "landing at " << (c.row ? "row " : "column ") << c.target;
  }
}

// Skipping frames that face away from a pixel must not skip one that sees it. A careless bound
// loses the corner of the frame first, and a barrel lens sees farther than its focal length says.
TEST_F(NearestCentreComposition, AFrameCoversEverythingItsLensSeesAndNothingElse) {
  Intrinsics barrel = lens;
  barrel.k1 = -0.2;
  Intrinsics pincushion = lens;
  pincushion.k1 = 0.2;
  Intrinsics tangential = lens;
  tangential.p1 = 0.05;
  tangential.p2 = -0.05;
  const Quat turned =
      Multiply(FromAzimuthElevation(-30.0, 35.0), FromAxisAngle(Vec3{0.0, 0.0, 1.0}, 0.4));
  Look(turned, Rgb{10, 20, 30});
  for (const Intrinsics& through : {lens, barrel, pincushion, tangential}) {
    solution.intrinsics = through;
    const Preview preview = Render(512);
    int32_t covered = 0;
    for (int32_t y = 0; y < preview.height; ++y) {
      for (int32_t x = 0; x < preview.width; ++x) {
        const Vec3 world = *EquirectDirection(Pixel{x + 0.5, y + 0.5}, 512, 256);
        const ProjectedPixel at = Project(through, Rotate(Conjugate(turned), world));
        const bool seen = at.valid && at.pixel.x >= 0.0 && at.pixel.x <= kWidth &&
                          at.pixel.y >= 0.0 && at.pixel.y <= kHeight;
        ASSERT_EQ(preview.At(x, y)[3], seen ? 255 : 0)
            << x << " " << y << " k1=" << through.k1 << " p1=" << through.p1;
        covered += seen ? 1 : 0;
      }
    }
    EXPECT_GT(covered, 1000) << "the premise: the frame covers something";
  }
}

// `FromAzimuthElevation` turns toward -X, and longitude increases toward +X.
TEST_F(NearestCentreComposition, ARotationMovesWhereTheFrameLands) {
  Look(FromAzimuthElevation(90.0, 0.0), Rgb{10, 20, 30});
  const Preview preview = Render(256);
  EXPECT_EQ(preview.At(64, 64)[3], 255);
  EXPECT_EQ(preview.At(128, 64)[3], 0);
  EXPECT_EQ(preview.At(192, 64)[3], 0);
}

// Interpolated between pixel centres. In the half pixel between the outermost centres and the
// frame's edge it is the outermost pixel's colour.
TEST_F(NearestCentreComposition, TheColourIsTheFramesWhereTheDirectionLands) {
  const Quat turned = FromAzimuthElevation(10.0, 5.0);
  Look(turned, [](int32_t x, int32_t y) {
    return Rgb{static_cast<uint8_t>(x * 3), static_cast<uint8_t>(y * 4), 7};
  });
  const Preview preview = Render(512);
  int32_t checked = 0;
  int32_t atTheEdge = 0;
  for (int32_t y = 0; y < preview.height; ++y) {
    for (int32_t x = 0; x < preview.width; ++x) {
      const std::optional<Vec3> world = EquirectDirection(Pixel{x + 0.5, y + 0.5}, 512, 256);
      ASSERT_TRUE(world.has_value());
      const ProjectedPixel at = Project(lens, Rotate(Conjugate(turned), *world));
      const bool inside = at.valid && at.pixel.x >= 0.0 && at.pixel.x <= kWidth &&
                          at.pixel.y >= 0.0 && at.pixel.y <= kHeight;
      if (!inside) continue;
      const double column = std::clamp(at.pixel.x - 0.5, 0.0, kWidth - 1.0);
      const double row = std::clamp(at.pixel.y - 0.5, 0.0, kHeight - 1.0);
      if (column != at.pixel.x - 0.5 || row != at.pixel.y - 0.5) ++atTheEdge;
      const std::array<uint8_t, 4> got = preview.At(x, y);
      ASSERT_EQ(got[3], 255) << x << " " << y;
      EXPECT_NEAR(got[0], column * 3.0, 0.51) << x << " " << y;
      EXPECT_NEAR(got[1], row * 4.0, 0.51) << x << " " << y;
      EXPECT_EQ(got[2], 7);
      ++checked;
    }
  }
  EXPECT_GT(checked, 100) << "the premise: the frame covers some of the sampled directions";
  EXPECT_GT(atTheEdge, 10) << "the premise: some of them land in the half pixel at the edge";
}

// Columns of 0 and 200 by turns, about five to a pixel, come out grey.
TEST_F(NearestCentreComposition, DetailFinerThanAPixelIsAveragedAway) {
  Look(FromAzimuthElevation(13.0, 7.0), [](int32_t x, int32_t) {
    const uint8_t stripe = x % 2 == 0 ? 0 : 200;
    return Rgb{stripe, stripe, stripe};
  });
  const Preview preview = Render(64);
  int32_t inside = 0;
  for (int32_t y = 0; y < preview.height; ++y) {
    for (int32_t x = 0; x < preview.width; ++x) {
      if (preview.At(x, y)[3] == 0) continue;
      // Not at the border, where a pixel is cut short and may hold one stripe more of one colour.
      const bool border = x == 0 || preview.At(x - 1, y)[3] == 0 || preview.At(x + 1, y)[3] == 0 ||
                          preview.At(x, y - 1)[3] == 0 || preview.At(x, y + 1)[3] == 0;
      if (border) continue;
      EXPECT_NEAR(preview.At(x, y)[0], 100, 20) << x << " " << y;
      ++inside;
    }
  }
  EXPECT_GT(inside, 20) << "the premise: some pixels are whole";
}

// Over a ramp, the mean about a pixel's middle is the ramp there. A mean about anything else would
// be half a source pixel off (ADR 0068).
TEST_F(NearestCentreComposition, AveragingMovesNothing) {
  const Quat turned = FromAzimuthElevation(13.0, 7.0);
  Look(turned, [](int32_t x, int32_t y) {
    return Rgb{static_cast<uint8_t>(x * 3), static_cast<uint8_t>(y * 4), 7};
  });
  constexpr int32_t kPreview = 128;
  const Preview preview = Render(kPreview);
  double along = 0.0;
  double down = 0.0;
  int32_t whole = 0;
  for (int32_t y = 0; y < preview.height; ++y) {
    for (int32_t x = 0; x < preview.width; ++x) {
      const Vec3 world = *EquirectDirection(Pixel{x + 0.5, y + 0.5}, kPreview, kPreview / 2);
      const ProjectedPixel at = Project(lens, Rotate(Conjugate(turned), world));
      // Far enough in that all of the preview's pixel is inside the frame.
      if (!at.valid || at.pixel.x < 3.0 || at.pixel.x > kWidth - 3.0 || at.pixel.y < 3.0 ||
          at.pixel.y > kHeight - 3.0) {
        continue;
      }
      along += preview.At(x, y)[0] / 3.0 - (at.pixel.x - 0.5);
      down += preview.At(x, y)[1] / 4.0 - (at.pixel.y - 0.5);
      ++whole;
    }
  }
  ASSERT_GT(whole, 100);
  EXPECT_NEAR(along / whole, 0.0, 0.05) << "columns of the frame";
  EXPECT_NEAR(down / whole, 0.0, 0.05) << "rows of the frame";
}

// What a pixel covers beyond the frame's edge must not darken it, whatever the preview's size.
TEST_F(NearestCentreComposition, AFrameOfOneColourIsThatColourToItsEdge) {
  for (const double roll : {0.0, 0.3, 0.8}) {
    for (const double elevation : {0.0, 50.0, 80.0}) {
      frames.clear();
      solution.frames.clear();
      solution.rotations.clear();
      Look(
          Multiply(FromAzimuthElevation(13.0, elevation), FromAxisAngle(Vec3{0.0, 0.0, 1.0}, roll)),
          Rgb{210, 120, 30});
      for (const int32_t width : {24, 64, 100, 128, 200, 256}) {
        const Preview preview = Render(width);
        for (int32_t y = 0; y < preview.height; ++y) {
          for (int32_t x = 0; x < preview.width; ++x) {
            if (preview.At(x, y)[3] == 0) continue;
            ASSERT_EQ(preview.At(x, y), (std::array<uint8_t, 4>{210, 120, 30, 255}))
                << x << " " << y << " of " << width << ", up " << elevation << ", rolled " << roll;
          }
        }
      }
    }
  }
}

// A lens whose distortion folds inside its frame has no image past the fold, and a pixel across it
// has no size to read off its far side. It takes the colour about its middle.
TEST_F(NearestCentreComposition, APixelAcrossTheFoldTakesWhatIsAboutItsMiddle) {
  Look(Quat{}, [](int32_t x, int32_t y) {
    return Rgb{static_cast<uint8_t>(x * 3), static_cast<uint8_t>(y * 4), 7};
  });
  solution.intrinsics.k1 = -1.2;
  constexpr int32_t kPreview = 128;
  const EquirectGrid finer{kPreview * 2, kPreview};
  const Preview preview = Render(kPreview);
  int32_t across = 0;
  for (int32_t y = 0; y < preview.height; ++y) {
    for (int32_t x = 0; x < preview.width; ++x) {
      if (preview.At(x, y)[3] == 0) continue;
      const bool whole = Project(solution.intrinsics, finer.At(2 * x, 2 * y)).valid &&
                         Project(solution.intrinsics, finer.At(2 * x + 1, 2 * y)).valid &&
                         Project(solution.intrinsics, finer.At(2 * x, 2 * y + 1)).valid;
      if (whole) continue;
      const Vec3 world = *EquirectDirection(Pixel{x + 0.5, y + 0.5}, kPreview, kPreview / 2);
      const Pixel middle = Project(solution.intrinsics, world).pixel;
      EXPECT_NEAR(preview.At(x, y)[0], (middle.x - 0.5) * 3.0, 1.0) << x << " " << y;
      EXPECT_NEAR(preview.At(x, y)[1], (middle.y - 0.5) * 4.0, 1.0) << x << " " << y;
      ++across;
    }
  }
  EXPECT_GT(across, 5) << "the premise: the covered part ends at a fold";
}

// How much a pixel covers of a frame grows with the focal length, which nothing bounds.
TEST_F(NearestCentreComposition, AFocalLengthPastAnyLensStillDraws) {
  Look(Quat{}, Rgb{10, 20, 30});
  solution.intrinsics.fx = solution.intrinsics.fy = 1e300;
  ASSERT_TRUE(IsUsableLens(solution.intrinsics)) << "the premise";
  const Preview preview = Render(64);
  EXPECT_EQ(preview.width, 64);
}

// Two frames twenty degrees either side of forward overlap across the middle twenty, and meet at
// forward. One is striped and the other plain, as bright as each other from afar. So the stripes say
// whose the detail is, and they fade within a few pixels of where the plain one looks more squarely.
TEST_F(NearestCentreComposition, WhereFramesOverlapTheDetailIsOfTheOneLookingMostSquarely) {
  Look(FromAzimuthElevation(20.0, 0.0), [](int32_t, int32_t y) {  // the left of the panorama
    const uint8_t stripe = y % 4 < 2 ? 150 : 90;
    return Rgb{stripe, stripe, stripe};
  });
  Look(FromAzimuthElevation(-20.0, 0.0), Rgb{121, 121, 121});
  const Preview preview = Render(720);
  // Half a degree a column: forward sits between columns 359 and 360.
  const auto striped = [&](int32_t x) {
    int32_t least = 255, most = 0;
    for (int32_t y = 170; y < 190; ++y) {
      least = std::min<int32_t>(least, preview.At(x, y)[0]);
      most = std::max<int32_t>(most, preview.At(x, y)[0]);
    }
    return most - least;
  };
  const int32_t whole = striped(330);
  EXPECT_GT(whole, 40);
  EXPECT_NEAR(striped(353), whole, 6);
  EXPECT_GT(striped(361), whole / 5);
  EXPECT_LT(striped(361), whole * 4 / 5);
  EXPECT_LT(striped(367), 6);
  EXPECT_LT(striped(380), 6);
}

// One glance is a call of its own, so a frame can have been left out.
// A phone in a hand moves as it turns, so two photos can both be right and still have a thing three degrees
// apart. Where one fades into the other the picture shows it once, and unbroken (ADR 0113).
TEST_F(NearestCentreComposition, AThingTwoFramesHaveApartIsShownOnce) {
  const auto look = [&](double heading) {
    return FromAxisAngle(Vec3{0, 1, 0}, -heading / kDegPerRad);
  };
  // A shelf across both, at a height of its own in each.
  const double heights[] = {1.5, -1.5};
  const double headings[] = {0.0, 30.0};
  const auto pixelOf = [&](size_t frame, double right, double up) {
    const double azimuth = right / kDegPerRad, elevation = up / kDegPerRad;
    const Vec3 way{std::cos(elevation) * std::sin(azimuth), std::sin(elevation),
                   -std::cos(elevation) * std::cos(azimuth)};
    return Project(lens, Rotate(Conjugate(look(headings[frame])), way)).pixel;
  };
  for (const size_t frame : {0u, 1u}) {
    Look(look(headings[frame]), [&](int32_t x, int32_t y) -> Rgb {
      const Vec3 way =
          Rotate(look(headings[frame]), Unproject(lens, Pixel{x + 0.5, y + 0.5}).direction);
      const double up = std::asin(way.y) * kDegPerRad;
      return std::abs(up - heights[frame]) < 1.2 ? Rgb{220, 220, 220} : Rgb{60, 60, 60};
    });
  }
  MatchedFrames matched{solution.frames[0], solution.frames[1], {}};
  for (double right = 2; right <= 28; right += 1) {
    for (const double off : {-10.0, -5.0, 0.0, 5.0, 10.0}) {
      const Pixel a = pixelOf(0, right, heights[0] + off), b = pixelOf(1, right, heights[1] + off);
      matched.matches.push_back(PixelMatch{static_cast<float>(a.x), static_cast<float>(a.y),
                                           static_cast<float>(b.x), static_cast<float>(b.y)});
    }
  }
  constexpr int32_t kAcross = 1440;  // four pixels a degree
  // How far the middle of the shelf moves from one column to the next at the most, in degrees.
  const auto step = [&](const Preview& preview) {
    double most = 0, before = 0;
    for (int32_t right = -15; right <= 45 * 4; ++right) {
      double rows = 0, light = 0;
      for (int32_t y = preview.height / 2 - 24; y < preview.height / 2 + 24; ++y) {
        const double bright = preview.At(kAcross / 2 + right, y)[0] - 60.0;
        if (bright < 20) continue;
        rows += bright * y;
        light += bright;
      }
      EXPECT_GT(light, 0.0) << right;
      const double at = rows / light / 4;
      if (right > -15) most = std::max(most, std::abs(at - before));
      before = at;
    }
    return most;
  };
  EXPECT_GT(step(Render(kAcross)), 0.3) << "the premise: it is broken where the frames meet";
  solution.matched.push_back(matched);
  const Preview evened = Render(kAcross);
  EXPECT_LT(step(evened), 0.12);
  // And it is one shelf, no taller than either frame has it: three pixels of a frame, which are twelve rows.
  // Two would span twenty.
  for (int32_t right = 0; right <= 30; ++right) {
    int32_t rows = 0;
    for (int32_t y = 0; y < evened.height; ++y) {
      if (evened.At(kAcross / 2 + right * 4, y)[0] > 140) ++rows;
    }
    EXPECT_GT(rows, 6) << right;
    EXPECT_LT(rows, 16) << right;
  }
  // The middles of the two are where they were.
  EXPECT_NEAR(evened.At(kAcross / 2, kAcross / 4 - 6)[0], 220, 4);
  EXPECT_NEAR(evened.At(kAcross / 2 + 120, kAcross / 4 + 6)[0], 220, 4);
}

TEST_F(NearestCentreComposition, AFrameThatWasNotGlancedAtIsRefused) {
  Look(Quat{}, Rgb{1, 2, 3});
  PreviewDraft draft = Glanced();
  Look(FromAzimuthElevation(30.0, 0.0), Rgb{4, 5, 6});
  const Status refused = engine.PaintPreview(solution, frames, 64, draft);
  EXPECT_EQ(refused.code, StatusCode::InvalidArgument);
  EXPECT_NE(refused.detail.find("not glanced at"), std::string::npos) << refused.detail;
  EXPECT_FALSE(draft.preview.id.valid());
  // One that the solve left out has been glanced at for nothing.
  ASSERT_TRUE(engine.Glance(frames[1], draft).ok());
  const FrameRef first = frames[0];
  frames = {frames[1]};
  solution.frames = {frames[0].id};
  solution.rotations = {Quat{}};
  EXPECT_TRUE(engine.PaintPreview(solution, frames, 64, draft).ok());
  EXPECT_TRUE(real.Forget(draft.preview).ok() && real.Forget(first).ok());
}

TEST_F(NearestCentreComposition, AGlanceAtWhatIsNoPhotoIsRefused) {
  const FrameRef grey = Paint(PixelFormat::Gray8, [](int32_t, int32_t) { return Rgb{}; });
  PreviewDraft draft;
  EXPECT_EQ(engine.Glance(grey, draft).code, StatusCode::Unsupported);
  Look(Quat{}, Rgb{1, 2, 3});
  store.refusePinOfHandedIn = true;
  EXPECT_EQ(engine.Glance(frames[0], draft).code, PinCountingStore::kPinRefused);
  EXPECT_TRUE(draft.glances.empty());
}

// And not a refusal, whatever the lens, since a default solution has none.
TEST_F(NearestCentreComposition, NothingPlacedIsNothingCovered) {
  solution.intrinsics = Intrinsics{};
  ASSERT_FALSE(IsUsableLens(solution.intrinsics)) << "the premise";
  const Preview preview = Render(64);
  ASSERT_EQ(preview.width, 64);
  for (size_t i = 3; i < preview.bytes.size(); i += 4) ASSERT_EQ(preview.bytes[i], 0) << i;
}

TEST_F(NearestCentreComposition, InputThatIsNotAPreviewIsRefused) {
  Look(Quat{}, Rgb{1, 2, 3});
  Look(FromAzimuthElevation(30.0, 0.0), Rgb{4, 5, 6});
  EXPECT_TRUE(RefusedSaying("no half to be high", 1));
  EXPECT_TRUE(RefusedSaying("no half to be high", 0));
  EXPECT_TRUE(RefusedSaying("no half to be high", -4));

  const std::vector<FrameRef> all = frames;
  frames.pop_back();
  EXPECT_EQ(Refused(), StatusCode::InvalidArgument) << "fewer frames than the solution names";
  frames = {all[1], all[0]};
  EXPECT_EQ(Refused(), StatusCode::InvalidArgument) << "the solution's frames in another order";
  frames = all;

  const GlobalSolution good = solution;
  solution.rotations[1] = Quat{0.0, 0.0, 0.0, 0.0};
  EXPECT_EQ(Refused(), StatusCode::InvalidArgument) << "a rotation that is not one";
  solution = good;
  solution.rotations.pop_back();
  EXPECT_EQ(Refused(), StatusCode::InvalidArgument) << "rotations not parallel to the frames";
  solution = good;
  solution.intrinsics.fx = 0.0;
  EXPECT_EQ(Refused(), StatusCode::InvalidArgument) << "a lens that cannot project";
  solution = good;
}

// `LensForFrame` turns the lens with the frame, so a frame turned, with its rotation rolled to
// match, colours what it did. To a level, since what evens it out is summed in another order.
TEST_F(NearestCentreComposition, AFrameTurnedAQuarterColoursWhatItColouredUnturned) {
  const auto pattern = [](int32_t x, int32_t y) {
    return Rgb{static_cast<uint8_t>(x * 4), static_cast<uint8_t>(y * 5),
               static_cast<uint8_t>((x * 7 + y * 3) % 256)};
  };
  const Quat facing = FromAzimuthElevation(20.0, 10.0);
  Look(facing, pattern);
  Look(FromAzimuthElevation(70.0, -5.0), Rgb{200, 10, 10});
  const Preview unturned = Render(256);

  // The picture turned clockwise: the new pixel (i, j) is the old (j, height - 1 - i), and the new
  // right is the old up. That is a roll of a quarter turn about -Z, the camera's forward axis.
  frames[0] = Paint(
      PixelFormat::RGBA8, [&](int32_t i, int32_t j) { return pattern(j, kHeight - 1 - i); },
      kHeight, kWidth);
  solution.frames[0] = frames[0].id;
  solution.rotations[0] =
      Multiply(facing, FromAxisAngle(Vec3{0.0, 0.0, 1.0}, std::numbers::pi / 2.0));
  const Preview turned = Render(256);

  ASSERT_EQ(turned.bytes.size(), unturned.bytes.size());
  int32_t differing = 0;
  for (size_t at = 0; at < turned.bytes.size(); at += 4) {
    for (size_t c = 0; c < 4; ++c) {
      if (std::abs(turned.bytes[at + c] - unturned.bytes[at + c]) > 1) ++differing;
    }
  }
  EXPECT_EQ(differing, 0);
  int32_t covered = 0;
  for (size_t at = 3; at < turned.bytes.size(); at += 4) covered += turned.bytes[at] == 255;
  EXPECT_GT(covered, 1000) << "the premise: the frames cover something to compare";
}

TEST_F(NearestCentreComposition, AFrameTurnedUnderALensThatCannotTurnIsRefused) {
  // A centre off the middle lands somewhere else turned either way, and a frame does not say which
  // way it was turned.
  Look(Quat{}, Rgb{10, 20, 30});
  solution.intrinsics.cx += 2;
  ASSERT_EQ(Refused(), StatusCode::Ok) << "the premise: the lens reads its own frame";
  frames[0] = Paint(PixelFormat::RGBA8, [](int32_t, int32_t) { return Rgb{}; }, kHeight, kWidth);
  solution.frames[0] = frames[0].id;
  EXPECT_TRUE(RefusedSaying("another size than the lens"));
}

// The mesh names a frame in fifteen bits. Refused before the first is looked for among the glances.
TEST_F(NearestCentreComposition, MoreFramesThanAPreviewCanTellApartIsRefused) {
  const FrameRef frame = Paint(PixelFormat::RGBA8, [](int32_t, int32_t) { return Rgb{}; });
  PreviewDraft draft;
  const auto refusalOf = [&](size_t count) {
    frames.assign(count, frame);
    solution.frames.assign(count, frame.id);
    solution.rotations.assign(count, Quat{});
    return engine.PaintPreview(solution, frames, 64, draft).detail;
  };
  EXPECT_NE(refusalOf(32768).find("more frames than"), std::string::npos);
  EXPECT_NE(refusalOf(32767).find("not glanced at"), std::string::npos);
}

// Refused before it is pinned, since the store cannot say its tier.
TEST_F(NearestCentreComposition, AFrameTheStoreDoesNotHoldIsTheStoresRefusal) {
  Look(Quat{}, Rgb{1, 2, 3});
  Look(FromAzimuthElevation(30.0, 0.0), Rgb{4, 5, 6});
  ASSERT_TRUE(real.Forget(frames[1]).ok());
  Result<FrameRef> answer = WholePreview(engine, store, solution, frames, 64);
  EXPECT_EQ(answer.status.code, StatusCode::NotFound);
  EXPECT_EQ(store.outstanding(), 0) << "the first frame's pin is released";
}

// Before any frame is pinned.
TEST_F(NearestCentreComposition, AnAnswerTheStoreCannotHoldIsTheStoresRefusal) {
  Look(Quat{}, Rgb{1, 2, 3});
  const int64_t before = real.Budget().value.heapUsedBytes;
  EXPECT_EQ(Refused(8192), StatusCode::FrameStoreExhausted) << "8192x4096 RGBA8 is 128 MiB";
  EXPECT_EQ(real.Budget().value.heapUsedBytes, before);
}

// Noise in frames that overlap and leave holes, so there are pixels seen by one frame, by several
// and by none.
struct InPieces : NearestCentreComposition {
  void SetUp() override {
    NearestCentreComposition::SetUp();
    uint32_t noise = 11;
    for (const Quat& looking :
         {Quat{}, FromAzimuthElevation(30.0, 10.0), FromAzimuthElevation(-35.0, 5.0),
          FromAzimuthElevation(10.0, 80.0), FromAzimuthElevation(170.0, -70.0)}) {
      Look(looking, [&noise](int32_t, int32_t) {
        noise = noise * 1664525u + 1013904223u;
        return Rgb{static_cast<uint8_t>(noise >> 24), static_cast<uint8_t>(noise >> 16),
                   static_cast<uint8_t>(noise >> 8)};
      });
    }
  }
  Status Piece(PreviewDraft& draft) {
    return engine.PaintPreview(solution, frames, kAcross, draft);
  }
  std::vector<uint8_t> Bytes(const PreviewDraft& draft) {
    const Result<std::span<uint8_t>> bytes = real.Pin(draft.preview);
    EXPECT_TRUE(bytes.ok()) << bytes.status.detail;
    EXPECT_TRUE(real.Release(draft.preview).ok());
    return {bytes.value.begin(), bytes.value.end()};
  }
  static constexpr int32_t kAcross = 130;
};

TEST_F(InPieces, EachCallReadsOneFrameOnceAndPinsNothingAfterwards) {
  PreviewDraft draft = Glanced();
  std::map<uint64_t, int32_t> before;
  for (const FrameRef& frame : frames) before[frame.id.value] = store.PinnedEver(frame);
  int32_t calls = 0;
  for (; !draft.finished; ++calls) {
    ASSERT_TRUE(Piece(draft).ok());
    ASSERT_EQ(store.outstanding(), 0) << "nothing is pinned between two calls";
    int32_t read = 0;
    for (const FrameRef& frame : frames) {
      read += store.PinnedEver(frame) - before[frame.id.value];
    }
    EXPECT_EQ(read, calls) << "the first call reads none";
  }
  EXPECT_EQ(calls, 6);
  const std::vector<uint8_t> whole = Bytes(draft);
  for (size_t at = 3; at < whole.size(); at += 4) ASSERT_TRUE(whole[at] == 0 || whole[at] == 255);
  // The call after the last changes nothing.
  EXPECT_TRUE(Piece(draft).ok());
  EXPECT_TRUE(Bytes(draft) == whole);
  EXPECT_TRUE(real.Forget(draft.preview).ok());
}

// Which frame colours what is settled without reading them.
TEST_F(InPieces, AFrameMovedBetweenTwoPiecesIsReadAndLeftWhereItWasMovedTo) {
  FakeSpillSink sink;
  MemoryFrameStoreAccess spilling{1 << 20, &sink};
  for (FrameRef& frame : frames) {
    const FrameRef moved = spilling.Allocate(kWidth, kHeight, PixelFormat::RGBA8).value;
    const Result<std::span<uint8_t>> from = real.Pin(frame), to = spilling.Pin(moved);
    std::copy(from.value.begin(), from.value.end(), to.value.begin());
    ASSERT_TRUE(real.Release(frame).ok() && spilling.Release(moved).ok());
    // Stored once before either picture, since a tier may keep a frame rounded.
    ASSERT_TRUE(spilling.Demote(moved, Residency::Spilled).ok());
    frame = moved;
  }
  for (size_t i = 0; i < frames.size(); ++i) solution.frames[i] = frames[i].id;
  NearestCentreCompositionEngine painter{spilling};
  const FrameRef whole = WholePreview(painter, spilling, solution, frames, kAcross).value;
  // Half of them come back to the heap before it begins, and all leave it while it is painted.
  for (size_t i = 0; i < frames.size(); i += 2) {
    ASSERT_TRUE(spilling.Pin(frames[i]).ok() && spilling.Release(frames[i]).ok());
  }
  PreviewDraft draft;
  for (const FrameRef& frame : frames) ASSERT_TRUE(painter.Glance(frame, draft).ok());
  for (size_t call = 0; !draft.finished; ++call) {
    ASSERT_TRUE(painter.PaintPreview(solution, frames, kAcross, draft).ok());
    const FrameRef& next = frames[call % frames.size()];
    ASSERT_TRUE(spilling.Demote(next, Residency::Spilled).ok());
    for (size_t i = 0; i <= std::min(call, frames.size() - 1); ++i) {
      EXPECT_EQ(spilling.ResidencyOf(frames[i]).value, Residency::Spilled) << i;
    }
  }
  const Result<std::span<uint8_t>> bytes = spilling.Pin(draft.preview), once = spilling.Pin(whole);
  ASSERT_TRUE(bytes.ok() && once.ok());
  EXPECT_TRUE(std::ranges::equal(bytes.value, once.value));
  EXPECT_TRUE(spilling.Release(draft.preview).ok() && spilling.Release(whole).ok());
}

TEST_F(InPieces, AFrameGoneBetweenTwoPiecesIsTheStoresRefusalAndNothingStaysPinned) {
  PreviewDraft draft = Glanced();
  while (draft.framesPainted == 0) ASSERT_TRUE(Piece(draft).ok());
  const FrameRef gone = frames[draft.framesPainted];
  ASSERT_TRUE(real.Forget(gone).ok());
  const Status refused = Piece(draft);
  EXPECT_EQ(refused.code, StatusCode::NotFound);
  EXPECT_NE(refused.detail.find("id " + std::to_string(gone.id.value)), std::string::npos)
      << refused.detail;
  EXPECT_EQ(store.outstanding(), 0);
  EXPECT_TRUE(real.Forget(draft.preview).ok()) << "still the caller's to forget";
}

// The store was opened for another capture, say. The picture is not begun again behind its caller's
// back.
TEST_F(InPieces, APictureGoneBetweenTwoPiecesIsTheStoresRefusal) {
  PreviewDraft draft = Glanced();
  ASSERT_TRUE(Piece(draft).ok());
  ASSERT_TRUE(real.Forget(draft.preview).ok());
  EXPECT_EQ(Piece(draft).code, StatusCode::NotFound);
}

TEST_F(InPieces, ADraftOfAnotherPictureIsRefused) {
  PreviewDraft draft = Glanced();
  ASSERT_TRUE(Piece(draft).ok());
  const std::vector<uint8_t> before = Bytes(draft);
  EXPECT_EQ(engine.PaintPreview(solution, frames, kAcross + 2, draft).code,
            StatusCode::InvalidArgument)
      << "another width";
  frames.pop_back();
  solution.frames.pop_back();
  solution.rotations.pop_back();
  EXPECT_EQ(Piece(draft).code, StatusCode::InvalidArgument) << "another set of frames";
  EXPECT_TRUE(Bytes(draft) == before);
  EXPECT_TRUE(real.Forget(draft.preview).ok());
}

// The contract does not allow this, and still nothing outside the frame may be read for it.
TEST_F(InPieces, AFrameTurnedBetweenTwoPiecesColoursNothingItNoLongerSees) {
  PreviewDraft draft = Glanced();
  ASSERT_TRUE(Piece(draft).ok());
  // A pixel that no other frame sees.
  constexpr size_t kBelow = (size_t{39} * kAcross + kAcross / 2) * 4;
  solution.rotations[0] = FromAzimuthElevation(180.0, 0.0);
  while (!draft.finished) ASSERT_TRUE(Piece(draft).ok());
  EXPECT_EQ(Bytes(draft)[kBelow + 3], 0);
  solution.rotations[0] = Quat{};
  EXPECT_EQ(Render(kAcross).bytes[kBelow + 3], 255) << "the premise";
  EXPECT_TRUE(real.Forget(draft.preview).ok());
}

// A picture the store would not pin, would not let go of, or describes as another shape than asked
// for. Its caller has the handle in every case, and nothing else could name it to the store.
TEST_F(InPieces, ARefusedPictureIsLeftToItsCaller) {
  PreviewDraft unpinned = Glanced();
  store.refusePinOfAllocated = true;
  EXPECT_EQ(Piece(unpinned).code, PinCountingStore::kPinRefused);
  EXPECT_TRUE(real.Forget(unpinned.preview).ok());
  store.refusePinOfAllocated = false;

  PreviewDraft unreleased = Glanced();
  store.refuseRelease = PinCountingStore::Whose::Allocated;
  EXPECT_EQ(Piece(unreleased).code, PinCountingStore::kReleaseDeclined);
  EXPECT_EQ(store.outstanding(), 1);
  EXPECT_TRUE(store.Release(unreleased.preview).ok());
  EXPECT_TRUE(real.Forget(unreleased.preview).ok());

  const std::vector<std::pair<const char*, std::function<void(FrameRef&)>>> lies = {
      {"rows further apart than they are", [](FrameRef& f) { f.stride += 4; }},
      {"another width", [](FrameRef& f) { f.width -= 2; }},
      {"another height", [](FrameRef& f) { f.height += 1; }},
      {"another format", [](FrameRef& f) { f.format = PixelFormat::BGRA8; }},
  };
  for (const auto& [lie, describe] : lies) {
    store.describeAllocated = describe;
    PreviewDraft draft = Glanced();
    EXPECT_EQ(Piece(draft).code, StatusCode::InvalidArgument) << lie;
    EXPECT_EQ(store.outstanding(), 0) << lie;
    EXPECT_TRUE(real.Forget(draft.preview).ok()) << lie;
  }
}

// Whichever call it was refused after.
TEST_F(InPieces, AfterARefusalPutRightItGoesOnToTheSamePicture) {
  const auto refusedAfterEachCall = [&] {
    const Preview whole = Render(kAcross);
    int calls = std::numeric_limits<int>::max();
    // In the last round none is refused.
    for (int refused = 0; refused <= calls; ++refused) {
      SCOPED_TRACE("refused after call " + std::to_string(refused));
      store.refuseRelease = PinCountingStore::Whose::Nobody;
      PreviewDraft draft = Glanced();
      for (calls = 0; !draft.finished; ++calls) {
        ASSERT_LT(calls, 100);
        store.releaseRefusals = 1;
        store.refuseRelease =
            calls == refused ? PinCountingStore::Whose::Allocated : PinCountingStore::Whose::Nobody;
        const Status piece = Piece(draft);
        if (calls != refused) {
          ASSERT_TRUE(piece.ok()) << piece.detail;
          continue;
        }
        ASSERT_EQ(piece.code, PinCountingStore::kReleaseDeclined);
        ASSERT_TRUE(store.Release(draft.preview).ok());
      }
      EXPECT_TRUE(Bytes(draft) == whole.bytes);
      EXPECT_TRUE(real.Forget(draft.preview).ok());
    }
  };
  refusedAfterEachCall();
  // One that looks where the first does colours nothing, so it is never read but for the glances.
  Look(Quat{}, Rgb{200, 200, 200});
  const int32_t before = store.PinnedEver(frames[1]);
  refusedAfterEachCall();
  EXPECT_EQ(2 * store.PinnedEver(frames.back()), store.PinnedEver(frames[1]) - before);
}

// The frame stays pinned, as the refusal says, for its caller to let go.
TEST_F(InPieces, AFrameTheStoreWillNotLetGoOfIsARefusal) {
  PreviewDraft draft = Glanced();
  ASSERT_TRUE(Piece(draft).ok());
  store.refuseRelease = PinCountingStore::Whose::HandedIn;
  EXPECT_EQ(Piece(draft).code, PinCountingStore::kReleaseDeclined);
  EXPECT_EQ(store.outstanding(), 1);
  EXPECT_TRUE(store.Release(frames[0]).ok());
  EXPECT_FALSE(real.Release(frames[0]).ok()) << "that was the only pin";
  // It was painted by then, and is not painted over itself.
  while (!draft.finished) ASSERT_TRUE(Piece(draft).ok());
  EXPECT_TRUE(Bytes(draft) == Render(kAcross).bytes);
  EXPECT_TRUE(real.Forget(draft.preview).ok());
}

// A sphere is larger than the heap on a phone (ADR 0023), so the preview borrows one frame at a
// time and puts each back: eight spilled frames in a store with room for four beside the answer.
TEST(NearestCentrePreview, IsMadeOfASphereLargerThanTheHeapAndLeavesItWhereItWas) {
  constexpr int64_t kFrameBytes = int64_t{kWidth} * kHeight * 4;
  constexpr int64_t kPreviewBytes = 64 * 32 * 4;
  FakeSpillSink sink;
  MemoryFrameStoreAccess store{4 * kFrameBytes + kPreviewBytes, &sink};
  NearestCentreCompositionEngine engine{store};
  GlobalSolution solution;
  solution.intrinsics = LensFromFieldOfView(60.0, 46.8, kWidth, kHeight);
  std::vector<FrameRef> frames;
  for (int k = 0; k < 8; ++k) {
    Result<FrameRef> frame = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
    ASSERT_TRUE(frame.ok()) << frame.status.detail;
    Result<std::span<uint8_t>> bytes = store.Pin(frame.value);
    ASSERT_TRUE(bytes.ok());
    std::fill(bytes.value.begin(), bytes.value.end(), static_cast<uint8_t>(10 + k));
    ASSERT_TRUE(store.Release(frame.value).ok());
    ASSERT_TRUE(store.Demote(frame.value, Residency::Spilled).ok());
    frames.push_back(frame.value);
    solution.frames.push_back(frame.value.id);
    solution.rotations.push_back(FromAzimuthElevation(45.0 * k, 0.0));
  }

  Result<FrameRef> preview = WholePreview(engine, store, solution, frames, 64);
  ASSERT_TRUE(preview.ok()) << preview.status.detail;
  for (const FrameRef& frame : frames) {
    EXPECT_EQ(store.ResidencyOf(frame).value, Residency::Spilled) << "put back where it was found";
  }
  Result<std::span<uint8_t>> drawn = store.Pin(preview.value);
  ASSERT_TRUE(drawn.ok());
  for (int32_t x = 0; x < 64; ++x) {
    const uint8_t* pixel = drawn.value.data() + 16 * preview.value.stride + x * 4;
    EXPECT_EQ(pixel[3], 255) << "the whole equator is seen, column " << x;
  }
  EXPECT_TRUE(store.Release(preview.value).ok());
  EXPECT_TRUE(store.Forget(preview.value).ok());
}

// The store may give rows a stride wider than their pixels. Every row of the frame differs, so one
// written at the wrong offset cannot land on its own colour.
TEST_F(NearestCentreComposition, TheAnswerIsWrittenThroughItsOwnStride) {
  Look(Quat{}, [](int32_t x, int32_t y) {
    return Rgb{static_cast<uint8_t>(x * 3), static_cast<uint8_t>(y * 4), 7};
  });
  const Preview packed = Render(256);
  store.padAllocatedPixels = 16;
  const Preview padded = Render(256);
  ASSERT_EQ(padded.width, packed.width);
  EXPECT_TRUE(padded.bytes == packed.bytes);
  // Every row it writes is there even where the span stops before the last row's padding.
  store.trimTailOfAllocated = 16 * 4;
  const Preview trimmed = Render(256);
  ASSERT_EQ(trimmed.width, packed.width);
  EXPECT_TRUE(trimmed.bytes == packed.bytes);
  // One byte fewer and the last row is not all there. The trim shortens only the span and not the
  // allocation, so an overrun would not show: the refusal is what to assert.
  store.trimTailOfAllocated = 16 * 4 + 1;
  EXPECT_EQ(Refused(256), StatusCode::InvalidArgument) << "one byte short of the last row";
}

// A handle naming the left half of a wider allocation is read as that half.
TEST_F(NearestCentreComposition, AFrameIsReadThroughItsOwnStride) {
  FrameRef wide = Paint(
      PixelFormat::RGBA8,
      [](int32_t x, int32_t y) {
        return x < kWidth ? Rgb{static_cast<uint8_t>(x * 3), static_cast<uint8_t>(y * 4), 7}
                          : Rgb{250, 250, 250};
      },
      kWidth * 2);
  wide.width = kWidth;
  frames.push_back(wide);
  solution.frames.push_back(wide.id);
  solution.rotations.push_back(Quat{});
  // The last row's padding is never read, so the span need not hold it.
  store.trimTailOfHandedIn = kWidth * 4;
  const Preview preview = Render(512);
  // One byte fewer and the last row is not all there.
  store.trimTailOfHandedIn = kWidth * 4 + 1;
  EXPECT_EQ(Refused(64), StatusCode::InvalidArgument) << "one byte short of the last row";
  store.trimTailOfHandedIn = kWidth * 4;
  int32_t checked = 0;
  for (int32_t y = 0; y < preview.height; ++y) {
    for (int32_t x = 0; x < preview.width; ++x) {
      const std::optional<Vec3> world = EquirectDirection(Pixel{x + 0.5, y + 0.5}, 512, 256);
      const ProjectedPixel at = Project(lens, *world);
      if (!at.valid || at.pixel.x < 1.0 || at.pixel.x > kWidth - 1.0 || at.pixel.y < 1.0 ||
          at.pixel.y > kHeight - 1.0) {
        continue;
      }
      const std::array<uint8_t, 4> got = preview.At(x, y);
      EXPECT_NEAR(got[0], (at.pixel.x - 0.5) * 3.0, 0.51) << x << " " << y;
      EXPECT_NEAR(got[1], (at.pixel.y - 0.5) * 4.0, 0.51) << x << " " << y;
      ++checked;
    }
  }
  EXPECT_GT(checked, 100);
}

// The second frame looks where the first does and loses every tie.
TEST_F(NearestCentreComposition, AFrameThatColoursNothingIsOnlyGlancedAt) {
  Look(Quat{}, Rgb{1, 2, 3});
  Look(Quat{}, Rgb{1, 2, 3});
  PreviewDraft draft = Glanced();
  // Not even asked its tier, so a frame the store no longer holds is no refusal here.
  ASSERT_TRUE(real.Forget(frames[1]).ok());
  while (!draft.finished) ASSERT_TRUE(engine.PaintPreview(solution, frames, 64, draft).ok());
  EXPECT_EQ(store.PinnedEver(frames[0]), 2);
  EXPECT_EQ(store.PinnedEver(frames[1]), 1);
  EXPECT_TRUE(real.Forget(draft.preview).ok());
}

// The 257th frame is the only one looking forward. A lost high byte would name the first, which
// faces away.
TEST_F(NearestCentreComposition, AFramesNumberPastOneByteIsReadWhole) {
  const FrameRef away = Paint(PixelFormat::RGBA8, [](int32_t, int32_t) { return Rgb{1, 1, 1}; });
  for (int k = 0; k < 256; ++k) {
    frames.push_back(away);
    solution.frames.push_back(away.id);
    solution.rotations.push_back(FromAzimuthElevation(180.0, 0.0));
  }
  Look(Quat{}, Rgb{90, 80, 70});
  EXPECT_EQ(Render(64).At(32, 16), (std::array<uint8_t, 4>{90, 80, 70, 255}));
}

// A pin the store refuses takes nothing from a caller who already held one.
TEST_F(NearestCentreComposition, ARefusedPinLeavesTheCallersPinAlone) {
  Look(Quat{}, Rgb{1, 2, 3});
  ASSERT_TRUE(real.Pin(frames[0]).ok());
  store.refusePinOfHandedIn = true;
  EXPECT_EQ(Refused(), PinCountingStore::kPinRefused) << "the store's own refusal";
  EXPECT_TRUE(real.Release(frames[0]).ok()) << "the caller's pin is still there";
  EXPECT_FALSE(real.Release(frames[0]).ok()) << "and only that one";
}

// The preview's own pin comes and goes, and it does not demote a frame somebody else is holding.
TEST_F(NearestCentreComposition, AFrameItsCallerHoldsPinnedIsReadAndLeftPinned) {
  Look(Quat{}, Rgb{1, 2, 3});
  ASSERT_TRUE(real.Pin(frames[0]).ok());
  EXPECT_EQ(Render(64).At(32, 16)[3], 255) << "the preview is made";
  EXPECT_EQ(real.ResidencyOf(frames[0]).value, Residency::HeapPinned);
  EXPECT_TRUE(real.Release(frames[0]).ok()) << "the caller's pin is still there to release";
  EXPECT_FALSE(real.Release(frames[0]).ok()) << "and it was the only one left";
}

// Reading it would fault it in with nothing to say where to put it back.
TEST_F(NearestCentreComposition, AFrameWhoseTierTheStoreCannotSayIsNotRead) {
  Look(Quat{}, Rgb{1, 2, 3});
  const int64_t before = real.Budget().value.heapUsedBytes;
  store.refuseResidency = true;
  EXPECT_EQ(Refused(), PinCountingStore::kTierUnknown) << "the store's own code";
  EXPECT_EQ(real.Budget().value.heapUsedBytes, before) << "the preview is given back";
  EXPECT_EQ(store.PinnedEver(frames[0]), 0) << "and the frame was never read";
}

// One spilled frame looking forward, for the cases about where a frame is left afterwards.
struct SpilledForward {
  FakeSpillSink sink;
  MemoryFrameStoreAccess store;
  NearestCentreCompositionEngine engine{store};
  GlobalSolution solution;
  std::vector<FrameRef> frames;
  // `adopted`: spilled by an earlier session and adopted from its document, which carries no
  // content hash.
  explicit SpilledForward(bool spill = true, int64_t ceiling = int64_t{1} << 24,
                          bool adopted = false)
      : store(ceiling, &sink) {
    solution.intrinsics = LensFromFieldOfView(60.0, 46.8, kWidth, kHeight);
    Result<FrameRef> frame;
    if (adopted) {
      MemoryFrameStoreAccess earlier{ceiling, &sink};
      frame = earlier.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
      EXPECT_TRUE(frame.ok());
      EXPECT_TRUE(earlier.Demote(frame.value, Residency::Spilled).ok());
      EXPECT_TRUE(store.Adopt(frame.value).ok());
    } else {
      frame = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
      EXPECT_TRUE(frame.ok());
      if (spill) {
        EXPECT_TRUE(store.Demote(frame.value, Residency::Spilled).ok());
      }
    }
    frames.push_back(frame.value);
    solution.frames.push_back(frame.value.id);
    solution.rotations.push_back(Quat{});
  }
  int64_t HeapUsed() { return store.Budget().value.heapUsedBytes; }
};

TEST(NearestCentrePreview, AFrameRefusedAfterItWasPinnedIsStillPutBackWhereItWas) {
  SpilledForward spilled;
  spilled.frames[0].stride = kWidth * 4 * 2;
  Result<FrameRef> answer =
      WholePreview(spilled.engine, spilled.store, spilled.solution, spilled.frames, 64);
  EXPECT_EQ(answer.status.code, StatusCode::InvalidArgument);
  EXPECT_EQ(spilled.store.ResidencyOf(spilled.frames[0]).value, Residency::Spilled);
  EXPECT_EQ(spilled.HeapUsed(), 0) << "neither the frame nor the answer is left in the heap";
}

// Rather than an answer with a frame quietly left in the heap.
TEST(NearestCentrePreview, AFrameTheStoreWillNotPutBackIsARefusal) {
  FakeSpillSink sink;
  MemoryFrameStoreAccess real{int64_t{1} << 24, &sink};
  PinCountingStore store{real};
  NearestCentreCompositionEngine engine{store};
  GlobalSolution solution;
  solution.intrinsics = LensFromFieldOfView(60.0, 46.8, kWidth, kHeight);
  Result<FrameRef> frame = real.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(frame.ok());
  ASSERT_TRUE(real.Demote(frame.value, Residency::Spilled).ok());
  const std::vector<FrameRef> frames = {frame.value};
  solution.frames.push_back(frame.value.id);
  solution.rotations.push_back(Quat{});
  store.refuseDemote = true;
  Result<FrameRef> answer = WholePreview(engine, store, solution, frames, 64);
  ASSERT_FALSE(answer.ok());
  EXPECT_EQ(answer.status.code, PinCountingStore::kDemoteRefused) << "the store's own code";
  EXPECT_EQ(real.Budget().value.heapUsedBytes, kWidth * kHeight * 4)
      << "the answer is given back; the frame is where the store left it";
  // The contract's recovery: a frame whose tier changed is out of place, and goes back to the tier
  // it had.
  const Result<Residency> now = real.ResidencyOf(frame.value);
  ASSERT_TRUE(now.ok());
  EXPECT_NE(now.value, Residency::Spilled) << "its tier changed";
  EXPECT_NE(now.value, Residency::HeapPinned) << "so there is no pin to release";
  store.refuseDemote = false;
  EXPECT_TRUE(real.Demote(frame.value, Residency::Spilled).ok());
  EXPECT_EQ(real.Budget().value.heapUsedBytes, 0) << "and it is back where it was found";
}

// That includes a frame of a resumed capture, whose document carries no hash.
TEST(NearestCentrePreview, ReadingASpilledFrameWritesNothingBack) {
  for (const bool adopted : {false, true}) {
    SpilledForward spilled(true, int64_t{1} << 24, adopted);
    const int written = spilled.sink.Writes();
    Result<FrameRef> answer =
        WholePreview(spilled.engine, spilled.store, spilled.solution, spilled.frames, 64);
    ASSERT_TRUE(answer.ok()) << answer.status.detail;
    EXPECT_EQ(spilled.sink.Writes(), written) << (adopted ? "adopted" : "spilled here");
    EXPECT_EQ(spilled.store.ResidencyOf(spilled.frames[0]).value, Residency::Spilled);
    EXPECT_TRUE(spilled.store.Forget(answer.value).ok());
  }
}

// A spilled frame with no room left to fault it in beside the preview.
TEST(NearestCentrePreview, AFrameThatCannotBePinnedIsTheStoresOwnRefusal) {
  SpilledForward full(true, int64_t{kWidth} * kHeight * 4 + 64 * 32 * 4 - 1);
  Result<FrameRef> answer = WholePreview(full.engine, full.store, full.solution, full.frames, 64);
  EXPECT_EQ(answer.status.code, StatusCode::FrameStoreExhausted) << answer.status.detail;
  EXPECT_EQ(full.store.ResidencyOf(full.frames[0]).value, Residency::Spilled);
  EXPECT_EQ(full.HeapUsed(), 0) << "the preview is given back";
}

// In a store that could have spilled it.
TEST(NearestCentrePreview, AFrameFoundInTheHeapIsLeftInTheHeap) {
  SpilledForward resident(false);
  Result<FrameRef> answer =
      WholePreview(resident.engine, resident.store, resident.solution, resident.frames, 64);
  ASSERT_TRUE(answer.ok()) << answer.status.detail;
  EXPECT_EQ(resident.store.ResidencyOf(resident.frames[0]).value, Residency::HeapUnpinned);
  EXPECT_TRUE(resident.store.Forget(answer.value).ok());
}

// By its place in the solution and its id, because its caller may hold pins of its own on the
// others and `ResidencyOf` does not say whose a pin is. The second of four, so not the first, the
// last, or the same place counted from the end. Its buffer is relabelled because the memory store
// counts ids and buffers together, and a name spelt from the buffer would pass.
TEST_F(NearestCentreComposition, AFrameLeftPinnedIsNamed) {
  Look(Quat{}, Rgb{1, 2, 3});
  Look(FromAzimuthElevation(90.0, 0.0), Rgb{4, 5, 6});
  Look(FromAzimuthElevation(180.0, 0.0), Rgb{7, 8, 9});
  Look(FromAzimuthElevation(270.0, 0.0), Rgb{10, 11, 12});
  frames[1].buffer = BufferId{frames[1].buffer.value + 1000};
  PreviewDraft draft = Glanced();
  store.refuseRelease = PinCountingStore::Whose::HandedIn;
  store.refuseReleaseOnlyOf = frames[1].id;
  Status refused;
  while (refused.ok() && !draft.finished) {
    refused = engine.PaintPreview(solution, frames, 64, draft);
  }
  const std::string named =
      "frame 1 of the solution (id " + std::to_string(frames[1].id.value) + ")";
  EXPECT_NE(refused.detail.find(named), std::string::npos) << refused.detail;
  EXPECT_EQ(store.outstanding(), 1);
  EXPECT_TRUE(store.Release(frames[1]).ok()) << "the frame it names is the one still pinned";
  EXPECT_TRUE(real.Forget(draft.preview).ok());
}

// A handle can carry an id the store has not issued yet, since a new store counts from 1 again.
// `Allocate` would issue it to the preview, which would then be read as its own frame.
TEST_F(NearestCentreComposition, AHandleNamingThePreviewIsRefused) {
  Look(Quat{}, Rgb{1, 2, 3});
  Result<FrameRef> probe = real.Allocate(2, 2, PixelFormat::RGBA8);
  ASSERT_TRUE(probe.ok());
  ASSERT_TRUE(real.Forget(probe.value).ok());
  PreviewDraft draft = Glanced();
  // Only the id, since the store names frames by it.
  frames[0].id = FrameId{probe.value.id.value + 1};
  draft.glances[0].frame = solution.frames[0] = frames[0].id;
  const Status refused = engine.PaintPreview(solution, frames, 64, draft);
  EXPECT_EQ(refused.code, StatusCode::InvalidArgument);
  EXPECT_NE(refused.detail.find("the preview itself"), std::string::npos) << refused.detail;
  EXPECT_TRUE(real.Forget(draft.preview).ok());
}

}  // namespace
}  // namespace sphanorama
