#pragma once

#include <optional>
#include <span>
#include <vector>

#include "engines/composition_engine/frame_view.h"
#include "resource_access/frame_store_access/pinned_frame.h"
#include "sphanorama/engines/composition_engine.h"

namespace sphanorama {

// How bright `frame` is, block by block.
FrameGlance GlanceAt(const PinnedFrame& pixels, const FrameRef& frame);

// What was glanced there, read between the middles of the blocks.
FrameGlance::Block Glanced(const FrameGlance& glance, const FrameView& view, const Pixel& at);

// What the frames' light is multiplied by, so that where two of them look the same way they show the
// same: every frame's exposure and tint, and the light that the lens they share loses in the corners.
struct Exposures {
  std::vector<double> gains;  // logarithms, three to a frame
  double falloff = 0;         // the logarithm of what the corners get back
};

// `glances[i]` is of the frame that `views[i]` is. A frame that nothing overlaps has a gain of nothing.
Exposures EvenedOut(std::span<const FrameView> views, std::span<const FrameGlance* const> glances);

// The light that a picture made of these frames has, looking one way: what the frames there make of it
// together, the ones in whose middle it is most. So it changes slowly from one frame to the next.
class SharedLight {
 public:
  SharedLight(std::span<const FrameView> views, std::span<const FrameGlance* const> glances,
              std::span<const double> gains, double falloff)
      : views_(views), glances_(glances), gains_(gains), falloff_(falloff) {}

  // The logarithms of what frame `index` has to be multiplied by for it, `way` landing at `at`.
  std::array<float, 3> GainOf(size_t index, const Vec3& way, const Pixel& at) const;

 private:
  std::array<double, 3> Evened(size_t index, const FrameGlance::Block& block,
                               const Pixel& at) const;

  std::span<const FrameView> views_;
  std::span<const FrameGlance* const> glances_;
  std::span<const double> gains_;
  double falloff_;
};

}  // namespace sphanorama
