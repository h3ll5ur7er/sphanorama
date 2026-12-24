#pragma once

#include <cstdint>
#include <span>

#include "resource_access/frame_store_access/spill_sink.h"

namespace sphanorama::bridge {

// The browser's spill destination: files of each project's own, behind OPFS sync access handles
// (ADR 0019, ADR 0097). A handle opens asynchronously and these calls cannot wait, so the worker
// opens a project's files before it hands the core a call that will ask for them.
//
// Each call goes straight to the worker's spill host, which has the files, their offsets and the
// free list. A browser without OPFS gets no host, and the composition root then gives the store no
// sink.
class OpfsSpillSink final : public ISpillSink {
 public:
  Status Write(uint64_t frame, std::span<const uint8_t> bytes, uint64_t hash) override;
  Result<uint64_t> Read(uint64_t frame, std::span<uint8_t> bytes) override;
  Result<bool> Has(uint64_t frame, int64_t size) override;
  Status Drop(uint64_t frame) override;
  Status Open(ProjectId project) override;
  Status Remove(ProjectId project) override;
  Result<bool> HasPhotosOf(ProjectId project) override;

  // Whether the worker installed a spill host at all.
  static bool Available();
};

}  // namespace sphanorama::bridge
