import { describe, expect, it } from 'vitest';
import type { Quat } from '../../../contracts/ts/contracts';
import {
  angularVelocityFromRotationRate,
  quaternionFromDeviceOrientation,
  quaternionFromSensorReading,
  toImuSample,
} from './orientation';

/**
 * Where the camera looks: the device's -Z axis in the core's frame. The tests compare this and not the
 * parts of a quaternion, which nobody can check by reading them.
 */
function look(q: Quat) {
  const { w, x, y, z } = q;
  return {
    x: -2 * (x * z + w * y),
    y: -2 * (y * z - w * x),
    z: -(1 - 2 * (x * x + y * y)),
  };
}

/**
 * The viewfinder's right edge in the same frame. The core measures roll from it, against the horizontal, so
 * it is what a level horizon means.
 */
function right(q: Quat) {
  const { w, x, y, z } = q;
  return { x: 1 - 2 * (y * y + z * z), y: 2 * (x * y + w * z), z: 2 * (x * z - w * y) };
}

const near = (actual: number, expected: number) => expect(actual).toBeCloseTo(expected, 6);

function pointsAt(v: { x: number; y: number; z: number }, x: number, y: number, z: number) {
  near(v.x, x);
  near(v.y, y);
  near(v.z, z);
}

const looksAt = (q: Quat, x: number, y: number, z: number) => pointsAt(look(q), x, y, z);

/**
 * Z-X'-Y'' made of three turns, each about one axis: what the expanded product in orientation.ts is checked
 * against.
 */
function axisAngle(x: number, y: number, z: number, deg: number): Quat {
  const half = (deg * Math.PI) / 360;
  const s = Math.sin(half);
  return { w: Math.cos(half), x: x * s, y: y * s, z: z * s };
}

function mul(a: Quat, b: Quat): Quat {
  return {
    w: a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    x: a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
    y: a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
    z: a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
  };
}

/** What AbsoluteOrientationSensor reports for the same attitude: [x, y, z, w], device frame. */
function sensorReading(a: number, b: number, g: number): number[] {
  const q = mul(mul(axisAngle(0, 0, 1, a), axisAngle(1, 0, 0, b)), axisAngle(0, 1, 0, g));
  return [q.x, q.y, q.z, q.w];
}

describe('quaternionFromDeviceOrientation', () => {
  it('reads a phone lying flat as a camera pointing at the floor', () => {
    // How a phone lies on a table. Wrong here, the first cell would seem to be half a sphere away.
    looksAt(quaternionFromDeviceOrientation(0, 0, 0, 0), 0, -1, 0);
  });

  it('reads a phone held upright as a camera pointing at the horizon', () => {
    looksAt(quaternionFromDeviceOrientation(0, 90, 0, 0), 0, 0, -1);
  });

  it('reads a phone tilted back as a camera pointing at the sky', () => {
    looksAt(quaternionFromDeviceOrientation(0, 180, 0, 0), 0, 1, 0);
  });

  it('turns compass heading into azimuth about the up axis', () => {
    // alpha grows counter-clockwise seen from above, as the plan's azimuth does. With the wrong sign a cell
    // runs away from whoever turns toward it.
    looksAt(quaternionFromDeviceOrientation(90, 90, 0, 0), -1, 0, 0);
    looksAt(quaternionFromDeviceOrientation(180, 90, 0, 0), 0, 0, 1);
  });

  it('swings the camera sideways when a flat phone is tipped onto its edge', () => {
    // gamma turns about the long axis of the phone. Flat and tipped a quarter turn, its camera looks along
    // the horizon.
    looksAt(quaternionFromDeviceOrientation(0, 0, 90, 0), -1, 0, 0);
    looksAt(quaternionFromDeviceOrientation(0, 0, -90, 0), 1, 0, 0);
  });

  it('stays a unit quaternion for arbitrary attitudes', () => {
    for (const [a, b, g] of [
      [37, 12, -83],
      [-140, 61, 44],
      [359, -179, 89],
    ]) {
      for (const screen of [0, 90, 180, 270]) {
        const q = quaternionFromDeviceOrientation(a, b, g, screen);
        near(Math.hypot(q.w, q.x, q.y, q.z), 1);
      }
    }
  });

  it('is a rotation, so the looking direction is always a unit vector', () => {
    for (const [a, b, g] of [
      [0, 45, 30],
      [200, -60, 170],
    ]) {
      const d = look(quaternionFromDeviceOrientation(a, b, g, 0));
      near(Math.hypot(d.x, d.y, d.z), 1);
    }
  });
});

