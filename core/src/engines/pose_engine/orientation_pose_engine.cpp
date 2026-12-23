#include "engines/pose_engine/orientation_pose_engine.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "OrientationPoseEngine";

// Above this the device is being swung and not aimed. A starting point and not a measurement.
constexpr double kUnusableRateRadPerSec = 2.0;

double Magnitude(const Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

Vec3 Subtract(const Vec3& a, const Vec3& b) { return Vec3{a.x - b.x, a.y - b.y, a.z - b.z}; }

Vec3 Scaled(const Vec3& v, double s) { return Vec3{v.x * s, v.y * s, v.z * s}; }

// Whether this sample's rate, or attitude, is a measurement. Asked of the sample and not of the
// session's capability, since a device can have the API and report nothing (ADR 0025). The flags are
// claims, so what is beside them is checked too: `Normalize` makes a broken rotation the identity,
// which is an ordinary direction that some cell lies in.
bool Measured(const ImuSample& sample) {
  return sample.hasAngularVelocity && IsUsableVector(sample.angularVelocity);
}

bool Attitude(const ImuSample& sample) {
  return sample.hasOrientation && IsUsableRotation(sample.orientation);
}

// How the disagreement between the gyroscope's prediction and the reading is split: part of it
// corrects the estimate now, and part of it is charged to the gyroscope's zero offset. Both are
// times and not a share a sample, which would smooth harder the faster a sensor reports. They are
// starting points: corrected faster, noise in the tilt makes the reticle shiver, and slower, the
// estimate ignores a phone that has turned.
//
// The offset is learned over minutes, because it changes over minutes. Learned in half a second it
// follows a tilt that circles, from noise or a sway read late, and that adds up to an offset about
// up which the gyroscope does not have: 23.5° of heading from a gravity that circles half a degree
// (ADR 0074).
constexpr double kCorrectionSeconds = 0.1;
constexpr double kBiasSeconds = 50.0;

// Heading is the part of a platform's attitude that can be wrong for seconds on end, because steel
// and wiring bend the magnetic field indoors. So only the turn about the world's up is trusted this
// slowly, and the gyroscope carries it in between (ADR 0074). A starting point too: across the
// two-second dwell that fires a burst it lets through under a tenth of a creep.
//
// The offset about up is learned from it as well, because gravity cannot see that one.
// `kBiasSeconds` is five times this, which keeps the heading's loop from ringing.
constexpr double kHeadingCorrectionSeconds = 10.0;

// The longest gap a prediction is made across. A browser's sensors report every 16 ms or so, so a
// longer one is a stall, such as a hidden tab or a busy main thread, and not an interval anybody
// measured.
constexpr double kLongestPredictionSeconds = 0.25;

// The largest disagreement about gravity a reading is fused across; past it the reading is not a
// measurement error (see where it is used). A tilt error in a reading is a few degrees.
constexpr double kLargestTiltRadians = 30.0 * std::numbers::pi / 180.0;

// The rotation from `from` to `to` as an axis-angle vector in `from`'s own frame, which is the
// frame of the gyroscope's rates. The short way round, since a quaternion and its negation are the
// same rotation.
Vec3 RotationBetween(const Quat& from, const Quat& to) {
  Quat error = Multiply(Conjugate(from), to);
  if (error.w < 0.0) {
    error = Quat{-error.w, -error.x, -error.y, -error.z};
  }
  const double axis = std::sqrt(error.x * error.x + error.y * error.y + error.z * error.z);
  if (axis < 1e-12) return Vec3{0.0, 0.0, 0.0};   // no rotation, and no axis to name it about
  const double radians = 2.0 * std::atan2(axis, error.w);
  const double scale = radians / axis;
  return Vec3{error.x * scale, error.y * scale, error.z * scale};
}

// Turns an orientation by a rate held for a time.
Quat Turned(const Quat& orientation, const Vec3& rate, double seconds) {
  const double magnitude = Magnitude(rate);
  if (magnitude <= 1e-9) return orientation;
  return Normalize(Multiply(orientation, FromAxisAngle(rate, magnitude * seconds)));
}

// What carries an attitude reported with screen angle `fromDeg` into the frame of one reported
// with `toDeg`: a page turn steps that frame about the axis the camera looks down by the change
// in angle, and the adapter's attitude is the device's turned by -angle (ADR 0017, ADR 0074).
// None where either angle is not finite, since such an angle names no frame.
Quat FrameTurn(double fromDeg, double toDeg) {
  if (!std::isfinite(fromDeg) || !std::isfinite(toDeg)) return Quat{};
  return FromAxisAngle(Vec3{0.0, 0.0, 1.0}, (fromDeg - toDeg) * std::numbers::pi / 180.0);
}

}  // namespace

