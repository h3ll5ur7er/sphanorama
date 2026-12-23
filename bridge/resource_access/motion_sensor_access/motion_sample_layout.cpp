#include "resource_access/motion_sensor_access/motion_sample_layout.h"

#include <algorithm>
#include <cstdint>

#include "sphanorama/wire.h"

namespace sphanorama::bridge {

size_t DecodeImuSamples(std::span<const double> flat, std::span<ImuSample> out) {
  const size_t taken = std::min(flat.size() / kDoublesPerSample, out.size());
  // Two indices, so that a sample dropped here takes no good one with it: the host has already let
  // go of them.
  size_t written = 0;
  for (size_t i = 0; i < taken; ++i) {
    const double* f = flat.data() + i * kDoublesPerSample;
    ImuSample& sample = out[written];
    // Checked before the cast, which is undefined for what an int64_t cannot hold. Dropped and not
    // mended: the pose engine integrates over the time between samples, so a made-up timestamp is a
    // made-up turn.
    if (!wire::IsRepresentableInt64(f[0])) continue;
    sample.timestampNs = static_cast<int64_t>(f[0]);
    sample.hasAngularVelocity = f[1] != 0.0;
    sample.angularVelocity = Vec3{f[2], f[3], f[4]};
    sample.acceleration = Vec3{f[5], f[6], f[7]};
    sample.hasMagnetometer = f[8] != 0.0;
    sample.magneticField = Vec3{f[9], f[10], f[11]};
    sample.hasOrientation = f[12] != 0.0;
    sample.orientation = Quat{f[13], f[14], f[15], f[16]};
    sample.screenAngleDeg = f[17];
    ++written;
  }
  // Whether the attitude and the rate are measurements is `OrientationPoseEngine::Integrate`'s to
  // ask, for every port alike.
  return written;
}

}  // namespace sphanorama::bridge
