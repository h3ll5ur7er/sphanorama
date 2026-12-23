/**
 * Rendering what CaptureSessionManager said, and nothing more.
 *
 * The client is not allowed to decide where a reticle belongs, how close is close enough, or
 * whether a cell is done — those are V4 and V1 decisions behind contracts. What is left is
 * presentation: turning a target cell, an angular error and an action into a ring radius and a
 * line of text.
 */
import type { CaptureGuidance, CoverageState } from '../../../../contracts/ts/contracts';

/** The fixed circle in the SVG. At or inside the acceptance cone the ring sits exactly on it. */
export const RETICLE_LOCKED_RADIUS = 7;
/** Bounded by the 100-unit viewBox, so a lost user still sees a ring rather than nothing. */
export const RETICLE_MAX_RADIUS = 44;

/** Where the ring stops growing: past this the aim is simply "somewhere else". */
const FULL_ERROR_DEG = 60;

export function reticleRadius(angularErrorDeg: number, acceptanceConeDeg: number): number {
  // A cone that is not a measurement closes nothing. `ICoveragePlannerEngine` requires it to be
  // finite and positive, both engines' `Plan` refuse otherwise, both `Locate`s skip such a cell and
  // the capture session refuses to keep one — and this is the sixth reading of that one number, the
  // one the user is actually looking at. Without the rule, `!(90 > Infinity)` is false and the ring
  // drew fully closed and `locked` ninety degrees off target while the core said `Seek` and nothing
  // fired: "a capture that looks ready and does nothing", which is the failure the engine header
  // names as the reason its guards must agree.
  //
  // Wide open rather than parked, because there is a real difference between the two cases. A cell
  // whose cone is broken is one the core will never let the user finish, and a ring at its widest
  // says "not this, keep looking" — which is what `Locate` is saying at the same moment.
  if (!(acceptanceConeDeg > 0) || !Number.isFinite(acceptanceConeDeg)) return RETICLE_MAX_RADIUS;
  // An error that is not a measurement gets the same answer as a cone that is not one, and for the
  // same reason — the two guards sit two lines apart and used to disagree about the same class of
  // input. `!(x > y)` was chosen to keep NaN out of the growth arithmetic below, which it does,
  // and it sent NaN to `RETICLE_LOCKED_RADIUS`: the fully-closed ring, drawn on target, for a pose
  // nobody measured. The comment here called that "parking the ring", which is what the widest
  // radius does and what this returns now.
  if (!Number.isFinite(angularErrorDeg)) return RETICLE_MAX_RADIUS;
  if (!(angularErrorDeg > acceptanceConeDeg)) return RETICLE_LOCKED_RADIUS;
  const span = Math.max(FULL_ERROR_DEG - acceptanceConeDeg, 1);
  const travel = Math.min(1, (angularErrorDeg - acceptanceConeDeg) / span);
  return RETICLE_LOCKED_RADIUS + (RETICLE_MAX_RADIUS - RETICLE_LOCKED_RADIUS) * travel;
}

/**
 * The nearest representative of `target` to `previous`, so a wrapping angle moves continuously.
 *
 * `rollErrorDeg` comes back in (-180, 180], and a phone rolled across that seam changes it by 358
 * degrees while moving two. Fed straight to the SVG it spins the horizon a full turn the wrong
 * way, inside a transition built for the small steps either side of the seam. Accumulating
 * instead means the number the client draws grows past a revolution and never jumps.
 */
export function unwrapDegrees(previous: number, target: number): number {
  // The positive remainder, because the accumulated angle is unbounded and JavaScript's % keeps
  // the sign of its left operand — after a few turns the plain form picks the long way round.
  const delta = ((((target - previous + 180) % 360) + 360) % 360) - 180;
  return previous + delta;
}

/**
 * What the core said, as a line to read and how far off the aim is, which is apart from the line
 * because it changes on every tick and the line is read out by a screen reader when it does.
 */
export function describeGuidance(
  guidance: CaptureGuidance, coverage: Pick<CoverageState, 'nodesSatisfied' | 'nodesTotal'>,
): { line: string; aimOff: string } {
  const progress = `${coverage.nodesSatisfied}/${coverage.nodesTotal} done`;
  const locked = guidance.cameraStillLocked ? ' · camera settings still locked, trying again' : '';
  return {
    line: `${describeAction(guidance)} · ${progress}${locked}`,
    // Without an aim the angle is measured from a pose nobody estimated, and `0° off` reads as
    // perfectly aimed at a cell the app cannot place.
    aimOff: guidance.action === 'Seek' && guidance.aimKnown
      ? `${guidance.angularErrorDeg.toFixed(0)}° off` : '',
  };
}

function describeAction({ action, targetNode }: CaptureGuidance): string {
  const cell = `cell ${targetNode}`;
  switch (action) {
    case 'SphereDone':
      return 'sphere complete';
    // Shown past the tick it is true on, when guidance may have moved to another cell, so it names
    // none (ADR 0075).
    case 'TooFast':
      return 'moved while capturing, nothing kept';
    // It can be a phone lying perfectly still, so the way out is to pick it up.
    case 'SensorSilent':
      return 'the motion sensor stopped reporting, nothing kept · hold the phone in your hand';
    case 'HoldStill':
      return `${cell} · hold still`;
    // `Fire` is a moment early: the burst is only being asked for, and a refusal replaces the line.
    case 'Fire':
    case 'Firing':
      return `${cell} · capturing`;
    case 'CellDone':
      return `${cell} · captured`;
    // Not worded as something to do: a cell that is captured fires no second burst.
    case 'AlreadyCaptured':
      return `${cell} · already captured`;
    default:
      return cell;
  }
}
