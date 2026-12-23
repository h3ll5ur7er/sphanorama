import { describe, expect, it } from 'vitest';

import { aimOf, direction, rotateInto } from './spherical';
import type { Quat } from '../../../contracts/ts/contracts';

/** A cell aimed by azimuth then elevation, as the core's FromAzimuthElevation builds one. */
function attitude(azimuthDeg: number, elevationDeg: number): Quat {
  const yaw = (azimuthDeg * Math.PI) / 360;
  const pitch = (elevationDeg * Math.PI) / 360;
  const [cy, sy] = [Math.cos(yaw), Math.sin(yaw)];
  const [cp, sp] = [Math.cos(pitch), Math.sin(pitch)];
  return { w: cy * cp, x: cy * sp, y: sy * cp, z: -sy * sp };
}

describe('rotateInto', () => {
  it('brings the camera\'s own forward axis back to straight ahead', () => {
    // In the camera's own frame, the direction the camera looks is straight ahead, whatever the attitude.
    // Only this fails for a conjugate with the wrong sign.
    for (let azimuth = -180; azimuth <= 180; azimuth += 30) {
      for (const elevation of [-60, 0, 60]) {
        const q = attitude(azimuth, elevation);
        const forward = rotateInto(q, direction(q));
        expect(forward.x).toBeCloseTo(0, 9);
        expect(forward.y).toBeCloseTo(0, 9);
        expect(forward.z).toBeCloseTo(-1, 9);
      }
    }
  });

  it('leaves a direction alone when there is no rotation to undo', () => {
    const world = { x: 0.3, y: -0.5, z: 0.81 };
    const still = rotateInto({ w: 1, x: 0, y: 0, z: 0 }, world);
    expect(still.x).toBeCloseTo(world.x, 9);
    expect(still.y).toBeCloseTo(world.y, 9);
    expect(still.z).toBeCloseTo(world.z, 9);
  });
});

describe('aimOf', () => {
  it('keeps azimuth inside the range the map divides by', () => {
    // `mapCoverage` leans on this range: `atan2` never answers below -pi, which is -180.
    for (let azimuth = -180; azimuth <= 180; azimuth += 0.25) {
      const { azimuthDeg } = aimOf(attitude(azimuth, 0));
      expect(azimuthDeg).toBeGreaterThanOrEqual(-180);
      expect(azimuthDeg).toBeLessThanOrEqual(180);
      expect(((azimuthDeg + 180) % 360) / 360).toBeGreaterThanOrEqual(0);
    }
  });
});
