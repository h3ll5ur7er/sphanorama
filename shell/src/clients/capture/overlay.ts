/**
 * What the capture overlay draws: a ring on every planned cell in view, and an arrow toward the
 * one to go to when it is not in view.
 *
 * Decisions only, so that they can be tested without a browser. Turning them into elements is the
 * painter's job. Which cell to go to is the planner's answer (V4), `CaptureGuidance.targetNode`.
 */
import type { CapturePlan, CoverageState, NodeId, Quat } from '../../../../contracts/ts/contracts';
import { intoViewfinder, lensAsHeld, sight, type ViewfinderFit } from './sighting';
import { holesOf, isCovered } from '../coverage';

export interface RingMark {
  node: NodeId;
  /** Fractions of the viewfinder: x grows right, y grows down. */
  x: number;
  y: number;
  /**
   * How much of the ring is drawn, from 0 to 1. On the cell being aimed at it is the countdown to a
   * burst that nobody presses anything to start, and only a picture of one: the core says when to
   * fire (ADR 0043).
   */
  fill: number;
  /** Whether this is the cell guidance is sending the user to. */
  isTarget: boolean;
  /** Whether this cell has its photos. `fill` cannot say so: it is 1 for a cell held long enough too. */
  captured: boolean;
}

export interface ArrowMark {
  /** Degrees clockwise from straight up. */
  bearingDeg: number;
  /**
   * How far the phone has to turn to face the cell. A cell 20 degrees to the right and one 160 degrees
   * to the right raise the same arrow otherwise.
   */
  awayDeg: number;
  /** Where to draw it, as fractions of the viewfinder: out toward the edge it points to. */
  x: number;
  y: number;
}

export interface Overlay {
  rings: RingMark[];
  arrow: ArrowMark | null;
}

export interface OverlayInput {
  plan: CapturePlan;
  coverage: CoverageState;
  attitude: Quat;
  targetNode: NodeId;
  /** Progress toward capturing the cell being aimed at, from 0 to 1. */
  holding?: number;
  /**
   * The camera frame and the box the page paints it into. Without it the markers are fractions of the
   * frame, which on a phone lands them short of what they name, since the box crops the frame.
   */
  fit?: ViewfinderFit;
}

/**
 * How far out the arrow sits, as a fraction from the centre. At the edge it reads as a signpost, and in
 * the middle as a compass. Short of the very edge, so that the glyph and its number stay on screen.
 */
const ARROW_REACH = 0.4;

export function planOverlay(input: OverlayInput): Overlay {
  const { plan, coverage, attitude, targetNode } = input;
  const planned = {
    horizontalFovDeg: plan.spec?.horizontalFovDeg ?? 0,
    verticalFovDeg: plan.spec?.verticalFovDeg ?? 0,
  };
  // `Begin` takes the angles from the camera, so a plan without them was never sized, and a frustum of
  // zero width lands every marker on infinity.
  const sized = planned.horizontalFovDeg > 0 && planned.verticalFovDeg > 0;
  if (!sized) return { rings: [], arrow: null };

  const holes = holesOf(coverage);
  // `NaN` apart, because it passes the clamp, and the browser discards a dash offset of "NaN": the ring
  // would freeze at what it last showed, which reads as a hold that stopped counting.
  const asked = input.holding ?? 0;
  const holding = Number.isFinite(asked) ? Math.min(1, Math.max(0, asked)) : 0;
  const fit = input.fit;
  const lens = fit ? lensAsHeld(planned, fit) : planned;
  const place = (x: number, y: number) => (fit ? intoViewfinder(x, y, fit) : { x, y });

  const rings: RingMark[] = [];
  let arrow: ArrowMark | null = null;

  for (const node of plan.nodes) {
    const seen = sight(attitude, node.targetOrientation, lens);
    const isTarget = node.id === targetNode;
    // Wins over any hold: a ring that emptied under someone who lingers would read as a lost photo.
    const captured = isCovered(holes, node.id);

    // Not to a captured cell, which guidance goes on naming once the sphere is covered.
    if (isTarget && !seen.onScreen && !captured) {
      const radians = (seen.bearingDeg * Math.PI) / 180;
      arrow = {
        bearingDeg: seen.bearingDeg,
        awayDeg: seen.awayDeg,
        // Not put through the fit, as a ring is: it names no point of the frame, and following the
        // crop would take it off the screen.
        x: 0.5 + ARROW_REACH * Math.sin(radians),
        y: 0.5 - ARROW_REACH * Math.cos(radians),
      };
    }
    if (!seen.onScreen) continue;

    const fill = captured ? 1 : isTarget ? holding : 0;
    rings.push({ node: node.id, ...place(seen.x, seen.y), fill, isTarget, captured });
  }

  return { rings, arrow };
}
