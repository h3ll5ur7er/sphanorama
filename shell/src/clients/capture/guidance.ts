/**
 * What CaptureSessionManager said, as a ring radius and a line of text. Where the reticle belongs, how
 * close is close enough and whether a cell is done are the core's to decide.
 */
import type { CaptureGuidance, CoverageState, NodeId } from '../../../../contracts/ts/contracts';

/** The fixed circle in the SVG. At or inside the acceptance cone the ring sits exactly on it. */
export const RETICLE_LOCKED_RADIUS = 7;
/** Bounded by the 100-unit viewBox, so a lost user still sees a ring rather than nothing. */
export const RETICLE_MAX_RADIUS = 44;

/** Where the ring stops growing: past this the aim is simply "somewhere else". */
const FULL_ERROR_DEG = 60;

export function reticleRadius(angularErrorDeg: number, acceptanceConeDeg: number): number {
  // Wide open where either is not a measurement. The core never fires on such a cell, and a closed ring
  // would look ready for a capture that does not come.
  if (!(acceptanceConeDeg > 0) || !Number.isFinite(acceptanceConeDeg)) return RETICLE_MAX_RADIUS;
  if (!Number.isFinite(angularErrorDeg)) return RETICLE_MAX_RADIUS;
  if (!(angularErrorDeg > acceptanceConeDeg)) return RETICLE_LOCKED_RADIUS;
  const span = Math.max(FULL_ERROR_DEG - acceptanceConeDeg, 1);
  const travel = Math.min(1, (angularErrorDeg - acceptanceConeDeg) / span);
  return RETICLE_LOCKED_RADIUS + (RETICLE_MAX_RADIUS - RETICLE_LOCKED_RADIUS) * travel;
}

/**
 * The nearest representative of `target` to `previous`, so that a wrapping angle moves continuously. A
 * phone rolled two degrees across the ±180 seam would otherwise spin the horizon a full turn the wrong
 * way.
 */
export function unwrapDegrees(previous: number, target: number): number {
  // The positive remainder, because the accumulated angle is unbounded and JavaScript's % keeps
  // the sign of its left operand — after a few turns the plain form picks the long way round.
  const delta = ((((target - previous + 180) % 360) + 360) % 360) - 180;
  return previous + delta;
}

/**
 * What the core said, as a line to read and how far off the aim is, which is apart from the line
 * because it changes on every tick and the line is read out by a screen reader when it does. `asked` is
 * the cells that were asked for again and are not captured yet.
 */
export function describeGuidance(
  guidance: CaptureGuidance,
  coverage: Pick<CoverageState, 'nodesSatisfied' | 'nodesTotal'>,
  asked: readonly NodeId[] = [],
): { line: string; aimOff: string } {
  const progress = `${coverage.nodesSatisfied}/${coverage.nodesTotal} done`;
  const locked = guidance.cameraStillLocked ? ' · camera settings still locked, trying again' : '';
  return {
    line: `${describeAction(guidance, asked)} · ${progress}${locked}`,
    // Without an aim the angle is measured from a pose nobody estimated, and `0° off` reads as
    // perfectly aimed at a cell the app cannot place.
    aimOff:
      guidance.action === 'Seek' && guidance.aimKnown ? `${guidance.angularErrorDeg.toFixed(0)}° off` : '',
  };
}

function describeAction({ action, targetNode }: CaptureGuidance, asked: readonly NodeId[]): string {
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
    case 'AlreadyCaptured': {
      const again =
        asked.length === 0 ? '' : ` · retake ${asked.length === 1 ? 'cell' : 'cells'} ${asked.join(', ')}`;
      return `${cell} · already captured${again}`;
    }
    default:
      return asked.includes(targetNode) ? `retake ${cell}` : cell;
  }
}
