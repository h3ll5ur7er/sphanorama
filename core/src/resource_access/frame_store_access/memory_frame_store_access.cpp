#include "resource_access/frame_store_access/memory_frame_store_access.h"

#include <limits>
#include <string>
#include <utility>

#include "utilities/pixel_format.h"
#include "utilities/session_document.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "MemoryFrameStoreAccess";

// FNV-1a. What the contract asks of a content hash is only that it depends on the bytes and
// nothing else — not that it is fast, and not that it is the same function the browser store
// picks. Two stores that disagreed on the value would still both satisfy it; two stores that
// disagreed on *whether equal bytes hash equally* would not.
uint64_t HashBytes(const std::vector<uint8_t>& bytes) {
  uint64_t hash = 1469598103934665603ull;
  for (const uint8_t byte : bytes) {
    hash ^= byte;
    hash *= 1099511628211ull;
  }
  return hash;
}

bool IsHeapTier(Residency residency) { return residency != Residency::Spilled; }

struct Layout {
  int64_t size = 0;
  int32_t stride = 0;
};

// What a frame of this shape takes up, or why there can be none: one rule for a frame being made and
// for one a document names.
Result<Layout> LayoutOf(int32_t width, int32_t height, PixelFormat format) {
  Layout layout;
  layout.size = FrameByteSize(width, height, format);
  if (layout.size <= 0) {
    return Err<Layout>(StatusCode::InvalidArgument, kComponent, "frame has no representable size");
  }
  // In int64, because a row of the widest frame does not fit an int32. A planar format's stride is its
  // luma row, and `BytesPerPixel` answers 0 for those.
  const int32_t perPixel = BytesPerPixel(format);
  const int64_t stride = perPixel > 0 ? static_cast<int64_t>(width) * perPixel
                                      : static_cast<int64_t>(width);
  if (stride > std::numeric_limits<int32_t>::max()) {
    return Err<Layout>(StatusCode::InvalidArgument, kComponent,
                       "a row of this frame does not fit a representable stride");
  }
  layout.stride = static_cast<int32_t>(stride);
  return Ok(layout);
}

}  // namespace

MemoryFrameStoreAccess::MemoryFrameStoreAccess(int64_t heapCeilingBytes, ISpillSink* spill)
    : spill_(spill), ceiling_(heapCeilingBytes) {}

MemoryFrameStoreAccess::Entry* MemoryFrameStoreAccess::Find(const FrameRef& frame) {
  const auto it = entries_.find(frame.id.value);
  return it == entries_.end() ? nullptr : &it->second;
}

void MemoryFrameStoreAccess::Reclassify(Entry& entry, Residency target) {
  if (IsHeapTier(entry.residency) == IsHeapTier(target)) {
    entry.residency = target;
    return;
  }
  if (IsHeapTier(target)) {
    spilled_ -= entry.size;
    heap_used_ += entry.size;
  } else {
    heap_used_ -= entry.size;
    spilled_ += entry.size;
  }
  entry.residency = target;
}

Result<FrameStoreBudget> MemoryFrameStoreAccess::Budget() {
  FrameStoreBudget budget;
  budget.heapCeilingBytes = ceiling_;
  budget.heapUsedBytes = heap_used_;
  budget.spilledBytes = spilled_;
  return Ok(budget);
}

Result<FrameRef> MemoryFrameStoreAccess::Allocate(int32_t width, int32_t height,
                                                  PixelFormat format) {
  const Result<Layout> layout = LayoutOf(width, height, format);
  if (!layout.ok()) return layout.status;
  const int64_t size = layout.value.size;
  if (size > ceiling_ - heap_used_) {
    // Refused, never attempted: an allocation that overruns on a phone is not an exception, it is
    // a page the operating system kills. The caller is told before that happens.
    //
    // And told why, when the why is known. Frames that could not leave the heap are the reason it
    // is full often enough to be worth naming, and nothing downstream can reconstruct it: the
    // demotion that failed reported to a caller that had already captured the cell and had
    // nothing to do about it.
    std::string detail = "allocation would exceed the heap ceiling";
    if (spill_refusal_.has_value()) {
      detail += ", and the spill sink last refused a frame";
      // A refusal that said nothing is still a refusal, and saying so is most of the value: it
      // tells the reader which of two opposite problems they have, even when the sink cannot say
      // which flavour of the first one.
      if (!spill_refusal_->empty()) detail += ": " + *spill_refusal_;
    }
    return Err<FrameRef>(StatusCode::FrameStoreExhausted, kComponent, detail);
  }

  FrameRef frame;
  frame.id = FrameId{next_id_};
  frame.buffer = BufferId{next_id_};
  frame.format = format;
  frame.width = width;
  frame.height = height;
  frame.stride = layout.value.stride;
  ++next_id_;

  Entry entry;
  entry.size = size;
  entry.bytes.assign(static_cast<size_t>(size), 0);
  entry.residency = Residency::HeapEncoded;
  entries_.emplace(frame.id.value, std::move(entry));
  heap_used_ += size;
  return Ok(frame);
}

