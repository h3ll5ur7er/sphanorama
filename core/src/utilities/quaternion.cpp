#include "utilities/quaternion.h"

#include <optional>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace sphanorama {

// Never inlined, so that there is one compiled copy and every caller gets the same rounding. The gate
// below tests this norm and its callers divide by it, and a compiler free to fuse a multiply and an
// add does so differently in different places: two copies an ulp apart disagree at the ends of the
// admissible range (ADR 0062). `std::fma` would also settle it, at ten times the price wherever that
// is a library routine.
[[gnu::noinline]] double Norm(const Quat& q) {
  return std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
}

Quat Normalize(const Quat& q) {
  const double norm = Norm(q);
  // Finite as well as positive: finite components past about 1.34e154 have an infinite norm, and
  // dividing by that gives the zero quaternion. `!(norm > ...)` is the form that catches NaN.
  if (!std::isfinite(norm) || !(norm > 1e-12)) return Quat{};
  return Quat{q.w / norm, q.x / norm, q.y / norm, q.z / norm};
}

std::optional<double> UsableNorm(const Quat& q) {
  // The norm has to be finite and not only the components: `Quat{0, 1e200, 0, 0}` is a half turn
  // whose squares overflow, and let through it normalises to straight ahead.
  if (!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z)) {
    return std::nullopt;
  }
  const double norm = Norm(q);
  if (!std::isfinite(norm) || !(norm > 1e-12)) return std::nullopt;
  return norm;
}

bool IsUsableRotation(const Quat& q) { return UsableNorm(q).has_value(); }

