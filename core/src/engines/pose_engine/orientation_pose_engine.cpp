#include "engines/pose_engine/orientation_pose_engine.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "utilities/quaternion.h"

namespace sphanorama {
namespace {

constexpr const char* kComponent = "OrientationPoseEngine";

// Above this the device is being swung rather than aimed, and a burst fired here yields five
// blurred frames and no good one. Chosen as a starting point, not a measurement — it is a config
// key's worth of tuning once real captures exist.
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

// How the disagreement between the gyroscope's prediction and the absolute reading is split: part
// of it corrects the estimate now, part of it is charged to the gyroscope's zero offset. The pair
// is what makes this a complementary filter rather than a choice between two sensors — the
// attitude decides where the estimate ends up, the gyroscope decides how it gets there, and
// neither has to be trusted in the band where it is bad.
//
// Both are times rather than a share of the error per sample, which would smooth harder the faster a
// device's sensor reports.
//
// Starting points rather than measurements. Correct faster, and noise in the reading's tilt makes the
// reticle shiver; slower, and the estimate ignores a phone that has turned.
//
// The offset is learned over minutes, for tilt and heading alike, because a gyroscope's offset
// changes over minutes and anything faster learns something else. Learned in half a second, it
// follows a tilt disagreement that goes round — noise, or a sway read a little late — and the
// offsets it learns, each at right angles to an up that is itself going round, add up along the
// phone's vertical to one about up that the gyroscope does not have: 23.5° of heading from a
// reading whose gravity circles half a degree (ADR 0074). Tilt has no need of the speed: an
// offset not yet learned stands only a correction time's worth away, a tenth of a degree at
// 0.02 rad/s.
constexpr double kCorrectionSeconds = 0.1;
constexpr double kBiasSeconds = 50.0;

// Heading is the one part of a platform's attitude that can be wrong for seconds on end: its
// fusion pulls towards a magnetic field that steel and wiring indoors have bent, and a phone held
// still watches the reticle creep. Gravity does not wander like that, so only the turn about the
// world's up is trusted this slowly, and the gyroscope carries it in between (ADR 0074).
//
// The offset about up is learned from it too, because gravity cannot see it and on a phone that
// keeps its tilt nothing else would. `kBiasSeconds` is five times this, which keeps the heading's
// loop from ringing — it overshoots a step once, by about a tenth — and is slow enough that a creep
// teaches the offset almost nothing.
//
// A starting point on the same footing as the two above. Across the two-second dwell that fires a
// burst it lets through under a tenth of a creep (ADR 0074).
constexpr double kHeadingCorrectionSeconds = 10.0;

// The longest gap a prediction is made across. A browser's sensors report every 16 ms or so, and
// the adapter already refuses a rate more than 200 ms from its attitude; a gap longer than this is
// a stall — a hidden tab, a capture loop so far behind that the adapter's buffer dropped samples,
// or the main thread the sensor events are delivered on — and not an interval anybody measured.
constexpr double kLongestPredictionSeconds = 0.25;

// The largest disagreement about gravity a reading is fused across; past it the reading is not a
// measurement error (see where it is used). A tilt error in a reading is a few degrees.
constexpr double kLargestTiltRadians = 30.0 * std::numbers::pi / 180.0;

// The rotation from `from` to `to` as an axis-angle vector in `from`'s own frame, which is the
// frame the gyroscope's rates are already in — so the disagreement can be subtracted from a rate
// without any change of basis.
//
// Taken along the short way round: a quaternion and its negation are the same rotation, and the
// arithmetic below would otherwise correct a one-degree error by turning 359 degrees.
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

// Turns an orientation by a rate held for a time. Small-angle about the instantaneous axis, which
// is what a sensor-rate sample is.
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
    // A rate is a measurement of an instant, and held across a gap nobody sampled it says nothing
    // about how the phone turned in it. A reading after one is a reading after a dropout.
    const bool spanned = seconds <= kLongestPredictionSeconds;

