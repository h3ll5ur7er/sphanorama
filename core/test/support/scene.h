#pragma once
#include <cstdint>
#include <functional>

#include "sphanorama/resource_access/frame_store_access.h"
#include "sphanorama/types.h"

namespace sphanorama::test {

// Rooms drawn by arithmetic and photographed through a pinhole, for what the photographed panorama
// (ADR 0059) cannot hold: blank walls, the same thing hung twice, and walls near enough that a phone
// swung on an arm sees them shift. Drawn here rather than by `tools/synth_dataset.py`, so a test of
// a whole capture needs no `uv`.

// The brightness, 0 to 255, seen from `from` looking along `along`, which need not be unit. In
// metres from the room's centre, y up.
using Scene = std::function<double(const Vec3& from, const Vec3& along)>;

// An 8 x 6 x 2.7 m office: plain painted walls and ceiling, a faint carpet, and few things on them
// — six windows, two doors, two shelves and four lamps, no two alike.
Scene SparseOffice();

// A 5 x 4 x 2.6 m room with something to see on every wall, the floor and the ceiling.
Scene FurnishedRoom();

// A furnished hall too large to shift as the phone moves, with a plain wall ahead. Two pictures hang
// on it, one planned cell apart: copies of one, or two different ones.
Scene HallWithTwoPictures(bool same);

// Upright stripes 0.16 degrees apart: wider than a pixel of a phone's frame and narrower than one of
// a 2048-wide panorama, whose honest picture of them is flat grey.
Scene FineStripes();
inline constexpr double kFineStripesMean = 128.0;

// One press of the shutter.
struct Shot {
  Quat orientation;            // device to world, as `PoseSample` reports it
  Vec3 position;               // metres from the room's centre
  double noise = 1.5;          // standard deviation of the sensor's noise, in levels
  double exposure = 1.0;       // multiplies the brightness before the noise
  int32_t smearPx = 1;         // how far the picture slid sideways while the shutter was open
  uint32_t seed = 1;           // of the noise
};

// What `shot` records through `lens`, as an `RGBA8` frame that belongs to the caller. The lens is a
// pinhole: its distortion is not read. Worked out here rather than asked of `camera_model`, so that
// a mistake there cannot cancel itself (ADR 0050).
Result<FrameRef> Photograph(IFrameStoreAccess& store, const Scene& scene, const Intrinsics& lens,
                            const Shot& shot);

}  // namespace sphanorama::test
