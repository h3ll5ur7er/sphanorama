#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "resource_access/frame_store_access/spill_sink.h"
#include "sphanorama/resource_access/frame_store_access.h"

namespace sphanorama {

struct FrameStoreBudget {
  int64_t heapCeilingBytes = 0;
  int64_t heapUsedBytes = 0;
  int64_t spilledBytes =
      0;  // that the spilled frames would take in memory, not what they take there
};

// V11: frames live in one heap allocation each, under a ceiling the caller states, and a spilled
// frame's bytes go where the injected `ISpillSink` puts them. Without a sink there is no spill
// tier, and demoting to it is refused.
//
// The ceiling is kept in the native build too, or the managers' tests would pass while a phone runs
// out.
//
// A photo is packed on its way to the sink and unpacked on its way back (ADR 0103), so that whoever
// pins one gets the pixels it was allocated with. Either way takes a buffer beside the ceiling,
// three eighths of the photo and one at a time: a full heap could not be emptied if it counted.
class MemoryFrameStoreAccess final : public IFrameStoreAccess {
 public:
  // The sink is optional and not owned. `firstFrame` is the first identity issued: where frames
  // outlive the process, the composition root gives one no earlier process can have reached.
  explicit MemoryFrameStoreAccess(int64_t heapCeilingBytes, ISpillSink* spill = nullptr,
                                  uint64_t firstFrame = 1);

  Result<FrameRef> Allocate(int32_t width, int32_t height, PixelFormat format) override;
  Result<std::span<uint8_t>> Pin(const FrameRef& frame) override;
  Status Release(const FrameRef& frame) override;
  Result<Residency> ResidencyOf(const FrameRef& frame) override;
  Status Demote(const FrameRef& frame, Residency target) override;
  Status Adopt(const FrameRef& frame) override;
  Result<bool> Has(const FrameRef& frame) override;
  Status Forget(const FrameRef& frame) override;
  Status Open(ProjectId project) override;
  Status Remove(ProjectId project) override;
  Result<bool> HasPhotosOf(ProjectId project) override;

  // What the ceiling is made of just now, for tests.
  Result<FrameStoreBudget> Budget();

 private:
  struct Entry {
    // Empty while the frame is spilled, which is why its shape and `size` are held beside it.
    std::vector<uint8_t> bytes;
    int64_t size = 0;
    int32_t width = 0;
    int32_t height = 0;
    PixelFormat format = PixelFormat::Unknown;
    // Whether the sink holds a copy. Not whether the frame is spilled: a fault-in leaves the copy
    // where it is.
    bool inSink = false;
    // The hash of the bytes a fault-in gave, for as long as the sink's copy is sure to be the one
    // they came from. A frame that still has it was only read, and putting it back skips the write.
    // Not the same as `inSink`: a refused rewrite may have cost the copy, and `Forget` still owes a
    // `Drop` for what is left.
    std::optional<uint64_t> readAs;
    Residency residency = Residency::HeapUnpinned;
    int pins = 0;
  };

  Entry* Find(const FrameRef& frame);
  // Whether the sink has a frame packed. Asked of the sink, whose copy may be one that an older
  // build stored whole.
  Result<bool> IsStoredPacked(const Entry& entry, uint64_t id);
  // Brings a spilled frame's bytes back, ceiling first, and leaves the residency to the caller.
  Status FaultIn(Entry& entry, uint64_t id);
  // Refused while a frame is pinned.
  Status RequireUnpinned() const;
  void ForgetAll();
  // Every residency change goes through here, so that the two totals cannot drift from the entries.
  void Reclassify(Entry& entry, Residency target);

  // Why the last spill was refused, and unset when the last one was not. A full disk and a sphere
  // too large for the phone both end at an allocation that does not fit, and this tells them apart.
  // Optional and not an empty string, since a sink may refuse and not say why.
  std::optional<std::string> spill_refusal_;

  std::map<uint64_t, Entry> entries_;
  ISpillSink* spill_;
  const int64_t ceiling_;
  // Running totals, because every `Allocate` and `Pin` reads them.
  int64_t heap_used_ = 0;
  int64_t spilled_ = 0;
  ProjectId open_;
  uint64_t next_id_;
};

}  // namespace sphanorama
