/**
 * The sensor's reading as azimuth, elevation and roll, which the coverage plan is written in too. For
 * Diagnostics: neither of the sensor's own forms, an Euler triple and a quaternion, can be compared
 * with a phone in a hand.
 */
import type { Quat } from '../../../../contracts/ts/contracts';
import { aimOfDirection, direction, type Vec3 } from '../spherical';

const RAD_TO_DEG = 180 / Math.PI;

/** The right edge of the picture: +X rotated by the attitude. */
function rightEdge(q: Quat): Vec3 {
  const { w, x, y, z } = q;
  return { x: 1 - 2 * (y * y + z * z), y: 2 * (x * y + w * z), z: 2 * (x * z - w * y) };
}

const dot = (a: Vec3, b: Vec3) => a.x * b.x + a.y * b.y + a.z * b.z;

const cross = (a: Vec3, b: Vec3): Vec3 => ({
  x: a.y * b.z - a.z * b.y,
  y: a.z * b.x - a.x * b.z,
  z: a.x * b.y - a.y * b.x,
});

/** -0 prints as "-0", which reads as a sign error in a column of angles that are otherwise zero. */
const whole = (deg: number) => (Math.round(deg) === 0 ? 0 : Math.round(deg));

export function describeAttitude(orientation: Quat): string {
  const aim = direction(orientation);
  const { azimuthDeg: azimuth, elevationDeg: elevation } = aimOfDirection(aim);

  // Roll against the level cell that shares this direction: from its horizontal +X axis to the
  // camera's, about the viewing axis. At a pole that reference is arbitrary, and still a number.
  const level: Vec3 = {
    x: Math.cos(azimuth / RAD_TO_DEG),
    y: 0,
    z: -Math.sin(azimuth / RAD_TO_DEG),
  };
  const here = rightEdge(orientation);
  const roll = Math.atan2(dot(cross(level, here), aim), dot(level, here)) * RAD_TO_DEG;

  return `az ${whole((azimuth + 360) % 360)}° el ${whole(elevation)}° roll ${whole(roll)}°`;
}
