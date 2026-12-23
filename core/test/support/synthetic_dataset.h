#pragma once
#include <string>
#include <vector>

#include "sphanorama/resource_access/frame_store_access.h"
#include "sphanorama/types.h"

namespace sphanorama {

// A frame `tools/synth_dataset.py` rendered, and the rotation it was rendered at.
struct SyntheticFrame {
  // `RGBA8`, and the caller's to `Forget`. Its bytes are signed, which the format cannot say: a
  // byte `b` of the file stands for `b / 255 * 2 - 1` (`convention.pixel_encoding` in `truth.json`).
  FrameRef frame;
  // Device to world, as the file spells it: a negative scalar part is kept, since `ScoreRotations`
  // takes the double cover off itself.
  Quat trueRotation;
};

struct SyntheticDataset {
  // The true lens, so `estimated` stays false; and a true global shutter, so a rolling shutter time
  // of 0 is the answer here rather than the "unknown" it can also mean.
  Intrinsics lens;
  std::vector<SyntheticFrame> frames;
};

// Reads the dataset in `directory` into `store` (ADR 0053). `NotFound` for a file that is not
// there; `InvalidArgument` for one that does not say, exactly, what a measurement needs of it. After
// a refusal the store may still hold frames read before it.
Result<SyntheticDataset> LoadSyntheticDataset(IFrameStoreAccess& store, const std::string& directory);

// The dataset's `reference.ppm`, the world its frames were rendered from as a `width` x `height`
// preview should draw it (ADR 0068). Refused at any other size: it is another preview's reference.
// The caller's to `Forget`, and in the frames' signed encoding.
Result<FrameRef> LoadSyntheticReference(IFrameStoreAccess& store, const std::string& directory,
                                        int32_t width, int32_t height);

}  // namespace sphanorama
