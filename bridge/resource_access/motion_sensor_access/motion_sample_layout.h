#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "sphanorama/types.h"

namespace sphanorama::bridge {

// The layout capture-host.ts writes. Read in another order the doubles decode into plausible
// values, and in a checkout the page and the core can come from different builds, so each side
// names its layout to the other before anything is read.
//
// Apart from the port, which needs Emscripten, so that a native test can check the order.
inline constexpr size_t kDoublesPerSample = 18;

// Which layout that is: MOTION_SAMPLE_LAYOUT in capture-host.ts. Bumped on any change to the order,
// the units or the sense of a field, and not only to the length.
inline constexpr int32_t kMotionSampleLayout = 2;

// Decodes whole samples from `flat` into `out`, as many as both hold, and returns how many it
// wrote. A sample whose timestamp is not a representable integer is dropped, and the rest close up
// over it.
size_t DecodeImuSamples(std::span<const double> flat, std::span<ImuSample> out);

}  // namespace sphanorama::bridge
