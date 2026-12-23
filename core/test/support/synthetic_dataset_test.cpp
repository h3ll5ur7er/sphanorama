// The loader is read against a dataset the renderer itself wrote and this repository commits, so it
// is held to the format and not to its author's idea of it (ADR 0053). What is asked of it is what
// would make a measurement wrong: a number in the wrong field, a pixel out of place, or a file that
// is not what it claims taken for one that is.
#include "support/synthetic_dataset.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "resource_access/frame_store_access/memory_frame_store_access.h"

namespace sphanorama {
namespace {

namespace fs = std::filesystem;

const fs::path kFixture = fs::path(SPHANORAMA_TEST_DATA_DIR) / "synthetic-ring-4";
constexpr size_t kPayloadBytes = 48 * 36 * 3;

std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in.good()) << path;
  return {std::istreambuf_iterator<char>(in), {}};
}

void Write(const fs::path& path, const std::string& bytes) {
  std::ofstream(path, std::ios::binary | std::ios::trunc) << bytes;
}

// The fixture's text with one piece of it changed. The piece has to be there, or the test damages
// nothing and passes for a reason of its own.
std::string With(std::string text, const std::string& piece, const std::string& instead) {
  const size_t at = text.find(piece);
  EXPECT_NE(at, std::string::npos) << piece;
  return at == std::string::npos ? text : text.replace(at, piece.size(), instead);
}

class SyntheticDatasetLoader : public ::testing::Test {
 protected:
  // A copy of the fixture to damage.
  void SetUp() override {
    std::string name = (fs::temp_directory_path() / "sphanorama-dataset-XXXXXX").string();
    ASSERT_NE(::mkdtemp(name.data()), nullptr);
    scratch_ = name;
    for (const auto& entry : fs::directory_iterator(kFixture)) {
      fs::copy(entry.path(), scratch_ / entry.path().filename());
    }
  }
  void TearDown() override {
    std::error_code ignored;
    fs::remove_all(scratch_, ignored);
  }

  void ExpectPixels(const FrameRef& frame, const std::string& rgb) {
    ASSERT_EQ(frame.format, PixelFormat::RGBA8);
    ASSERT_EQ(rgb.size(), static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height) * 3);
    const Result<std::span<uint8_t>> pinned = store_.Pin(frame);
    ASSERT_TRUE(pinned.ok()) << pinned.status.detail;
    int wrong = 0;
    size_t at = 0;
    for (int32_t y = 0; y < frame.height; ++y) {
      const uint8_t* pixel = pinned.value.data() + static_cast<size_t>(y) * frame.stride;
      for (int32_t x = 0; x < frame.width; ++x, pixel += 4) {
        for (int c = 0; c < 3; ++c) wrong += pixel[c] != static_cast<uint8_t>(rgb[at++]);
        wrong += pixel[3] != 255;
      }
    }
    EXPECT_EQ(wrong, 0);
    EXPECT_TRUE(store_.Release(frame).ok());
  }

  fs::path scratch_;
  MemoryFrameStoreAccess store_{1 << 24};
};

TEST_F(SyntheticDatasetLoader, ReadsBackWhatTheRendererWrote) {
  const Result<SyntheticDataset> loaded = LoadSyntheticDataset(store_, kFixture.string());
  ASSERT_TRUE(loaded.ok()) << loaded.status.detail;
  EXPECT_DOUBLE_EQ(loaded.value.lens.fx, 36.95675913154999);
  EXPECT_DOUBLE_EQ(loaded.value.lens.fy, 38.60112456917206);
  EXPECT_FALSE(loaded.value.lens.estimated);

  // A quarter turn about +y a frame. The last is written with a negative scalar part, and stays so.
  const double half = 0.7071067811865476;
  const std::vector<Quat> expected = {{1, 0, 0, 0}, {half, 0, half, 0}, {0, 0, 1, 0},
                                      {-half, 0, half, 0}};
  ASSERT_EQ(loaded.value.frames.size(), expected.size());
  for (size_t i = 0; i < expected.size(); ++i) {
    const auto& [frame, turn] = loaded.value.frames[i];
    EXPECT_NEAR(turn.w, expected[i].w, 1e-9) << i;
    EXPECT_NEAR(turn.x, expected[i].x, 1e-9) << i;
    EXPECT_NEAR(turn.y, expected[i].y, 1e-9) << i;
    EXPECT_NEAR(turn.z, expected[i].z, 1e-9) << i;
    EXPECT_EQ(frame.width, 48);
    EXPECT_EQ(frame.height, 36);
    const std::string file = Read(kFixture / ("frame_000" + std::to_string(i) + ".ppm"));
    ExpectPixels(frame, file.substr(file.size() - kPayloadBytes));
  }
}

