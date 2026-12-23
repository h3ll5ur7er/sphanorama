/**
 * The review panel's DOM: the coverage map, the candidate strip, and the click that overrides a
 * pick.
 *
 * It decides nothing: where a cell sits comes from `mapCoverage`, the strip's order from the core's
 * ranking, and a click is a `SetSelection` (UC-3). The core arrives as a few functions rather than
 * the facade, so the panel can be driven without a worker and can call nothing else.
 */
import type {
  Candidate, CandidateId, CapturePlan, CoverageState, FramePreview, NodeId,
} from '../../../../contracts/ts/contracts';
import { candidateStrip } from './candidates';
import { mapCoverage } from './coverage-map';

export interface ReviewElements {
  panel: HTMLElement;
  map: HTMLElement;
  stripHeading: HTMLElement;
  /** Asks for the open cell again, where it has photos. */
  retake: HTMLButtonElement;
  strip: HTMLElement;
}

/**
 * The long edge the strip asks the core for. A thumbnail sits in a 4rem box, so 128 covers it on a
 * 2x screen, and what crosses is uncompressed RGBA: a whole cell at 128 is 384 KB where its frames
 * are 39 MB (ADR 0038). How large the picture *looks* is CSS.
 */
export const PREVIEW_MAX_EDGE = 128;

/**
 * What the facade hands back. A union rather than optional fields, so `answered.value` cannot be
 * touched on the failing branch.
 */
type Answered<T> = { readonly ok: true; readonly value: T } | { readonly ok: false };

/**
 * Turns a rejected call into a failed answer. Every call rejects once the worker is gone, and one
 * that escaped `open()` would leave the previous cell's rows on screen with nothing said. The
 * reason goes to the console: a user cannot act on it, and a developer needs it.
 */
function answering<T>(call: Promise<Answered<T>>): Promise<Answered<T>> {
  return call.then(undefined, (reason: unknown) => {
    console.error('sphanorama review: a call to the core did not answer', reason);
    return { ok: false } as const;
  });
}

export interface ReviewCore {
  candidates(node: NodeId): Promise<Answered<Candidate[]>>;
  candidatePreview(
    node: NodeId, candidate: CandidateId, maxEdge: number): Promise<Answered<FramePreview>>;
  /** A refusal carries the core's status, which goes to the console: the screen cannot say why. */
  setSelection(
    node: NodeId, candidate: CandidateId): Promise<{ readonly ok: boolean; readonly status?: unknown }>;
  /** Leads the capture back to this cell. Its photos stay, beside the ones to come. */
  retake(node: NodeId): Promise<{ readonly ok: boolean; readonly status?: unknown }>;
  /** What the core has recorded for this cell. A zero candidate means nobody has chosen. */
  selection(node: NodeId): Promise<Answered<CandidateId>>;
}

/**
 * Draws a preview on a canvas. Passed in, because a 2D context cannot be had outside a browser and
 * what a test needs to see is *which* candidate is painted and *when*.
 */
export type PaintPreview = (canvas: HTMLCanvasElement, preview: FramePreview) => void;

/**
 * Whether a preview's pixels are the shape its dimensions claim. `ImageData` throws on a mismatch,
 * and a throw would stop every row after this one from being drawn.
 */
export function previewIsDrawable(preview: FramePreview): boolean {
  // Whole numbers, not merely positive ones: `ImageData` truncates 1.5 to 1 before it compares the
  // size with the pixel count, so a payload that matched here would still throw there.
  return Number.isInteger(preview.width) && Number.isInteger(preview.height)
    && preview.width > 0 && preview.height > 0
    && preview.pixels.length === preview.width * preview.height * 4;
}

/**
 * The real painter: RGBA8 straight into an `ImageData` and onto the canvas (ADR 0038).
 *
 * The pixels are copied because `ImageData` refuses a buffer that might be shared, and the type of
 * the decoded bytes cannot say that they are not. At a long edge of 128 the copy is 48 KB.
 */
export const paintPreviewOnCanvas: PaintPreview = (canvas, preview) => {
  // Before the context, so a malformed preview is not reported as a canvas that would not draw.
  if (!previewIsDrawable(preview)) {
    canvas.dataset.preview = 'malformed';
    return;
  }
  const context = canvas.getContext('2d');
  if (context === null) {
    // Marked rather than thrown: one row that cannot be drawn must not stop the rows after it.
    canvas.dataset.preview = 'missing';
    return;
  }
  canvas.width = preview.width;
  canvas.height = preview.height;
  const pixels = new Uint8ClampedArray(preview.pixels);
  context.putImageData(new ImageData(pixels, preview.width, preview.height), 0, 0);
  canvas.dataset.preview = 'ready';
};

