// Entry point for the WASM module. The ABI is in module.cpp, which the native tests build too, and
// the Emscripten target needs a source of its own.
#include "module.h"

// Referencing the exports keeps them from being stripped before EMSCRIPTEN_KEEPALIVE applies.
extern "C" int32_t sph_module_link_anchor();
extern "C" int32_t sph_module_link_anchor() {
  return sph_probe_field_count();
}