// Every number different and none of them zero: the fixture's lens has no distortion and its ring
// turns about one axis, so it cannot tell a field from its neighbour or from a default.
TEST_F(SyntheticDatasetLoader, PutsEveryNumberInTheFieldItIsNamedFor) {
  Write(scratch_ / "truth.json", R"({
    "convention": {"rotation": "device -> world, unit quaternion, matching sphanorama::Quat"},
    "intrinsics": {"fx": 11.5, "fy": 22.5, "cx": 33.5, "cy": 44.5, "k1": 0.11, "k2": 0.22,
                   "k3": 0.33, "p1": 0.44, "p2": 0.55, "width": 48, "height": 36},
    "frames": [{"file": "frame_0002.ppm",
                "rotation": {"w": -0.18257418583505536, "x": 0.3651483716701107,
                             "y": -0.5477225575051661, "z": 0.7302967433402214}}]})");
  const Result<SyntheticDataset> loaded = LoadSyntheticDataset(store_, scratch_.string());
  ASSERT_TRUE(loaded.ok()) << loaded.status.detail;
  const Intrinsics& lens = loaded.value.lens;
  EXPECT_DOUBLE_EQ(lens.fx, 11.5);
  EXPECT_DOUBLE_EQ(lens.fy, 22.5);
  EXPECT_DOUBLE_EQ(lens.cx, 33.5);
  EXPECT_DOUBLE_EQ(lens.cy, 44.5);
  EXPECT_DOUBLE_EQ(lens.k1, 0.11);
  EXPECT_DOUBLE_EQ(lens.k2, 0.22);
  EXPECT_DOUBLE_EQ(lens.k3, 0.33);
  EXPECT_DOUBLE_EQ(lens.p1, 0.44);
  EXPECT_DOUBLE_EQ(lens.p2, 0.55);
  EXPECT_EQ(lens.width, 48);
  EXPECT_EQ(lens.height, 36);
  ASSERT_EQ(loaded.value.frames.size(), 1u);
  const auto& [frame, turn] = loaded.value.frames[0];
  EXPECT_DOUBLE_EQ(turn.w, -0.18257418583505536);
  EXPECT_DOUBLE_EQ(turn.x, 0.3651483716701107);
  EXPECT_DOUBLE_EQ(turn.y, -0.5477225575051661);
  EXPECT_DOUBLE_EQ(turn.z, 0.7302967433402214);
  const std::string named = Read(kFixture / "frame_0002.ppm");
  ExpectPixels(frame, named.substr(named.size() - kPayloadBytes));
}

TEST_F(SyntheticDatasetLoader, RefusesTruthThatDoesNotSayWhatAMeasurementNeeds) {
  const std::string truth = Read(kFixture / "truth.json");
  const struct {
    const char* what;
    std::string text;
    const char* says;
  } cases[] = {
      {"no JSON", "a ring of four frames", "truth.json is not readable"},
      {"cut short", truth.substr(0, truth.size() / 2), "truth.json is not readable"},
      {"no lens", With(truth, "\"intrinsics\"", "\"optics\""), "intrinsics.fx"},
      {"a lens with no k3", With(truth, "\"k3\"", "\"k4\""), "intrinsics.k3"},
      {"a width in words", With(truth, "\"width\": 48", "\"width\": \"48\""), "intrinsics.width"},
      {"an infinite centre", With(truth, "\"cx\": 24.0", "\"cx\": 1e400"), "intrinsics.cx"},
      {"no width", With(truth, "\"width\": 48", "\"width\": 0"), "no pixels"},
      {"rotations the other way", With(truth, "device -> world", "world -> device"), "convention"},
      {"no word on rotations", With(truth, "\"convention\"", "\"notes\""), "convention"},
      {"no frames", With(truth, "\"frames\"", "\"shots\""), "no frames"},
      {"an empty list of frames", truth.substr(0, truth.find("\"frames\"")) + "\"frames\": []}",
       "no frames"},
      {"a frame with no file", With(truth, "\"file\"", "\"name\""), "no file"},
      {"a frame with no rotation", With(truth, "\"rotation\": {", "\"turn\": {"), "number for w"},
      {"a rotation with no y", With(truth, "\"y\": 0.0", "\"v\": 0.0"), "number for y"},
      {"a rotation of zeros", With(truth, "\"w\": 1.0", "\"w\": 0.0"), "norm 0.0"},
      {"a rotation not quite unit", With(truth, "\"w\": 1.0", "\"w\": 1.00001"), "norm 1.00001"},
  };
  for (const auto& damaged : cases) {
    SCOPED_TRACE(damaged.what);
    Write(scratch_ / "truth.json", damaged.text);
    const Result<SyntheticDataset> loaded = LoadSyntheticDataset(store_, scratch_.string());
    EXPECT_EQ(loaded.status.code, StatusCode::InvalidArgument);
    EXPECT_NE(loaded.status.detail.find(damaged.says), std::string::npos) << loaded.status.detail;
  }
}

