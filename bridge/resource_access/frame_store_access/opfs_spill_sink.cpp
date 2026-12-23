#include "resource_access/frame_store_access/opfs_spill_sink.h"

#include <emscripten/emscripten.h>

namespace sphanorama::bridge {
namespace {

constexpr const char* kComponent = "OpfsSpillSink";

// The host side of the port. Each call is synchronous on the worker's sync access handle, which
// is the entire reason the core is in a worker (ADR 0019).
//
// Frame ids cross as doubles because that is what a JavaScript number is. They come from the
// store's own counter, and `Adopt` refuses to step it past 2^52 (`IdentityWithHeadroom`), so every
// one of them is exact. So is a project's, which the page issued as one, and a hash, by `ISpillSink`.
// Nothing here asks whether there is a host: the store is given this sink only where there is.
//
// The byte spans cross as a pointer and a length, viewed through HEAPU8 rather than copied. The
// view is taken and used inside one synchronous call with no allocation in between, so memory
// growth cannot detach it underneath: growth happens on the C++ side of a call, never inside
// one of these.

EM_JS(int32_t, host_spill_available, (), {
  return Module.sphSpill ? 1 : 0;
});

constexpr int32_t kNowhere = -2;

// 1 for written, 0 for refused, -1 where no project is open, `kNowhere` where this page has no files.
EM_JS(int32_t, host_spill_write, (double frame, const uint8_t* bytes, int32_t size, double hash), {
  const wrote = Module.sphSpill.write(frame, HEAPU8.subarray(bytes, bytes + size), hash);
  return wrote === 'nowhere' ? -2 : wrote === null ? -1 : wrote ? 1 : 0;
});

// The hash the frame was written with, or -1 where it could not be read.
EM_JS(double, host_spill_read, (double frame, uint8_t* into, int32_t size), {
  const hash = Module.sphSpill.read(frame, HEAPU8.subarray(into, into + size));
  return hash === null ? -1 : hash;
});

EM_JS(int32_t, host_spill_has, (double frame, double size), {
  const held = Module.sphSpill.has(frame, size);
  return held === null ? -1 : held ? 1 : 0;
});

EM_JS(int32_t, host_spill_drop, (double frame), {
  return Module.sphSpill.drop(frame) ? 1 : 0;
});

constexpr int32_t kNoFiles = 3;

// 0 for done, 1 for a project another tab has open, 2 for no room, `kNoFiles` for anything else.
EM_JS(int32_t, host_spill_open, (double project), {
  const said = Module.sphSpill.open(project);
  return said === 'ok' ? 0 : said === 'busy' ? 1 : said === 'full' ? 2 : 3;
});

EM_JS(int32_t, host_spill_remove, (double project), {
  const said = Module.sphSpill.remove(project);
  return said === 'ok' ? 0 : said === 'busy' ? 1 : said === 'full' ? 2 : 3;
});

EM_JS(int32_t, host_spill_has_photos_of, (double project), {
  const has = Module.sphSpill.hasPhotosOf(project);
  return has === null ? -1 : has ? 1 : 0;
});

Status AsStatus(int32_t answered) {
  if (answered == 0) return Status::Ok();
  if (answered == 1) {
    return Fail(StatusCode::Busy, kComponent,
                "This capture is open in another tab of this browser. Close that tab, then try again.");
  }
  if (answered == 2) {
    return Fail(StatusCode::StorageQuotaExceeded, kComponent, "there is no room for the photos' files");
  }
  return Fail(StatusCode::Internal, kComponent,
              "This browser would not give the app the files for the photos of this capture. Reload, then "
              "try again.");
}

}  // namespace

bool OpfsSpillSink::Available() { return host_spill_available() != 0; }

Status OpfsSpillSink::Write(uint64_t frame, std::span<const uint8_t> bytes, uint64_t hash) {
  if (bytes.empty()) return Fail(StatusCode::InvalidArgument, kComponent, "nothing to spill");
  const int32_t wrote = host_spill_write(static_cast<double>(frame), bytes.data(),
                                         static_cast<int32_t>(bytes.size()), static_cast<double>(hash));
  if (wrote == kNowhere) {
    return Fail(StatusCode::Unsupported, kComponent, "this page has no files to keep photos in");
  }
  if (wrote < 0) return Fail(StatusCode::FailedPrecondition, kComponent, "no project is open");
  if (wrote == 0) {
    // The host does not say why, and the honest reason on a phone is almost always the same one:
    // there is no more room. A caller that could tell the two apart would do nothing different —
    // the store keeps the frame in the heap either way.
    return Fail(StatusCode::StorageQuotaExceeded, kComponent,
                "the spill file would not take this frame");
  }
  return Status::Ok();
}

Result<uint64_t> OpfsSpillSink::Read(uint64_t frame, std::span<uint8_t> bytes) {
  if (bytes.empty()) {
    return Err<uint64_t>(StatusCode::InvalidArgument, kComponent, "nothing to read into");
  }
  const double hash = host_spill_read(static_cast<double>(frame), bytes.data(),
                                      static_cast<int32_t>(bytes.size()));
  if (hash < 0) {
    return Err<uint64_t>(StatusCode::Internal, kComponent, "the spilled frame could not be read back");
  }
  return Ok(static_cast<uint64_t>(hash));
}

Result<bool> OpfsSpillSink::Has(uint64_t frame, int64_t size) {
  const int32_t said = host_spill_has(static_cast<double>(frame), static_cast<double>(size));
  if (said < 0) {
    return Err<bool>(StatusCode::Unsupported, kComponent, "this spill host cannot say what it holds");
  }
  return Ok(said != 0);
}

Status OpfsSpillSink::Open(ProjectId project) {
  return AsStatus(host_spill_open(static_cast<double>(project.value)));
}

Status OpfsSpillSink::Remove(ProjectId project) {
  return AsStatus(host_spill_remove(static_cast<double>(project.value)));
}

Result<bool> OpfsSpillSink::HasPhotosOf(ProjectId project) {
  const int32_t said = host_spill_has_photos_of(static_cast<double>(project.value));
  if (said < 0) return AsStatus(kNoFiles);
  return Ok(said != 0);
}

Status OpfsSpillSink::Drop(uint64_t frame) {
  if (host_spill_drop(static_cast<double>(frame)) == 0) {
    return Fail(StatusCode::Internal, kComponent, "the spilled frame could not be released");
  }
  return Status::Ok();
}

}  // namespace sphanorama::bridge
