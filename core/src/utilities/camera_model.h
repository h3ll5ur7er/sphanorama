#pragma once

#include "sphanorama/types.h"

namespace sphanorama {

// The lens, as maths: projection between a direction the camera looks in and the pixel that direction
// lands on, and back.
//
// **Directions, not points.** A panorama taken from one place is a pure rotation (ADR 0005), so
// there is no depth here: every point along a direction lands on the same pixel.
//
// **Camera space** is the rest of the core's: **-Z forward, +Y up, +X right**, matching
// `Direction(q)` in utilities/quaternion.h and the browser's DeviceOrientation. **Image space** is
// the ordinary raster one: **+x right, +y down**, origin at the image's top-left corner, so a pixel
// centre sits at a half-integer. The Y axis flips between the two, which is the easiest thing here to
// get silently wrong.
//
// **Distortion is Brown-Conrady** in OpenCV's order, so `k1 k2 p1 p2 k3` from a calibration elsewhere
// can be used unchanged. Its `cx` and `cy` are **half a pixel out**: OpenCV puts a pixel's centre at
// an integer, so a centred lens has `cx = (width - 1) / 2` there and `width / 2` here.

// A point in image space. Not `Vec3` with a dead component: a pixel that cannot be mistaken for a
// direction is worth more than the reuse.
struct Pixel {
  double x = 0, y = 0;
};

// Whether these intrinsics describe a camera at all: every field this model reads finite, a positive
// focal length on both axes, an image with area, and the optical centre inside it. A
// default-constructed `Intrinsics` is not usable, which is what a capture holds before a build has
// estimated its lens.
bool IsUsableLens(const Intrinsics& lens);

// Intrinsics for a lens of a stated field of view over an image of a stated size, with no
// distortion. The only place intrinsics are invented rather than measured: it seeds an estimate, and
// renders synthetic datasets whose truth is known because the lens was chosen. A real lens is
// estimated by `IRegistrationEngine::Refine`, which sets `estimated` (ADR 0066); this does not.
//
// An unusable lens for a field of view that is not a lens: zero, negative, 180 degrees or wider, or
// not a number.
Intrinsics LensFromFieldOfView(double horizontalFovDeg, double verticalFovDeg, int32_t width,
                               int32_t height);

// The lens a frame of `width` by `height` was taken through: `lens` when the frame is its shape,
// and `lens` turned a quarter when the frame is its shape turned, since a phone turned about the
// way it looks hands back its frames the other way round and its lens is the same glass. Which way
// it turned the frame's shape cannot say, so only a lens that reads the same either way turns: its
// centre in the middle of its frame, to a millionth of a pixel, no tangential distortion and no
// rolling shutter. Anything
// else, and a frame of neither shape, answers a lens `IsUsableLens` refuses.
Intrinsics LensForFrame(const Intrinsics& lens, int32_t width, int32_t height);

// The field of view these intrinsics imply, in degrees: the angle from the optical centre out to one
// edge plus the angle out to the other, measured by asking the model where those edges look. So a
// barrelled lens reports the wider angle it sees, and one whose centre is off sees less than a
// centred one of the same focal length.
//
// 0, the contract's word for "will not say", for an unusable lens or one with an edge no direction
// lands on.
double HorizontalFovDeg(const Intrinsics& lens);
double VerticalFovDeg(const Intrinsics& lens);

// The farthest from straight ahead that any point of the frame looks, in radians: a direction farther
// off than this has no image in it, which costs a caller one dot product to know instead of a
// `Project`. A quarter turn, which rules out nothing in front of the lens, where that is not known: an
// unusable lens, one with a corner no direction lands on, and one with tangential distortion, whose
// farthest point need not be a corner.
double WidestAngleRad(const Intrinsics& lens);

// Not `Projection`, which in the contracts is what a panorama is rendered into.
struct ProjectedPixel {
  // Only when `valid`. A refusal leaves this at the origin, which is an ordinary pixel, so the flag is
  // the only answer.
  Pixel pixel;
  // Whether the direction has an image at all. Refused: an unusable lens or a direction that is not a
  // measurement; a direction at or behind the plane through the optical centre; and one at or past
  // the *first* radius where the distortion stops increasing, where the image folds back over itself
  // and two directions share a pixel. First and not nearest, since the slope can turn negative and
  // come back, and a radius past that dip is folded over however healthy the slope is there.
  bool valid = false;
};

// A direction in camera space projected to the pixel it lands on. The direction need not be a
// unit vector; only its bearing is read.
ProjectedPixel Project(const Intrinsics& lens, const Vec3& cameraSpace);

struct UnprojectedDirection {
  // Unit, and only when `valid`. A refusal leaves this zero, which `Normalize` passes on quietly.
  Vec3 direction;
  bool valid = false;
};

// The direction that lands on a pixel — `Project` run backwards.
//
// Brown-Conrady has no closed-form inverse, so this solves for one by damped Newton and **refuses
// rather than answering approximately** where the solution does not land back on the pixel it was
// given: a best guess would be a wrong rotation later that nothing would attribute to the lens.
//
// `Project` accepting a direction is not quite a promise that this takes it back: of 625,953 in-frame
// pixels it accepts over a grid of lenses, six are refused here, all at extreme tangential distortion
// with a strong negative k2.
UnprojectedDirection Unproject(const Intrinsics& lens, const Pixel& pixel);

}  // namespace sphanorama
