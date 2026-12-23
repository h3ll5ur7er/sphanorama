/**
 * What the capture draws over the picture: the line beside the circle, the ring, the horizon and
 * the markers. It shows what the core said and decides nothing about it.
 */
import type {
  CaptureGuidance,
  CapturePlan,
  CoverageState,
  NodeId,
  Quat,
} from '../../../../contracts/ts/contracts';
import {
  describeGuidance,
  reticleRadius,
  RETICLE_LOCKED_RADIUS,
  RETICLE_MAX_RADIUS,
  unwrapDegrees,
} from './guidance';
import { planOverlay } from './overlay';
import { createOverlayPainter } from './painter';
import { whenNew } from './when-new';

export interface GuidanceElements {
  /** Its `data-action` and `data-cell` say what the core did, to whoever waits for that. Empty for any other line. */
  line: HTMLElement;
  aimOff: Element;
  reticle: Element;
  horizon: Element;
  cells: HTMLElement;
  arrow: HTMLElement;
  picture: Pick<HTMLVideoElement, 'videoWidth' | 'videoHeight'>;
}

/** What the markers are drawn from. */
export interface Sighted {
  plan: CapturePlan;
  coverage: CoverageState;
  attitude: Quat;
  targetNode: NodeId;
  /** How much of the dwell the core says has been served (ADR 0043). */
  holding: number;
  /** The cells that were asked for again and are not captured yet. */
  asked: readonly NodeId[];
}

export interface GuidanceView {
  /** A new session draws its horizon from level and owes nobody a held line. */
  begin(): void;
  /** Shows a line and keeps the aiming line, rewritten on every tick, from replacing it at once. */
  say(line: string): void;
  /** Replaces whatever the line says, now. */
  write(line: string): void;
  guide(
    guidance: CaptureGuidance,
    coneDeg: number,
    done: Pick<CoverageState, 'nodesSatisfied' | 'nodesTotal'>,
    asked: readonly NodeId[],
  ): void;
  markers(sighted: Sighted): void;
  /** Takes down everything drawn relative to a pose, for when there is none. */
  clear(): void;
}

/** Long enough to read a short line, and short enough not to hide the aim from someone aiming. */
const HOLD_MS = 1200;

/** What guidance says on tick after tick. Everything else is news, and true for one tick only. */
const STEADY: ReadonlySet<CaptureGuidance['action']> = new Set([
  'Seek',
  'HoldStill',
  'AlreadyCaptured',
  'Firing',
]);

export function createGuidanceView(ui: GuidanceElements, now: () => number): GuidanceView {
  const overlay = createOverlayPainter(ui.cells, ui.arrow);
  let heldUntilMs = 0;
  // Accumulated, so that rolling past the ±180 seam turns the horizon by what the hand moved.
  let horizonDeg = 0;
  /** The cell the arrow points at, and the one guidance named when it was chosen. */
  let led: { from: NodeId; to: NodeId } | null = null;

  const tilt = whenNew((deg: string) => ui.horizon.setAttribute('transform', `rotate(${deg} 50 50)`));
  const drawRadius = whenNew((radius: string) => ui.reticle.setAttribute('r', radius));
  const drawLocked = whenNew((locked: boolean) => {
    ui.reticle.classList.toggle('locked', locked);
  });
  const ring = (radius: number, locked: boolean) => {
    drawRadius(radius.toFixed(1));
    drawLocked(locked);
  };
  // A screen reader may read out any write to the line, also of what it says already. The angle
  // changes on every tick, so it has an element of its own.
  const writeLine = whenNew((line: string) => {
    ui.line.textContent = line;
  });
  const writeAimOff = whenNew((aimOff: string) => {
    ui.aimOff.textContent = aimOff;
  });
  const markAction = whenNew((action: string) => {
    ui.line.dataset.action = action;
  });
  const markCell = whenNew((cell: string) => {
    ui.line.dataset.cell = cell;
  });
  const write = (line: string, aimOff = '', guidance: CaptureGuidance | null = null) => {
    writeLine(line);
    writeAimOff(aimOff);
    markAction(guidance?.action ?? '');
    markCell(String(guidance?.targetNode ?? ''));
  };
  const hold: typeof write = (...told) => {
    write(...told);
    heldUntilMs = now() + HOLD_MS;
  };

  return {
    begin() {
      heldUntilMs = 0;
      horizonDeg = 0;
      led = null;
    },
    say: (line) => hold(line),
    write: (line) => write(line),

    guide(guidance, coneDeg, done, asked) {
      // Without an aim the angles are measured from a pose nobody estimated: the ring would close on
      // whichever cell is straight ahead of it.
      const radius = guidance.aimKnown
        ? reticleRadius(guidance.angularErrorDeg, coneDeg)
        : RETICLE_MAX_RADIUS;
      ring(radius, guidance.aimKnown && radius === RETICLE_LOCKED_RADIUS);
      // The roll the core reported, which fades out near straight up and down (ADR 0072).
      horizonDeg = unwrapDegrees(horizonDeg, guidance.aimKnown ? -guidance.rollErrorDeg : 0);
      tilt(horizonDeg.toFixed(1));

      const { line, aimOff } = describeGuidance(guidance, done, asked);
      if (!STEADY.has(guidance.action) || guidance.cameraStillLocked) hold(line, aimOff, guidance);
      else if (now() >= heldUntilMs) write(line, aimOff, guidance);
    },

    markers({ holding, ...sighted }) {
      const from = sighted.targetNode;
      const plan = planOverlay({
        ...sighted,
        holding,
        pointedAt: led?.from === from ? led.to : undefined,
        // Measured on every paint: the video has no size until its first frame, and the box changes
        // shape when the phone is turned.
        fit: {
          frameWidth: ui.picture.videoWidth,
          frameHeight: ui.picture.videoHeight,
          boxWidth: ui.cells.clientWidth,
          boxHeight: ui.cells.clientHeight,
        },
      });
      led = plan.arrow === null ? null : { from, to: plan.arrow.node };
      overlay.show(plan);
    },

    clear() {
      overlay.show({ rings: [], arrow: null });
      // Wide open rather than hidden: an open ring says that nothing is being aimed at.
      ring(RETICLE_MAX_RADIUS, false);
      tilt('0');
    },
  };
}
