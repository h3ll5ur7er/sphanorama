/**
 * Where a planned cell falls in the viewfinder, and which way to turn when it does not.
 *
 * The lens is the plan's, so that the markers are drawn through the one the cells were spaced for.
 */
import type { Quat } from '../../../../contracts/ts/contracts';
import { direction, rotateInto } from '../spherical';

const DEG_TO_RAD = Math.PI / 180;
const RAD_TO_DEG = 180 / Math.PI;

/** The two angles the camera sees, across the picture and up it. */
export interface Lens {
  horizontalFovDeg: number;
  verticalFovDeg: number;
}

/**
 * Where something is, from the viewfinder's point of view. Off screen there are no coordinates, so that
 * nobody can use them: behind you the perspective divide changes sign, and would place a cell on the
 * opposite side.
 */
export type Sighting =
  | {
      readonly onScreen: true;
      readonly x: number;
      readonly y: number;
      readonly bearingDeg: number;
      readonly awayDeg: number;
    }
  | { readonly onScreen: false; readonly bearingDeg: number; readonly awayDeg: number };

/**
 * The camera frame, and the box the page paints it into. `object-fit: cover` scales the frame until it
 * fills the box and crops the rest, so a fraction of the one is not a fraction of the other (ADR 0028).
 */
export interface ViewfinderFit {
  frameWidth: number;
  frameHeight: number;
  boxWidth: number;
  boxHeight: number;
}

/**
 * The plan's lens as the picture has it now. The plan names the angles as the phone was held when the
 * capture began, and the picture turns with the phone: the wide one belongs to the longer edge. As
 * planned while the picture has no size yet.
 */
export function lensAsHeld(planned: Lens, picture: Pick<ViewfinderFit, 'frameWidth' | 'frameHeight'>): Lens {
  const { frameWidth, frameHeight } = picture;
  const { horizontalFovDeg, verticalFovDeg } = planned;
  const turned = (frameWidth - frameHeight) * (horizontalFovDeg - verticalFovDeg) < 0;
  return frameWidth > 0 && frameHeight > 0 && turned
    ? { horizontalFovDeg: verticalFovDeg, verticalFovDeg: horizontalFovDeg }
    : planned;
}

/**
 * A point in the camera frame, as a fraction of the box on screen. Unchanged while either has no size
 * yet: the first readings arrive before the video reports one, and before layout has run.
 */
export function intoViewfinder(x: number, y: number, fit: ViewfinderFit): { x: number; y: number } {
  const measured = fit.frameWidth > 0 && fit.frameHeight > 0 && fit.boxWidth > 0 && fit.boxHeight > 0;
  if (!measured) return { x, y };

  // What `cover` does: the larger ratio, so that the frame fills the box on both axes.
  const scale = Math.max(fit.boxWidth / fit.frameWidth, fit.boxHeight / fit.frameHeight);
  return {
    x: 0.5 + (x - 0.5) * ((fit.frameWidth * scale) / fit.boxWidth),
    y: 0.5 + (y - 0.5) * ((fit.frameHeight * scale) / fit.boxHeight),
  };
}

/**
 * Degrees clockwise from straight up: 90 is to the right, 270 to the left. It holds behind the camera
 * too, where a cell behind you and to the left is reached by turning left. Directly ahead or behind,
 * where every direction is as good, it answers zero.
 */
function bearingOf(x: number, y: number): number {
  const clockwiseFromUp = Math.atan2(x, y) * RAD_TO_DEG;
  return (clockwiseFromUp + 360) % 360;
}

export function sight(attitude: Quat, target: Quat, lens: Lens): Sighting {
  // The cell's direction as the camera sees it: +X right, +Y up, -Z straight ahead.
  const seen = rotateInto(attitude, direction(target));
  const bearingDeg = bearingOf(seen.x, seen.y);
  // Both directions are unit vectors, so the dot product with straight ahead is just -z.
  const awayDeg = Math.acos(Math.min(1, Math.max(-1, -seen.z))) * RAD_TO_DEG;

  // Zero or less is beside or behind the camera, where a perspective divide mirrors the picture.
  const ahead = -seen.z;
  if (ahead <= 0) return { onScreen: false, bearingDeg, awayDeg };

  // Half the frame at unit distance. The tangent, not the angle, because the frame is flat.
  const halfWidth = Math.tan((lens.horizontalFovDeg / 2) * DEG_TO_RAD);
  const halfHeight = Math.tan((lens.verticalFovDeg / 2) * DEG_TO_RAD);
  if (!(halfWidth > 0) || !(halfHeight > 0)) return { onScreen: false, bearingDeg, awayDeg };

  const across = seen.x / ahead / halfWidth;
  const up = seen.y / ahead / halfHeight;
  if (Math.abs(across) > 1 || Math.abs(up) > 1) return { onScreen: false, bearingDeg, awayDeg };

  // The page's y grows down, and this is the one place that turns it over.
  return { onScreen: true, x: 0.5 + across / 2, y: 0.5 - up / 2, bearingDeg, awayDeg };
}
