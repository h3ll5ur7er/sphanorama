// A `FrameRef` is a value its caller fills in, so every engine that reads one may be handed a lie. They
// are asked together here, because they are only safe while they agree.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "engines/composition_engine/nearest_centre_composition_engine.h"
#include "engines/frame_preview_engine/box_frame_preview_engine.h"
#include "engines/frame_quality_engine/sharpness_frame_quality_engine.h"
#include "engines/registration_engine/feature_registration_engine.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/whole_preview.h"
#include "utilities/camera_model.h"

namespace sphanorama {
namespace {

constexpr int32_t kEdge = 128;
constexpr int32_t kLargest = std::numeric_limits<int32_t>::max();

struct Lie {
  const char* name;
  StatusCode refused;
  std::function<void(FrameRef&)> tell;
};

const std::vector<Lie> kLies = {
    {"a frame the store never had", StatusCode::NotFound,
     [](FrameRef& f) { f.id = FrameId{999999}; }},
    {"compressed bytes", StatusCode::Unsupported,
     [](FrameRef& f) { f.format = PixelFormat::EncodedJpeg; }},
    {"no width", StatusCode::InvalidArgument, [](FrameRef& f) { f.width = 0; }},
    {"a height below nothing", StatusCode::InvalidArgument, [](FrameRef& f) { f.height = -1; }},
    {"no stride", StatusCode::InvalidArgument, [](FrameRef& f) { f.stride = 0; }},
    {"rows that overlap", StatusCode::InvalidArgument, [](FrameRef& f) { f.stride -= 1; }},
    {"a row more than there is", StatusCode::InvalidArgument, [](FrameRef& f) { f.height += 1; }},
    {"rows further apart than they are", StatusCode::InvalidArgument,
     [](FrameRef& f) { f.stride += 1; }},
    {"more rows than can be counted in bytes", StatusCode::InvalidArgument,
     [](FrameRef& f) {
       f.height = kLargest;
       f.stride = kLargest;
     }},
    {"one row longer than the frame", StatusCode::InvalidArgument,
     [](FrameRef& f) {
       const int32_t pixel = f.stride / f.width;
       f.width = 400000;
       f.height = 1;
       f.stride = f.width * pixel;
     }},
};

// Chroma follows the picture in the same bytes, so reading it as picture stays in bounds and no
// sanitizer sees it.
const std::vector<Lie> kPlanarLies = {
    {"chroma counted as picture", StatusCode::InvalidArgument,
     [](FrameRef& f) { f.height += f.height / 2; }},
    {"chroma behind a narrower width", StatusCode::InvalidArgument,
     [](FrameRef& f) {
       f.width = f.width * 5 / 8;
       f.height += f.height / 2;
     }},
};

// One engine, a frame of its own that it can read, and what it says to any handle of that frame.
class Reader {
 public:
  virtual ~Reader() = default;
  virtual FrameRef Frame() { return Textured(PixelFormat::RGBA8); }
  virtual Status Read(const FrameRef& handle) = 0;

  void RefusesEach(const std::vector<Lie>& lies, const FrameRef& frame) {
    for (const Lie& lie : lies) {
      FrameRef handle = frame;
      lie.tell(handle);
      const Status refused = Read(handle);
      EXPECT_EQ(refused.code, lie.refused) << lie.name << ": " << refused.detail;
      EXPECT_EQ(store.ResidencyOf(frame).value, Residency::HeapEncoded)
          << lie.name << " left the frame pinned";
    }
    // And the truth is read, by the engine that refused all of those.
    const Status read = Read(frame);
    EXPECT_TRUE(read.ok()) << read.detail;
    EXPECT_EQ(store.ResidencyOf(frame).value, Residency::HeapEncoded);
  }

  FrameRef Textured(PixelFormat format) {
    const Result<FrameRef> frame = store.Allocate(kEdge, kEdge, format);
    EXPECT_TRUE(frame.ok()) << frame.status.detail;
    const Result<std::span<uint8_t>> bytes = store.Pin(frame.value);
    uint32_t noise = 7;
    for (uint8_t& byte : bytes.value) {
      noise = noise * 1664525u + 1013904223u;
      byte = static_cast<uint8_t>(noise >> 24);
    }
    EXPECT_TRUE(store.Release(frame.value).ok());
    return frame.value;
  }

