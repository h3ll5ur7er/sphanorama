#include "utilities/camera_model.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "utilities/quaternion.h"

namespace sphanorama {

// **On the guards below.** Each refuses at the first point its question can be answered, although a
// later one would often catch the same input. What would do the catching otherwise is a NaN running
// through a polynomial and failing a comparison, which `-ffast-math` withdraws and another libm may
// round differently. So most of them can be removed one at a time without a test failing. Two cannot
// be done without:
//
//   - `Unproject`'s `check.valid`: a refused `ProjectedPixel` carries the pixel (0, 0), so without it
//     that one input pixel gets a confident wrong direction.
//   - `Project`'s `isfinite(u, v)`: with `k3 = 1e293` every intermediate is finite and positive and
//     only `fx * xd` overflows, with nothing after it to notice.

namespace {

constexpr double kDegToRad = std::numbers::pi / 180.0;
constexpr double kRadToDeg = 180.0 / std::numbers::pi;

// How far an unprojected direction may land from the pixel it came from when projected back, in
// normalised image units — tight enough that a distortion which does not invert is caught, loose
// enough that an ordinary one is never refused for rounding. It binds only near a fold: a lens
// without one round-trips within about 3e-14, over four orders under it (measured over every second
// pixel: undistorted 1.7e-16, the five-term barrel 9.9e-15, the 115-degree ultra-wide 2.8e-14).
// Each axis is judged in its own focal length, so in pixels it is fx times this across and fy
// times this down, and it holds an answer under a millionth of a pixel only while both are below
// 1000.
constexpr double kInverseToleranceNormalised = 1e-9;

// Brown-Conrady is inverted by damped Newton, which stops as soon as it has stopped moving.
//
// Not by the obvious fixed point, xn <- (xd - tangential(xn)) / radial(xn), which cycles on lenses
// that fold nowhere: a 115-degree lens with k1 = -0.3, k2 = 0.1 loses a quarter of its frame to it.
//
// Measured over every accepted in-frame pixel of the lenses in this file's tests: a median of 1 pass
// undistorted and 4 to 5 distorted, 12 at most. So twenty is a ceiling with room in it, and running
// out is a failure to converge.
constexpr int kInverseIterations = 20;

// How many halvings a damped step may take, and how many times the first guess may be pulled toward
// the optical centre before the model is defined where it stands. Thirty is a factor of a billion.
constexpr int kBacktrackSteps = 30;

// A Newton step this small has arrived: the method roughly squares its error each pass, so what is
// left is far below the tolerance above.
constexpr double kSettledStepNormalised = 1e-14;

bool HasDistortion(const Intrinsics& lens) {
  return lens.k1 != 0.0 || lens.k2 != 0.0 || lens.k3 != 0.0 || lens.p1 != 0.0 || lens.p2 != 0.0;
}

// The radial polynomial, and the slope of r * radial(r^2) with respect to r. The slope decides whether
// a pixel exists at all: where the map stops increasing the image folds back over itself, two
// directions land on one pixel, and there is no inverse to find.
double Radial(const Intrinsics& lens, double r2) {
  return 1.0 + r2 * (lens.k1 + r2 * (lens.k2 + r2 * lens.k3));
}

double RadialSlope(const Intrinsics& lens, double r2) {
  return 1.0 + r2 * (3.0 * lens.k1 + r2 * (5.0 * lens.k2 + r2 * 7.0 * lens.k3));
}

// Where the distortion sends a point, and its Jacobian there. In one evaluation, so that the solver
// and the fold test cannot disagree about where the fold is.
//
// Where the determinant stops being positive the map has folded. For a purely radial lens it factors
// into `Radial(r2) * RadialSlope(r2)`, which is why that case is settled in closed form below; `p1`
// and `p2` are not radial and nothing about the polynomial constrains them.
struct Distorted {
  double x = 0, y = 0;          // the distorted point
  double dxdx = 0, dydy = 0;    // the Jacobian's diagonal
  double cross = 0;             // both off-diagonal terms — the map is a gradient field, so they
                                // are equal, which is why there is one of them
  double radial = 0;
  double determinant = 0;
};

Distorted DistortAt(const Intrinsics& lens, double xn, double yn) {
  Distorted at;
  const double r2 = xn * xn + yn * yn;
  at.radial = Radial(lens, r2);
  at.x = xn * at.radial + 2.0 * lens.p1 * xn * yn + lens.p2 * (r2 + 2.0 * xn * xn);
  at.y = yn * at.radial + lens.p1 * (r2 + 2.0 * yn * yn) + 2.0 * lens.p2 * xn * yn;
  const double dRadial = lens.k1 + r2 * (2.0 * lens.k2 + r2 * 3.0 * lens.k3);   // d(radial)/d(r2)
  at.dxdx = at.radial + 2.0 * xn * xn * dRadial + 2.0 * lens.p1 * yn + 6.0 * lens.p2 * xn;
  at.dydy = at.radial + 2.0 * yn * yn * dRadial + 6.0 * lens.p1 * yn + 2.0 * lens.p2 * xn;
  at.cross = 2.0 * xn * yn * dRadial + 2.0 * lens.p1 * xn + 2.0 * lens.p2 * yn;
  at.determinant = at.dxdx * at.dydy - at.cross * at.cross;
  return at;
}

double DistortionJacobian(const Intrinsics& lens, double xn, double yn) {
  return DistortAt(lens, xn, yn).determinant;
}

// Whether the model is defined at a point at all — somewhere a Newton step may stand.
bool DefinedAt(const Distorted& at) { return at.radial > 0.0 && at.determinant > 0.0; }

// Whether the radial map increases over the *whole* way out to this radius, rather than merely at it.
// `RadialSlope` is a cubic in r^2 and can dip below zero and come back: with k1 = -1 and k2 = 0.3 it is
// negative between r = 0.650 and r = 1.256, and asking only at the endpoint would admit two directions
// 39 degrees apart to one pixel, which no round trip can tell apart.
//
// The slope is 1 at the optical centre, so it is enough to check the endpoint and every local minimum
// inside the interval. Those sit at the roots of the slope's own derivative,
// 3k1 + 10k2 u + 21k3 u^2 in u = r^2, so there are at most two to try.
bool RadialMapIncreasesUpTo(const Intrinsics& lens, double r2) {
  if (!(RadialSlope(lens, r2) > 0.0)) return false;

  const double a = 21.0 * lens.k3;
  const double b = 10.0 * lens.k2;
  const double c = 3.0 * lens.k1;

  // A turning point outside (0, r2) says nothing about this interval, and neither does one that is not
  // finite: it compares false on both bounds.
  const auto climbsAt = [&](double u) {
    if (!(u > 0.0 && u < r2)) return true;
    return RadialSlope(lens, u) > 0.0;
  };

  if (a == 0.0) {
    // The slope is affine in u (or constant), so it cannot turn: the endpoint settled it.
    if (b == 0.0) return true;
    return climbsAt(-c / b);
  }
  const double discriminant = b * b - 4.0 * a * c;
  // `b*b` and `4ac` can each overflow, and `inf - inf` is NaN: "could not tell", not "no real roots",
  // which would skip both checks below.
  if (!std::isfinite(discriminant)) return false;
  if (discriminant < 0.0) return true;   // never turns, so the endpoint settled it
  const double root = std::sqrt(discriminant);
  return climbsAt((-b + root) / (2.0 * a)) && climbsAt((-b - root) / (2.0 * a));
}

// Whether the distortion is invertible everywhere on the straight line from the optical centre out
// to this point — the property `Project` promises and `Unproject` relies on.
//
// The radial part is exact. The tangential part has no cheap closed form for where it first folds, so
// the determinant is **sampled** along the ray, and a fold thinner than a sixty-fourth of it would
// slip through. The round trip cannot stand in for this: past a fold the answer is a genuine
// preimage, only the wrong one of two, and a lens has answered 86 degrees out that way.
bool DistortionInvertsAlongTheRay(const Intrinsics& lens, double xn, double yn) {
  if (!RadialMapIncreasesUpTo(lens, xn * xn + yn * yn)) return false;
  if (lens.p1 == 0.0 && lens.p2 == 0.0) return true;   // radial only, and that was exact

  constexpr int kRaySamples = 64;
  for (int i = 1; i <= kRaySamples; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(kRaySamples);
    if (!(DistortionJacobian(lens, xn * t, yn * t) > 0.0)) return false;
  }
  return true;
}

}  // namespace

bool IsUsableLens(const Intrinsics& lens) {
  // rollingShutterLineTimeNs is deliberately not read: it says when a row was exposed, not where a
  // direction lands, and a lens with an unknown line time is still a lens.
  if (!std::isfinite(lens.fx) || !std::isfinite(lens.fy) || !std::isfinite(lens.cx) ||
      !std::isfinite(lens.cy) || !std::isfinite(lens.k1) || !std::isfinite(lens.k2) ||
      !std::isfinite(lens.k3) || !std::isfinite(lens.p1) || !std::isfinite(lens.p2)) {
    return false;
  }
  if (lens.fx <= 0.0 || lens.fy <= 0.0) return false;
  if (lens.width <= 0 || lens.height <= 0) return false;
  // The optical centre has to be inside the image: the fold reasoning, the field of view and the
  // projection were none of them written for a lens where it is not.
  return lens.cx > 0.0 && lens.cx < static_cast<double>(lens.width) && lens.cy > 0.0 &&
         lens.cy < static_cast<double>(lens.height);
}

Intrinsics LensFromFieldOfView(double horizontalFovDeg, double verticalFovDeg, int32_t width,
                               int32_t height) {
  Intrinsics lens;
  if (!std::isfinite(horizontalFovDeg) || !std::isfinite(verticalFovDeg)) return lens;
  if (horizontalFovDeg <= 0.0 || verticalFovDeg <= 0.0) return lens;
  // At 180 degrees the half-angle's tangent is infinite. `RingsCoveragePlannerEngine` lets exactly
  // 180 through and this does not.
  if (horizontalFovDeg >= 180.0 || verticalFovDeg >= 180.0) return lens;
  if (width <= 0 || height <= 0) return lens;

  const double halfWidth = static_cast<double>(width) / 2.0;
  const double halfHeight = static_cast<double>(height) / 2.0;
  lens.fx = halfWidth / std::tan(horizontalFovDeg * kDegToRad / 2.0);
  lens.fy = halfHeight / std::tan(verticalFovDeg * kDegToRad / 2.0);
  lens.cx = halfWidth;
  lens.cy = halfHeight;
  lens.width = width;
  lens.height = height;
  return lens;
}

Intrinsics LensForFrame(const Intrinsics& lens, int32_t width, int32_t height) {
  if (!IsUsableLens(lens)) return Intrinsics{};
  if (width == lens.width && height == lens.height) return lens;
  if (width != lens.height || height != lens.width) return Intrinsics{};
  // A centre in the middle and radial distortion are the same about the optical axis turned
  // either way; the frame has rotated a quarter, so its axes, and their focal lengths, swap. The
  // middle to a millionth of a pixel, since a lens rescaled to its frames can land a rounding off.
  constexpr double kMiddlePx = 1e-6;
  const bool centred =
      std::abs(lens.cx - static_cast<double>(lens.width) / 2.0) <= kMiddlePx &&
      std::abs(lens.cy - static_cast<double>(lens.height) / 2.0) <= kMiddlePx;
  if (!centred || lens.p1 != 0.0 || lens.p2 != 0.0 || lens.rollingShutterLineTimeNs != 0.0) {
    return Intrinsics{};
  }
  Intrinsics turned = lens;
  turned.fx = lens.fy;
  turned.fy = lens.fx;
  turned.cx = lens.cy;
  turned.cy = lens.cx;
  turned.width = lens.height;
  turned.height = lens.width;
  return turned;
}

// Asked of the model rather than read off the focal length, because distortion counts: on the test
// suite's distorted lens fx alone says 66 degrees and the frame subtends nearly 73.
double HorizontalFovDeg(const Intrinsics& lens) {
  if (!IsUsableLens(lens)) return 0.0;
  const UnprojectedDirection left = Unproject(lens, Pixel{0.0, lens.cy});
  const UnprojectedDirection right =
      Unproject(lens, Pixel{static_cast<double>(lens.width), lens.cy});
  if (!left.valid || !right.valid) return 0.0;
  return AngleBetweenDirections(left.direction, right.direction) * kRadToDeg;
}

double VerticalFovDeg(const Intrinsics& lens) {
  if (!IsUsableLens(lens)) return 0.0;
  const UnprojectedDirection top = Unproject(lens, Pixel{lens.cx, 0.0});
  const UnprojectedDirection bottom =
      Unproject(lens, Pixel{lens.cx, static_cast<double>(lens.height)});
  if (!top.valid || !bottom.valid) return 0.0;
  return AngleBetweenDirections(top.direction, bottom.direction) * kRadToDeg;
}

double WidestAngleRad(const Intrinsics& lens) {
  constexpr double kQuarterTurn = std::numbers::pi / 2.0;
  if (lens.p1 != 0.0 || lens.p2 != 0.0) return kQuarterTurn;
  const double w = lens.width;
  const double h = lens.height;
  double widest = 0.0;
  for (const Pixel& corner : {Pixel{0.0, 0.0}, Pixel{w, 0.0}, Pixel{0.0, h}, Pixel{w, h}}) {
    const UnprojectedDirection ray = Unproject(lens, corner);
    if (!ray.valid) return kQuarterTurn;
    widest = std::max(widest, AngleBetweenDirections(ray.direction, Vec3{0.0, 0.0, -1.0}));
  }
  return widest;
}

ProjectedPixel Project(const Intrinsics& lens, const Vec3& cameraSpace) {
  ProjectedPixel out;
  if (!IsUsableLens(lens) || !IsUsableVector(cameraSpace)) return out;

  // -Z is forward, so depth is the negated Z. Zero or negative depth is the direction lying in or
  // behind the plane through the optical centre. Written as `> 0.0` rather than `<= 0.0` so that a
  // NaN reaching here refuses rather than passes.
  const double depth = -cameraSpace.z;
  if (!(depth > 0.0)) return out;

  const double xn = cameraSpace.x / depth;
  const double yn = -cameraSpace.y / depth;   // the world's up is the image's down
  if (!std::isfinite(xn) || !std::isfinite(yn)) return out;

  double xd = xn;
  double yd = yn;
  // Every lens in use so far is a pinhole, and this is asked for every pixel of a preview: the fold
  // and the polynomial are worth asking about only where there is one.
  if (HasDistortion(lens)) {
    if (!DistortionInvertsAlongTheRay(lens, xn, yn)) return out;
    // Through `DistortAt`, as the solver goes, so the two cannot disagree about where a point lands.
    const Distorted at = DistortAt(lens, xn, yn);
    if (!(at.radial > 0.0)) return out;
    xd = at.x;
    yd = at.y;
  }

  const double u = lens.fx * xd + lens.cx;
  const double v = lens.fy * yd + lens.cy;
  if (!std::isfinite(u) || !std::isfinite(v)) return out;

  out.pixel = Pixel{u, v};
  out.valid = true;
  return out;
}

UnprojectedDirection Unproject(const Intrinsics& lens, const Pixel& pixel) {
  UnprojectedDirection out;
  if (!IsUsableLens(lens)) return out;
  if (!std::isfinite(pixel.x) || !std::isfinite(pixel.y)) return out;

  const double xd = (pixel.x - lens.cx) / lens.fx;
  const double yd = (pixel.y - lens.cy) / lens.fy;
  if (!std::isfinite(xd) || !std::isfinite(yd)) return out;

  double xn = xd;
  double yn = yd;

  // Newton starts from the distorted coordinate. On a pincushion lens (k1 > 0) that sits outside the
  // answer and can already be past the fold, where refusing would refuse a pixel `Project` itself
  // produced. So it is pulled in until the model is defined where it stands, which the optical
  // centre always is.
  for (int i = 0; i < kBacktrackSteps; ++i) {
    if (DefinedAt(DistortAt(lens, xn, yn))) break;
    xn *= 0.5;
    yn *= 0.5;
  }

  for (int i = 0; i < kInverseIterations; ++i) {
    const Distorted at = DistortAt(lens, xn, yn);
    if (!DefinedAt(at)) return out;

    const double residualX = at.x - xd;
    const double residualY = at.y - yd;
    const double residual = residualX * residualX + residualY * residualY;

    const double fullX = -(at.dydy * residualX - at.cross * residualY) / at.determinant;
    const double fullY = -(at.dxdx * residualY - at.cross * residualX) / at.determinant;
    if (!std::isfinite(fullX) || !std::isfinite(fullY)) return out;

    // Arrived. Tested on the full step and before the damping: every halving of a zero step stands
    // where the iterate already is, so none of the thirty improves on it. It changes no answer, so no
    // test pins it; without it an undistorted pixel costs nearly nine times as much.
    if (fullX * fullX + fullY * fullY <= kSettledStepNormalised * kSettledStepNormalised) break;

    // Damped, because near a fold a full step overshoots into territory the model does not describe.
    // Halved until the trial point is both defined and closer than where we stand; asking only that it
    // be defined would let it cycle.
    double scale = 1.0;
    bool stepped = false;
    double stepX = 0.0;
    double stepY = 0.0;
    for (int b = 0; b < kBacktrackSteps; ++b) {
      stepX = scale * fullX;
      stepY = scale * fullY;
      const double tryX = xn + stepX;
      const double tryY = yn + stepY;
      const Distorted trial = DistortAt(lens, tryX, tryY);
      if (DefinedAt(trial)) {
        const double dx = trial.x - xd;
        const double dy = trial.y - yd;
        if (dx * dx + dy * dy < residual) {
          xn = tryX;
          yn = tryY;
          stepped = true;
          break;
        }
      }
      scale *= 0.5;
    }
    // Nowhere better to stand. The round-trip check below decides whether this is an answer.
    if (!stepped) break;
    // A damped step can be small while the full one is not. The same check judges that too.
    if (stepX * stepX + stepY * stepY <= kSettledStepNormalised * kSettledStepNormalised) break;
  }

  const Vec3 direction = Normalize(Vec3{xn, -yn, -1.0});

  // Checked against the forward model, since an iterate that has stopped moving has not necessarily
  // stopped at the right place. By calling `Project` rather than repeating it, so that the two agree
  // on where the fold is.
  const ProjectedPixel check = Project(lens, direction);
  if (!check.valid) return out;
  const double errorX = (check.pixel.x - pixel.x) / lens.fx;
  const double errorY = (check.pixel.y - pixel.y) / lens.fy;
  if (!(std::sqrt(errorX * errorX + errorY * errorY) <= kInverseToleranceNormalised)) return out;

  out.direction = direction;
  out.valid = true;
  return out;
}

}  // namespace sphanorama
