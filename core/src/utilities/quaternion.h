#pragma once

#include <optional>
#include <string_view>

#include "sphanorama/types.h"

namespace sphanorama {

// Orientation maths shared by the coverage planner, the pose engine and registration.
//
// **The functions that answer a question about orientations are total**: degenerate input (a zero
// quaternion from an uninitialised sensor read, a zero axis) yields identity, or zero for the ones
// returning an angle, rather than NaN. NaN does not fail loudly: it runs through a whole capture and
// surfaces as a sphere that will not close.
//
// Three are outside that promise. `Multiply` is algebra: a zero quaternion in is a zero out, which
// `IsUsableRotation` can still refuse, where an identity could not be questioned. `Conjugate`
// normalises first, so a zero comes out as the identity: ask before calling it. And `Norm` answers NaN
// and infinity as they are, because `IsUsableRotation` is built on it.

double Norm(const Quat& q);

// Returns identity for a degenerate quaternion rather than dividing by zero.
Quat Normalize(const Quat& q);

// Whether this quaternion describes a rotation at all. What decides rather than draws asks this first:
// `Normalize` answers a degenerate one with the identity, which is also what a phone held level
// reports, so "I could not tell" would become "pointing straight ahead", where a cell can be.
bool IsUsableRotation(const Quat& q);

// Why a pose sample is not one, or nothing if it is. No pose is spelled with `confidence` zero, and
// then the orientation is not read; any other confidence outside [0, 1], or an orientation that is
// not a rotation where the confidence claims one, is a defect upstream. One rule for every door a
// pose comes into the capture by and for `Refine`, so the capture cannot hold a pose the solve will
// refuse (ADR 0065).
std::optional<std::string_view> PoseSampleDefect(const PoseSample& pose);

// The norm `IsUsableRotation` tested, for a caller that gates and then divides, to spare it a second
// evaluation. Empty exactly when `IsUsableRotation` is false. A norm spelled out by hand may round
// another way than this one, and then the gate and the division disagree: see `Norm`.
std::optional<double> UsableNorm(const Quat& q);

// Whether this vector is a measurement — every component finite. Not whether it is non-zero: a
// stationary phone really does report a zero angular velocity, and that is a rate rather than a
// silence.
bool IsUsableVector(const Vec3& v);

// Identity for a degenerate axis (zero, or one whose length is not finite) and for an angle that is
// not finite.
Quat FromAxisAngle(const Vec3& axis, double radians);

// Rotation separating two orientations, in radians, in [0, pi]. Treats q and -q as the same
// orientation, because they are. Zero where either is not a rotation.
double AngleBetween(const Quat& a, const Quat& b);

Quat Multiply(const Quat& a, const Quat& b);

// The inverse rotation, for a unit quaternion.
Quat Conjugate(const Quat& q);

// A vector rotated by an orientation.
Vec3 Rotate(const Quat& q, const Vec3& v);

// Orientation looking at a point on the sphere. Azimuth turns about +Y from the forward axis;
// elevation lifts toward +Y. This is the convention the coverage plan is expressed in.
Quat FromAzimuthElevation(double azimuthDeg, double elevationDeg);

// The direction the device is looking: -Z rotated by the orientation, matching the convention
// the browser's DeviceOrientation reports against.
Vec3 Direction(const Quat& q);

double Dot(const Vec3& a, const Vec3& b);
Vec3 Cross(const Vec3& a, const Vec3& b);

// Returns the zero vector for a degenerate input rather than dividing by zero, so callers can
// test for it instead of propagating NaN through a whole session.
Vec3 Normalize(const Vec3& v);

// The angle between two directions, in radians, in [0, pi]. Unlike AngleBetween on orientations
// this ignores rotation about the axis — which is what "how far off am I aiming" means.
double AngleBetweenDirections(const Vec3& a, const Vec3& b);

// How far `current` is rolled against `target` about its own viewing axis, in radians, signed and
// in (-pi, pi]: the twist left over once the shortest turn has carried the target's view onto the
// current one. Swapping the two negates it, except at a half-turn exactly, which reads pi either way.
//
// Zero for what is not a rotation, and for views within about two millionths of a radian of opposite,
// where every turn across the view is a shortest one and there is no roll to report. Near opposite it
// is continuous and far from steady: circling the point behind a level cell reads two full turns.
//
// Two *level* orientations are not always zero apart: the shortest turn between views at different
// azimuths away from the horizon tips the horizon as it goes, so a level phone fifteen degrees of
// azimuth from a level cell thirty degrees up reads about 7.5 degrees.
double RollBetween(const Quat& current, const Quat& target);

// How far `current` is rolled from level about its own view, with `RollBetween`'s range and sign: the
// roll against the orientation that looks the same way with the horizon flat. A level phone reads
// zero wherever it points, which `RollBetween` against a fixed target cannot do. Unsteady near straight
// up and down, where level is undefined. Zero for what is not a rotation.
double RollFromLevel(const Quat& current);

}  // namespace sphanorama