 protected:
  MemoryFrameStoreAccess store{1 << 24};
};

class Scoring final : public Reader {
  Status Read(const FrameRef& handle) override {
    return SharpnessFrameQualityEngine{store}.Score(handle, PoseSample{}, NodeContext{}).status;
  }
};

class Reducing final : public Reader {
  Status Read(const FrameRef& handle) override {
    return BoxFramePreviewEngine{store}.Reduce(handle, 16).status;
  }
};

class Extracting final : public Reader {
  Status Read(const FrameRef& handle) override {
    return FeatureRegistrationEngine{store, FeatureDetector::Orb}.ExtractFeatures(handle).status;
  }
};

class Matching : public Reader {
 public:
  explicit Matching(FrameRef FeatureSet::*rows) : rows_(rows) {}

 private:
  FrameRef Frame() override {
    const Result<FeatureSet> set = engine_.ExtractFeatures(Textured(PixelFormat::RGBA8));
    EXPECT_TRUE(set.ok()) << set.status.detail;
    EXPECT_GT(set.value.count, 0);
    set_ = set.value;
    return set_.*rows_;
  }
  Status Read(const FrameRef& handle) override {
    FeatureSet told = set_;
    told.*rows_ = handle;
    const Intrinsics lens = LensFromFieldOfView(66.0, 66.0, kEdge, kEdge);
    return engine_.EstimatePairwise(set_, told, Quat{1, 0, 0, 0}, lens).status;
  }

  FeatureRegistrationEngine engine_{store, FeatureDetector::Orb};
  FrameRef FeatureSet::*rows_;
  FeatureSet set_;
};

class Composing final : public Reader {
  Status Read(const FrameRef& handle) override {
    GlobalSolution solution;
    solution.frames = {handle.id};
    solution.rotations = {Quat{1, 0, 0, 0}};
    // The lens of the frame the handle describes, so that the shape is not refused as the lens's.
    solution.intrinsics = LensFromFieldOfView(66.0, 66.0, std::max(handle.width, 1),
                                              std::max(handle.height, 1));
    NearestCentreCompositionEngine engine{store};
    const Result<FrameRef> preview = WholePreview(engine, store, solution, std::vector{handle}, 64);
    if (preview.ok()) {
      EXPECT_TRUE(store.Forget(preview.value).ok());
    }
    return preview.status;
  }
};

struct Named {
  const char* name;
  std::function<std::unique_ptr<Reader>()> make;
};

class EveryReader : public ::testing::TestWithParam<Named> {};

TEST_P(EveryReader, RefusesALyingHandleTheSameWayAndLetsGoOfTheFrame) {
  const std::unique_ptr<Reader> reader = GetParam().make();
  reader->RefusesEach(kLies, reader->Frame());
}

INSTANTIATE_TEST_SUITE_P(
    Frames, EveryReader,
    ::testing::Values(Named{"Scoring", [] { return std::make_unique<Scoring>(); }},
                      Named{"Reducing", [] { return std::make_unique<Reducing>(); }},
                      Named{"Extracting", [] { return std::make_unique<Extracting>(); }},
                      Named{"MatchingDescriptors",
                            [] { return std::make_unique<Matching>(&FeatureSet::descriptors); }},
                      Named{"MatchingKeypoints",
                            [] { return std::make_unique<Matching>(&FeatureSet::keypoints); }},
                      Named{"Composing", [] { return std::make_unique<Composing>(); }}),
    [](const auto& tested) { return std::string(tested.param.name); });

TEST(PlanarFrames, AreReadAsFarAsTheirPictureAndNoFurther) {
  for (const PixelFormat format : {PixelFormat::NV12, PixelFormat::I420}) {
    Scoring scoring;
    scoring.RefusesEach(kPlanarLies, scoring.Textured(format));
    Extracting extracting;
    extracting.RefusesEach(kPlanarLies, extracting.Textured(format));
  }
}

}  // namespace
}  // namespace sphanorama
