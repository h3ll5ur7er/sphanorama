#pragma once

#include <cstdint>

namespace sphanorama::bridge {

// How much of the WASM heap the frame store may spend: a modest share of the device's RAM, within
// what the build allows, and enough for one burst. Neither number says how much this tab may keep,
// and no browser does.
//
// The number is not tried out first. A WASM heap that has grown does not shrink, and on a phone the
// browser may kill the tab before an allocation fails.

// What to use where the browser will not report device memory. Safari and Firefox do not, so this
// is what every iPhone gets.
inline constexpr int64_t kStatedCeilingBytes = 128ll << 20;

// The least a store needs to hold one default burst, without which no cell can be captured. The
// share is rounded up to it, but never past what the module can address.
inline constexpr int64_t kFloorCeilingBytes = 48ll << 20;

// The share of the device's RAM that one tab's frames may take: 256 MB on a 4 GB phone. The
// browser, the rest of the page and every other tab live in the same memory, and it is this tab
// that is killed for taking too much.
inline constexpr int64_t kDeviceMemoryShare = 16;

// How much of the linked heap may be frames. The rest is for the plan, the candidates and every
// temporary an engine makes, which would otherwise fail to allocate while the store thinks itself
// within budget.
inline constexpr int64_t kLinkedHeapNumerator = 3;
inline constexpr int64_t kLinkedHeapDenominator = 4;

// `deviceMemoryBytes` is 0 where the browser will not say, and `linkedMaxBytes` is
// `emscripten_get_heap_max()`. Whatever they are, the answer is above zero: a store with no room at
// all looks to a user like a broken camera.
int64_t ChooseHeapCeiling(int64_t deviceMemoryBytes, int64_t linkedMaxBytes);

}  // namespace sphanorama::bridge
