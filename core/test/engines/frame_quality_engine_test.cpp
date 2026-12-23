// V6 — what makes a frame the best of its burst.
//
// The numbers this engine produces are not knowable in advance and would be meaningless if they
// were: variance of a Laplacian has no natural unit and its scale depends on contrast and
// resolution. So every test here asserts an *invariant* — an ordering, a floor, a permutation —
// rather than a value. That is the shape the skill asks for when the expected output cannot be
// written down, and it is the shape that survives the algorithm being tuned.
#include <gtest/gtest.h>

#include <limits>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <utility>
#include <vector>

#include "engines/frame_quality_engine/sharpness_frame_quality_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"

namespace sphanorama {
namespace {

constexpr int32_t kWidth = 64;
constexpr int32_t kHeight = 64;

class FrameQuality : public ::testing::Test {
 protected:
  MemoryFrameStoreAccess store{1 << 22};
  SharpnessFrameQualityEngine engine{store};

  /** An I420 frame with flat luma and chroma full of edges, so that reading chroma shows. */
  FrameRef PlanarFrame(int32_t width, int32_t height) {
    const Result<FrameRef> allocated = store.Allocate(width, height, PixelFormat::I420);
    EXPECT_TRUE(allocated.ok()) << allocated.status.detail;
    const Result<std::span<uint8_t>> pinned = store.Pin(allocated.value);
    EXPECT_TRUE(pinned.ok()) << pinned.status.detail;
    const size_t luma = static_cast<size_t>(width) * height;
    for (size_t at = 0; at < pinned.value.size(); ++at) {
      pinned.value[at] = at < luma ? 128 : static_cast<uint8_t>(((at / 4) % 2) == 0 ? 16 : 240);
    }
    EXPECT_TRUE(store.Release(allocated.value).ok());
    return allocated.value;
  }

  /** A planar frame whose luma carries the detail, and whose chroma is flat. */
  template <typename Paint>
  FrameRef PlanarFrameWithDetail(PixelFormat format, Paint paint, int32_t width = kWidth,
                                 int32_t height = kHeight) {
    auto allocated = store.Allocate(width, height, format);
    EXPECT_TRUE(allocated.ok()) << allocated.status.detail;
    auto pinned = store.Pin(allocated.value);
    EXPECT_TRUE(pinned.ok()) << pinned.status.detail;
    const size_t luma = static_cast<size_t>(width) * height;
    // Mid-grey chroma, so a measure that strayed past the luma plane would read flatness and score
    // *lower* — the direction that shows up, rather than one that flatters the result.
    std::fill(pinned.value.begin(), pinned.value.end(), static_cast<uint8_t>(128));
    for (int32_t y = 0; y < height; ++y) {
      for (int32_t x = 0; x < width; ++x) {
        pinned.value[static_cast<size_t>(y) * allocated.value.stride + x] = paint(x, y);
      }
    }
    EXPECT_LE(luma, pinned.value.size());
    EXPECT_TRUE(store.Release(allocated.value).ok());
    return allocated.value;
  }

  /** A frame whose luma at (x, y) is whatever `paint` says. RGBA8, so grey means r == g == b. */
  template <typename Paint>
  FrameRef Frame(Paint paint, int32_t width = kWidth, int32_t height = kHeight) {
    auto allocated = store.Allocate(width, height, PixelFormat::RGBA8);
    EXPECT_TRUE(allocated.ok()) << allocated.status.detail;
    auto pinned = store.Pin(allocated.value);
    EXPECT_TRUE(pinned.ok()) << pinned.status.detail;
    for (int32_t y = 0; y < height; ++y) {
      for (int32_t x = 0; x < width; ++x) {
        const uint8_t value = paint(x, y);
        const size_t at = (static_cast<size_t>(y) * width + x) * 4;
        pinned.value[at] = value;
        pinned.value[at + 1] = value;
        pinned.value[at + 2] = value;
        pinned.value[at + 3] = 255;
      }
    }
    EXPECT_TRUE(store.Release(allocated.value).ok());
    return allocated.value;
  }