export interface ReviewPanel {
  /** Redraws the map. Called when coverage changes, which is when a cell completes. */
  show(plan: CapturePlan, coverage: CoverageState): void;
  /** Opens a cell's strip, as clicking its dot does. Exposed so a test can drive it. */
  open(node: NodeId): Promise<void>;
  /** The session is over: leaves nothing of it on the page, which the next one's panel draws on. */
  close(): void;
}

const NO_CELL_OPEN = 'Pick a cell to see its photos.';

const percent = (fraction: number) => `${(fraction * 100).toFixed(2)}%`;

export function createReviewPanel(
  elements: ReviewElements, core: ReviewCore, paint: PaintPreview): ReviewPanel {
  let opened: NodeId | null = null;
  const dots = new Map<NodeId, HTMLButtonElement>();
  // The strip's rows, by the photo each one picks.
  const buttons = new Map<CandidateId, HTMLButtonElement>();
  // Which open() call the strip belongs to. Every call crosses to the worker (ADR 0019), so two
  // quick taps are two answers in flight in no promised order, and only the newest may draw.
  let latest = 0;
  // The open cell's previews, so that recording a pick does not read its pixels again: fetching a
  // spilled cell of eight back costs around 350 ms of file work. Only what the strip is showing is
  // kept, since the previews were reduced so that the page need not hold every frame.
  let previewsFor: NodeId | null = null;
  const previews = new Map<CandidateId, FramePreview>();
  // How many picks are still in flight for each cell. The last to *land* refreshes the strip.
  // Counted, rather than asking which was issued last, because the answers may arrive in any order
  // and the strip has to show what the core ended up holding.
  const outstanding = new Map<NodeId, number>();
  elements.stripHeading.textContent = NO_CELL_OPEN;
  elements.retake.hidden = true;

  /**
   * Fills in the strip's pictures one at a time, so they appear as they arrive and a cell the user
   * has left costs nothing past the candidate being read.
   */
  async function fillPreviews(
    node: NodeId, ticket: number, rows: ReadonlyMap<CandidateId, HTMLCanvasElement>,
  ): Promise<void> {
    for (const [candidate, canvas] of rows) {
      const held = previews.get(candidate);
      if (held !== undefined) {
        paint(canvas, held);
        continue;
      }
      const answered = await answering(
        core.candidatePreview(node, candidate, PREVIEW_MAX_EDGE));
      // Checked before the cache is written, so a late answer cannot put one cell's frames among
      // another's.
      if (ticket !== latest) return;
      if (!answered.ok) {
        // A retake can forget a frame between the list being read and its picture being asked for.
        // The row stays and says only that the picture is not there.
        canvas.dataset.preview = 'missing';
        continue;
      }
      previews.set(candidate, answered.value);
      paint(canvas, answered.value);
    }
  }

  function addDot(node: NodeId): HTMLButtonElement {
    const dot = document.createElement('button');
    dot.type = 'button';
    dot.className = 'cell';
    dot.addEventListener('click', () => { void open(node); });
    elements.map.append(dot);
    dots.set(node, dot);
    return dot;
  }

  function markOpened(): void {
    for (const [node, dot] of dots) dot.setAttribute('aria-pressed', String(node === opened));
  }

  async function retake(node: NodeId): Promise<void> {
    const ticket = latest;
    elements.retake.disabled = true;
    const asked = await core.retake(node).catch((reason: unknown) => ({ ok: false, status: reason }));
    elements.retake.disabled = false;
    // A browser takes the focus from a button that is disabled.
    if (document.activeElement === document.body) elements.retake.focus();
    if (asked.ok) return;
    console.error('sphanorama review: the core refused a retake', asked.status);
    if (ticket === latest) {
      elements.stripHeading.textContent = `Cell ${node} cannot be retaken now. Try again.`;
    }
  }

  async function open(node: NodeId): Promise<void> {
    opened = node;
    // Before the await: the mark answers the tap, and the strip follows when the core does.
    markOpened();
    const ticket = ++latest;
    const [answered, recorded] = await Promise.all(
      [answering(core.candidates(node)), answering(core.selection(node))]);
    if (ticket !== latest) return;
    // The rows are about to be replaced, and an element that is removed loses the focus to the
    // page. It goes back to the same photo's new row, or to the cell when that photo is gone.
    const focused = [...buttons].find(([, button]) => button === document.activeElement)?.[0];
    const restoreFocus = () => {
      if (focused === undefined) return;
      (buttons.get(focused) ?? dots.get(node))?.focus({ preventScroll: true });
    };
    buttons.clear();
    elements.strip.replaceChildren();
    // Guidance leads to a cell without photos in any case.
    elements.retake.hidden = !answered.ok || answered.value.length === 0;
    elements.retake.onclick = () => { void retake(node); };
    if (!answered.ok) {
      elements.stripHeading.textContent = `Cell ${node} could not be read.`;
      restoreFocus();
      return;
    }

    // After the ticket check, so a tap that is overtaken before it paints does not cost the cell
    // still on screen its pictures.
    if (previewsFor !== node) {
      previews.clear();
      previewsFor = node;
    }

    // A read that failed is not "nobody has chosen": nothing is marked, and the heading says why,
    // rather than show the ranking's pick as what the build will use (ADR 0040).
    const entries = candidateStrip(answered.value, recorded.ok ? recorded.value : 'unreadable');
    // A retake gives this same cell new identities, and the pictures of the old ones go too.
    for (const candidate of previews.keys()) {
      if (!entries.some((entry) => entry.candidate === candidate)) previews.delete(candidate);
    }
    const counted = entries.length === 0
      ? `Cell ${node}: nothing captured yet.`
      : `Cell ${node}: ${entries.length} photo${entries.length === 1 ? '' : 's'}, best first.`;
    elements.stripHeading.textContent = recorded.ok || entries.length === 0
      ? counted
      : `${counted} Could not tell which one is in use.`;

    const rows = new Map<CandidateId, HTMLCanvasElement>();
    for (const entry of entries) {
      const item = document.createElement('li');
      const button = document.createElement('button');
      button.type = 'button';
      button.setAttribute('aria-pressed', String(entry.isInForce));
      const thumbnail = document.createElement('canvas');
      thumbnail.className = 'thumb';
      // Marked from the start, so the box has its shape and the strip does not move as pictures
      // land.
      thumbnail.dataset.preview = 'pending';
      const label = document.createElement('span');
      label.className = 'strip-label';
      label.textContent = `#${entry.candidate}${entry.isAutomaticPick ? ' · best' : ''}`;
      button.append(thumbnail, label);
      button.addEventListener('click', () => {
        void (async () => {
          // Released in the `finally`, whichever way the block is left: a count that is not
          // released keeps this cell from ever refreshing again.
          outstanding.set(node, (outstanding.get(node) ?? 0) + 1);
          let left = 0;
          try {
            // A refusal and a failure need no undoing. Opening the cell again asks the core what is
            // recorded, so the strip shows what the build will use either way.
            const answered = await core.setSelection(node, entry.candidate);
            if (!answered.ok) console.error('sphanorama review: the core refused a pick', answered.status);
          } catch (reason: unknown) {
            console.error('sphanorama review: recording a pick did not answer', reason);
          } finally {
            // Always there: it was set before the await, and is removed only once no write is
            // counted in it.
            const held = outstanding.get(node) as number;
            left = held - 1;
            if (left === 0) outstanding.delete(node);
            else outstanding.set(node, left);
          }

          // `opened` is the last cell *asked for*, not the one painted: a refresh here would take
          // the newest ticket and draw this cell over the one the user is on the way to. `left`
          // says another pick for this cell has yet to land, and that one will refresh.
          if (opened !== node || left > 0) return;
          await open(node);
        })();
      });
      item.append(button);
      elements.strip.append(item);
      rows.set(entry.candidate, thumbnail);
      buttons.set(entry.candidate, button);
    }
    restoreFocus();
    await fillPreviews(node, ticket, rows);
  }

  return {
    show(plan, coverage) {
      elements.panel.dataset.active = 'true';
      let openedChanged = false;
      for (const cell of mapCoverage(plan, coverage)) {
        // A cell that is drawn already is updated where it stands: replacing it would take the
        // focus, or a tap that is half done, away with it.
        const dot = dots.get(cell.node) ?? addDot(cell.node);
        const before = dot.dataset.state;
        openedChanged ||= cell.node === opened && before !== undefined && before !== cell.state;
        dot.dataset.state = cell.state;
        dot.style.left = percent(cell.x);
        dot.style.top = percent(cell.y);
        dot.setAttribute(
          'aria-label',
          `Cell ${cell.node}, ${cell.state === 'hole' ? 'not captured' : 'captured'}`);
      }
      markOpened();
      // Its strip was read before the cell was captured, and would go on saying that nothing was.
      if (openedChanged && opened !== null) void open(opened);
    },
    open,
    close() {
      latest += 1;
      opened = null;
      elements.panel.dataset.active = 'false';
      elements.map.replaceChildren();
      elements.strip.replaceChildren();
      elements.stripHeading.textContent = NO_CELL_OPEN;
      elements.retake.hidden = true;
    },
  };
}