Result<PoseState> OrientationPoseEngine::Initial(PoseMode mode, MotionCapability capability) {
  PoseState state;
  state.mode = mode;
  state.capability = capability;
  return Ok(state);
}

Result<PoseState> OrientationPoseEngine::Integrate(const PoseState& prior,
                                                   std::span<const ImuSample> samples) {
  PoseState state = prior;

  for (const ImuSample& sample : samples) {
    // A page turn steps the frame the attitude and the rates are reported in and says nothing about
    // the phone, so the estimate and the offset are carried into the sample's frame before anything is
    // compared with it (ADR 0074).
    if (std::isfinite(sample.screenAngleDeg) && sample.screenAngleDeg != state.screenAngleDeg) {
      const Quat turn = FrameTurn(state.screenAngleDeg, sample.screenAngleDeg);
      state.pose.orientation = Normalize(Multiply(state.pose.orientation, turn));
      state.gyroBias = Rotate(Conjugate(turn), state.gyroBias);
      state.screenAngleDeg = sample.screenAngleDeg;
    }

    // Asked of each sample, since a stream can carry rates on some and not on others.
    const bool fusing = Measured(sample);
    // Whether there is an interval to integrate a rate over.
    const bool elapsed = state.observed && sample.timestampNs > state.pose.timestampNs;
    // And whether what would be predicted descends from a reading. Dead reckoning can start from the
    // identity; a filter cannot, or most of a direction nobody chose survives the first real reading.
    const bool predictable = state.absolute && elapsed;
    const double seconds =
        elapsed ? static_cast<double>(sample.timestampNs - state.pose.timestampNs) * 1e-9 : 0.0;
    // A rate is a measurement of an instant. Held across a gap nobody sampled, it says nothing
    // about how the phone turned in it.
    const bool spanned = seconds <= kLongestPredictionSeconds;

    if (Attitude(sample) && !(fusing && predictable && spanned)) {
      // Ground truth, taken as it stands. With no gyroscope there is nothing to disagree with it,
      // and on the first sample there is no elapsed time to have predicted anything over.
      state.pose.orientation = Normalize(sample.orientation);
      state.absolute = true;
      state.anchored = true;
    } else if (Attitude(sample)) {
      // Predict where the gyroscope says the device now points, then take part of the way back to
      // where the reading says it does. The prediction carries the fast motion, and the reading
      // anchors the slow drift.
      const Quat predicted =
          Turned(state.pose.orientation, Subtract(sample.angularVelocity, state.gyroBias), seconds);

      // Split about the world's up and not the phone's own vertical: pitched up, most of a compass
      // error lies along the axis the camera looks down.
      //
      // As a twist and a swing, and not by projecting a rotation vector onto up. Projected, a large
      // heading jump turns part of itself into a tilt that is not there, and the gyroscope is
      // charged for it. The swing is exactly the disagreement about where gravity points.
      const Vec3 up = Rotate(Conjugate(predicted), Vec3{0.0, 1.0, 0.0});
      const Quat disagreement = Multiply(Conjugate(predicted), Normalize(sample.orientation));
      const double along = Dot(Vec3{disagreement.x, disagreement.y, disagreement.z}, up);
      const Quat twist = Normalize(Quat{disagreement.w, up.x * along, up.y * along, up.z * along});
      const Quat swing = Multiply(Conjugate(twist), disagreement);
      const Vec3 heading = RotationBetween(Quat{}, twist);
      const Vec3 tilt = RotationBetween(Quat{}, swing);

      // A platform measures gravity well, so tens of degrees of it are not a measurement error, but
      // a turn faster than the rate held across a gap, or a broken reading. Taken whole, like a
      // reading after a gap; fused, most of it would be charged to the gyroscope.
      if (Magnitude(tilt) > kLargestTiltRadians) {
        state.pose.orientation = Normalize(sample.orientation);
      } else {
        // Exponential, so that ten samples of 1 ms correct as much as one of 10 ms.
        const double share = 1.0 - std::exp(-seconds / kCorrectionSeconds);
        const double headingShare = 1.0 - std::exp(-seconds / kHeadingCorrectionSeconds);
        state.pose.orientation =
            Turned(Turned(predicted, heading, headingShare), tilt, share);

        // The same disagreement, charged to the gyroscope as the rate error that must have produced
        // it. A standing disagreement is that error times the window it built up over, which is
        // `seconds / share`, so multiplying by `share` leaves a rate, however fast the samples
        // arrive. Charging `seconds` instead is quadratic in the gap. One observation moves the
        // offset by at most half a percent of the error it saw.
        //
        // A phone that is really turning needs no exception: the reading then agrees with the
        // prediction.
        const double charge = share / kBiasSeconds;
        const double headingCharge = headingShare / kBiasSeconds;
        state.gyroBias = Subtract(state.gyroBias, Scaled(tilt, charge));
        state.gyroBias = Subtract(state.gyroBias, Scaled(heading, headingCharge));
      }
      state.absolute = true;
      // Not implied by `absolute`: the prior is a caller's value.
      state.anchored = true;
    } else if (elapsed && fusing) {
      // Dead reckoning, where nothing corrects the offset. Only with a measured rate, or the
      // learned offset would be subtracted from an empty field and turn the phone backwards.
      const Vec3 rate = Subtract(sample.angularVelocity, state.gyroBias);
      if (Magnitude(rate) > 1e-9) {
        state.pose.orientation = Turned(state.pose.orientation, rate, seconds);
        // `anchored` stays as it was: a rate says how far the phone turned and not from where.
        state.absolute = false;
      }
      // Across a gap the estimate stops descending from the reading before it, whatever the rate
      // integrated to.
      if (!spanned) state.absolute = false;
    }
    // The clock only moves forward, or one stale sample would hand its successor an interval it never
    // had. And only for a sample that measured something: timed from an empty one, a reading after a
    // gap would be predicted across the few milliseconds since.
    if (Attitude(sample) || Measured(sample)) {
      state.pose.timestampNs = std::max(state.pose.timestampNs, sample.timestampNs);
      state.observed = true;
    }
  }

  // Zero where none was measured, since a port may leave anything in the field, and one number that is
  // not finite makes the session document unreadable.
  if (!samples.empty()) {
    state.pose.angularVelocity =
        Measured(samples.back()) ? samples.back().angularVelocity : Vec3{};
  }
  // Zero until an absolute reading has been folded in. A stream of rates alone turns the orientation and
  // has never been told where it started.
  state.pose.confidence = !state.anchored ? 0.0 : (state.absolute ? 1.0 : 0.5);
  return Ok(state);
}

