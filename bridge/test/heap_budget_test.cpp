// How much of the heap the frame store may spend, by what the device reports. When a tab takes more than
// the phone will give it, the operating system ends the tab, and no status code says so.
#include <gtest/gtest.h>

#include <cstdint>

#include "heap_budget.h"

namespace sphanorama::bridge {
namespace {

constexpr int64_t kGiB = 1ll << 30;
constexpr int64_t kMiB = 1ll << 20;

// A linked maximum so large that only the memory of the device counts.
constexpr int64_t kRoomy = 4 * kGiB;

TEST(ChooseHeapCeiling, ScalesWithTheDeviceRatherThanStandingStill) {
  const int64_t small = ChooseHeapCeiling(1 * kGiB, kRoomy);
  const int64_t large = ChooseHeapCeiling(8 * kGiB, kRoomy);
  EXPECT_LT(small, large);
}

TEST(ChooseHeapCeiling, TakesOnlyAFractionOfWhatTheDeviceHas) {
  // The rest of the browser, the page and every other tab are in that memory too, and the tab that is ended
  // for asking too much is this one.
  EXPECT_LT(ChooseHeapCeiling(4 * kGiB, kRoomy), 4 * kGiB / 4);
}

TEST(ChooseHeapCeiling, NeverExceedsWhatTheModuleWasLinkedToAllow) {
  // A store with a ceiling above the maximum of the build would keep its photos in memory until the heap
  // failed to grow.
  const int64_t linked = 64 * kMiB;
  EXPECT_LE(ChooseHeapCeiling(8 * kGiB, linked), linked);
}

TEST(ChooseHeapCeiling, LeavesRoomInTheLinkedHeapForEverythingThatIsNotAFrame) {
  // The heap also holds the plan, the candidates and whatever an engine needs for a moment. With all of it
  // for frames, `malloc` would fail while the store is still within its budget.
  const int64_t linked = 256 * kMiB;
  EXPECT_LT(ChooseHeapCeiling(8 * kGiB, linked), linked);
}

TEST(ChooseHeapCeiling, FallsBackToAStatedNumberWhenTheBrowserWillNotSayHowMuchMemoryThereIs) {
  // Safari and Firefox do not report `deviceMemory`, so this is every iPhone.
  const int64_t unknown = ChooseHeapCeiling(0, kRoomy);
  EXPECT_EQ(unknown, kStatedCeilingBytes);
}

TEST(ChooseHeapCeiling, StillClampsTheFallbackToTheLinkedHeap) {
  // The fallback is a guess about the device, and the linked maximum is a fact about the build.
  const int64_t linked = 32 * kMiB;
  EXPECT_LE(ChooseHeapCeiling(0, linked), linked);
}

TEST(ChooseHeapCeiling, KeepsABurstPossibleOnADeviceThatReportsAlmostNothing) {
  // A store that cannot hold a burst cannot capture a cell at all.
  const int64_t tiny = ChooseHeapCeiling(kGiB / 4, kRoomy);
  EXPECT_GE(tiny, kFloorCeilingBytes);
}

TEST(ChooseHeapCeiling, TheFloorDoesNotOverrideTheLinkedHeap) {
  // The floor would promise memory that the module can never address.
  const int64_t linked = kFloorCeilingBytes / 2;
  EXPECT_LE(ChooseHeapCeiling(kGiB / 4, linked), linked);
}

TEST(ChooseHeapCeiling, ATinyLinkedHeapIsAFactRatherThanASilence) {
  // Zero means that the platform did not say, and the share of three bytes is also zero. Only the maximum
  // itself says which of the two it is.
  EXPECT_LE(ChooseHeapCeiling(8 * kGiB, 3), 3);
}

TEST(ChooseHeapCeiling, TakesTheShareOfTheLinkedHeapWithoutOverflowing) {
  // Divided first and then multiplied, which loses up to two bytes and cannot overflow, whatever the
  // browser hands over. The build with sanitizers fails here for the other order.
  const int64_t ceiling = ChooseHeapCeiling(8 * kGiB, INT64_MAX);
  EXPECT_GT(ceiling, 0);
  EXPECT_LE(ceiling, 8 * kGiB / kDeviceMemoryShare);
}

TEST(ChooseHeapCeiling, IsNeverNegativeOrZeroHoweverNonsensicalTheInputs) {
  // Both numbers come from the browser, and a store with a ceiling of zero refuses every photo.
  EXPECT_GT(ChooseHeapCeiling(-1, kRoomy), 0);
  EXPECT_GT(ChooseHeapCeiling(kGiB, -1), 0);
  EXPECT_GT(ChooseHeapCeiling(0, 0), 0);
}

TEST(ChooseHeapCeiling, IsDeterministicForTheSameDevice) {
  // A capture has to meet the same limit each time the page is opened on one phone.
  EXPECT_EQ(ChooseHeapCeiling(4 * kGiB, kRoomy), ChooseHeapCeiling(4 * kGiB, kRoomy));
}

}  // namespace
}  // namespace sphanorama::bridge
