#include "resource_access/frame_store_access/memory_frame_store_access.h"

#include <cstring>
#include <limits>
#include <string>
#include <utility>

#include "resource_access/frame_store_access/stored_photo.h"
#include "utilities/pixel_format.h"
#include "utilities/session_document.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "MemoryFrameStoreAccess";

// A word at a time, because every frame is hashed when it is spilled and again each time it is read.
// Each step is one-to-one, so a change within one word always shows. The shift is there for changes in
// two: a multiply only carries upwards, so without it their top bits could cancel. The top 53 bits,
// which every bit below them has reached, so that a sink can keep it as a double.
uint64_t HashBytes(std::span<const uint8_t> bytes) {
  uint64_t hash = bytes.size();
  const auto mix = [&hash](uint64_t word) {
    hash = (hash ^ word) * 0x9E3779B97F4A7C15ull;
    hash ^= hash >> 32;
  };
  size_t at = 0;
  for (; bytes.size() - at >= sizeof(uint64_t); at += sizeof(uint64_t)) {
    uint64_t word;
    std::memcpy(&word, bytes.data() + at, sizeof(word));
    mix(word);
  }
  // Apart from the loop: a copy whose length is not a constant is a call, and made this three times
  // slower in WebAssembly.
  if (at < bytes.size()) {
    uint64_t rest = 0;
    std::memcpy(&rest, bytes.data() + at, bytes.size() - at);
    mix(rest);
  }
  return hash >> 11;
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

MemoryFrameStoreAccess::MemoryFrameStoreAccess(int64_t heapCeilingBytes, ISpillSink* spill,
                                               uint64_t firstFrame)
    : spill_(spill), ceiling_(heapCeilingBytes), next_id_(firstFrame) {}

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

Result<bool> MemoryFrameStoreAccess::IsStoredPacked(const Entry& entry, uint64_t id) {
  if (entry.format != PixelFormat::RGBA8) return Ok(false);
  return spill_->Has(id, PackedPhotoBytes(entry.width, entry.height));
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
    // Refused and never attempted: on a phone an allocation past the limit is a page that the
    // system kills. A spill that was refused is named, since frames that could not leave are often
    // why the heap is full, and whoever was told of that has long gone on.
    std::string detail = "allocation would exceed the heap ceiling";
    if (spill_refusal_.has_value()) {
      detail += ", and the spill sink last refused a frame";
      // One that said nothing is named too.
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
  entry.width = width;
  entry.height = height;
  entry.format = format;
  entry.bytes.assign(static_cast<size_t>(size), 0);
  entry.residency = Residency::HeapUnpinned;
  entries_.emplace(frame.id.value, std::move(entry));
  heap_used_ += size;
  return Ok(frame);
}

Status MemoryFrameStoreAccess::FaultIn(Entry& entry, uint64_t id) {
  // A spilled frame has a sink it went to, since `Demote` refuses to spill without one.
  if (entry.residency != Residency::Spilled) return Status::Ok();

  // Something else may have taken the room since the spill. Before the read, or the memory is
  // already spent.
  if (entry.size > ceiling_ - heap_used_) {
    return Fail(StatusCode::FrameStoreExhausted, kComponent,
                "faulting this frame in would exceed the heap ceiling");
  }
  // Into a buffer of its own, so that a read that fails halfway leaves the entry holding nothing
  // that the store does not count.
  SPH_TRY(const bool packed, IsStoredPacked(entry, id));
  std::vector<uint8_t> stored(static_cast<size_t>(
      packed ? PackedPhotoBytes(entry.width, entry.height) : entry.size));
  SPH_TRY(const uint64_t written, spill_->Read(id, std::span<uint8_t>(stored)));
  if (written != 0 && written != HashBytes(stored)) {
    // Given up, or every resume would offer this photo again and every build would fail on it.
    (void)spill_->Drop(id);
    return Fail(StatusCode::Internal, kComponent,
                "a stored photo is damaged; open this capture again to retake it");
  }
  if (packed) {
    entry.bytes.resize(static_cast<size_t>(entry.size));
    UnpackPhoto(stored, entry.width, entry.height, entry.bytes);
  } else {
    entry.bytes = std::move(stored);
  }
  entry.readAs = HashBytes(entry.bytes);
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
  // Counted, since two may hold the same frame, and the first to finish must not take the other's
  // span.
  if (--entry->pins == 0) Reclassify(*entry, Residency::HeapUnpinned);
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
  // Pinned would claim a mapping that nobody took.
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
  // Without this the frame would leave the heap's total and keep its bytes, and the next allocation
  // would take room that nobody gave up.
  if (target == Residency::Spilled && spill_ == nullptr) {
    return Fail(StatusCode::Unsupported, kComponent,
                "this store has no spill sink, so a frame has nowhere to spill to");
  }

  if (target == Residency::Spilled && entry->residency != Residency::Spilled) {
    // A frame that was only read is in the sink already. Writing it again costs a write a read, and
    // could lose it to a full disk, since a sink may give up the old copy for a rewrite that it
    // then refuses. And packing is not quite repeatable: a photo packed at every read would never
    // stop changing.
    if (!(entry->readAs.has_value() && *entry->readAs == HashBytes(entry->bytes))) {
      // Written first and freed only once that succeeds, or a full disk would cost the photo.
      std::vector<uint8_t> packed;
      std::span<const uint8_t> stored(entry->bytes);
      if (entry->format == PixelFormat::RGBA8) {
        packed.resize(static_cast<size_t>(PackedPhotoBytes(entry->width, entry->height)));
        if (PackPhoto(entry->bytes, entry->width, entry->height, packed)) stored = packed;
      }
      if (auto written = spill_->Write(frame.id.value, stored, HashBytes(stored)); !written.ok()) {
        spill_refusal_ = written.detail;
        entry->readAs.reset();
        return written;
      }
      spill_refusal_.reset();
      entry->inSink = true;
    }
    std::vector<uint8_t>().swap(entry->bytes);
  } else if (target != Residency::Spilled && entry->residency == Residency::Spilled) {
    // A caller may name a heap tier, and the bytes have to come with it.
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

  const Result<Layout> layout = LayoutOf(frame.width, frame.height, frame.format);
  if (!layout.ok()) return layout.status;
  const int64_t size = layout.value.size;
  if (size > ceiling_) {
    return Fail(StatusCode::FrameStoreExhausted, kComponent,
                "this frame is larger than the whole heap, so it could never be pinned");
  }
  if (const Entry* held = Find(frame); held != nullptr) {
    // No identity is issued twice, so this is the frame itself: a restore tried again after it failed
    // partway, or a capture resumed in the tab that ended it, which may still have it in memory.
    if (held->size == size) return Status::Ok();
    return Fail(StatusCode::FailedPrecondition, kComponent,
                "this store already holds a different frame under that identity");
  }

  // Nowhere to spill to is nowhere a frame could come from.
  if (spill_ == nullptr) {
    return Fail(StatusCode::Unsupported, kComponent,
                "this store has no spill tier, so there is nothing to adopt a frame out of");
  }

  Entry entry;
  entry.size = size;
  entry.width = frame.width;
  entry.height = frame.height;
  entry.format = frame.format;
  entry.inSink = true;
  entry.residency = Residency::Spilled;
  entries_.emplace(frame.id.value, std::move(entry));
  spilled_ += size;

  // Stepped over, because a resumed session keeps capturing, and its new frames must not take the
  // identities of those a document names.
  if (frame.id.value >= next_id_) next_id_ = frame.id.value + 1;
  return Status::Ok();
}

Result<bool> MemoryFrameStoreAccess::Has(const FrameRef& frame) {
  const Entry* entry = Find(frame);
  if (entry == nullptr) return Ok(false);
  if (entry->residency != Residency::Spilled) return Ok(true);
  SPH_TRY(const bool packed, IsStoredPacked(*entry, frame.id.value));
  if (packed) return Ok(true);
  return spill_->Has(frame.id.value, entry->size);
}

Status MemoryFrameStoreAccess::RequireUnpinned() const {
  for (const auto& held : entries_) {
    if (held.second.pins > 0) {
      return Fail(StatusCode::FailedPrecondition, kComponent,
                  "a frame is still pinned; the mapping Pin promised outlives this call");
    }
  }
  return Status::Ok();
}

void MemoryFrameStoreAccess::ForgetAll() {
  // next_id_ stays where it is: see `Open` in the contract.
  entries_.clear();
  heap_used_ = 0;
  spilled_ = 0;
  spill_refusal_.reset();
}

Status MemoryFrameStoreAccess::Open(ProjectId project) {
  if (!project.valid()) {
    return Fail(StatusCode::InvalidArgument, kComponent, "photos are stored for a project");
  }
  if (project == open_) return Status::Ok();
  if (Status unpinned = RequireUnpinned(); !unpinned.ok()) return unpinned;
  if (spill_ != nullptr) {
    if (Status opened = spill_->Open(project); !opened.ok()) return opened;
  }
  ForgetAll();
  open_ = project;
  return Status::Ok();
}

Status MemoryFrameStoreAccess::Remove(ProjectId project) {
  const bool isOpen = project.valid() && project == open_;
  if (isOpen) {
    if (Status unpinned = RequireUnpinned(); !unpinned.ok()) return unpinned;
  }
  if (spill_ != nullptr) {
    if (Status removed = spill_->Remove(project); !removed.ok()) return removed;
  }
  if (isOpen) {
    ForgetAll();
    open_ = ProjectId{};
  }
  return Status::Ok();
}

Result<bool> MemoryFrameStoreAccess::HasPhotosOf(ProjectId project) {
  if (project.valid() && project == open_ && !entries_.empty()) return Ok(true);
  if (spill_ == nullptr) return Ok(false);
  return spill_->HasPhotosOf(project);
}

Status MemoryFrameStoreAccess::Forget(const FrameRef& frame) {
  Entry* entry = Find(frame);
  if (entry == nullptr) return Fail(StatusCode::NotFound, kComponent, "no such frame");
  if (entry->pins > 0) {
    // `Pin` promises its span until `Release`.
    return Fail(StatusCode::FailedPrecondition, kComponent, "frame is still pinned");
  }
  if (entry->inSink) {
    // Whether or not the frame is spilled, since one that was read back still has its copy, and
    // nothing else knows of it. A refusal keeps the entry, so that what the sink still holds goes
    // on being counted.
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

}  // namespace sphanorama
