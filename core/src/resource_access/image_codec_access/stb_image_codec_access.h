#pragma once

#include <span>
#include <vector>

#include "sphanorama/resource_access/frame_store_access.h"
#include "sphanorama/resource_access/image_codec_access.h"

namespace sphanorama {

// A JPEG writer inside the core, over stb's, because a browser's encoders answer too late for a
// call that cannot wait (ADR 0087). It leaves each frame unpinned, in the tier it found it in.
class StbImageCodecAccess final : public IImageCodecAccess {
 public:
  explicit StbImageCodecAccess(IFrameStoreAccess& frames) : frames_(frames) {}

  // An `RGBA8` frame as a JPEG at the spec's quality, one to a hundred, its alpha dropped. With
  // `attachGPanoXmp` it is tagged as part of a sphere: the one the spec names, as wide as the
  // frame, with the frame a band centred on its horizon, or with none named the frame as the whole
  // of one.
  //
  //   InvalidArgument  a quality out of range, a side past a JPEG's 65535, a frame of two gigabytes
  //                    or more, one that is not part of the sphere asked for, and a handle whose
  //                    claims do not fit the bytes held
  //   Unsupported      AVIF and PNG
  //
  // A handle that names the wrong format over as many bytes is written as what it names, since the
  // store does not say what format a frame has.
  Result<std::vector<uint8_t>> Encode(const FrameRef& frame, const EncodeSpec& spec) override;

 private:
  IFrameStoreAccess& frames_;
};

}  // namespace sphanorama
