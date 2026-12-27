#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

#include "engines/pose_engine/orientation_pose_engine.h"
#include "sphanorama/types.h"
#include "utilities/quaternion.h"

namespace sphanorama::test {

// A capture in a room whose steel bends the magnetic field. The compass is out by an amount that depends
// on where the phone is, the estimate goes after it (ADR 0074), and the person goes after the marker, so
// the photo is taken of another direction than the cell's.

struct Aimed {
  Quat truth;           // where the phone looked
  PoseSample reported;  // where the app took it to look
};

// How far the compass is out where a phone that looks along `out` is, in degrees. The phone is on the end
// of an arm, so which way it looks is where it is, and straight up or down it is where the person stands.
inline double CompassBendDeg(const Vec3& out, double mostDeg) {
  const double level = std::hypot(out.x, out.z);
  const double heading = std::atan2(out.x, -out.z);
  return mostDeg * level * (0.75 * std::sin(heading) + 0.4 * std::sin(2.0 * heading + 0.7));
}

// The photos of a person who turns to where the app shows each of `cells`, at 25 degrees a second, and
// keeps to the marker for as long as a burst takes.
inline std::vector<Aimed> AimedWithABentCompass(const std::vector<Quat>& cells, double mostDeg) {
  constexpr double kDegPerRad = 180.0 / std::numbers::pi;
  constexpr int64_t kStepNs = 16'666'667;
  constexpr double kStep = static_cast<double>(kStepNs) * 1e-9;
  constexpr double kMostATick = 25.0 / kDegPerRad * kStep;
  constexpr int kHeld = 180;
  std::vector<Aimed> photos;
  if (cells.empty()) return photos;
  OrientationPoseEngine engine;
  PoseState state = engine.Initial().value;
  Quat at = cells.front();
  int64_t now = 0;
  const auto tick = [&](const Vec3& turn) {
    const double way = std::sqrt(Dot(turn, turn));
    if (way > 1e-9) at = Normalize(Multiply(at, FromAxisAngle(turn, way)));
    ImuSample sample;
    sample.timestampNs = now += kStepNs;
    sample.hasAngularVelocity = true;
    sample.angularVelocity = Vec3{turn.x / kStep, turn.y / kStep, turn.z / kStep};
    sample.hasOrientation = true;
    sample.headingFromCompass = true;
    const double bend = CompassBendDeg(Direction(at), mostDeg) / kDegPerRad;
    sample.orientation = Normalize(Multiply(FromAxisAngle(Vec3{0, 1, 0}, bend), at));
    state = engine.Integrate(state, std::vector<ImuSample>{sample}).value;
  };
  tick(Vec3{0, 0, 0});
  for (const Quat& cell : cells) {
    int held = 0;
    while (held < kHeld) {
      Quat to = Normalize(Multiply(Conjugate(state.pose.orientation), cell));
      if (to.w < 0) to = Quat{-to.w, -to.x, -to.y, -to.z};
      const double half = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
      const double way = 2.0 * std::atan2(half, to.w);
      const double step = half > 1e-12 ? std::min(way, kMostATick) / half : 0.0;
      tick(Vec3{to.x * step, to.y * step, to.z * step});
      if (way <= kMostATick) ++held;
    }
    photos.push_back(Aimed{at, state.pose});
  }
  return photos;
}

}  // namespace sphanorama::test