bool IsUsableVector(const Vec3& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

Quat FromAxisAngle(const Vec3& axis, double radians) {
  const double length = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
  // Finite too, as in `Normalize`: divided by an infinite length, `s` is zero and what is left is a
  // quaternion of norm |cos(half)|, which passes for a rotation.
  if (!std::isfinite(length) || !(length > 1e-12)) return Quat{};

  // Reachable: `OrientationPoseEngine` turns by the difference of two angles that come from the page.
  if (!std::isfinite(radians)) return Quat{};

  const double half = radians * 0.5;
  const double s = std::sin(half) / length;
  return Quat{std::cos(half), axis.x * s, axis.y * s, axis.z * s};
}

double AngleBetween(const Quat& a, const Quat& b) {
  // Asked before either is normalised, because `Normalize` turns what is not a rotation into the
  // identity, and the other would be measured against that.
  if (!IsUsableRotation(a) || !IsUsableRotation(b)) return 0.0;
  const Quat turn = Multiply(Conjugate(a), Normalize(b));
  // From the sine as well as the cosine: near no turn the cosine is flat, and `acos` of it reads
  // nothing under about two millionths of a degree. |w|, because q and -q are the same rotation and
  // a sign flip in the sensor's stream is not a jump of half a turn.
  const double sine = std::sqrt(turn.x * turn.x + turn.y * turn.y + turn.z * turn.z);
  return 2.0 * std::atan2(sine, std::abs(turn.w));
}

Quat Multiply(const Quat& a, const Quat& b) {
  return Quat{
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
      a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
      a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
  };
}

Quat Conjugate(const Quat& q) {
  const Quat n = Normalize(q);
  return Quat{n.w, -n.x, -n.y, -n.z};
}

Vec3 Rotate(const Quat& q, const Vec3& v) {
  // v + 2w(u x v) + 2(u x (u x v)), with u the vector part — the standard form, which avoids
  // building a matrix for a single vector.
  const Quat n = Normalize(q);
  const Vec3 u{n.x, n.y, n.z};
  const Vec3 uv{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
  const Vec3 uuv{u.y * uv.z - u.z * uv.y, u.z * uv.x - u.x * uv.z, u.x * uv.y - u.y * uv.x};
  return Vec3{
      v.x + 2.0 * (n.w * uv.x + uuv.x),
      v.y + 2.0 * (n.w * uv.y + uuv.y),
      v.z + 2.0 * (n.w * uv.z + uuv.z),
  };
}

Quat FromAzimuthElevation(double azimuthDeg, double elevationDeg) {
  constexpr double kDegToRad = std::numbers::pi / 180.0;
  // Yaw first, then pitch in the yawed frame: azimuth sweeps the horizon and elevation lifts out
  // of it, which is how a capture plan is read and how a user turns.
  const Quat yaw = FromAxisAngle(Vec3{0, 1, 0}, azimuthDeg * kDegToRad);
  const Quat pitch = FromAxisAngle(Vec3{1, 0, 0}, elevationDeg * kDegToRad);
  return Normalize(Multiply(yaw, pitch));
}

Vec3 Direction(const Quat& q) {
  const Quat n = Normalize(q);
  // -Z rotated by n, expanded rather than going through a matrix.
  return Vec3{
      -2.0 * (n.x * n.z + n.w * n.y),
      -2.0 * (n.y * n.z - n.w * n.x),
      -(1.0 - 2.0 * (n.x * n.x + n.y * n.y)),
  };
}

double Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 Cross(const Vec3& a, const Vec3& b) {
  return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

Vec3 Normalize(const Vec3& v) {
  const double length = std::sqrt(Dot(v, v));
  // Finite too, as for the quaternion above.
  if (!std::isfinite(length) || !(length > 1e-12)) return Vec3{0, 0, 0};
  return Vec3{v.x / length, v.y / length, v.z / length};
}

double AngleBetweenDirections(const Vec3& a, const Vec3& b) {
  const Vec3 x = Normalize(a);
  const Vec3 y = Normalize(b);
  // `!(… > 0.5)` rather than `… < 0.5`, so that the NaN an infinite component leaves lands here with
  // the other things that are not directions. Out of `acos` it would lose every comparison, and
  // "inside the cone" would depend on which way round a caller asked.
  if (!(Dot(x, x) > 0.5) || !(Dot(y, y) > 0.5)) return 0.0;
  return std::acos(std::clamp(Dot(x, y), -1.0, 1.0));
}

namespace {
// The squared cosine of half the swing below which the views count as opposite: a swing within
// about two millionths of a radian of a half-turn. Exactly opposite views built from angles in
// degrees land below 1e-30 and a tenth of a degree short of opposite near 1e-6, so the floor sits
// between them with room either side.
constexpr double kOppositeViews = 1e-12;
}  // namespace

double RollBetween(const Quat& current, const Quat& target) {
  // The turn from the target to the current, in the target's own frame, where the view is -Z. Its
  // part about -Z is the twist and the rest is the swing; the twist's half-angle is read straight
  // off the scalar and the -Z component, whatever the swing, and either sign of the quaternion
  // gives the same angle once wrapped.
  //
  // Both are checked before either is normalised, because `Normalize` turns what is not a rotation
  // into the identity, and a target that became the identity would be measured against as level.
  if (!IsUsableRotation(current) || !IsUsableRotation(target)) return 0.0;
  const Quat turn = Multiply(Conjugate(target), Normalize(current));
  const double along = -turn.z;
  // The squared cosine of half the swing: it vanishes as the two views turn opposite.
  if (!(turn.w * turn.w + along * along > kOppositeViews)) return 0.0;
  const double angle = 2.0 * std::atan2(along, turn.w);
  if (angle > std::numbers::pi) return angle - 2.0 * std::numbers::pi;
  if (angle <= -std::numbers::pi) return angle + 2.0 * std::numbers::pi;
  return angle;
}

double RollFromLevel(const Quat& current) {
  // Level is the orientation `FromAzimuthElevation` builds for the same view: it has no roll by
  // construction, so this is `RollBetween` against a target that looks exactly where the phone
  // does and the swing between them is nothing.
  constexpr double kRadToDeg = 180.0 / std::numbers::pi;
  const Vec3 view = Direction(current);
  const double elevationDeg = std::asin(std::clamp(view.y, -1.0, 1.0)) * kRadToDeg;
  const double azimuthDeg = std::atan2(-view.x, -view.z) * kRadToDeg;
  return RollBetween(current, FromAzimuthElevation(azimuthDeg, elevationDeg));
}

std::optional<std::string_view> PoseSampleDefect(const PoseSample& pose) {
  // Written so a NaN fails it: every comparison with one is false.
  if (!(pose.confidence >= 0.0 && pose.confidence <= 1.0)) return "a confidence outside [0, 1]";
  if (pose.confidence > 0.0 && !IsUsableRotation(pose.orientation)) {
    return "an orientation that is not a rotation while its confidence claims one";
  }
  return std::nullopt;
}

}  // namespace sphanorama