describe('the screen the user is holding, not the chassis', () => {
  // A phone held in landscape, level, its camera to the north. The browser reports how the case is turned;
  // only `screen.orientation` knows which way up the page is.
  const landscapeLevel = [90, 0, -90] as const;

  it('reads a level landscape phone as having a level horizon', () => {
    const q = quaternionFromDeviceOrientation(...landscapeLevel, 90);
    looksAt(q, 0, 0, -1);
    // Horizontal, so that the roll against a level cell is zero.
    pointsAt(right(q), 1, 0, 0);
  });

  it('would call that same phone rolled a quarter turn if the screen angle were ignored', () => {
    // Without the screen's angle, the case's right edge points at the sky in landscape, and the horizon
    // would stand on end.
    pointsAt(right(quaternionFromDeviceOrientation(...landscapeLevel, 0)), 0, 1, 0);
  });

  it('turns the viewfinder about the camera without moving where the camera looks', () => {
    // The screen turns about the axis the camera looks along. It may change the horizon and never the aim,
    // or turning the phone would lead to another cell.
    for (const [a, b, g] of [
      [0, 90, 0],
      [37, 12, -83],
      [200, -60, 170],
    ]) {
      const aim = look(quaternionFromDeviceOrientation(a, b, g, 0));
      for (const screen of [90, 180, 270]) {
        pointsAt(look(quaternionFromDeviceOrientation(a, b, g, screen)), aim.x, aim.y, aim.z);
      }
    }
  });

  it('turns the horizon the whole way round as the screen angle does', () => {
    const upright = [0, 90, 0] as const;
    pointsAt(right(quaternionFromDeviceOrientation(...upright, 0)), 1, 0, 0);
    pointsAt(right(quaternionFromDeviceOrientation(...upright, 90)), 0, -1, 0);
    pointsAt(right(quaternionFromDeviceOrientation(...upright, 180)), -1, 0, 0);
    pointsAt(right(quaternionFromDeviceOrientation(...upright, 270)), 0, 1, 0);
  });
});

describe('quaternionFromSensorReading', () => {
  it('agrees with the Euler path on every attitude, which is what makes them interchangeable', () => {
    // Two sources, one frame: guidance must not jump when the adapter falls back from the sensor to the
    // event in the middle of a session.
    for (const [a, b, g] of [
      [0, 0, 0],
      [0, 90, 0],
      [37, 12, -83],
      [-140, 61, 44],
      [90, 0, -90],
    ]) {
      for (const screen of [0, 90, 180, 270]) {
        const fromSensor = quaternionFromSensorReading(sensorReading(a, b, g), screen);
        const fromEuler = quaternionFromDeviceOrientation(a, b, g, screen);
        // q and -q are the same rotation, so what they do is compared.
        pointsAt(look(fromSensor), look(fromEuler).x, look(fromEuler).y, look(fromEuler).z);
        pointsAt(right(fromSensor), right(fromEuler).x, right(fromEuler).y, right(fromEuler).z);
      }
    }
  });

  it('reads the reading in the order the Generic Sensor API writes it', () => {
    // [x, y, z, w], and not [w, x, y, z], which gives a rotation that looks right and is wrong everywhere.
    looksAt(quaternionFromSensorReading(sensorReading(0, 90, 0), 0), 0, 0, -1);
    looksAt(quaternionFromSensorReading(sensorReading(0, 0, 0), 0), 0, -1, 0);
  });

  it('accepts the typed array the sensor actually hands over', () => {
    const reading = Float32Array.from(sensorReading(0, 90, 0));
    looksAt(quaternionFromSensorReading(reading, 0), 0, 0, -1);
  });
});

describe('toImuSample', () => {
  it('marks the sample as carrying an absolute orientation', () => {
    // Without the flag the core would not use the orientation.
    const orientation = quaternionFromDeviceOrientation(0, 90, 0, 0);
    const sample = toImuSample({
      timestampNs: 1234,
      orientation,
      screenAngleDeg: 0,
      headingFromCompass: true,
    });
    expect(sample.hasOrientation).toBe(true);
    expect(sample.timestampNs).toBe(1234);
    looksAt(sample.orientation, 0, 0, -1);
  });

  it('says which way up the page was, which is the frame both halves are in', () => {
    // Converted already, so the core applies nothing; it needs the angle to notice the frame
    // change and carry its estimate across (ADR 0074).
    const sample = toImuSample({
      timestampNs: 0,
      orientation: quaternionFromDeviceOrientation(10, 20, 30, 90),
      screenAngleDeg: 90,
      headingFromCompass: false,
    });
    expect(sample.screenAngleDeg).toBe(90);
  });

  it('says that no rate was measured rather than inventing a zero that reads as one', () => {
    const sample = toImuSample({
      timestampNs: 0,
      orientation: quaternionFromDeviceOrientation(10, 20, 30, 0),
      screenAngleDeg: 0,
      headingFromCompass: false,
    });
    expect(sample.angularVelocity).toEqual({ x: 0, y: 0, z: 0 });
    expect(sample.hasAngularVelocity).toBe(false);
  });

  it('carries a measured rate and marks it as measured', () => {
    const sample = toImuSample({
      timestampNs: 0,
      orientation: quaternionFromDeviceOrientation(0, 0, 0, 0),
      screenAngleDeg: 0,
      headingFromCompass: false,
      angularVelocity: { x: 0.1, y: 0.2, z: 0.3 },
    });
    expect(sample.hasAngularVelocity).toBe(true);
    expect(sample.angularVelocity).toEqual({ x: 0.1, y: 0.2, z: 0.3 });
  });

  it('marks a measured rate of exactly zero as measured', () => {
    // A phone that is held still reports zeros, and they are worth as much as any other reading.
    const sample = toImuSample({
      timestampNs: 0,
      orientation: quaternionFromDeviceOrientation(0, 0, 0, 0),
      screenAngleDeg: 0,
      headingFromCompass: false,
      angularVelocity: { x: 0, y: 0, z: 0 },
    });
    expect(sample.hasAngularVelocity).toBe(true);
  });
});

