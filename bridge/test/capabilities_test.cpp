// What the probe says that this build can do where it runs. The one that ships has no threads (ADR 0088),
// and a browser without cross-origin isolation has no SharedArrayBuffer to give any.
#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "capabilities.h"
#include "module.h"
#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/fake_spill_sink.h"

extern "C" int32_t sph_photo_bytes_per_megapixel();

namespace sphanorama::bridge {
namespace {

TEST(ProbeRuntime, ReportsNoThreadsWithoutCrossOriginIsolation) {
  // As on GitHub Pages, which cannot send the COOP and COEP headers.
  const auto caps = ProbeRuntime(8, /*crossOriginIsolated=*/false);
  EXPECT_FALSE(caps.threads);
  EXPECT_FALSE(caps.sharedMemory);
  EXPECT_EQ(caps.hardwareConcurrency, 0);
}

TEST(ProbeRuntime, ReportsNoThreadsOnASingleCoreDevice) {
  const auto caps = ProbeRuntime(1, /*crossOriginIsolated=*/true);
  EXPECT_FALSE(caps.threads);
}

TEST(ProbeRuntime, AnswersFromTheBuildItIsIn) {
  const auto caps = ProbeRuntime(16, /*crossOriginIsolated=*/true);
#if defined(__EMSCRIPTEN_PTHREADS__)
  EXPECT_TRUE(caps.threads);
  EXPECT_EQ(caps.hardwareConcurrency, 16);
#else
  // What this build can use, and not what the machine offers.
  EXPECT_FALSE(caps.threads);
  EXPECT_EQ(caps.hardwareConcurrency, 0);
#endif
}

TEST(ProbeRuntime, ConcurrencyIsZeroWheneverThreadsAreUnavailable) {
  for (const bool isolated : {false, true}) {
    const auto caps = ProbeRuntime(4, isolated);
    if (!caps.threads) {
      EXPECT_EQ(caps.hardwareConcurrency, 0);
    }
  }
}

// The module says the order of its own fields, so that the page has no copy of it that could come to differ
// and read wrong values.
TEST(ProbeFieldNames, EveryFieldHasAName) {
  const int32_t count = sph_probe_field_count();
  ASSERT_GT(count, 0);
  for (int32_t i = 0; i < count; ++i) {
    const char* name = sph_probe_field_name(i);
    ASSERT_NE(name, nullptr) << "field " << i;
    EXPECT_GT(std::string(name).size(), 0u) << "field " << i;
  }
}

TEST(ProbeFieldNames, NamesAreDistinct) {
  std::set<std::string> names;
  for (int32_t i = 0; i < sph_probe_field_count(); ++i) {
    names.insert(sph_probe_field_name(i));
  }
  EXPECT_EQ(static_cast<int32_t>(names.size()), sph_probe_field_count());
}

TEST(ProbeFieldNames, OutOfRangeIndexReturnsNullRatherThanReadingPastTheTable) {
  EXPECT_EQ(sph_probe_field_name(-1), nullptr);
  EXPECT_EQ(sph_probe_field_name(sph_probe_field_count()), nullptr);
  EXPECT_EQ(sph_probe_field_name(9999), nullptr);
}

TEST(ProbeRuntimeAbi, WritesEveryFieldAndReportsSuccess) {
  std::vector<int32_t> out(static_cast<size_t>(sph_probe_field_count()), -1);
  ASSERT_EQ(sph_probe_runtime(4, 0, out.data()), 0);
  for (const int32_t value : out) EXPECT_NE(value, -1);
}

TEST(ProbeRuntimeAbi, RefusesANullBufferRatherThanWritingThroughIt) {
  EXPECT_NE(sph_probe_runtime(4, 0, nullptr), 0);
}

TEST(ProbeRuntimeAbi, FieldNamesMatchWhatTheProbeReports) {
  std::vector<int32_t> out(static_cast<size_t>(sph_probe_field_count()), 0);
  ASSERT_EQ(sph_probe_runtime(8, 0, out.data()), 0);

  std::map<std::string, int32_t> decoded;
  for (int32_t i = 0; i < sph_probe_field_count(); ++i) {
    decoded[sph_probe_field_name(i)] = out[static_cast<size_t>(i)];
  }
  const auto caps = ProbeRuntime(8, false);
  EXPECT_EQ(decoded.at("threads"), caps.threads ? 1 : 0);
  EXPECT_EQ(decoded.at("sharedMemory"), caps.sharedMemory ? 1 : 0);
  EXPECT_EQ(decoded.at("simd"), caps.simd ? 1 : 0);
  EXPECT_EQ(decoded.at("hardwareConcurrency"), caps.hardwareConcurrency);
}

// The page works out from it how much room a capture needs, before the first photo is taken.
TEST(PhotoBytesPerMegapixel, IsWhatTheFrameStoreMakesOfAPhoto) {
  FakeSpillSink sink;
  MemoryFrameStoreAccess store{5'000'000, &sink};
  const FrameRef photo = store.Allocate(1000, 1000, PixelFormat::RGBA8).value;
  const Result<std::span<uint8_t>> pixels = store.Pin(photo);
  ASSERT_TRUE(pixels.ok()) << pixels.status.detail;
  std::fill(pixels.value.begin(), pixels.value.end(), uint8_t{255});
  ASSERT_TRUE(store.Release(photo).ok());
  ASSERT_TRUE(store.Demote(photo, Residency::Spilled).ok());

  EXPECT_EQ(static_cast<size_t>(sph_photo_bytes_per_megapixel()), sink.Held(photo.id.value).size());
}

}  // namespace
}  // namespace sphanorama::bridge
