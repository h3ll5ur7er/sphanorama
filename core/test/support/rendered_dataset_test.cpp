#include "support/rendered_dataset.h"

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>

namespace sphanorama::test {
namespace {

/**
 * The quoting survives a real shell, not a shell we imagine.
 *
 * **Asserted by running one**, because the failure being guarded against is the shell's parse and
 * not the string's contents — a test comparing `Quoted(x)` against an expected literal would pass
 * for an escape that `sh` reads differently from the author. `printf %s` writes the argument back
 * with nothing added, so what comes out is exactly what the shell decided the argument was.
 */
TEST(ShellQuoting, APathWithAnApostropheReachesTheCommandIntact) {
  const std::string awkward = "/home/o'brien/my repo/$(touch pwned)/`id`; rm -rf x";
  const std::string command = "printf %s " + Quoted(awkward);
  std::FILE* pipe = ::popen(command.c_str(), "r");
  ASSERT_NE(pipe, nullptr);
  std::string seen;
  char chunk[256];
  while (std::fgets(chunk, sizeof(chunk), pipe) != nullptr) seen += chunk;
  ASSERT_EQ(::pclose(pipe), 0);
  EXPECT_EQ(seen, awkward);
}

// What `CanMeasure` does to the test that calls it, caught before it reaches this one.
std::optional<testing::TestPartResult> Verdict(const Rendered& rendered, const char* required) {
  const char* held = std::getenv("SPHANORAMA_REQUIRE_ACCURACY");
  const std::optional<std::string> restored = held ? std::optional<std::string>(held) : std::nullopt;
  if (required != nullptr) {
    ::setenv("SPHANORAMA_REQUIRE_ACCURACY", required, 1);
  } else {
    ::unsetenv("SPHANORAMA_REQUIRE_ACCURACY");
  }
  testing::TestPartResultArray verdicts;
  bool can = false;
  {
    testing::ScopedFakeTestPartResultReporter caught(&verdicts);
    can = CanMeasure(rendered);
  }
  if (restored) {
    ::setenv("SPHANORAMA_REQUIRE_ACCURACY", restored->c_str(), 1);
  } else {
    ::unsetenv("SPHANORAMA_REQUIRE_ACCURACY");
  }
  EXPECT_EQ(can, verdicts.size() == 0);
  if (verdicts.size() == 0) return std::nullopt;
  return verdicts.GetTestPartResult(0);
}

TEST(CanMeasure, SkipsWhatCouldNotBeRenderedUnlessItIsRequired) {
  // A ring of no frames, which the renderer refuses where there is one and the shell where there
  // is not.
  const Rendered nothing(0, 640, 480, World::Checkerboard);
  ASSERT_FALSE(nothing.ok());

  for (const char* optional : {static_cast<const char*>(nullptr), "", "0"}) {
    const auto verdict = Verdict(nothing, optional);
    ASSERT_TRUE(verdict.has_value());
    EXPECT_TRUE(verdict->skipped()) << verdict->message();
  }
  const auto required = Verdict(nothing, "1");
  ASSERT_TRUE(required.has_value());
  EXPECT_TRUE(required->fatally_failed()) << required->message();
}

}  // namespace
}  // namespace sphanorama::test