  FrameRef Flat(uint8_t value = 128) { return Frame([value](int32_t, int32_t) { return value; }); }

  /** A handle that names a real frame and lies about how big it is. */
  static FrameRef Claiming(FrameRef real, int32_t width, int32_t height, int32_t stride) {
    FrameRef lying = real;
    lying.width = width;
    lying.height = height;
    lying.stride = stride;
    return lying;
  }

  /** Hard black-and-white squares: the most sharpness a frame this size can carry. */
  FrameRef Checkerboard(int32_t square = 4) {
    return Frame([square](int32_t x, int32_t y) -> uint8_t {
      return ((x / square) + (y / square)) % 2 == 0 ? 0 : 255;
    });
  }

  /** The same pattern at the same period with no edges in it: a blurred photograph. */
  FrameRef SoftCheckerboard(int32_t square = 4) {
    return Frame([square](int32_t x, int32_t y) -> uint8_t {
      const double u = std::cos(std::numbers::pi * x / square);
      const double v = std::cos(std::numbers::pi * y / square);
      // 126 rather than 127, so that no value comes within 0.4 of a whole number and the bytes do not
      // depend on the last bit of the platform's `std::cos`. That holds for squares of 4 only.
      return static_cast<uint8_t>(127.5 + 126.0 * u * v);
    });
  }

  double Sharpness(const FrameRef& frame, const NodeContext& context = {}) {
    auto scored = engine.Score(frame, PoseSample{}, context);
    EXPECT_TRUE(scored.ok()) << scored.status.detail;
    return scored.value.sharpness;
  }

  /** One picture at `gain` times the exposure. Its levels stay whole at 0.5, 1 and 1.5. */
  FrameRef Exposed(double gain) {
    return Frame([gain](int32_t x, int32_t y) -> uint8_t {
      return static_cast<uint8_t>(((x / 4) + (y / 4)) % 2 == 0 ? 40 * gain : 120 * gain);
    });
  }

  /** The frames as one burst, each scored on arrival beside those before it, as a capture does. */
  std::vector<Candidate> Burst(const std::vector<FrameRef>& frames) {
    std::vector<Candidate> burst;
    for (const FrameRef& frame : frames) {
      NodeContext context;
      context.siblings = burst;
      const Result<QualityScore> scored = engine.Score(frame, PoseSample{}, context);
      EXPECT_TRUE(scored.ok()) << scored.status.detail;
      Candidate candidate;
      candidate.id = CandidateId{burst.size() + 1};
      candidate.frame = frame;
      candidate.quality = scored.value;
      burst.push_back(candidate);
    }
    return burst;
  }

  /** A candidate as `Rank` sees it: numbers, and no frame. */
  static Candidate Scored(uint64_t id, double sharpness, double meanLuma,
                          double turningRadPerS = 0) {
    Candidate candidate;
    candidate.id = CandidateId{id};
    candidate.quality.sharpness = sharpness;
    candidate.quality.meanLuma = meanLuma;
    candidate.pose.angularVelocity = Vec3{0, turningRadPerS, 0};
    return candidate;
  }

