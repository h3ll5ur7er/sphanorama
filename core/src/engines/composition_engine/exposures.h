#pragma once

#include <array>
#include <cstddef>
#include <span>

#include "engines/composition_engine/frame_view.h"
#include "resource_access/frame_store_access/pinned_frame.h"
#include "sphanorama/engines/composition_engine.h"

namespace sphanorama {

// How bright `frame` is, block by block.
FrameGlance GlanceAt(const PinnedFrame& pixels, const FrameRef& frame);

// What was glanced there, read between the middles of the blocks.
FrameGlance::Block Glanced(const FrameGlance& glance, const FrameView& view, const Pixel& at);

// `glances[i]` is of the frame that `views[i]` is. A frame that nothing overlaps has no gain of its own.
FrameExposures EvenedOut(std::span<const FrameView> views,
                         std::span<const FrameGlance* const> glances);

// The light that a picture made of these frames has, looking one way: what the frames make of it together
// that show the same thing there, the ones in whose middle it is most. So what no gain explains changes
// slowly from one frame to the next, and what only one of them saw is left to that one.
class SharedLight {
 public:
  SharedLight(std::span<const FrameView> views, std::span<const FrameGlance* const> glances,
              const FrameExposures& exposures)
      : views_(views), glances_(glances), exposures_(exposures) {}

  struct Gain {
    std::array<float, 3> light;  // logarithms
    // How far what is nearly white in this frame is white: where it is burnt out about there, and no other
    // frame says how much light there was.
    float white = 0;
  };
  // What frame `index` has to be multiplied by for it, `way` landing at `at`.
  Gain GainOf(size_t index, const Vec3& way, const Pixel& at) const;

  // The light of a block of a frame at the one exposure that all of them are brought to, and how much of
  // that is given back looking one way.
  std::array<double, 3> Evened(size_t index, const FrameGlance::Block& block,
                               const Pixel& at) const;
  std::array<double, 3> GivenBack(const Vec3& way) const;

 private:
  std::span<const FrameView> views_;
  std::span<const FrameGlance* const> glances_;
  const FrameExposures& exposures_;
};

}  // namespace sphanorama
