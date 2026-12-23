/**
 * An attitude as a place on the sphere, for display: the inverse of the core's `FromAzimuthElevation`.
 * Shared by the capture and review clients, because two derivations could disagree by a sign that
 * nobody would notice until a capture came out mirrored.
 */
import type { Quat } from '../../../contracts/ts/contracts';

const RAD_TO_DEG = 180 / Math.PI;

export type Vec3 = { x: number; y: number; z: number };

/** Where the camera looks: -Z rotated by the attitude. */
export function direction(q: Quat): Vec3 {
  const { w, x, y, z } = q;
  return {
    x: -2 * (x * z + w * y),
    y: -2 * (y * z - w * x),
    z: -(1 - 2 * (x * x + y * y)),
  };
}

/** A world direction as something with this attitude sees it, its roll included. */
export function rotateInto(q: Quat, world: Vec3): Vec3 {
  // By the conjugate, whose vector part is negated.
  const [x, y, z, w] = [-q.x, -q.y, -q.z, q.w];
  const tx = 2 * (y * world.z - z * world.y);
  const ty = 2 * (z * world.x - x * world.z);
  const tz = 2 * (x * world.y - y * world.x);
  return {
    x: world.x + w * tx + (y * tz - z * ty),
    y: world.y + w * ty + (z * tx - x * tz),
    z: world.z + w * tz + (x * ty - y * tx),
  };
}

export interface Aim {
  /** Degrees clockwise from straight ahead, in (-180, 180]. */
  azimuthDeg: number;
  /** Degrees above the horizon, in [-90, 90]. */
  elevationDeg: number;
}

/**
 * Yaw about +Y, then pitch about +X, so the looking direction is
 * (-cos el · sin az, sin el, -cos el · cos az). At a pole every azimuth points there, and this says 0.
 */
export function aimOf(orientation: Quat): Aim {
  return aimOfDirection(direction(orientation));
}

/** The same for a caller that already has the looking direction. */
export function aimOfDirection(aim: Vec3): Aim {
  return {
    elevationDeg: Math.asin(Math.max(-1, Math.min(1, aim.y))) * RAD_TO_DEG,
    azimuthDeg: Math.atan2(-aim.x, -aim.z) * RAD_TO_DEG,
  };
}