Status MemoryFrameStoreAccess::FaultIn(Entry& entry, uint64_t id) {
  // Nothing to bring back unless the frame left, and it cannot have left without a sink to leave
  // to — Demote refuses that — so `spill_` is non-null for the rest of this.
  if (entry.residency != Residency::Spilled) return Status::Ok();

  // Spilling gave the budget back and something else may have taken it since. Reading without
  // re-checking the ceiling is how a store that exists to model memory pressure quietly stops
  // modelling it: the manager tests keep passing while the device is over its budget. Checked
  // before the read, not after, because the bytes are in hand by then and the damage is done.
  if (entry.size > ceiling_ - heap_used_) {
    return Fail(StatusCode::FrameStoreExhausted, kComponent,
                "faulting this frame in would exceed the heap ceiling");
  }
  // Read into a buffer of its own and moved in only once it is whole, rather than filled in
  // place. A read that failed halfway would otherwise leave the entry holding a frame-sized
  // allocation full of nothing while still classified as spilled — memory the store does not
  // charge itself for, on a device that spilled precisely because it had none. Rolling that back
  // by hand is a line nothing can observe and everything depends on; not creating the state is
  // better than remembering to undo it.
  std::vector<uint8_t> bytes(static_cast<size_t>(entry.size));
  if (auto read = spill_->Read(id, std::span<uint8_t>(bytes)); !read.ok()) return read;
  // A whole read is what vouches for the sink's copy: it holds exactly these bytes. Recorded so
  // that putting the frame back unchanged skips the write, which matters most for an adopted
  // frame — its document carries no hash, and without this every frame of a resumed sphere would
  // go through the rewrite that loses the only copy when the sink refuses it.
  entry.spilledHash = HashBytes(bytes);
  entry.sinkCopyIntact = true;
  entry.bytes = std::move(bytes);
  return Status::Ok();
}

Result<std::span<uint8_t>> MemoryFrameStoreAccess::Pin(const FrameRef& frame) {
  Entry* entry = Find(frame);
  if (entry == nullptr) {
    return Err<std::span<uint8_t>>(StatusCode::NotFound, kComponent, "no such frame");
  }
  if (auto faulted = FaultIn(*entry, frame.id.value); !faulted.ok()) return faulted;
  Reclassify(*entry, Residency::HeapPinned);
  ++entry->pins;
  return Ok(std::span<uint8_t>(entry->bytes));
}

Status MemoryFrameStoreAccess::Release(const FrameRef& frame) {
  Entry* entry = Find(frame);
  if (entry == nullptr) return Fail(StatusCode::NotFound, kComponent, "no such frame");
  if (entry->pins == 0) {
    return Fail(StatusCode::FailedPrecondition, kComponent, "frame is not pinned");
  }
  // Nested pins are counted rather than collapsed: two engines may hold the same frame, and the
  // first one to finish must not invalidate the other's span.
  if (--entry->pins == 0) Reclassify(*entry, Residency::HeapEncoded);
  return Status::Ok();
}

Result<Residency> MemoryFrameStoreAccess::ResidencyOf(const FrameRef& frame) {
  Entry* entry = Find(frame);
  if (entry == nullptr) return Err<Residency>(StatusCode::NotFound, kComponent, "no such frame");
  return Ok(entry->residency);
}