  std::vector<uint64_t> Ranked(const std::vector<Candidate>& candidates,
                               const SelectionPolicy& policy = {}) {
    const Result<std::vector<CandidateId>> ranked = engine.Rank(candidates, policy);
    EXPECT_TRUE(ranked.ok()) << ranked.status.detail;
    std::vector<uint64_t> ids;
    for (const CandidateId& id : ranked.value) ids.push_back(id.value);
    return ids;
  }
};

// ------------------------------------------------------------------ sharpness

TEST_F(FrameQuality, AFrameWithNoDetailHasNoSharpness) {
  // The floor, and it has to be exactly zero rather than small: a flat frame is what a covered
  // lens produces, and it must not out-rank anything.
  EXPECT_DOUBLE_EQ(Sharpness(Flat()), 0.0);
}

TEST_F(FrameQuality, DetailScoresAboveNoDetail) {
  EXPECT_GT(Sharpness(Checkerboard()), Sharpness(Flat()));
}

TEST_F(FrameQuality, ASharpEdgeScoresAboveTheSameStructureSmearedOut) {
  // The whole point of the measure. Both frames carry the same pattern at the same period and
  // roughly the same contrast; one has edges and the other does not. A sharpness measure that
  // could not separate these would rank a burst by nothing.
  EXPECT_GT(Sharpness(Checkerboard()), Sharpness(SoftCheckerboard()));
}

TEST_F(FrameQuality, SharpnessDoesNotDependOnWhereTheDetailSits) {
  // Selection compares frames of the same scene taken moments apart, so a measure that moved with
  // the content would rank hand shake. One patch of detail in two places, both clear of the border:
  // shifting a whole checkerboard only inverts it, which any measure here would answer alike.
  const auto patchAt = [](int32_t originX, int32_t originY) {
    return [originX, originY](int32_t x, int32_t y) -> uint8_t {
      const bool inside = x >= originX && x < originX + 16 && y >= originY && y < originY + 16;
      if (!inside) return 128;
      return ((x / 2) + (y / 2)) % 2 == 0 ? 0 : 255;
    };
  };
  const FrameRef nearTheTopLeft = Frame(patchAt(8, 8));
  const FrameRef nearTheBottomRight = Frame(patchAt(40, 40));
  EXPECT_NEAR(Sharpness(nearTheTopLeft), Sharpness(nearTheBottomRight),
              Sharpness(nearTheTopLeft) * 0.05);
}

TEST_F(FrameQuality, EveryPlanarFormatIsScoredFromItsOwnLumaPlane) {
  // Equal to RGBA8 rather than above zero, which any number would be: Rec. 601 over equal channels is
  // the channel itself, so a grey RGBA8 frame and a planar one of the same luma score identically.
  const auto detail = [](int32_t x, int32_t y) -> uint8_t {
    return ((x / 4) + (y / 4)) % 2 == 0 ? 0 : 255;
  };
  const double reference = Sharpness(Frame(detail));
  ASSERT_GT(reference, 0.0) << "the reference frame has to have detail for this to ask anything";

  for (const PixelFormat format : {PixelFormat::Gray8, PixelFormat::NV12, PixelFormat::I420}) {
    const FrameRef planar = PlanarFrameWithDetail(format, detail);
    EXPECT_DOUBLE_EQ(Sharpness(planar), reference)
        << "format " << static_cast<int>(format)
        << " is not being read from its luma plane the way RGBA8 is";
  }
}

TEST_F(FrameQuality, TheSameSceneScoresTheSameWhateverResolutionItArrivesAt) {
  // The measure is about the scene and not about what the camera handed over. The checkerboard at 512
  // with eight-pixel squares and at 1024 with sixteen is one picture sampled twice, and both reduce to
  // 256 with four. The other fixtures here are too small to be reduced at all.
  MemoryFrameStoreAccess big{1 << 25};
  SharpnessFrameQualityEngine wide{big};

  const auto scoreOf = [&](int32_t edge, int32_t square) {
    auto allocated = big.Allocate(edge, edge, PixelFormat::RGBA8);
    EXPECT_TRUE(allocated.ok()) << allocated.status.detail;
    auto pinned = big.Pin(allocated.value);
    EXPECT_TRUE(pinned.ok()) << pinned.status.detail;
    for (int32_t y = 0; y < edge; ++y) {
      for (int32_t x = 0; x < edge; ++x) {
        const uint8_t v = ((x / square) + (y / square)) % 2 == 0 ? 0 : 255;
        const size_t at = (static_cast<size_t>(y) * edge + x) * 4;
        pinned.value[at] = pinned.value[at + 1] = pinned.value[at + 2] = v;
        pinned.value[at + 3] = 255;
      }
    }
    EXPECT_TRUE(big.Release(allocated.value).ok());
    const Result<QualityScore> scored = wide.Score(allocated.value, PoseSample{}, NodeContext{});
    EXPECT_TRUE(scored.ok()) << scored.status.detail;
    return scored.value.sharpness;
  };

  const double coarse = scoreOf(1024, 16);
  const double fine = scoreOf(512, 8);
  ASSERT_GT(coarse, 0.0) << "the fixture has to have detail for this to ask anything";
  EXPECT_NEAR(coarse, fine, coarse * 0.05)
      << "the same scene scored differently at two resolutions, so the reduction to "
         "kMeasureEdge is not doing the work its comment claims";
}

TEST_F(FrameQuality, ScoringIsDeterministic) {
  const FrameRef frame = Checkerboard();
  EXPECT_DOUBLE_EQ(Sharpness(frame), Sharpness(frame));
}

TEST_F(FrameQuality, AFrameTheStoreCannotProduceIsAFailureRatherThanAZero) {
  // A default QualityScore is what a genuinely terrible frame gets, so a scorer that returned one
  // on failure would make the two indistinguishable — and the manager would bank a cell whose
  // frames nothing ever read.
  FrameRef stranger;
  stranger.id = FrameId{9999};
  stranger.width = kWidth;
  stranger.height = kHeight;
  stranger.format = PixelFormat::RGBA8;
  EXPECT_FALSE(engine.Score(stranger, PoseSample{}, NodeContext{}).ok());
}

TEST_F(FrameQuality, AHandleWhoseOwnArithmeticWouldOverflowIsRefused) {
  // At its largest, `(height - 1) * stride + rowBytes` wraps negative, and a negative is smaller than
  // any allocation. With no stride given the step is `width * 4`, which is the way in.
  const FrameRef honest = Frame([](int32_t, int32_t) -> uint8_t { return 128; });
  FrameRef absurd = honest;
  absurd.width = std::numeric_limits<int32_t>::max();
  absurd.height = std::numeric_limits<int32_t>::max();
  absurd.stride = 0;

  const Result<QualityScore> scored = engine.Score(absurd, PoseSample{}, NodeContext{});
  ASSERT_FALSE(scored.ok());
  EXPECT_EQ(scored.status.code, StatusCode::InvalidArgument) << scored.status.detail;
}

TEST_F(FrameQuality, APlanarHandleClaimingChromaIsPictureIsRefused) {
  // In bounds, so nothing crashes: a frame with no detail scores 8,532 on its chroma instead of 0.
  const FrameRef honest = PlanarFrame(kWidth, kHeight);
  FrameRef overclaimed = honest;
  overclaimed.height = kHeight + kHeight / 2;

  const Result<QualityScore> scored = engine.Score(overclaimed, PoseSample{}, NodeContext{});
  ASSERT_FALSE(scored.ok());
  EXPECT_EQ(scored.status.code, StatusCode::InvalidArgument) << scored.status.detail;
}

TEST_F(FrameQuality, AFrameWithNoPixelsInItIsRefused) {
  // The rule about grid sizes would refuse these too, with the same code. The detail is asked for
  // because "too small to measure" is not what is wrong with a frame of no width.
  const FrameRef source = Frame([](int32_t, int32_t) -> uint8_t { return 128; });
  for (const auto& [width, height] : std::vector<std::pair<int32_t, int32_t>>{
           {0, kHeight}, {kWidth, 0}, {-1, kHeight}, {kWidth, -1}}) {
    FrameRef empty = source;
    empty.width = width;
    empty.height = height;
    const Result<QualityScore> scored = engine.Score(empty, PoseSample{}, NodeContext{});
    ASSERT_FALSE(scored.ok()) << width << "x" << height;
    EXPECT_EQ(scored.status.code, StatusCode::InvalidArgument)
        << width << "x" << height << ": " << scored.status.detail;
    EXPECT_NE(scored.status.detail.find("no pixels"), std::string::npos)
        << "refused, but by the grid-size rule rather than the guard this test is for: "
        << scored.status.detail;
  }
}

TEST_F(FrameQuality, AFrameTooSmallToHoldALaplacianIsRefused) {
  // Its Laplacian is an empty sum, and the zero that gives reads as "no detail" rather than as "not a
  // photograph". Long and thin both ways, because a square asks about both edges at once.
  for (const auto& [width, height] : std::vector<std::pair<int32_t, int32_t>>{
           {2, 2}, {2, 64}, {64, 2}}) {
    const FrameRef tiny = Frame([](int32_t x, int32_t y) -> uint8_t {
      return static_cast<uint8_t>(((x + y) % 2) == 0 ? 0 : 255);
    }, width, height);

    const Result<QualityScore> scored = engine.Score(tiny, PoseSample{}, NodeContext{});
    ASSERT_FALSE(scored.ok()) << width << "x" << height
                              << ": not a photograph; scoring it reports an empty sum";
    EXPECT_EQ(scored.status.code, StatusCode::InvalidArgument)
        << width << "x" << height << ": " << scored.status.detail;
  }
}

TEST_F(FrameQuality, APlanarHandleWithAWideStrideIsRefused) {
  // A narrower width buys room for more rows inside the same bytes, and those are chroma: 26,940.9
  // instead of 0. Not the fixture's 64x64, where the size alone refuses the claim.
  const FrameRef honest = PlanarFrame(640, 480);
  FrameRef smuggled = honest;
  smuggled.width = 400;
  smuggled.height = 720;
  smuggled.stride = 640;

  const Result<QualityScore> scored = engine.Score(smuggled, PoseSample{}, NodeContext{});
  ASSERT_FALSE(scored.ok()) << "chroma was scored as picture";
  EXPECT_EQ(scored.status.code, StatusCode::InvalidArgument) << scored.status.detail;
}

TEST_F(FrameQuality, AFormatWithNoPixelsToReadIsRefused) {
  // Encoded frames are coming — the frame store's own comment says a JPEG tier is what makes a
  // sphere fit — and scoring one as if it were raster would read the header as image data.
  auto allocated = store.Allocate(kWidth, kHeight, PixelFormat::RGBA8);
  ASSERT_TRUE(allocated.ok());
  FrameRef encoded = allocated.value;
  encoded.format = PixelFormat::EncodedJpeg;
  EXPECT_EQ(engine.Score(encoded, PoseSample{}, NodeContext{}).status.code,
            StatusCode::Unsupported);
}

TEST_F(FrameQuality, GreyFramesAreScoredWithoutNeedingColour) {
  // The browser hands over RGBA today, but a camera port that produced Gray8 or NV12 would be
  // reading luma directly — and luma is all this measure ever wanted.
  auto allocated = store.Allocate(kWidth, kHeight, PixelFormat::Gray8);
  ASSERT_TRUE(allocated.ok());
  auto pinned = store.Pin(allocated.value);
  ASSERT_TRUE(pinned.ok());
  for (size_t i = 0; i < pinned.value.size(); ++i) {
    pinned.value[i] = ((i / 4) + (i / (kWidth * 4))) % 2 == 0 ? 0 : 255;
  }
  ASSERT_TRUE(store.Release(allocated.value).ok());

  auto scored = engine.Score(allocated.value, PoseSample{}, NodeContext{});
  ASSERT_TRUE(scored.ok()) << scored.status.detail;
  EXPECT_GT(scored.value.sharpness, 0.0);
}

// ------------------------------------------------------------------ exposure agreement

TEST_F(FrameQuality, AFrameWithNothingToDisagreeWithAgrees) {
  EXPECT_DOUBLE_EQ(Burst({Checkerboard()}).back().quality.exposureAgreement, 1.0);
}

TEST_F(FrameQuality, FramesOfTheSameBrightnessAgree) {
  EXPECT_DOUBLE_EQ(Burst({Flat(128), Flat(128)}).back().quality.exposureAgreement, 1.0);
}

TEST_F(FrameQuality, AgreementIsTheAverageOverEverySibling) {
  const std::vector<Candidate> burst = Burst({Flat(100), Flat(130), Flat(160), Flat(100)});
  EXPECT_DOUBLE_EQ(burst.back().quality.meanLuma, 100.0);
  EXPECT_DOUBLE_EQ(burst.back().quality.exposureAgreement, 1.0 - 30.0 / 255.0);
}

TEST_F(FrameQuality, ASiblingIsNotReadAgain) {
  // Its frame is gone from the store, so only its score can say how bright it was.
  std::vector<Candidate> siblings = Burst({Flat(40)});
  ASSERT_TRUE(store.Forget(siblings.front().frame).ok());
  NodeContext context;
  context.siblings = siblings;

  const Result<QualityScore> scored = engine.Score(Flat(220), PoseSample{}, context);
  ASSERT_TRUE(scored.ok()) << scored.status.detail;
  EXPECT_DOUBLE_EQ(scored.value.exposureAgreement, 1.0 - 180.0 / 255.0);
}

TEST_F(FrameQuality, ASiblingWhoseBrightnessNobodyMeasuredIsNotCompared) {
  // One written down before brightness was: zero there is not black.
  const std::vector<Candidate> siblings{Scored(1, 900, 0)};
  NodeContext context;
  context.siblings = siblings;

  const Result<QualityScore> scored = engine.Score(Flat(220), PoseSample{}, context);
  ASSERT_TRUE(scored.ok()) << scored.status.detail;
  EXPECT_DOUBLE_EQ(scored.value.exposureAgreement, 1.0);
}

TEST_F(FrameQuality, ABgraFrameIsReadInItsOwnChannelOrder) {
  // The same picture in the two byte orders is as bright. Read as if it were RGBA, a blue BGRA frame
  // is weighed at 0.299 instead of 0.114, and looks two and a half times brighter than it is.
  const int32_t width = 32;
  const int32_t height = 32;
  const auto paint = [&](PixelFormat format, uint8_t r, uint8_t g, uint8_t b) {
    auto allocated = store.Allocate(width, height, format);
    EXPECT_TRUE(allocated.ok());
    auto pinned = store.Pin(allocated.value);
    EXPECT_TRUE(pinned.ok());
    for (size_t at = 0; at + 3 < pinned.value.size(); at += 4) {
      // Byte order, not colour order: BGRA puts blue first, so the same visual colour is written
      // with its components swapped.
      pinned.value[at] = format == PixelFormat::BGRA8 ? b : r;
      pinned.value[at + 1] = g;
      pinned.value[at + 2] = format == PixelFormat::BGRA8 ? r : b;
      pinned.value[at + 3] = 255;
    }
    EXPECT_TRUE(store.Release(allocated.value).ok());
    return allocated.value;
  };

  const FrameRef asRgba = paint(PixelFormat::RGBA8, 0, 0, 255);
  const FrameRef asBgra = paint(PixelFormat::BGRA8, 0, 0, 255);
  const std::vector<Candidate> both = Burst({asRgba, asBgra});
  EXPECT_DOUBLE_EQ(both[0].quality.meanLuma, both[1].quality.meanLuma)
      << "the same blue in two byte orders was read as two different brightnesses";
}

// ------------------------------------------------------------------ ranking

TEST_F(FrameQuality, RanksTheSharpestFirst) {
  EXPECT_EQ(Ranked(Burst({SoftCheckerboard(), Checkerboard()})), (std::vector<uint64_t>{2, 1}));
}

TEST_F(FrameQuality, AnExposureOutlierTakenFirstDoesNotRankFirst) {
  // Five takes of one picture, equally sharp, and the first at half as much exposure again.
  const std::vector<uint64_t> ranked =
      Ranked(Burst({Exposed(1.5), Exposed(1), Exposed(1), Exposed(1), Exposed(1)}));
  EXPECT_EQ(ranked, (std::vector<uint64_t>{2, 3, 4, 5, 1}));
}

TEST_F(FrameQuality, TheOrderTheyWereTakenInChangesNothing) {
  // Two equally sharp and two flat, so that agreement decides within each pair.
  std::vector<FrameRef> frames{Exposed(1), Exposed(1.5), Flat(80), Flat(70)};
  std::vector<uint64_t> bestFirst;
  for (const FrameRef& frame : frames) bestFirst.push_back(frame.id.value);
  const auto byId = [](const FrameRef& a, const FrameRef& b) { return a.id.value < b.id.value; };
  do {
    const std::vector<Candidate> burst = Burst(frames);
    std::vector<uint64_t> ranked;
    for (const uint64_t id : Ranked(burst)) ranked.push_back(burst[id - 1].frame.id.value);
    EXPECT_EQ(ranked, bestFirst) << "with frame " << frames.front().id.value << " taken first";
  } while (std::next_permutation(frames.begin(), frames.end(), byId));
}

TEST_F(FrameQuality, NeitherABrighterSmearNorADarkFramesNoiseIsDetail) {
  // A sharp frame, one smeared at half as much exposure again, and one so dark that what it holds is
  // mostly noise. Again with half the light on all three, since a dim room is no reason to choose
  // otherwise.
  for (const double light : {1.0, 0.5}) {
    const double squared = light * light;
    EXPECT_EQ(Ranked({Scored(1, 763 * squared, 150 * light), Scored(2, 130 * squared, 30 * light),
                      Scored(3, 687 * squared, 100 * light)}),
              (std::vector<uint64_t>{3, 1, 2}))
        << "in light " << light;
  }
}

TEST_F(FrameQuality, AFrameTakenWhileTurningRanksBelowOneHeldStill) {
  EXPECT_EQ(Ranked({Scored(1, 700, 100, -0.5), Scored(2, 700, 100, 0.01)}),
            (std::vector<uint64_t>{2, 1}));
  // Also where chance gave it a little more detail.
  EXPECT_EQ(Ranked({Scored(1, 735, 100, 0.5), Scored(2, 700, 100, 0.01)}),
            (std::vector<uint64_t>{2, 1}));
}

TEST_F(FrameQuality, AHandsTremorDoesNotOutweighASharperFrame) {
  EXPECT_EQ(Ranked({Scored(1, 700, 100, 0.01), Scored(2, 770, 100, 0.05)}),
            (std::vector<uint64_t>{2, 1}));
}

TEST_F(FrameQuality, ATurnRateNobodyMeasuredIsTakenToBeUsual) {
  // A reading can come without a rate in the middle of a burst. It does not say the phone was still.
  EXPECT_EQ(Ranked({Scored(1, 580, 100), Scored(2, 770, 100, 0.3)}), (std::vector<uint64_t>{2, 1}));
  EXPECT_EQ(Ranked({Scored(1, 700, 100, 0.01), Scored(2, 700, 100), Scored(3, 700, 100, 0.5)}),
            (std::vector<uint64_t>{1, 2, 3}));
}

TEST_F(FrameQuality, ABlackFrameRanksLast) {
  // However still the phone was held for it, and however much another photo is smeared.
  for (const double smear : {0.2, 0.27, 0.5, 5.0}) {
    EXPECT_EQ(Ranked({Scored(1, 0, 0, 0.01), Scored(2, 40, 100, smear), Scored(3, 400, 100, 0.01),
                      Scored(4, 400, 100, 0.01), Scored(5, 400, 100, 0.01)}),
              (std::vector<uint64_t>{3, 4, 5, 2, 1}))
        << "smeared at " << smear << " rad/s";
  }
  // Beside photos written down before brightness was measured there is none to go by.
  EXPECT_EQ(Ranked({Scored(1, 0, 0), Scored(2, 100, 0), Scored(3, 900, 0)}),
            (std::vector<uint64_t>{3, 2, 1}));
}

TEST_F(FrameQuality, ABrightnessNobodyMeasuredIsTakenToBeUsual) {
  // A cell from an older document, taken again: its frame is judged beside the new ones, neither
  // ahead of them nor behind.
  EXPECT_EQ(Ranked({Scored(1, 700, 90), Scored(2, 800, 0), Scored(3, 900, 90)}),
            (std::vector<uint64_t>{3, 2, 1}));
  // And with no brightness at all, sharpness alone.
  EXPECT_EQ(Ranked({Scored(1, 700, 0), Scored(2, 800, 0)}), (std::vector<uint64_t>{2, 1}));
}

TEST_F(FrameQuality, RankingIsAPermutationOfWhatItWasGiven) {
  // Not a filter. A ranking that dropped a candidate would silently shrink the evidence pool the
  // retake feature is built on, and one that invented an id would name a frame nothing holds.
  std::vector<Candidate> candidates;
  for (uint64_t id = 1; id <= 5; ++id) {
    const double step = static_cast<double>(id);
    candidates.push_back(Scored(id, step * 1.5, 50 + step * 20));
  }
  std::vector<uint64_t> got = Ranked(candidates);
  std::sort(got.begin(), got.end());
  EXPECT_EQ(got, (std::vector<uint64_t>{1, 2, 3, 4, 5}));
}

TEST_F(FrameQuality, TiesBreakOnIdentitySoTheSameCandidatesBuildTheSameSphere) {
  EXPECT_EQ(Ranked({Scored(7, 4, 128), Scored(3, 4, 128), Scored(5, 4, 128)}),
            (std::vector<uint64_t>{3, 5, 7}));
}

TEST_F(FrameQuality, ThePolicyDecidesWhatBestMeans) {
  // One is the sharpest, one was held still, and one is nearest to the others in brightness.
  const std::vector<Candidate> candidates{Scored(1, 4000, 200, 1.0), Scored(2, 100, 100, 0.01),
                                          Scored(3, 100, 110, 1.0)};
  SelectionPolicy nothing;
  nothing.weightSharpness = nothing.weightExposure = nothing.weightStillness = 0;

  SelectionPolicy sharpness = nothing;
  sharpness.weightSharpness = 1;
  EXPECT_EQ(Ranked(candidates, sharpness).front(), 1u);
  SelectionPolicy stillness = nothing;
  stillness.weightStillness = 1;
  EXPECT_EQ(Ranked(candidates, stillness).front(), 2u);
  SelectionPolicy exposure = nothing;
  exposure.weightExposure = 1;
  EXPECT_EQ(Ranked(candidates, exposure).front(), 3u);
}

TEST_F(FrameQuality, SharpnessIsWeighedAgainstExposureRatherThanDrowningIt) {
  // Sharpness runs into the thousands and agreement is a fraction, so weighing them as they come
  // would let the units decide. The first is a little sharper for its brightness and stands alone in
  // it, which shows as a seam.
  EXPECT_EQ(Ranked({Scored(1, 6250, 250), Scored(2, 1250, 50), Scored(3, 1250, 50),
                    Scored(4, 1250, 50)}),
            (std::vector<uint64_t>{2, 3, 4, 1}));
}

TEST_F(FrameQuality, AFrameRefThatLiesAboutItsSizeIsRefusedRatherThanRead) {
  // A handle is the caller's claim, and after a reload it is what a document says. Only the store
  // knows how much there is to read.
  const FrameRef real = Flat(128);

  for (const auto& [label, lying] : {
           std::pair{"width", Claiming(real, kWidth * 8, kHeight, 0)},
           std::pair{"height", Claiming(real, kWidth, kHeight * 8, 0)},
           std::pair{"stride", Claiming(real, kWidth, kHeight, kWidth * 4 * 8)},
           std::pair{"everything", Claiming(real, 4096, 4096, 16384)},
       }) {
    auto scored = engine.Score(lying, PoseSample{}, NodeContext{});
    EXPECT_FALSE(scored.ok()) << "a frame claiming more " << label << " than it has was read";
    if (!scored.ok()) {
      EXPECT_EQ(scored.status.code, StatusCode::InvalidArgument) << label;
    }
  }
}

TEST_F(FrameQuality, AStrideNarrowerThanARowIsRefused) {
  // It reads inside the allocation, so a bounds check alone lets it past, and what it scores is a
  // shear of the picture.
  auto scored = engine.Score(Claiming(Flat(128), kWidth, kHeight, kWidth * 4 - 4),
                             PoseSample{}, NodeContext{});
  EXPECT_FALSE(scored.ok());
  if (!scored.ok()) {
    EXPECT_EQ(scored.status.code, StatusCode::InvalidArgument);
  }
}

TEST_F(FrameQuality, RankingNothingIsNotAFailure) {
  // A cell with no candidates is a cell nobody has captured yet, which the manager asks about
  // routinely. Refusing would make "empty" and "broken" the same answer.
  EXPECT_TRUE(Ranked({}).empty());
}

}  // namespace
}  // namespace sphanorama
