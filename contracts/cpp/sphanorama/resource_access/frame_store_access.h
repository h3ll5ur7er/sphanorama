#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V11 — where pixel bytes live. The only component that knows how much memory exists, and the
// reason a 15 GB sphere of bursts fits on a phone.
//
// Not marked as a boundary: this contract moves bytes through the shared heap rather than
// through marshalled values, so its TypeScript adapter is written against the shared-heap
// protocol rather than mirroring this signature. See ADR 0009.
class IFrameStoreAccess {
 public:
  virtual ~IFrameStoreAccess() = default;

  virtual Result<FrameRef> Allocate(int32_t width, int32_t height, PixelFormat) = 0;

  // Pin promotes to HeapPinned, faulting in from spill if needed, and guarantees the mapping
  // until Release. Engines read pixels only between Pin and Release.
  //
  // Refused with `FrameStoreExhausted` where the frame would no longer fit in memory.
  virtual Result<std::span<uint8_t>> Pin(const FrameRef&) = 0;
  virtual Status Release(const FrameRef&) = 0;

  // Residency is store state rather than frame identity, so it is queried, never carried on
  // the handle: a FrameRef copied before a spill would otherwise lie about where its bytes are.
  virtual Result<Residency> ResidencyOf(const FrameRef& frame) = 0;

  // Moves a frame to a cheaper tier. Only tiers a demotion can actually produce are accepted:
  // `HeapPinned` is what Pin establishes and not something a store may assert on its own, and a
  // store with no GPU tier refuses `GpuTexture` rather than pretending. Taking any value would
  // have ResidencyOf reporting a state that was never true.
  //
  // `StorageQuotaExceeded` where the device has no room for a spilled frame, and `FailedPrecondition`
  // where no project is open to keep it for. It then stays in memory.
  //
  // A photo that is spilled comes back slightly changed, once: an opaque `RGBA8` frame is stored with its
  // colour at half the resolution each way (ADR 0103). From then on every `Pin` gives the same bytes, on
  // this page and on later ones, until somebody writes to them. Any other frame comes back bit for bit.
  virtual Status Demote(const FrameRef&, Residency target) = 0;
  // Takes back a frame this store never allocated, whose bytes are already in the sink.
  //
  // The identity comes from the caller, which is the whole point of it: a store dies with its
  // tab, and after a reload the only thing left naming the frames a capture took is the session
  // document. The frame arrives `Spilled` and a later `Pin` faults it in exactly as it would one
  // this store had demoted itself.
  //
  // The handle comes from a document, which can be damaged. Refused are a shape `Allocate` would not
  // make, a frame larger than the whole heap, and an identity too high for the store to count past.
  //
  // It does not check that the bytes are down there: `Has` does, so that a caller can give up one lost
  // frame rather than the capture.
  virtual Status Adopt(const FrameRef& frame) = 0;

  // Whether this frame's bytes can be read back, asked without reading them: true for a frame in
  // memory, and for a spilled one whose whole copy is still stored. False for one this store does not
  // know. It is how a resumed capture finds the cells whose photos are gone, since `Adopt` does not
  // check. Bytes that changed on the disk show only when they are read, and count as lost from then on.
  // Fallible, since storage can be there and unable to answer.
  virtual Result<bool> Has(const FrameRef&) = 0;

  virtual Status Forget(const FrameRef&) = 0;

  // From here on the spilled frames are this project's: what is demoted is stored with its photos, and
  // what is adopted is looked for among them (ADR 0097). Until the first `Open` nothing can be spilled.
  //
  // Every frame held for another project is forgotten, with no stored byte of any project touched, so
  // one that was not spilled is gone. Opening the project that is open changes nothing. Refused, with
  // nothing changed, while a frame is pinned, since Pin promises its mapping until Release; `Busy`
  // while another tab has this project open; and `StorageQuotaExceeded` where not even an empty file fits.
  //
  // No frame identity is issued twice, by this store or by the store of another page: a `FrameRef` or a
  // document that outlives its frame then finds nothing, rather than a photo of another capture.
  virtual Status Open(ProjectId project) = 0;

  // Deletes every photo stored for a project, and is a success where there is none. Where that project
  // is the open one its frames are forgotten too, and nothing can be spilled until the next `Open`.
  // Refused as `Open` is, and where the storage does not answer, which is not to have none.
  virtual Status Remove(ProjectId project) = 0;

  // Whether this store has any photo of a project: stored on the device, whether or not the project is
  // open, or still in memory for the open one.
  virtual Result<bool> HasPhotosOf(ProjectId project) = 0;
};

}  // namespace sphanorama
