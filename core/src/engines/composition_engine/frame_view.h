#pragma once

#include <optional>

#include "sphanorama/types.h"
#include "utilities/camera_model.h"
#include "utilities/quaternion.h"

namespace sphanorama {

// One frame as a preview asks about it, millions of times: how squarely it looks a way, and where that
// way lands in it. Its rotation is kept as the camera's axes in the world, so that turning a direction
// into the camera is three dot products.
class FrameView {
 public:
  // The lens as the frame was held (`LensForFrame`).
  FrameView(const Quat& rotation, const Intrinsics& lens);

  const Intrinsics& lens() const { return lens_; }

  // The way the frame looks, a unit vector.
  const Vec3& Ahead() const { return forward_; }

  // The cosine of the angle between that and `way`, a unit vector too.
  double Facing(const Vec3& way) const { return Dot(forward_, way); }

  // Whether a way faced so might land in the frame, or within `radians` of it: most of a sphere's
  // frames face away from any one way, and this spares projecting through them.
  bool MightSee(double facing) const { return facing >= leastFacing_; }
  bool MightSee(double facing, double radians) const {
    return facing >= leastFacing_ - radians;  // an angle changes by more than its cosine does
  }

  // Where a way lands, in the frame or beside it. Nothing where no way it could be is in the picture's
  // plane.
  std::optional<Pixel> Image(const Vec3& way) const {
    const ProjectedPixel at =
        Project(lens_, Vec3{Dot(right_, way), Dot(up_, way), -Dot(forward_, way)});
    if (!at.valid) return std::nullopt;
    return at.pixel;
  }
  // The same, and nothing where that is beside the frame.
  std::optional<Pixel> Landing(const Vec3& way) const {
    const std::optional<Pixel> at = Image(way);
    if (!at || Inside(*at) < 0.0) return std::nullopt;
    return at;
  }

  // How many pixels it is from there to the nearest edge of the frame, below zero outside.
  double Inside(const Pixel& at) const;

  // One in the middle of the frame and nothing at its edges, so that what is weighed by it fades out
  // before the frame ends.
  double Middling(const Pixel& at) const;

  // The square of how far from the middle that is, one in the corners: light falls off with it. No more
  // beside the frame, since a way across the lens lands at no distance that is a number.
  double Outward(const Pixel& at) const;

 private:
  Intrinsics lens_;
  Vec3 right_, up_, forward_;
  double leastFacing_;
};

}  // namespace sphanorama
