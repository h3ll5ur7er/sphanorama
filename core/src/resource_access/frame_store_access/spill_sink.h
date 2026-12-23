#pragma once

#include <cstdint>
#include <span>

#include "sphanorama/types.h"

namespace sphanorama {

// Where a spilled frame's bytes actually go.
//
// A seam inside the frame-store component rather than a contract of its own, and deliberately so.
// V11 is *where pixel bytes live*, and IFrameStoreAccess owns it: residency tiers, the ceiling,
// the fault-in on Pin and every decision about when a frame should leave the heap are the store's
// and stay there. What varies underneath is only the destination — RAM on a desktop, an OPFS sync
// access handle on a phone — and that is one component's implementation detail, not a second axis.
// Promoting it to contracts/ would make it a resource access that another resource access calls,
// which is the coupling the layer rules exist to prevent.
//
// Each project's frames are kept apart, and one project is open at a time: the calls about a frame are
// about the open project's. There is no listing, which is the invariant: the store knows which frames it
// put here and asks for them by the identity it gave them.
class ISpillSink {
 public:
  virtual ~ISpillSink() = default;

  // Takes a copy, and the store's hash of it to hand back with it: below 2^53, since it crosses to the
  // page as a double. The store frees its own buffer immediately afterwards, so a sink that merely
  // borrowed the span would have spilled nothing. A refused write leaves no part of it that `Has` or
  // `Read` would take for a frame, and may have cost the frame's earlier copy.
  virtual Status Write(uint64_t frame, std::span<const uint8_t> bytes, uint64_t hash) = 0;

  // Fills `bytes` completely or fails, and answers the hash they were written with, or zero for a frame
  // stored before hashes were. A short read is a failure rather than a partial frame: half a frame that
  // reports success is a stitch artefact nobody can trace back to here.
  virtual Result<uint64_t> Read(uint64_t frame, std::span<uint8_t> bytes) = 0;

  // Whether a whole copy of `size` bytes is here for this frame, answered without reading it.
  virtual Result<bool> Has(uint64_t frame, int64_t size) = 0;

  // Idempotent. The store calls it when a spilled frame is forgotten, and a sink that has already
  // lost the frame has nothing to report — the outcome the caller wanted is the outcome it has.
  virtual Status Drop(uint64_t frame) = 0;

  // `IFrameStoreAccess` says what these three mean. A refusal changes nothing down here.
  virtual Status Open(ProjectId project) = 0;
  virtual Status Remove(ProjectId project) = 0;
  virtual Result<bool> HasPhotosOf(ProjectId project) = 0;
};

}  // namespace sphanorama