Status MemoryFrameStoreAccess::Demote(const FrameRef& frame, Residency target) {
  Entry* entry = Find(frame);
  if (entry == nullptr) return Fail(StatusCode::NotFound, kComponent, "no such frame");
  // Not every residency is something a demotion can produce, and accepting them all made
  // ResidencyOf report states that were not true. Pinned is the clearest: it meant the store
  // claimed a mapping nothing had established, and the Release that followed failed.
  if (target == Residency::HeapPinned) {
    return Fail(StatusCode::InvalidArgument, kComponent,
                "pinning is what Pin is for; a demotion cannot produce it");
  }
  if (target == Residency::GpuTexture) {
    return Fail(StatusCode::Unsupported, kComponent, "this store has no GPU tier");
  }
  if (entry->pins > 0) {
    return Fail(StatusCode::FailedPrecondition, kComponent, "cannot demote a pinned frame");
  }
  // No sink means no spill tier, and saying so is the only honest answer. It used to relabel:
  // the entry moved from the heap total to the spilled total and kept its vector, so the store
  // freed budget without freeing a byte and then let the next allocation take the room it had
  // just pretended to release. On a phone the thing that notices is the operating system.
  //
  // Uniform rather than per-platform, because the store cannot know which platform it is and
  // does not need to: a store holding a sink has somewhere to put the bytes, and a store without
  // one does not. Natively there is no sink, so the native build has no spill tier either —
  // which is true, and is a ceiling refusal on a desktop rather than a dead tab on a phone.
  if (target == Residency::Spilled && spill_ == nullptr) {
    return Fail(StatusCode::Unsupported, kComponent,
                "this store has no spill sink, so a frame has nowhere to spill to");
  }

  if (target == Residency::Spilled && entry->residency != Residency::Spilled) {
    // A frame faulted in to be read and put back unchanged is already in the sink. Writing it
    // again costs a write per read, and on the browser sink a rewrite that fails has already let
    // the old copy go — so a caller that only read a frame could lose it to a full disk.
    const uint64_t hash = HashBytes(entry->bytes);
    if (!(entry->sinkCopyIntact && hash == entry->spilledHash)) {
      // The write comes first and the heap is freed only once it succeeds. A sink out of quota is
      // the ordinary case on a phone, and a demotion that dropped the bytes and then reported
      // failure would lose a captured cell to a full disk.
      if (auto written = spill_->Write(frame.id.value, std::span<const uint8_t>(entry->bytes));
          !written.ok()) {
        spill_refusal_ = written.detail;
        entry->sinkCopyIntact = false;
        return written;
      }
      // Whatever was wrong is not wrong now, so the next refusal should not still be blaming it.
      spill_refusal_.reset();
      entry->spilledHash = hash;
      entry->inSink = true;
    }
    std::vector<uint8_t>().swap(entry->bytes);
  } else if (target != Residency::Spilled && entry->residency == Residency::Spilled) {
    // Demote is named for the direction it usually goes, and the contract lets a caller name any
    // producible tier — including a heap one. Reclassifying without the bytes would leave a frame
    // that reports itself resident and pins to nothing.
    if (auto faulted = FaultIn(*entry, frame.id.value); !faulted.ok()) return faulted;
  }

  Reclassify(*entry, target);
  return Status::Ok();
}

Status MemoryFrameStoreAccess::Adopt(const FrameRef& frame) {
  // The identity is the caller's here, out of a document, and `next_id_` is about to be stepped past
  // it: far enough up, the counter would wrap and issue this capture's own frames again.
  if (!IdentityWithHeadroom(frame.id.value) || !frame.buffer.valid()) {
    return Fail(StatusCode::InvalidArgument, kComponent,
                "a frame cannot be adopted without an identity, or under one too high to count past");
  }

  // A store with nowhere to spill has nowhere a frame could have come *from* either, and a frame
  // adopted into one could never be pinned. Refusing here says so while the caller still has the
  // document in hand, rather than at a fault-in that reads as a lost frame.
  if (spill_ == nullptr) {
    return Fail(StatusCode::Unsupported, kComponent,
                "this store has no spill tier, so there is nothing to adopt a frame out of");
  }
  const Result<Layout> layout = LayoutOf(frame.width, frame.height, frame.format);
  if (!layout.ok()) return layout.status;
  const int64_t size = layout.value.size;
  if (size > ceiling_) {
    return Fail(StatusCode::FrameStoreExhausted, kComponent,
                "this frame is larger than the whole heap, so it could never be pinned");
  }
  if (auto existing = entries_.find(frame.id.value); existing != entries_.end()) {
    // Idempotent for the frame it already has. A restore that failed partway leaves frames taken
    // back under the identities their document gave them, and the next attempt asks for exactly
    // those again — the alternative to accepting them is a caller that has to undo its own
    // adoptions, and undoing one means forgetting it, which takes the sink's copy of the capture
    // with it. Same identity, same size, still in the sink: that is the same frame, not a second
    // one, and this is the answer the caller wanted.
    const Entry& held = existing->second;
    if (held.residency == Residency::Spilled && held.inSink && held.size == size) {
      return Status::Ok();
    }
    return Fail(StatusCode::FailedPrecondition, kComponent,
                "this store already holds a different frame under that identity");
  }

  Entry entry;
  entry.size = size;
  // Carried from the handle rather than recomputed: ContentHash answers for a spilled frame out
  // of this field, and the bytes are not here to hash. It was true when the document was written
  // and a spilled frame cannot be written to, so it is true now.
  entry.spilledHash = frame.contentHash;
  entry.inSink = true;
  entry.residency = Residency::Spilled;
  entries_.emplace(frame.id.value, std::move(entry));
  spilled_ += size;

  // Stepped over, because a resumed session keeps capturing and its new frames come from this
  // counter. Two frames under one identity is a store that hands the wrong pixels to whoever asks
  // second, and the ids in a restored document are exactly the ones a fresh store would reissue.
  if (frame.id.value >= next_id_) next_id_ = frame.id.value + 1;
  return Status::Ok();
}

