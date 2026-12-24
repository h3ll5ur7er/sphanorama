#pragma once

#include <cstdint>

#include "export.h"

// The call surface of the core: one entry point, one result buffer. The dispatch behind it is
// generated (facade.generated.cpp), since in a switch written by hand a forgotten case is a call
// that exists on one side only. A client resolves method ids by name at startup, because inserting
// a method shifts them.
extern "C" {

// Which contracts this core was generated from. A page that has another number must not call it: the
// two are cached separately, and each reads the other's bytes by position (ADR 0092).
int32_t sph_contract_fingerprint();

int32_t sph_facade_method_count();

// Name of method `id`, or nullptr if out of range.
const char* sph_facade_method_name(int32_t id);

// Decodes `args`, dispatches, and leaves the encoded Result in the internal buffer. Returns the
// result length in bytes; the buffer is valid until the next call. Never throws (ADR 0006): a
// malformed payload comes back as an encoded failure, not a trap.
int32_t sph_facade_call(int32_t methodId, const uint8_t* args, int32_t argsLen);

const uint8_t* sph_facade_result();

}  // extern "C"