Result<double> OrientationPoseEngine::Stability(std::span<const ImuSample> samples) {
  if (samples.empty()) {
    // Not "perfectly still": a dropout says nothing about whether the device is moving.
    return Err<double>(StatusCode::FailedPrecondition, kComponent,
                       "no samples to judge stability from");
  }

  // Each gap between samples is judged by the better signal there is for *that* gap: a measured rate,
  // or the difference between two attitudes, which is noisier. Chosen once for the batch, one measured
  // zero at its start would hide a swing after it (ADR 0025).
  double peak = 0.0;
  bool measured = false;
  const ImuSample* previous = nullptr;

  for (const ImuSample& sample : samples) {
    if (Measured(sample)) {
      peak = std::max(peak, Magnitude(sample.angularVelocity));
      measured = true;
    } else if (previous != nullptr && Attitude(sample) &&
               sample.timestampNs > previous->timestampNs) {
      const double seconds =
          static_cast<double>(sample.timestampNs - previous->timestampNs) * 1e-9;
      // In one frame first: across a page turn a still phone's attitudes are a quarter-turn apart.
      const Quat before = Multiply(previous->orientation,
                                   FrameTurn(previous->screenAngleDeg, sample.screenAngleDeg));
      peak = std::max(peak, AngleBetween(before, sample.orientation) / seconds);
      measured = true;
    }
    // Whatever carried an attitude is what the next gap is measured from.
    if (Attitude(sample)) previous = &sample;
  }

  if (!measured) {
    // One attitude says where the phone is, not whether it is moving, and "perfectly still" from it
    // would be an answer nobody measured.
    return Err<double>(StatusCode::FailedPrecondition, kComponent,
                       "a single sample cannot show whether the device is moving");
  }
  return Ok(std::clamp(1.0 - peak / kUnusableRateRadPerSec, 0.0, 1.0));
}

}  // namespace sphanorama
