#pragma once

#include <cstdint>
#include <span>

#include "sphanorama/types.h"

namespace sphanorama {

// Where a spilled frame's bytes go. A seam inside the frame store and not a contract: the store
// owns the tiers, the ceiling and the fault-in, and only the destination varies.
//
// Each project's frames are kept apart, and one project is open at a time: the calls about a frame
// are about the open project's. There is no listing, since the store asks by the identity it gave a
// frame.
class ISpillSink {
 public:
  virtual ~ISpillSink() = default;

  // Takes a copy, since the store frees its own buffer at once, and the store's hash of it to hand
  // back with it: below 2^53, since it crosses to the page as a double. A refused write leaves
  // nothing that `Has` or `Read` would take for a frame, and may have cost the frame's earlier
  // copy.
  virtual Status Write(uint64_t frame, std::span<const uint8_t> bytes, uint64_t hash) = 0;

  // Fills `bytes` completely or fails, and answers the hash they were written with, or zero for a
  // frame stored without one.
  virtual Result<uint64_t> Read(uint64_t frame, std::span<uint8_t> bytes) = 0;

  // Whether a whole copy of `size` bytes is here for this frame, answered without reading it.
  virtual Result<bool> Has(uint64_t frame, int64_t size) = 0;

  // Idempotent: a sink that has lost the frame already has nothing to report.
  virtual Status Drop(uint64_t frame) = 0;

  // `IFrameStoreAccess` says what these three mean. A refusal changes nothing down here.
  virtual Status Open(ProjectId project) = 0;
  virtual Status Remove(ProjectId project) = 0;
  virtual Result<bool> HasPhotosOf(ProjectId project) = 0;
};

}  // namespace sphanorama
