#pragma once

#include <cstdint>

// The C++ side of the WASM boundary, and the only tree that may name Emscripten:
// tools/layer_check.py fails the build if core/ does. By layer it is a client, which calls managers
// and nothing else.
namespace sphanorama::bridge {

// What this build can do, for the page to show. The one build that ships has no threads (ADR 0088),
// so all three fields about them answer false or zero.
struct RuntimeCapabilities {
  bool simd = false;
  bool threads = false;
  bool sharedMemory = false;
  int32_t hardwareConcurrency = 0;
};

RuntimeCapabilities ProbeRuntime(int32_t reportedConcurrency, bool crossOriginIsolated);

}  // namespace sphanorama::bridge
