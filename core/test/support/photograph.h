#pragma once

namespace sphanorama::test {

// The panorama that accuracy is measured in (ADR 0059), from the repository root, where the
// generator runs. In a header of its own because the WebAssembly runner cannot include the native
// renderer.
inline constexpr const char* kPhotograph = "core/test/data/panoramas/small_hangar_01_1k.jpg";

}  // namespace sphanorama::test
