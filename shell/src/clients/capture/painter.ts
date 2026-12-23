/**
 * The overlay's elements: a ring per cell in view, and an arrow toward the one out of view. What they
 * say is `planOverlay`'s decision.
 *
 * Rings are positioned HTML and not shapes in one SVG across the viewfinder, which would either
 * letterbox its coordinates, and put markers in the wrong place, or stretch every circle.
 */
import type { NodeId } from '../../../../contracts/ts/contracts';
import type { ArrowMark, Overlay, RingMark } from './overlay';
import { whenNew } from './when-new';

/** The circle the fill is drawn on, in the ring's own tiny coordinate system. */
const RADIUS = 9;
const CIRCUMFERENCE = 2 * Math.PI * RADIUS;

const percent = (fraction: number) => `${(fraction * 100).toFixed(3)}%`;

/** One cell's ring on the page, and what draws it. `null` hides it. */
function createRing(layer: HTMLElement, node: NodeId): (ring: RingMark | null) => void {
  const host = document.createElement('div');
  host.className = 'cell-ring';
  // For the tests, which could not otherwise see one cell's element handed to another.
  host.dataset.node = String(node);
  host.innerHTML =
    `<svg viewBox="0 0 24 24" aria-hidden="true">` +
    `<circle class="ring-track" cx="12" cy="12" r="${RADIUS}"></circle>` +
    // Turned so that the fill starts at the top, as a clock does, and not at three o'clock.
    `<circle class="ring-fill" cx="12" cy="12" r="${RADIUS}" transform="rotate(-90 12 12)"></circle>` +
    `</svg>`;
  const arc = host.querySelector('.ring-fill') as SVGCircleElement;
  // One dash as long as the circumference, slid back by what is not filled yet.
  arc.style.strokeDasharray = CIRCUMFERENCE.toFixed(3);

  const hidden = whenNew((now: boolean) => {
    host.hidden = now;
  });
  const left = whenNew((now: string) => {
    host.style.left = now;
  });
  const top = whenNew((now: string) => {
    host.style.top = now;
  });
  const target = whenNew((now: string) => {
    host.dataset.target = now;
  });
  const captured = whenNew((now: string) => {
    host.dataset.captured = now;
  });
  const unfilled = whenNew((now: string) => {
    arc.style.strokeDashoffset = now;
  });
  layer.append(host);

  return (ring) => {
    hidden(ring === null);
    if (ring === null) return;
    left(percent(ring.x));
    top(percent(ring.y));
    target(String(ring.isTarget));
    // For the stylesheet: the fill is the same on a captured cell and on one held long enough to fire.
    captured(String(ring.captured));
    unfilled((CIRCUMFERENCE * (1 - ring.fill)).toFixed(3));
  };
}

function createArrow(host: HTMLElement): (arrow: ArrowMark | null) => void {
  const glyph = host.querySelector<SVGElement>('svg');
  const away = host.querySelector<HTMLElement>('.arrow-away');
  const hidden = whenNew((now: boolean) => {
    host.hidden = now;
  });
  // Where it is wanted. The stylesheet knows what else is on the screen, and keeps it clear.
  const x = whenNew((now: string) => host.style.setProperty('--x', now));
  const y = whenNew((now: string) => host.style.setProperty('--y', now));
  // The glyph alone is turned, or the distance under it would stand on its head.
  const turn = whenNew((now: string) => {
    if (glyph !== null) glyph.style.transform = now;
  });
  const distance = whenNew((now: string) => {
    if (away !== null) away.textContent = now;
  });

  return (arrow) => {
    hidden(arrow === null);
    if (arrow === null) return;
    x(percent(arrow.x));
    y(percent(arrow.y));
    turn(`rotate(${arrow.bearingDeg.toFixed(1)}deg)`);
    distance(`${Math.round(arrow.awayDeg)}°`);
  };
}

export interface OverlayPainter {
  show(overlay: Overlay): void;
}

export function createOverlayPainter(layer: HTMLElement, arrow: HTMLElement): OverlayPainter {
  const drawArrow = createArrow(arrow);
  // Keyed by cell and not by position in the list. `.ring-fill` has a transition, so an element handed
  // to another cell as the phone turns draws that one's ring part-way through the last one's arc.
  const rings = new Map<NodeId, (ring: RingMark | null) => void>();

  return {
    show(overlay) {
      const drawn = new Set<NodeId>();
      for (const ring of overlay.rings) {
        let draw = rings.get(ring.node);
        if (draw === undefined) {
          draw = createRing(layer, ring.node);
          rings.set(ring.node, draw);
        }
        draw(ring);
        drawn.add(ring.node);
      }
      // A cell that is no longer in view keeps its element, hidden. A plan only grows by a fill,
      // within its 2000-cell bound (ADR 0086), so the map is bounded by that count.
      for (const [node, draw] of rings) {
        if (!drawn.has(node)) draw(null);
      }
      drawArrow(overlay.arrow);
    },
  };
}