    if (Attitude(sample) && !(fusing && predictable && spanned)) {
      // Ground truth, taken as it stands. With no gyroscope there is nothing to disagree with it,
      // and on the first sample there is no elapsed time to have predicted anything over.
      state.pose.orientation = Normalize(sample.orientation);
      state.absolute = true;
      state.anchored = true;
    } else if (Attitude(sample)) {
      // Predict where the gyroscope says the device now points, then take part of the way back to
      // where the reading says it does. The prediction carries the fast motion the reading is too
      // slow and too noisy to follow; the reading anchors the slow drift the gyroscope cannot see
      // in itself.
      const Quat predicted =
          Turned(state.pose.orientation, Subtract(sample.angularVelocity, state.gyroBias), seconds);

      // Split about the world's up rather than the phone's own vertical: pitched up, most of a
      // compass error lies along the axis the camera looks down.
      //
      // As a twist and a swing, not by projecting a rotation vector onto up. The two agree for
      // small disagreements and part company for large ones: projected, a heading jump carries
      // part of a small tilt with it and turns the rest sideways, and the fast loop chasing that
      // charges the gyroscope for a tilt that is not there. The swing is exactly the disagreement
      // about where gravity points, whatever the heading.
      const Vec3 up = Rotate(Conjugate(predicted), Vec3{0.0, 1.0, 0.0});
      const Quat disagreement = Multiply(Conjugate(predicted), Normalize(sample.orientation));
      const double along = Dot(Vec3{disagreement.x, disagreement.y, disagreement.z}, up);
      const Quat twist = Normalize(Quat{disagreement.w, up.x * along, up.y * along, up.z * along});
      const Quat swing = Multiply(Conjugate(twist), disagreement);
      const Vec3 heading = RotationBetween(Quat{}, twist);
      const Vec3 tilt = RotationBetween(Quat{}, swing);

      // Gravity is the half of an attitude a platform measures well, so a reading whose gravity is
      // tens of degrees from the prediction's is not a measurement error: a real turn faster than
      // the rate held across a gap shorter than kLongestPredictionSeconds, or a reading broken
      // outright. Taken whole, like a reading after a gap; fused, the share of it leaning towards
      // the world's up would be corrected at the heading's speed and the rest charged to the
      // gyroscope. The offset stays where it is, since the frame the rates arrive in did not turn.
      if (Magnitude(tilt) > kLargestTiltRadians) {
        state.pose.orientation = Normalize(sample.orientation);
      } else {
        // Exponential, so that ten samples of 1 ms correct as much as one of 10 ms.
        const double share = 1.0 - std::exp(-seconds / kCorrectionSeconds);
        const double headingShare = 1.0 - std::exp(-seconds / kHeadingCorrectionSeconds);
        state.pose.orientation =
            Turned(Turned(predicted, heading, headingShare), tilt, share);

        // The same disagreement, charged to the gyroscope — but first turned back into the *rate*
        // error that must have produced it, which is what a zero offset is. `share` does that: a
        // standing disagreement is the rate error times the window it accumulated over, and
        // `seconds / share` is that window, so multiplying by `share` leaves a rate, and dividing
        // by kBiasSeconds integrates it with one time constant however fast the samples arrive.
        // Charging `seconds` instead is quadratic in the gap, and once ran a 0.02 rad/s offset to
        // 10 rad/s at one-second gaps. A gap here is at most kLongestPredictionSeconds, so one
        // observation moves the offset by at most half a percent of the rate error it saw.
        //
        // No stillness detector, and none needed: what accumulates is the part of the error that
        // keeps pointing the same way. A device that is really turning produces a prediction the
        // reading agrees with, so there is nothing to charge.
        const double charge = share / kBiasSeconds;
        const double headingCharge = headingShare / kBiasSeconds;
        state.gyroBias = Subtract(state.gyroBias, Scaled(tilt, charge));
        state.gyroBias = Subtract(state.gyroBias, Scaled(heading, headingCharge));
      }
      state.absolute = true;
      // Not implied by `absolute`: the prior is a caller's value.
      state.anchored = true;
    } else if (elapsed && fusing) {
      // Dead reckoning, where nothing corrects the offset at all: an offset left in the rate
      // integrates straight into the answer.
      //
      // Only with a measured rate, or the learned offset would be subtracted from an empty field and
      // turn the phone backwards.
      const Vec3 rate = Subtract(sample.angularVelocity, state.gyroBias);
      if (Magnitude(rate) > 1e-9) {
        state.pose.orientation = Turned(state.pose.orientation, rate, seconds);
        // `anchored` stays as it was: a rate says how far the phone turned and not from where.
        state.absolute = false;
      }
      // Across a gap the rate says nothing about the turn either, still or not, so the estimate
      // stops descending from the reading before it whatever the rate integrated to.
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
    // Whatever carried an attitude is what the next gap is measured from, whether or not its own
    // rate was the thing that judged it.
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
