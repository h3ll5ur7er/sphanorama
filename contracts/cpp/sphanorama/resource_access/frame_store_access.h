#pragma once
#include <span>
#include "sphanorama/types.h"

namespace sphanorama {

// V11 — where pixel bytes live. The only component that knows how much memory there is, and the
// reason a sphere of bursts, near a gigabyte, fits on a phone.
//
// Not mirrored for the page: `Pin` answers a span of the core's own memory, which does not cross as
// a value.
class IFrameStoreAccess {
 public:
  virtual ~IFrameStoreAccess() = default;

  virtual Result<FrameRef> Allocate(int32_t width, int32_t height, PixelFormat) = 0;

  // Brings a frame into memory if it is spilled, and keeps it at that address until `Release`.
  // Engines read pixels only in between.
  //
  // `FrameStoreExhausted` where the frame would no longer fit, and `Internal` where the stored
  // photo could not be read. One whose bytes are damaged is given up, and `Has` says no from then
  // on; any other is still there, and the next `Pin` may succeed.
  virtual Result<std::span<uint8_t>> Pin(const FrameRef&) = 0;
  virtual Status Release(const FrameRef&) = 0;

  // Asked of the store and never carried on the handle: a `FrameRef` copied before a spill would go
  // on saying that the bytes are in memory.
  virtual Result<Residency> ResidencyOf(const FrameRef& frame) = 0;

  // Moves a frame to another tier. Not to `HeapPinned`, which only `Pin` gives.
  //
  //   StorageQuotaExceeded  the device has no room for a spilled frame, which then stays in memory
  //   FailedPrecondition    the frame is pinned, or no project is open to keep it for
  //   Unsupported           a tier this store does not have
  //
  // A photo comes back from the disk slightly changed, once: an opaque `RGBA8` frame is stored with
  // its colour at half the resolution each way (ADR 0103). From then on every `Pin` gives the same
  // bytes, on this page and on later ones, until somebody writes to them. Any other frame comes
  // back bit for bit.
  virtual Status Demote(const FrameRef&, Residency target) = 0;
  // Takes back a spilled frame this store never allocated, under the identity a document names it
  // by: a store dies with its tab, and the documents are what is left. It arrives `Spilled`, and
  // `Pin` faults it in.
  //
  // A document can be damaged. Refused are a shape `Allocate` would not make, a frame larger than
  // the whole heap, and an identity too high for the store to count past. Whether the bytes are
  // there is `Has`'s to say, so that a caller can give up one lost frame and not the capture.
  virtual Status Adopt(const FrameRef& frame) = 0;

  // Whether this frame's bytes can be read back, asked without reading them: true in memory, and
  // for a spilled frame whose whole copy is stored, and false for one this store does not know.
  // Bytes that changed on the disk show only when they are read, and count as lost from then on. A
  // storage that cannot answer is a failure, and not a no.
  virtual Result<bool> Has(const FrameRef&) = 0;

  virtual Status Forget(const FrameRef&) = 0;

  // From here on the spilled frames are this project's: what is demoted is stored with its photos,
  // and what is adopted is looked for among them (ADR 0097). Until the first `Open` nothing can be
  // spilled. Every frame held for another project is forgotten, so one that was not spilled is
  // gone. Opening the project that is open changes nothing.
  //
  //   FailedPrecondition    a frame is still pinned
  //   Busy                  another tab has this project open
  //   StorageQuotaExceeded  not even an empty file fits
  //   Internal              the storage did not open the file, or this browser gives the app none
  //
  // No identity is issued twice, by this store or by another page's, so a `FrameRef` or a document
  // that outlives its frame finds nothing, and never a photo of another capture.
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