Result<bool> MemoryFrameStoreAccess::Has(const FrameRef& frame) {
  const Entry* entry = Find(frame);
  if (entry == nullptr) return Ok(false);
  if (entry->residency != Residency::Spilled) return Ok(true);
  return spill_->Has(frame.id.value, entry->size);
}

Status MemoryFrameStoreAccess::Clear() {
  // Both refusals come before anything is dropped, so a refused clear is a clear that did not
  // happen rather than one that got halfway. The caller's next move — Begin declining to start a
  // session — is only safe if "refused" and "unchanged" are the same state.
  for (const auto& held : entries_) {
    if (held.second.pins > 0) {
      return Fail(StatusCode::FailedPrecondition, kComponent,
                  "a frame is still pinned; the mapping Pin promised outlives this call");
    }
  }
  if (spill_ != nullptr) {
    // Asked of the sink even when this store has spilled nothing, which is the whole point: the
    // frames that make a clear necessary belong to a process that is gone, and this store has
    // never heard of them. A sink that has nothing to drop reports success.
    if (auto cleared = spill_->Clear(); !cleared.ok()) {
      // Refused is not the same as untouched down there — the browser's refuses when its handle
      // has gone — so no copy is counted on to spare a write any more.
      for (auto& held : entries_) held.second.sinkCopyIntact = false;
      return cleared;
    }
  }
  entries_.clear();
  heap_used_ = 0;
  spilled_ = 0;
  // next_id_ deliberately stays where it is; see the contract.
  spill_refusal_.reset();
  return Status::Ok();
}

Result<uint64_t> MemoryFrameStoreAccess::TierGeneration() {
  // Asked of the sink every time rather than cached. It changes underneath this store exactly
  // once — a clear this store made — but caching it would be a second copy of a truth that lives
  // in a file, and the file is the thing that outlives the process.
  //
  // Zero when there is no sink, and that is an answer rather than a refusal: a store with nowhere
  // to spill has no pixels that can outlive it, so there is no capture for a document to be
  // matched against wrongly through `Adopt`. A document written here records zero and matches
  // zero on the way back — and every frame it names is refused by `Adopt`, which is where the
  // honest failure for a tierless store is. A reader by id has no such backstop; the contract
  // says so.
  if (spill_ == nullptr) return Ok<uint64_t>(0);
  return spill_->Generation();
}

Status MemoryFrameStoreAccess::Forget(const FrameRef& frame) {
  Entry* entry = Find(frame);
  if (entry == nullptr) return Fail(StatusCode::NotFound, kComponent, "no such frame");
  if (entry->pins > 0) {
    // Pin promises its span stays valid until Release. Erasing the entry under that promise is a
    // use-after-free for whoever still holds the span, and the manager's rollback paths call
    // Forget on frames they may not have released.
    return Fail(StatusCode::FailedPrecondition, kComponent, "frame is still pinned");
  }
  // Taken off whichever total was holding it. Going through Reclassify first would work and
  // would read as a spill that is really a deletion.
  if (entry->inSink) {
    // Nothing else ever will. The store is the only thing that knows this frame is down there,
    // and a sphere's worth of abandoned bursts would fill the device's quota with bytes no code
    // path can name. Asked of the copy rather than the residency, because selection spills a
    // burst's candidates, faults each one in to look at it and discards most of them — every one
    // of those is resident at the moment it is forgotten and has a slot in the file regardless.
    //
    // A refusal is reported rather than swallowed, and the entry stays, so the budget keeps
    // accounting for what the sink still holds.
    if (auto dropped = spill_->Drop(frame.id.value); !dropped.ok()) return dropped;
  }
  if (IsHeapTier(entry->residency)) {
    heap_used_ -= entry->size;
  } else {
    spilled_ -= entry->size;
  }
  entries_.erase(frame.id.value);
  return Status::Ok();
}

Result<uint64_t> MemoryFrameStoreAccess::ContentHash(const FrameRef& frame) {
  Entry* entry = Find(frame);
  if (entry == nullptr) return Err<uint64_t>(StatusCode::NotFound, kComponent, "no such frame");
  // A frame in the sink still has a content hash, and the build graph's fingerprints depend on
  // it: hashing the empty vector left behind would make every spilled frame identical to every
  // other, so an incremental rebuild would reuse one cell's work for another's.
  if (entry->residency == Residency::Spilled) return Ok(entry->spilledHash);
  return Ok(HashBytes(entry->bytes));
}

}  // namespace sphanorama
