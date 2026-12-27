#pragma once
#include <cstdint>
#include <vector>

#include "sphanorama/resource_access/frame_store_access.h"
#include "sphanorama/types.h"
#include "support/scene.h"

namespace sphanorama::test {

// A sphere of photos of a drawn room, and what is wrong with a panorama painted from them.

// How the photos of one sphere differ from what one camera, turned about one point, would have taken.
struct Handheld {
  double armMetres = 0;     // the phone swings round the person, so near things shift
  double misplacedDeg = 0;  // the most that a photo is placed beside where it was taken
  bool automatic = false;   // each photo has an exposure, a tint and darker corners of its own
  int32_t darkPhoto = -1;   // this one gets a fifth of the light
  bool shadowsAtWill =
      false;  // an automatic one lifts the shadows of one photo and not of the next
};

struct PhotographedRoom {
  std::vector<FrameRef> frames;
  GlobalSolution solution;  // where they are placed
};

// The sphere that the page plans, photographed upright through a phone's lens, the longer edge of the
// photos `longEdge` pixels.
PhotographedRoom PhotographSphere(IFrameStoreAccess& store, const Scene& scene, int32_t longEdge,
                                  const Handheld& how);

// The light that comes from every direction of the panorama, seen from the middle of the room: the
// mean over each pixel, row by row.
std::vector<double> TrueLight(const Scene& scene, int32_t width);

// What a person sees wrong in a panorama.
struct Flaws {
  // How much the light changes across a border by itself: more than it does there in either of the two
  // photos that meet. As a logarithm, so 0.1 is a tenth brighter on one side. The mean over all borders,
  // and the worst twentieth of them.
  double step = 0;
  double worstStep = 0;
  // What is wrong when all detail is blurred away, in levels of 255: the mean difference from the room
  // taken at the one exposure and tint that fit the picture best, since a picture has no right brightness.
  double uneven = 0;
  // How much detail there is along the borders, 1 as in the room. Less is blur, and more is something
  // drawn twice.
  double detail = 0;
  double seen = 0;  // the share of the picture that any photo shows
  // The share of the picture that no photo shows: more than 15 levels from all of them, a pixel to the
  // side included. Only photos of one exposure can be asked, since another is another level.
  double strange = 0;
  // The share that is white, and a photo shows there what it is that is so bright.
  double lost = 0;
};

// `light` is `TrueLight` at the picture's width. The photos still have to be in the store.
Flaws Judge(IFrameStoreAccess& store, const FrameRef& picture, const PhotographedRoom& room,
            const std::vector<double>& light);

}  // namespace sphanorama::test
