#pragma once

#include <memory>

#include "resource_access/frame_store_access/memory_frame_store_access.h"
#include "support/fake_spill_sink.h"

namespace sphanorama {

// How the contract suite builds a store. The fixture owns the sink and hands the store a pointer to
// it: a store without one refuses to spill, which is half of the contract.
struct MemoryFrameStoreAccessFactory {
  using Sink = FakeSpillSink;

  static std::unique_ptr<MemoryFrameStoreAccess> Create(Sink* sink) {
    // Small, so that the exhaustion cases are reachable.
    return std::make_unique<MemoryFrameStoreAccess>(1 << 20, sink);
  }
};

}  // namespace sphanorama
