/**
 * Platform attitude readings, translated into the frame the core plans in.
 *
 * `DeviceOrientationEvent` reports intrinsic Z-X'-Y'' Tait-Bryan angles against an east-north-up earth
 * frame; the orientation sensors report the same rotation as a quaternion in `[x, y, z, w]` order;
 * the core plans in a Y-up frame whose -Z is forward.
 *
 * Both readings describe the chassis, and the app is aimed with the viewfinder, which the browser turns
 * as the phone is turned. `screen.orientation.angle` is the difference, and applying it here is what
 * makes the core's +X mean "the right edge of the picture" (ADR 0017).
 */
import type { ImuSample, Quat, Vec3 } from '../../../contracts/ts/contracts';
import type { OrientationSample } from './motion';

const DEG_TO_RAD = Math.PI / 180;

/** Earth (east-north-up) into the core's frame: -90° about east, so up becomes +Y. */
const EARTH_TO_CORE: Quat = { w: Math.SQRT1_2, x: -Math.SQRT1_2, y: 0, z: 0 };

function multiply(a: Quat, b: Quat): Quat {
  return {
    w: a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    x: a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
    y: a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
    z: a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
  };
}

/**
 * The chassis attitude as the viewfinder's, in the core's frame. The screen turns about the axis the
 * camera looks along, so this changes the horizon and cannot change the aim. Post-multiplied, because
 * that rotation is expressed in the device's own frame.
 */
function toCoreFrame(device: Quat, screenAngleDeg: number): Quat {
  const half = (screenAngleDeg * DEG_TO_RAD) / 2;
  const screen: Quat = { w: Math.cos(half), x: 0, y: 0, z: -Math.sin(half) };
  return multiply(EARTH_TO_CORE, multiply(device, screen));
}

/** A vector turned by a quaternion: q ⊗ v ⊗ q*. */
function rotate(q: Quat, v: Vec3): Vec3 {
  const t = multiply(q, { w: 0, x: v.x, y: v.y, z: v.z });
  const out = multiply(t, { w: q.w, x: -q.x, y: -q.y, z: -q.z });
  return { x: out.x, y: out.y, z: out.z };
}

/**
 * `DeviceMotionEvent.rotationRate` as the viewfinder's angular velocity, in rad/s.
 *
 * The platform's names are not in axis order: `alpha` is about the device's Z, `beta` about X, `gamma`
 * about Y, all in degrees per second. The screen's rotation applies inverted here, because a rate is a
 * vector in the body's frame: post-multiplying the attitude by `s` turns such vectors by `s⁻¹`.
 * `EARTH_TO_CORE` changes the world's frame, which a body rate does not see.
 */
export function angularVelocityFromRotationRate(
  alphaDegPerSec: number,
  betaDegPerSec: number,
  gammaDegPerSec: number,
  screenAngleDeg: number,
): Vec3 {
  const device: Vec3 = {
    x: betaDegPerSec * DEG_TO_RAD,
    y: gammaDegPerSec * DEG_TO_RAD,
    z: alphaDegPerSec * DEG_TO_RAD,
  };
  const half = (screenAngleDeg * DEG_TO_RAD) / 2;
  const inverseScreen: Quat = { w: Math.cos(half), x: 0, y: 0, z: Math.sin(half) };
  return rotate(inverseScreen, device);
}

/**
 * A DeviceOrientation triple as the viewfinder's attitude: applied to -Z it is where the camera looks.
 *
 * The screen angle is required because leaving it out is easy to miss: the reticle still tracks, and
 * only the horizon is a quarter turn out.
 */
export function quaternionFromDeviceOrientation(
  alphaDeg: number,
  betaDeg: number,
  gammaDeg: number,
  screenAngleDeg: number,
): Quat {
  const z = (alphaDeg * DEG_TO_RAD) / 2;
  const x = (betaDeg * DEG_TO_RAD) / 2;
  const y = (gammaDeg * DEG_TO_RAD) / 2;

  const cX = Math.cos(x),
    sX = Math.sin(x);
  const cY = Math.cos(y),
    sY = Math.sin(y);
  const cZ = Math.cos(z),
    sZ = Math.sin(z);

  // Z ⊗ X ⊗ Y, expanded — the composition the DeviceOrientation spec defines. Composing three
  // axis-angle quaternions would be clearer and is measurably slower at sensor rate.
  const device: Quat = {
    w: cX * cY * cZ - sX * sY * sZ,
    x: sX * cY * cZ - cX * sY * sZ,
    y: cX * sY * cZ + sX * cY * sZ,
    z: cX * cY * sZ + sX * sY * cZ,
  };

  return toCoreFrame(device, screenAngleDeg);
}

/**
 * How far one sensor's idea of ahead is turned about the vertical from another's, in radians, from what
 * both read of the phone at one moment. Whatever else the two disagree on is their error and is left out.
 */
export function headingFrom(from: ArrayLike<number>, to: ArrayLike<number>): number {
  const back: Quat = { w: from[3], x: -from[0], y: -from[1], z: -from[2] };
  const turn = multiply({ w: to[3], x: to[0], y: to[1], z: to[2] }, back);
  return 2 * Math.atan2(turn.z, turn.w);
}

/** How far a phone turned, about any axis, between two readings of one sensor, in radians. */
export function turnBetween(from: ArrayLike<number>, to: ArrayLike<number>): number {
  const dot = from[0] * to[0] + from[1] * to[1] + from[2] * to[2] + from[3] * to[3];
  return 2 * Math.acos(Math.min(1, Math.abs(dot)));
}

/** A sensor's reading with the earth's frame turned about the vertical, anticlockwise from above. */
export function turnedAboutUp(reading: ArrayLike<number>, radians: number): ArrayLike<number> {
  const turn: Quat = { w: Math.cos(radians / 2), x: 0, y: 0, z: Math.sin(radians / 2) };
  const turned = multiply(turn, { w: reading[3], x: reading[0], y: reading[1], z: reading[2] });
  return [turned.x, turned.y, turned.z, turned.w];
}

/** The same from an `OrientationSensor.quaternion`, which is `[x, y, z, w]` in the device's frame. */
export function quaternionFromSensorReading(reading: ArrayLike<number>, screenAngleDeg: number): Quat {
  const device: Quat = {
    w: reading[3],
    x: reading[0],
    y: reading[1],
    z: reading[2],
  };
  return toCoreFrame(device, screenAngleDeg);
}

/**
 * A motion sample as the contract's IMU sample. The flags say what was measured, because zero is a real
 * rate (ADR 0015, ADR 0025).
 */
export function toImuSample(sample: OrientationSample): ImuSample {
  return {
    timestampNs: sample.timestampNs,
    angularVelocity: sample.angularVelocity ?? { x: 0, y: 0, z: 0 },
    hasAngularVelocity: sample.angularVelocity !== undefined,
    hasOrientation: true,
    orientation: sample.orientation,
    screenAngleDeg: sample.screenAngleDeg,
    headingFromCompass: sample.headingFromCompass,
  };
}