TEST_F(SyntheticDatasetLoader, RefusesAFrameFileThatIsNotTheOneDescribed) {
  const std::string file = Read(kFixture / "frame_0003.ppm");
  const std::string pixels = file.substr(file.size() - kPayloadBytes);
  const struct {
    const char* what;
    std::string bytes;
    const char* says;
  } cases[] = {
      {"empty", "", "not 8-bit P6"},
      {"grey", "P5\n48 36\n255\n" + pixels, "not 8-bit P6"},
      {"two bytes a sample", "P6\n48 36\n65535\n" + pixels + pixels, "not 8-bit P6"},
      {"another shape", "P6\n36 48\n255\n" + pixels, "36x48 and should be 48x36"},
      {"a pixel short", file.substr(0, file.size() - 3), "does not hold the pixels"},
      {"a pixel over", file + "\n\n\n", "does not hold the pixels"},
  };
  for (const auto& damaged : cases) {
    SCOPED_TRACE(damaged.what);
    Write(scratch_ / "frame_0003.ppm", damaged.bytes);
    const Result<SyntheticDataset> loaded = LoadSyntheticDataset(store_, scratch_.string());
    EXPECT_EQ(loaded.status.code, StatusCode::InvalidArgument);
    EXPECT_NE(loaded.status.detail.find(damaged.says), std::string::npos) << loaded.status.detail;
  }
}

TEST_F(SyntheticDatasetLoader, SaysWhichFileIsMissing) {
  fs::remove(scratch_ / "frame_0003.ppm");
  Result<SyntheticDataset> loaded = LoadSyntheticDataset(store_, scratch_.string());
  EXPECT_EQ(loaded.status.code, StatusCode::NotFound);
  EXPECT_NE(loaded.status.detail.find("frame_0003.ppm"), std::string::npos) << loaded.status.detail;

  fs::remove(scratch_ / "truth.json");
  loaded = LoadSyntheticDataset(store_, scratch_.string());
  EXPECT_EQ(loaded.status.code, StatusCode::NotFound);
  EXPECT_NE(loaded.status.detail.find("truth.json"), std::string::npos) << loaded.status.detail;
}

TEST_F(SyntheticDatasetLoader, ReadsTheReferenceOnlyAtTheSizeAskedFor) {
  EXPECT_EQ(LoadSyntheticReference(store_, scratch_.string(), 4, 2).status.code,
            StatusCode::NotFound);
  std::string pixels;
  for (int i = 0; i < 4 * 2 * 3; ++i) pixels.push_back(static_cast<char>(i * 7));
  Write(scratch_ / "reference.ppm", "P6\n4 2\n255\n" + pixels);
  const Result<FrameRef> read = LoadSyntheticReference(store_, scratch_.string(), 4, 2);
  ASSERT_TRUE(read.ok()) << read.status.detail;
  ExpectPixels(read.value, pixels);
  EXPECT_EQ(LoadSyntheticReference(store_, scratch_.string(), 2, 4).status.code,
            StatusCode::InvalidArgument);
}

}  // namespace
}  // namespace sphanorama
