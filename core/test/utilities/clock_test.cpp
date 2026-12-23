// Time is injected rather than called directly so that burst intervals and dwells are
// deterministic under test.
#include <gtest/gtest.h>

#include <limits>

#include "support/manual_clock.h"
#include "utilities/clock.h"

namespace sphanorama {
namespace {

TEST(SystemClock, MonotonicTimeNeverGoesBackwards) {
  SystemClock clock;
  const int64_t a = clock.MonotonicNs();
  const int64_t b = clock.MonotonicNs();
  EXPECT_GE(b, a);
}

TEST(ManualClock, StartsAtZeroAndOnlyMovesWhenTold) {
  ManualClock clock;
  EXPECT_EQ(clock.MonotonicNs(), 0);
  EXPECT_EQ(clock.MonotonicNs(), 0);
  clock.AdvanceMs(5);
  EXPECT_EQ(clock.MonotonicNs(), 5'000'000);
  clock.AdvanceMs(-5);
  EXPECT_EQ(clock.MonotonicNs(), 5'000'000);
}

TEST(ManualClock, IgnoresAStepItCannotRepresentAndTakesTheLargestItCan) {
  constexpr int64_t kLargestMs = std::numeric_limits<int64_t>::max() / 1'000'000;
  ManualClock clock;
  clock.AdvanceMs(std::numeric_limits<int64_t>::max());
  clock.AdvanceMs(kLargestMs + 1);
  EXPECT_EQ(clock.MonotonicNs(), 0);

  clock.AdvanceMs(kLargestMs);
  EXPECT_EQ(clock.MonotonicNs(), kLargestMs * 1'000'000);
  // Small enough to convert and still too large to add.
  clock.AdvanceMs(1);
  clock.AdvanceMs(kLargestMs);
  EXPECT_EQ(clock.MonotonicNs(), kLargestMs * 1'000'000);
}

}  // namespace
}  // namespace sphanorama
