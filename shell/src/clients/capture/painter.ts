/**
 * The overlay's elements: a ring per cell in view, and an arrow toward the one out of view. What they
 * say is `planOverlay`'s decision.
 *
 * Rings are positioned HTML and not shapes in one SVG across the viewfinder, which would either
 * letterbox its coordinates, and put markers in the wrong place, or stretch every circle.
 */
import type { Overlay, RingMark } from './overlay';

/** The circle the fill is drawn on, in the ring's own tiny coordinate system. */
const RADIUS = 9;
const CIRCUMFERENCE = 2 * Math.PI * RADIUS;

function ringElement(): HTMLElement {
  const host = document.createElement('div');
  host.className = 'cell-ring';
  host.innerHTML =
    `<svg viewBox="0 0 24 24" aria-hidden="true">`
    + `<circle class="ring-track" cx="12" cy="12" r="${RADIUS}"></circle>`
    // Turned so that the fill starts at the top, as a clock does, and not at three o'clock.
    + `<circle class="ring-fill" cx="12" cy="12" r="${RADIUS}" transform="rotate(-90 12 12)"></circle>`
    + `</svg>`;
  return host;
}

function paintRing(host: HTMLElement, ring: RingMark): void {
  // For the tests, which could not otherwise see one cell's element handed to another.
  host.dataset.node = String(ring.node);
  host.style.left = `${(ring.x * 100).toFixed(3)}%`;
  host.style.top = `${(ring.y * 100).toFixed(3)}%`;
  host.dataset.target = String(ring.isTarget);
  // For the stylesheet: the fill is the same on a captured cell and on one held long enough to fire.
  host.dataset.captured = String(ring.captured);
  const fill = host.querySelector<SVGCircleElement>('.ring-fill');
  if (fill === null) return;
  // One dash as long as the circumference, slid back by what is not filled yet.
  fill.style.strokeDasharray = `${CIRCUMFERENCE.toFixed(3)}`;
  fill.style.strokeDashoffset = `${(CIRCUMFERENCE * (1 - ring.fill)).toFixed(3)}`;
}

export interface OverlayPainter {
  show(overlay: Overlay): void;
}

export function createOverlayPainter(layer: HTMLElement, arrow: HTMLElement): OverlayPainter {
  const glyph = arrow.querySelector<SVGElement>('svg');
  const away = arrow.querySelector<HTMLElement>('.arrow-away');
  // Keyed by cell and not by position in the list. `.ring-fill` has a transition, so an element handed
  // to another cell as the phone turns draws that one's ring part-way through the last one's arc.
  const rings = new Map<number, HTMLElement>();

  return {
    show(overlay) {
      const drawn = new Set<number>();
      for (const ring of overlay.rings) {
        const key = ring.node as number;
        let host = rings.get(key);
        if (host === undefined) {
          host = ringElement();
          rings.set(key, host);
          layer.append(host);
        }
        host.hidden = false;
        paintRing(host, ring);
        drawn.add(key);
      }
      // A cell that is no longer in view keeps its element, hidden. A plan only grows by a fill,
      // within its 2000-cell bound (ADR 0086), so the map is bounded by that count.
      for (const [key, host] of rings) {
        if (!drawn.has(key)) host.hidden = true;
      }

      arrow.hidden = overlay.arrow === null;
      if (overlay.arrow !== null) {
        // The glyph alone is turned, or the distance under it would stand on its head.
        // Where it is wanted. The stylesheet knows what else is on the screen, and keeps it clear.
        arrow.style.setProperty('--x', `${(overlay.arrow.x * 100).toFixed(3)}%`);
        arrow.style.setProperty('--y', `${(overlay.arrow.y * 100).toFixed(3)}%`);
        if (glyph !== null) {
          glyph.style.transform = `rotate(${overlay.arrow.bearingDeg.toFixed(1)}deg)`;
        }
        if (away !== null) away.textContent = `${Math.round(overlay.arrow.awayDeg)}°`;
      }
    },
  };
}