describe('angularVelocityFromRotationRate', () => {
  /**
   * The turn from `from` to `to` in the body's frame, as an axis times an angle in radians.
   *
   * The pose engine does this with two attitudes, so it is what ties the rate of a sample to its attitude.
   * A rate about the wrong axis shows nowhere else: the attitude is right, and only the correction pulls
   * the wrong way.
   */
  function rotationBetween(from: Quat, to: Quat): { x: number; y: number; z: number } {
    const conj = { w: from.w, x: -from.x, y: -from.y, z: -from.z };
    let error = {
      w: conj.w * to.w - conj.x * to.x - conj.y * to.y - conj.z * to.z,
      x: conj.w * to.x + conj.x * to.w + conj.y * to.z - conj.z * to.y,
      y: conj.w * to.y - conj.x * to.z + conj.y * to.w + conj.z * to.x,
      z: conj.w * to.z + conj.x * to.y - conj.y * to.x + conj.z * to.w,
    };
    if (error.w < 0) error = { w: -error.w, x: -error.x, y: -error.y, z: -error.z };
    const axis = Math.hypot(error.x, error.y, error.z);
    if (axis < 1e-12) return { x: 0, y: 0, z: 0 };
    const radians = 2 * Math.atan2(axis, error.w);
    return {
      x: (error.x / axis) * radians,
      y: (error.y / axis) * radians,
      z: (error.z / axis) * radians,
    };
  }

  /**
   * Turns the phone about one of its axes at a known rate, and compares the rate as converted with the
   * attitudes on either side of it.
   */
  function agreesWithTheAttitudes(axis: 'alpha' | 'beta' | 'gamma', screenAngleDeg: number): void {
    const rateDegPerSec = 12;
    const seconds = 0.25;
    const at = (t: number) =>
      quaternionFromDeviceOrientation(
        axis === 'alpha' ? rateDegPerSec * t : 0,
        axis === 'beta' ? rateDegPerSec * t : 0,
        axis === 'gamma' ? rateDegPerSec * t : 0,
        screenAngleDeg,
      );

    const measured = rotationBetween(at(0), at(seconds));
    const converted = angularVelocityFromRotationRate(
      axis === 'alpha' ? rateDegPerSec : 0,
      axis === 'beta' ? rateDegPerSec : 0,
      axis === 'gamma' ? rateDegPerSec : 0,
      screenAngleDeg,
    );

    expect(converted.x).toBeCloseTo(measured.x / seconds, 6);
    expect(converted.y).toBeCloseTo(measured.y / seconds, 6);
    expect(converted.z).toBeCloseTo(measured.z / seconds, 6);
  }

  it('agrees with how the attitude actually changes, on every axis', () => {
    agreesWithTheAttitudes('alpha', 0);
    agreesWithTheAttitudes('beta', 0);
    agreesWithTheAttitudes('gamma', 0);
  });

  it('agrees with the attitudes when the screen is rotated under the device too', () => {
    // The rate is about the case's axes, and the picture's turn under it. Wrong here, nothing shows
    // upright, and everything is 90 degrees out in landscape.
    agreesWithTheAttitudes('alpha', 90);
    agreesWithTheAttitudes('beta', 90);
    agreesWithTheAttitudes('gamma', 90);
  });

  it('is in radians per second, not degrees', () => {
    // The browser reports degrees, and the contract says radians.
    const converted = angularVelocityFromRotationRate(180, 0, 0, 0);
    expect(Math.hypot(converted.x, converted.y, converted.z)).toBeCloseTo(Math.PI, 9);
  });
});
