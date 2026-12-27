#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "engines/composition_engine/frame_view.h"
#include "sphanorama/types.h"
#include "utilities/equirect.h"

namespace sphanorama {

// Where a picture shows what several frames see, each a little elsewhere.
//
// A phone in a hand moves as it turns, and near things then lie beside each other by degrees that no
// turning of the frames takes back. So every frame is shifted, direction by direction, to where the frames
// that match there have a thing between them, nearest to where those have it in whose middle it is most. Where
// one frame fades into the next both show it in the same place, and in a frame's own middle nothing moves
// (ADR 0113).
class SharedPlaces {
 public:
  // `views[i]` is of `solution.frames[i]`. What the solution has no matches for is not shifted.
  SharedPlaces(const GlobalSolution& solution, std::span<const FrameView> views);

  // Whether nothing is shifted anywhere.
  bool still() const { return pairs_.empty(); }

  // What to add to `way` before looking it up in frame `index`.
  Vec3 ShiftOf(size_t index, const Vec3& way) const;

  // Where `way` lands in a frame once shifted by that. Unshifted where that would be beside the frame, whose
  // edge has little to say anyway.
  static std::optional<Pixel> Landing(const FrameView& view, const Vec3& way, const Vec3& shift) {
    const std::optional<Pixel> at =
        view.Landing(Vec3{way.x + shift.x, way.y + shift.y, way.z + shift.z});
    return at ? at : view.Landing(way);
  }

 private:
  // The things that two frames both have: where between them each lies, and how far the first has it from
  // the second.
  struct Pair {
    size_t a, b;
    struct Thing {
      Vec3 at;
      Vec3 apart;
    };
    std::vector<Thing> things;
  };
  // The shifts at one point of the grid, of the frames that have one there.
  struct Shift {
    size_t frame;
    Vec3 by;
  };
  struct Point {
    bool known = false;
    std::vector<Shift> shifts;
  };

  const Point& At(int32_t column, int32_t row) const;

  std::span<const FrameView> views_;
  std::vector<Pair> pairs_;
  // Worked out where somebody asks, since one call paints one frame and that is a part of the sphere.
  mutable std::vector<Point> grid_;
};

}  // namespace sphanorama
