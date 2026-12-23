#include "capabilities.h"

namespace sphanorama::bridge {

RuntimeCapabilities ProbeRuntime(int32_t reportedConcurrency, bool crossOriginIsolated) {
  RuntimeCapabilities caps;

#if defined(__wasm_simd128__)
  caps.simd = true;
#endif

  // Never true in the build that ships, which has no threads. In one that had them the page would
  // have to be isolated as well, or the browser shares no memory (ADR 0088).
#if defined(__EMSCRIPTEN_PTHREADS__)
  caps.sharedMemory = crossOriginIsolated;
  caps.threads = crossOriginIsolated && reportedConcurrency > 1;
#else
  (void)crossOriginIsolated;
  caps.threads = false;
  caps.sharedMemory = false;
#endif

  caps.hardwareConcurrency = caps.threads ? reportedConcurrency : 0;
  return caps;
}

}  // namespace sphanorama::bridge
