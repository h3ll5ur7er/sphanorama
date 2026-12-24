#pragma once

#include <cstdint>

// The C ABI the JavaScript side calls (ADR 0012). In a header so that the native tests can call it
// too. Structured results go into a buffer the caller allocated, which JavaScript reads through
// HEAP32.
extern "C" {

// Number of int32 slots sph_probe_runtime writes.
int32_t sph_probe_field_count();

// Name of slot `index`, or nullptr if out of range. The page reads the order from here and keeps
// none of its own, since a reordering on one side alone would read as plausible nonsense.
const char* sph_probe_field_name(int32_t index);

// Writes sph_probe_field_count() int32 values into `out`. Returns 0 on success, non-zero if the
// caller passed a null buffer — no exceptions cross this boundary (ADR 0006).
int32_t sph_probe_runtime(int32_t concurrency, int32_t crossOriginIsolated, int32_t* out);

}  // extern "C"
