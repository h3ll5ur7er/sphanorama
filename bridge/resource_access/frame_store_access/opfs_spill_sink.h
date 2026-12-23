#pragma once

#include <cstdint>
#include <span>

#include "resource_access/frame_store_access/spill_sink.h"

namespace sphanorama::bridge {

// The browser's spill destination: files of each project's own, behind OPFS sync access handles
// (ADR 0019, ADR 0097). A handle opens asynchronously and these calls cannot wait, so the worker opens a
// project's files before it hands the core a call that will ask for them.
//
// Each call goes straight through to the page-side host, and it has no state of its own. The file, the
// offsets inside it and the free list all live on the JavaScript side, because the allocator is where the
// handle is — and because the store above has no business knowing a file is involved at all.
//
// A host that is not installed — a browser with no origin private file system — leaves every call failing. That is not the way a frame store copes with
// having nowhere to spill: the composition root simply does not hand it a sink in that case, and a
// store with no sink refuses to spill at all.
class OpfsSpillSink final : public ISpillSink {
 public:
  Status Write(uint64_t frame, std::span<const uint8_t> bytes, uint64_t hash) override;
  Result<uint64_t> Read(uint64_t frame, std::span<uint8_t> bytes) override;
  Result<bool> Has(uint64_t frame, int64_t size) override;
  Status Drop(uint64_t frame) override;
  Status Open(ProjectId project) override;
  Status Remove(ProjectId project) override;
  Result<bool> HasPhotosOf(ProjectId project) override;

  // Whether the worker installed a spill host at all. Read once by the composition root, which
  // is the only thing entitled to decide whether the store gets a sink.
  static bool Available();
};

}  // namespace sphanorama::bridge
