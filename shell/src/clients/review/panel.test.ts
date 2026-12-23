// The panel's own decisions, which are about *when* an answer may reach the DOM: every call it
// makes crosses a worker.
import { afterEach, describe, expect, it, vi } from 'vitest';

import {
  createReviewPanel,
  paintPreviewOnCanvas,
  previewIsDrawable,
  PREVIEW_MAX_EDGE,
  type PaintPreview,
  type ReviewCore,
  type ReviewElements,
} from './panel';
import type {
  Candidate,
  CandidateId,
  CapturePlan,
  CoverageState,
  FramePreview,
  NodeId,
} from '../../../../contracts/ts/contracts';

/**
 * Detached elements rather than a shared document, so that no test passes on another test's DOM.
 */
function elements(): ReviewElements {
  const make = () => document.createElement('div');
  return {
    panel: make(),
    map: make(),
    stripHeading: make(),
    strip: make(),
    retake: document.createElement('button'),
  };
}

function candidate(id: number, node: number): Candidate {
  return {
    id,
    node,
    frame: { id },
    pose: { confidence: 1 },
    quality: { sharpness: id / 10, meanLuma: 128 },
  } as unknown as Candidate;
}

/** Enough microtask turns for the panel's awaits to unwind, however many it takes. */
async function settle(turns = 6): Promise<void> {
  for (let turn = 0; turn < turns; turn += 1) await Promise.resolve();
}

/** The shape the facade answers with, mirrored here so the fake core can hand one back. */
type Answered<T> = { readonly ok: true; readonly value: T } | { readonly ok: false };

/** A preview of a candidate, sized as the core would size one. */
function preview(candidate: number): FramePreview {
  const width = 4;
  const height = 3;
  return {
    frame: candidate as unknown as FramePreview['frame'],
    width,
    height,
    format: 'RGBA8',
    pixels: new Uint8Array(width * height * 4).fill(candidate),
  };
}

/** A painter that records what it was asked to draw, so the DOM never needs a real canvas. */
function recordingPainter() {
  const painted: Array<{ candidate: number; canvas: HTMLCanvasElement }> = [];
  const paint: PaintPreview = (canvas, drawn) => {
    canvas.dataset.preview = 'ready';
    painted.push({ candidate: drawn.frame as unknown as number, canvas });
  };
  return { paint, painted };
}

/** A core whose answers are released by hand, so an out-of-order reply can be staged. */
function deferredCore() {
  const pending = new Map<number, (candidates: Candidate[]) => void>();
  // An answer staged before the call that collects it: the panel re-opens a cell from inside a
  // click handler, where a test holds no promise.
  const queued = new Map<number, Candidate[]>();
  const previewsPending = new Map<number, (answer: Answered<FramePreview>) => void>();
  const previewCalls: Array<{ node: number; candidate: number; maxEdge: number }> = [];
  // Which candidates have no frame any more, as after a retake.
  const gone = new Set<number>();
  // Whether previews answer as they are asked for, or wait to be released by hand.
  let holdPreviews = false;
  // The selections the core is holding.
  const recorded = new Map<number, number>();
  let writesLand = true;
  let selectionReadable = true;
  const writes: Array<() => void> = [];
  // Every time the panel asked for a cell's list. A refresh that never happened does not show in
  // the DOM when the core's answer has not changed.
  const candidateCalls: number[] = [];
  // A core whose calls reject, as every call does once the worker is gone.
  let reads: 'answer' | 'reject' = 'answer';
  const core: ReviewCore = {
    candidates: (node: NodeId) =>
      new Promise((resolve, reject) => {
        candidateCalls.push(node as number);
        if (reads === 'reject') {
          reject(new Error('the worker is gone'));
          return;
        }
        const staged = queued.get(node as number);
        if (staged !== undefined) {
          queued.delete(node as number);
          resolve({ ok: true, value: staged });
          return;
        }
        pending.set(node as number, (value) => resolve({ ok: true, value }));
      }),
    candidatePreview: (node: NodeId, candidate: CandidateId, maxEdge: number) =>
      new Promise((resolve, reject) => {
        previewCalls.push({
          node: node as number,
          candidate: candidate as number,
          maxEdge,
        });
        if (reads === 'reject') {
          reject(new Error('the worker is gone'));
          return;
        }
        const answer: Answered<FramePreview> = gone.has(candidate as number)
          ? { ok: false }
          : { ok: true, value: preview(candidate as number) };
        if (holdPreviews) previewsPending.set(candidate as number, resolve);
        else resolve(answer);
      }),
    setSelection: (node: NodeId, candidate: CandidateId) =>
      new Promise((resolve) => {
        writes.push(() => {
          // A write that never lands leaves the previous answer standing.
          if (writesLand) recorded.set(node as number, candidate as number);
          resolve(
            writesLand
              ? { ok: true }
              : { ok: false, status: { code: 'InvalidArgument', detail: 'refused by the test' } },
          );
        });
      }),
    selection: (node: NodeId) =>
      reads === 'reject'
        ? Promise.reject(new Error('the worker is gone'))
        : Promise.resolve(
            selectionReadable
              ? { ok: true as const, value: (recorded.get(node as number) ?? 0) as CandidateId }
              : { ok: false as const },
          ),
    retake: async () => ({ ok: true }),
  };
  async function releaseWrite(index: number): Promise<void> {
    const [release] = writes.splice(index, 1);
    if (release === undefined) throw new Error(`no selection is in flight at ${index}`);
    release();
    // Enough turns for the click handler to resume and for the open() it may then await.
    for (let turn = 0; turn < 4; turn += 1) await Promise.resolve();
  }

  return {
    core,
    previewCalls,
    candidateCalls,
    /** Make every call reject, as a dead worker does. */
    killWorker() {
      reads = 'reject';
    },
    /** What the core already has recorded, as a reload would find it. */
    record(node: number, candidate: number) {
      recorded.set(node, candidate);
    },
    /** Make the next writes fail, as a core that refuses would. */
    refuseWrites() {
      writesLand = false;
    },
    /** Make reading a selection fail, which the strip has to survive. */
    refuseReads() {
      selectionReadable = false;
    },
    forget(candidate: number) {
      gone.add(candidate);
    },
    holdPreviews() {
      holdPreviews = true;
    },
    releasePreview(candidate: number) {
      const release = previewsPending.get(candidate);
      if (release === undefined) throw new Error(`no preview in flight for ${candidate}`);
      previewsPending.delete(candidate);
      release(gone.has(candidate) ? { ok: false } : { ok: true, value: preview(candidate) });
    },
    answer(node: number, candidates: Candidate[]) {
      const release = pending.get(node);
      if (release === undefined) {
        queued.set(node, candidates);
        return;
      }
      pending.delete(node);
      release(candidates);
    },
    /** How many writes are waiting to be let through. */
    writesInFlight() {
      return writes.length;
    },
    /** Lets the oldest in-flight SetSelection through, and waits for what it set off to settle. */
    async recorded() {
      await releaseWrite(0);
    },
    /**
     * Lets one in-flight SetSelection through by position, oldest first. The worker answers in
     * order today, and the panel does not assume so.
     */
    recordedAt: releaseWrite,
  };
}

/** A node aimed at an azimuth, built the way the core's FromAzimuthElevation builds one. */
function node(id: number, azimuthDeg: number) {
  const half = (azimuthDeg * Math.PI) / 360;
  return {
    id,
    acceptanceConeDeg: 4,
    ringIndex: 0,
    targetOrientation: { w: Math.cos(half), x: 0, y: Math.sin(half), z: 0 },
  };
}

// Here rather than after each assertion: a `mockRestore()` below a failing `expect` never runs, and
// a leaked `console.error` spy silences every test after it.
afterEach(() => {
  vi.restoreAllMocks();
});

const plan = { nodes: [node(1, 0), node(2, 90)], spec: {} } as unknown as CapturePlan;
const coverage = { nodesSatisfied: 0, holes: [], underOverlapped: [] } as unknown as CoverageState;

/** The cells the map marks as open, by the name a screen reader gives them. */
function pressedCells(ui: ReviewElements): Array<string | null> {
  return Array.from(ui.map.querySelectorAll('.cell[aria-pressed="true"]'), (dot) =>
    dot.getAttribute('aria-label'),
  );
}

describe('opening a cell', () => {
  it('marks the cell you tapped at once, and only that one', () => {
    // No answer is ever released here: the mark says which cell was asked for, so it cannot wait
    // for the core, or for the next cell to complete.
    const { core } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    expect(pressedCells(ui)).toEqual([]);

    const dots = ui.map.querySelectorAll<HTMLButtonElement>('.cell');
    dots[0].click();
    expect(pressedCells(ui)).toEqual([expect.stringContaining('Cell 1')]);
    dots[1].click();
    expect(pressedCells(ui)).toEqual([expect.stringContaining('Cell 2')]);
  });

  it('names the cell whose photos the strip is showing', async () => {
    const { core, answer } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const first = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1)]);
    await first;
    expect(ui.stripHeading.textContent).toBe('Cell 1: 1 photo, best first.');

    // Until the second cell answers, the rows on screen are still the first one's.
    const second = panel.open(2 as NodeId);
    expect(ui.stripHeading.textContent).toBe('Cell 1: 1 photo, best first.');
    answer(2, [candidate(20, 2), candidate(21, 2)]);
    await second;
    expect(ui.stripHeading.textContent).toBe('Cell 2: 2 photos, best first.');
  });

  it('lets the answer you are waiting for win, whatever order the replies arrive in', async () => {
    // Two quick taps are two answers in flight in no promised order, and drawing whichever settles
    // last would put one cell's candidates under another cell's heading.
    const { core, answer } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const first = panel.open(1 as NodeId);
    const second = panel.open(2 as NodeId);
    answer(2, [candidate(20, 2)]);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await Promise.all([first, second]);

    expect(Array.from(ui.strip.querySelectorAll('button'), (b) => b.textContent)).toEqual([
      expect.stringContaining('#20'),
    ]);
  });

  it('does not haul you back to the cell you were on when a pick is recorded late', async () => {
    // Recording a pick re-opens its cell, and the user can have moved on by the time it answers. A
    // re-open would then take both the strip and the map's mark back to the cell they left.
    const { core, answer, recorded } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const first = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1)]);
    await first;
    ui.strip.querySelector('button')!.click();

    const second = panel.open(2 as NodeId);
    answer(2, [candidate(20, 2)]);
    await second;
    await recorded();

    expect(Array.from(ui.strip.querySelectorAll('button'), (b) => b.textContent)).toEqual([
      expect.stringContaining('#20'),
    ]);
    expect(pressedCells(ui)).toEqual([expect.stringContaining('Cell 2')]);
  });

  it('does refresh the strip when the pick lands and you are still on that cell', async () => {
    // Staying put still has to redraw, or the strip would go on showing the automatic pick as the
    // one in force.
    const { core, answer, recorded } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;
    ui.strip.querySelectorAll('button')[1].click();
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recorded();

    const pressed = Array.from(ui.strip.querySelectorAll('button'))
      .filter((button) => button.getAttribute('aria-pressed') === 'true')
      .map((button) => button.textContent);
    expect(pressed).toEqual([expect.stringContaining('#11')]);
  });

  it("shows each candidate's frame rather than only what the core knows about it", async () => {
    const { core, answer, previewCalls } = deferredCore();
    const { paint, painted } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    // One picture per row, in the order the core ranked them.
    expect(painted.map((p) => p.candidate)).toEqual([10, 11]);
    expect(ui.strip.querySelectorAll('canvas.thumb')).toHaveLength(2);
    expect(
      Array.from(ui.strip.querySelectorAll('canvas.thumb'), (c) => (c as HTMLElement).dataset.preview),
    ).toEqual(['ready', 'ready']);
    // Asked for at the size the strip draws, not at whatever the frame happens to be.
    expect(previewCalls.map((call) => call.maxEdge)).toEqual([PREVIEW_MAX_EDGE, PREVIEW_MAX_EDGE]);
    // Which one the build takes, and not how the core came to it.
    expect(Array.from(ui.strip.querySelectorAll('button'), (button) => button.textContent)).toEqual([
      '#10 · best',
      '#11',
    ]);
  });

  it('leaves a row readable when its frame has gone', async () => {
    // A retake forgets a cell's frames while a strip fetched a moment before still names them, and
    // one missing picture must not take the rest of the strip with it.
    const { core, answer, forget } = deferredCore();
    const { paint, painted } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    forget(10);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    expect(painted.map((p) => p.candidate)).toEqual([11]);
    expect(
      Array.from(ui.strip.querySelectorAll('canvas.thumb'), (c) => (c as HTMLElement).dataset.preview),
    ).toEqual(['missing', 'ready']);
    expect(ui.strip.querySelectorAll('button')).toHaveLength(2);
  });

  it('does not paint a preview into the cell that replaced the one it was asked for', async () => {
    // A cell of eight is eight answers in flight while the user is free to tap another dot.
    const { core, answer, holdPreviews, releasePreview } = deferredCore();
    const { paint, painted } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    holdPreviews();

    const first = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1)]);
    await settle();
    const second = panel.open(2 as NodeId);
    answer(2, [candidate(20, 2)]);
    releasePreview(10);
    await first;
    releasePreview(20);
    await second;

    expect(painted.map((p) => p.candidate)).toEqual([20]);
  });

  it("does not read a cell's pixels again to show a pick it just recorded", async () => {
    // Asking for a preview again costs hundreds of milliseconds of file work, to redraw a picture
    // the page still holds.
    const { core, answer, recorded, previewCalls } = deferredCore();
    const { paint, painted } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;
    expect(previewCalls).toHaveLength(2);

    ui.strip.querySelectorAll('button')[1].click();
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recorded();

    expect(previewCalls).toHaveLength(2);
    // Redrawn from what was already held, so the refreshed strip still has its pictures.
    expect(painted.map((p) => p.candidate)).toEqual([10, 11, 10, 11]);
  });

  it('drops the pictures it was holding when another cell is opened', async () => {
    // The cache is for the cell on screen: the page cannot hold every cell's pictures.
    const { core, answer, previewCalls } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const first = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1)]);
    await first;
    const second = panel.open(2 as NodeId);
    answer(2, [candidate(20, 2)]);
    await second;
    const again = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1)]);
    await again;

    expect(previewCalls.map((call) => call.candidate)).toEqual([10, 20, 10]);
  });

  it('keeps them when a tap for another cell is superseded before it paints', async () => {
    // The cache is dropped for the cell that is *painted*, not for every cell that is asked for.
    const { core, answer, previewCalls } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const first = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await first;

    // Cell 2 is asked for and abandoned: its answer never arrives, so this promise stays pending
    // and cannot reject into some other test.
    void panel.open(2 as NodeId);
    const again = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await again;

    expect(previewCalls.map((call) => call.candidate)).toEqual([10, 11]);
  });

  it('drops the pictures of candidates a retake replaced', async () => {
    // A retake gives a cell new identities, and the pictures of the old ones would otherwise be
    // held for as long as the user stays on it.
    const { core, answer, previewCalls } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const first = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await first;

    // The same cell, retaken: different identities, none of the old ones.
    const retaken = panel.open(1 as NodeId);
    answer(1, [candidate(12, 1), candidate(13, 1)]);
    await retaken;

    // And back to what it was, which is the only way to ask whether 10 and 11 were still held.
    const restored = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await restored;

    expect(previewCalls.map((call) => call.candidate)).toEqual([10, 11, 12, 13, 10, 11]);
  });

  it('shows the pick the core has recorded, not one it watched being made', async () => {
    // What a reload finds: a panel that watched nothing being picked, over a core that already has
    // a selection.
    const { core, answer, record } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    record(1, 11); // chosen before this panel existed, as a reload would find it

    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    const pressed = [...ui.strip.querySelectorAll('button')].map((button) =>
      button.getAttribute('aria-pressed'),
    );
    // Not the ranking's own pick, so this cannot pass by falling back to the first.
    expect(pressed).toEqual(['false', 'true']);
  });

  it('leaves the previous pick in force when the core refuses the new one', async () => {
    // Re-opening asks the core, which still holds what it held: the strip shows what the build will
    // use rather than what the user last touched.
    const { core, answer, record, refuseWrites, recorded, candidateCalls } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    record(1, 11);
    refuseWrites();

    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    const logged = vi.spyOn(console, 'error').mockImplementation(() => {});
    [...ui.strip.querySelectorAll('button')][0].click();
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recorded();

    const pressed = [...ui.strip.querySelectorAll('button')].map((button) =>
      button.getAttribute('aria-pressed'),
    );
    expect(pressed).toEqual(['false', 'true']);
    // The screen cannot say why, so the console has to (ADR 0070).
    expect(logged).toHaveBeenCalledWith(
      'sphanorama review: the core refused a pick',
      expect.objectContaining({ detail: 'refused by the test' }),
    );
    // A panel that never refreshed would leave the same pick marked, so the read is asserted too.
    expect(candidateCalls).toEqual([1, 1]);
  });

  it('says so, and marks nothing in force, when the selection cannot be read', async () => {
    // A failed read is not "nobody has chosen": marking the ranking's pick would say the build will
    // use it, which nobody knows (ADR 0040). The rows stay, since they were read, and picking again
    // is how a user repairs this.
    const { core, answer, record, refuseReads } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    record(1, 11);
    refuseReads();

    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    const pressed = [...ui.strip.querySelectorAll('button')].map((button) =>
      button.getAttribute('aria-pressed'),
    );
    expect(pressed).toEqual(['false', 'false']);
    // Exact, so that no wording around the two facts can invert them.
    expect(ui.stripHeading.textContent).toBe(
      'Cell 1: 2 photos, best first. Could not tell which one is in use.',
    );
  });

  it('coalesces two quick picks into one refresh', async () => {
    // The earlier of two refreshes would read a core the later write is about to change. This is
    // about how many there are; the order the picks land in has its own test below.
    const { core, answer, recorded, candidateCalls } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    const buttons = [...ui.strip.querySelectorAll('button')] as HTMLButtonElement[];
    buttons[0].click();
    buttons[1].click();
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recorded();
    await recorded();

    // The open, and one refresh — not two.
    expect(candidateCalls).toEqual([1, 1]);
    const pressed = [...ui.strip.querySelectorAll('button')].map((button) =>
      button.getAttribute('aria-pressed'),
    );
    expect(pressed).toEqual(['false', 'true']);
  });

  it('says the cell could not be read when the worker is gone, rather than going quiet', async () => {
    // Every call rejects once the worker is gone. One nobody catches would take `open()` with it,
    // and fail this test through its own await.
    const { core, killWorker } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const reported = vi.spyOn(console, 'error').mockImplementation(() => {});
    killWorker();

    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    await panel.open(1 as NodeId);

    expect(ui.stripHeading.textContent).toBe('Cell 1 could not be read.');
    expect(ui.strip.querySelectorAll('button')).toHaveLength(0);
    // The heading carries no reason, since a user can do nothing about it. A developer looks here,
    // and needs the rejection's own reason rather than a placeholder.
    expect(reported).toHaveBeenCalledWith(
      'sphanorama review: a call to the core did not answer',
      expect.objectContaining({ message: 'the worker is gone' }),
    );
  });

  it('keeps the rows it drew when the worker dies partway through the pictures', async () => {
    // The likeliest place for a worker to die, since the pictures are eight round trips where the
    // list is one: the rows stay, without pictures, and are not left on `pending`.
    const { core, answer, killWorker } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    // After the candidate list has been answered and before its pictures are asked for.
    killWorker();
    await opening;

    expect(ui.stripHeading.textContent).toBe('Cell 1: 2 photos, best first.');
    expect(ui.strip.querySelectorAll('button')).toHaveLength(2);
    expect([...ui.strip.querySelectorAll('canvas')].map((c) => c.dataset.preview)).toEqual([
      'missing',
      'missing',
    ]);
  });

  it('says only that nothing is captured when an empty cell also cannot be read', async () => {
    // No row to mark, so a note about which one is in use would be about nothing.
    const { core, answer, refuseReads } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    refuseReads();

    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    const opening = panel.open(1 as NodeId);
    answer(1, []);
    await opening;

    expect(ui.stripHeading.textContent).toBe('Cell 1: nothing captured yet.');
  });

  it('shows the later of two quick picks, not whichever refresh ran first', async () => {
    // Both clicks come from one render. Were that render's ticket what decides who refreshes, the
    // first write's refresh would make the second stand down, and the strip would keep the earlier
    // pick.
    const { core, answer, recorded, writesInFlight } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    const buttons = () => [...ui.strip.querySelectorAll('button')];
    const pressedIndex = () =>
      buttons().findIndex((button) => button.getAttribute('aria-pressed') === 'true');

    // The *second* candidate is the later pick, because the first is what an unchosen cell marks: a
    // panel that had stopped asking the core would pass with it.
    buttons()[0].click();
    buttons()[1].click();
    expect(writesInFlight()).toBe(2);

    // Released one at a time: both at once would let the second write land before the first refresh
    // read anything.
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recorded();
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recorded();

    expect(pressedIndex()).toBe(1);
  });

  it('shows what the core holds when two picks for one cell land out of order', async () => {
    // Released newest-first, the core ends up holding the *older* pick, and the strip has to agree
    // with the core rather than with whichever was issued last.
    const { core, answer, recordedAt, writesInFlight } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    const buttons = [...ui.strip.querySelectorAll('button')] as HTMLButtonElement[];
    buttons[0].click(); // candidate 10, issued first
    buttons[1].click(); // candidate 11, issued second
    expect(writesInFlight()).toBe(2);

    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recordedAt(1); // the later pick lands first: the core holds 11
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recordedAt(0); // the earlier pick lands last: the core holds 10

    const pressed = [...ui.strip.querySelectorAll('button')].map((button) =>
      button.getAttribute('aria-pressed'),
    );
    expect(pressed).toEqual(['true', 'false']);
  });

  it('refreshes a cell you came back to while its pick was still in flight', async () => {
    // Only the count can hold this refresh back, and it must be this cell's own: one shared with
    // the other cell's pick, still in flight, would leave the strip on the ranking's choice.
    const { core, answer, recordedAt } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const first = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await first;
    [...ui.strip.querySelectorAll('button')][1].click(); // cell 1 → 11, left in flight

    const second = panel.open(2 as NodeId);
    answer(2, [candidate(20, 2), candidate(21, 2)]);
    await second;
    [...ui.strip.querySelectorAll('button')][0].click(); // cell 2 → 20, also in flight

    const back = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await back;

    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recordedAt(0); // cell 1's write lands, and cell 1 is what is on screen

    const pressed = [...ui.strip.querySelectorAll('button')].map((button) =>
      button.getAttribute('aria-pressed'),
    );
    expect(pressed).toEqual(['false', 'true']);
  });

  it('still refreshes a cell after an earlier pick was released while you were away', async () => {
    // A pick that lands while its cell is off screen releases its count without refreshing. Were
    // the count to leak on that path, no later pick on the cell would refresh it.
    const { core, answer, recordedAt, candidateCalls } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const first = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await first;
    [...ui.strip.querySelectorAll('button')][1].click(); // cell 1, left in flight

    const second = panel.open(2 as NodeId);
    answer(2, [candidate(20, 2)]);
    await second;
    await recordedAt(0); // lands off-cell: no refresh, but a release

    const back = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await back;

    const before = candidateCalls.length;
    [...ui.strip.querySelectorAll('button')][0].click();
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recordedAt(0);
    expect(candidateCalls.length).toBe(before + 1);
  });

  it('still refreshes after a pick whose write throws rather than rejects', async () => {
    // The count is released on a synchronous throw as well, which `ReviewCore` permits. The second
    // pick is the assertion: it refreshes only if the first one was released.
    const { core, answer, recorded, candidateCalls } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const reported = vi.spyOn(console, 'error').mockImplementation(() => {});
    let thrown = false;
    const throwing: ReviewCore = {
      ...core,
      setSelection: ((node: NodeId, candidate: CandidateId) => {
        if (!thrown) {
          thrown = true;
          throw new Error('not even a promise');
        }
        return core.setSelection(node, candidate);
      }) as ReviewCore['setSelection'],
    };
    const panel = createReviewPanel(ui, throwing, paint);
    panel.show(plan, coverage);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    const buttons = () => [...ui.strip.querySelectorAll('button')] as HTMLButtonElement[];
    buttons()[1].click(); // throws where a promise was expected
    for (let turn = 0; turn < 4; turn += 1) await Promise.resolve();

    const before = candidateCalls.length;
    buttons()[0].click(); // an ordinary pick, on the same cell
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recorded();
    expect(candidateCalls.length).toBe(before + 1);
    // The strip says nothing about a failed write, so the console is the only place to learn of it.
    expect(reported).toHaveBeenCalledWith(
      'sphanorama review: recording a pick did not answer',
      expect.objectContaining({ message: 'not even a promise' }),
    );
  });

  it('still refreshes after a pick whose write rejects', async () => {
    // The same as for a throw: the second pick refreshes only if the first one was released.
    const { core, answer, recorded, candidateCalls } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const reported = vi.spyOn(console, 'error').mockImplementation(() => {});
    let rejected = false;
    const rejecting: ReviewCore = {
      ...core,
      setSelection: ((node: NodeId, candidate: CandidateId) => {
        if (!rejected) {
          rejected = true;
          return Promise.reject(new Error('the worker is gone'));
        }
        return core.setSelection(node, candidate);
      }) as ReviewCore['setSelection'],
    };
    const panel = createReviewPanel(ui, rejecting, paint);
    panel.show(plan, coverage);

    const opening = panel.open(1 as NodeId);
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await opening;

    const buttons = () => [...ui.strip.querySelectorAll('button')] as HTMLButtonElement[];
    buttons()[1].click();
    for (let turn = 0; turn < 4; turn += 1) await Promise.resolve();

    const before = candidateCalls.length;
    buttons()[0].click();
    answer(1, [candidate(10, 1), candidate(11, 1)]);
    await recorded();
    expect(candidateCalls.length).toBe(before + 1);
    expect(reported).toHaveBeenCalledWith(
      'sphanorama review: recording a pick did not answer',
      expect.objectContaining({ message: 'the worker is gone' }),
    );
  });

  it('still draws the cell you asked for when the replies are in order', async () => {
    const { core, answer } = deferredCore();
    const { paint } = recordingPainter();
    const ui = elements();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);

    const opening = panel.open(3 as NodeId);
    answer(3, [candidate(30, 3)]);
    await opening;

    expect(ui.strip.querySelectorAll('button')).toHaveLength(1);
  });
});

describe('paintPreviewOnCanvas', () => {
  const shaped = (width: number, height: number, bytes: number) => ({
    frame: 1 as FramePreview['frame'],
    width,
    height,
    format: 'RGBA8' as FramePreview['format'],
    pixels: new Uint8Array(bytes),
  });

  it('accepts a preview whose pixels are the shape its dimensions claim', () => {
    expect(previewIsDrawable(shaped(4, 3, 4 * 3 * 4))).toBe(true);
  });

  it('refuses one whose dimensions are not whole numbers', () => {
    // 1.5x8 with 48 pixels passes the count, and then `ImageData` truncates 1.5 to 1 before
    // comparing, and throws.
    expect(previewIsDrawable(shaped(1.5, 8, Math.round(1.5 * 8 * 4)))).toBe(false);
    expect(previewIsDrawable(shaped(4, 2.5, Math.round(4 * 2.5 * 4)))).toBe(false);
    expect(previewIsDrawable(shaped(Number.NaN, 8, 0))).toBe(false);
    expect(previewIsDrawable(shaped(Number.POSITIVE_INFINITY, 8, 0))).toBe(false);
  });

  it('refuses one whose pixel count does not match its dimensions', () => {
    // A throw from `ImageData` would stop every row after this one from being drawn.
    expect(previewIsDrawable(shaped(4, 3, 4 * 3 * 4 - 4))).toBe(false);
    expect(previewIsDrawable(shaped(4, 3, 4 * 3 * 4 + 4))).toBe(false);
    expect(previewIsDrawable(shaped(0, 3, 0))).toBe(false);
    expect(previewIsDrawable(shaped(4, 0, 0))).toBe(false);
  });

  it('marks a malformed preview rather than throwing', () => {
    // Told apart from `missing`, which every canvas here gets: this environment has no 2D context,
    // so one shared marker would pass without the guard.
    const canvas = document.createElement('canvas');
    expect(() => paintPreviewOnCanvas(canvas, shaped(4, 3, 7))).not.toThrow();
    expect(canvas.dataset.preview).toBe('malformed');
  });

  it('leaves a well-formed preview to the canvas, whatever the canvas does about it', () => {
    const canvas = document.createElement('canvas');
    paintPreviewOnCanvas(canvas, shaped(4, 3, 4 * 3 * 4));
    expect(canvas.dataset.preview).not.toBe('malformed');
  });
});

describe('asking for a cell again', () => {
  async function opened(photos: number, retake: ReviewCore['retake']) {
    const { core, answer } = deferredCore();
    const ui = elements();
    const panel = createReviewPanel(ui, { ...core, retake }, recordingPainter().paint);
    panel.show(plan, coverage);
    const opening = panel.open(1 as NodeId);
    answer(
      1,
      Array.from({ length: photos }, (_, i) => candidate(10 + i, 1)),
    );
    await opening;
    return { ui, panel, answer };
  }
  const agreed = async () => ({ ok: true });

  it('is offered for a cell with photos, and for no other', async () => {
    const { core } = deferredCore();
    const fresh = elements();
    createReviewPanel(fresh, core, recordingPainter().paint);
    expect(fresh.retake.hidden).toBe(true);
    // Guidance leads to a cell without photos by itself.
    expect((await opened(0, agreed)).ui.retake.hidden).toBe(true);
    const { ui, panel } = await opened(2, agreed);
    expect(ui.retake.hidden).toBe(false);
    panel.close();
    expect(ui.retake.hidden).toBe(true);
  });

  it('asks for the cell whose photos are shown', async () => {
    const asked: NodeId[] = [];
    const { ui, panel, answer } = await opened(2, async (node) => {
      asked.push(node);
      return { ok: true };
    });
    ui.retake.click();
    const opening = panel.open(2 as NodeId);
    ui.retake.click();
    await settle();
    answer(2, [candidate(20, 2)]);
    await opening;
    ui.retake.click();
    await settle();
    // The second press came while the first was out.
    expect(asked).toEqual([1, 2]);
  });

  it('says so when the core will not, and can be pressed again', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    for (const no of [
      async () => ({ ok: false }),
      async () => {
        throw new Error('gone');
      },
    ]) {
      const { ui } = await opened(2, no);
      ui.retake.click();
      expect(ui.retake.disabled).toBe(true);
      await settle();
      expect(ui.stripHeading.textContent).toMatch(/^Cell 1 cannot be retaken now/);
      expect(ui.retake.disabled).toBe(false);
    }
  });

  it('does not say it over another cell', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    let refuse = () => {};
    const { ui, panel, answer } = await opened(
      2,
      () =>
        new Promise((resolve) => {
          refuse = () => resolve({ ok: false });
        }),
    );
    ui.retake.click();
    const opening = panel.open(2 as NodeId);
    answer(2, [candidate(20, 2)]);
    await opening;
    refuse();
    await settle();
    expect(ui.stripHeading.textContent).toMatch(/^Cell 2: 1 photo/);
  });
});

describe('keeping the keyboard where it was', () => {
  it('goes back to the button for a retake that was refused, unless it went elsewhere', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const elsewhere = document.createElement('button');
    for (const goes of [false, true]) {
      let refuse = () => {};
      const { core, answer } = deferredCore();
      const ui = elements();
      const panel = createReviewPanel(
        ui,
        {
          ...core,
          retake: () =>
            new Promise((resolve) => {
              refuse = () => resolve({ ok: false });
            }),
        },
        recordingPainter().paint,
      );
      document.body.replaceChildren(ui.retake, elsewhere);
      panel.show(plan, coverage);
      const opening = panel.open(1 as NodeId);
      answer(1, [candidate(10, 1)]);
      await opening;
      ui.retake.click();
      // A browser takes the focus from a button that is disabled. This DOM does not.
      elsewhere.focus();
      if (!goes) elsewhere.blur();
      refuse();
      await settle();
      expect(document.activeElement).toBe(goes ? elsewhere : ui.retake);
    }
  });

  /** On the page, because focus is the document's: a detached button cannot hold it. */
  function mounted(): ReviewElements {
    const ui = elements();
    document.body.replaceChildren(ui.map, ui.strip);
    return ui;
  }
  const twoOf = (first: number) => [candidate(first, 1), candidate(first + 1, 1)];

  it('fills in a cell without replacing it, or adding it twice', () => {
    const { core } = deferredCore();
    const { paint } = recordingPainter();
    const ui = mounted();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, { ...coverage, holes: [1, 2] as NodeId[] });
    const dot = ui.map.querySelector<HTMLButtonElement>('.cell')!;
    dot.focus();

    panel.show(plan, { ...coverage, holes: [2] as NodeId[] });

    expect(document.activeElement).toBe(dot);
    expect(Array.from(ui.map.querySelectorAll('.cell'), (cell) => cell.getAttribute('aria-label'))).toEqual([
      'Cell 1, captured',
      'Cell 2, not captured',
    ]);
    expect(dot.dataset.state).toBe('covered');
  });

  it('reads the open cell again once it is captured, and not while nothing about it changed', async () => {
    const { core, answer, candidateCalls } = deferredCore();
    const { paint } = recordingPainter();
    const ui = mounted();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, { ...coverage, holes: [1, 2] as NodeId[] });
    void panel.open(1 as NodeId);
    answer(1, []);
    await settle();
    expect(ui.stripHeading.textContent).toContain('nothing captured yet');

    // Another cell's capture is not this one's.
    panel.show(plan, { ...coverage, holes: [1] as NodeId[] });
    expect(candidateCalls).toEqual([1]);

    panel.show(plan, { ...coverage, holes: [] as NodeId[] });
    expect(candidateCalls).toEqual([1, 1]);
    answer(1, [candidate(4, 1)]);
    await settle();
    expect(ui.stripHeading.textContent).toContain('1 photo');
  });

  it('adds the cells a fill appended', () => {
    const { core } = deferredCore();
    const { paint } = recordingPainter();
    const ui = mounted();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    panel.show({ ...plan, nodes: [...plan.nodes, node(3, 45)] } as CapturePlan, coverage);
    expect(ui.map.querySelectorAll('.cell')).toHaveLength(3);
  });

  it('leaves nothing for the next session, whatever answers after it is over', async () => {
    const { core, answer, recorded, holdPreviews, releasePreview, candidateCalls } = deferredCore();
    const { paint, painted } = recordingPainter();
    const ui = mounted();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    const asked = ui.stripHeading.textContent;
    expect(asked).toMatch(/pick a cell/i);
    holdPreviews();
    const opening = panel.open(1 as NodeId);
    answer(1, twoOf(10));
    await settle();
    ui.strip.querySelector('button')!.click();

    panel.close();
    releasePreview(10);
    await recorded();
    await opening;
    await settle();
    expect(ui.panel.dataset.active).toBe('false');
    expect(ui.map.childElementCount + ui.strip.childElementCount).toBe(0);
    expect(ui.stripHeading.textContent).toBe(asked);
    expect(painted).toEqual([]);
    expect(candidateCalls).toEqual([1]);
  });

  it('stays on the photo that was picked', async () => {
    const { core, answer, recorded } = deferredCore();
    const { paint } = recordingPainter();
    const ui = mounted();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    const opening = panel.open(1 as NodeId);
    answer(1, twoOf(10));
    await opening;

    const second = ui.strip.querySelectorAll('button')[1];
    second.focus();
    second.click();
    answer(1, twoOf(10));
    await recorded();

    expect(document.activeElement?.textContent).toContain('#11');
    expect(document.activeElement?.getAttribute('aria-pressed')).toBe('true');
  });

  it('goes back to the cell when the photo it was on is gone', async () => {
    const { core, answer, recorded } = deferredCore();
    const { paint } = recordingPainter();
    const ui = mounted();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    const opening = panel.open(1 as NodeId);
    answer(1, twoOf(10));
    await opening;

    const second = ui.strip.querySelectorAll('button')[1];
    second.focus();
    second.click();
    answer(1, twoOf(20)); // the cell was shot again while the pick was in flight
    await recorded();

    expect(document.activeElement?.getAttribute('aria-label')).toBe('Cell 1, captured');
  });

  it('goes back to the cell when its photos can no longer be read', async () => {
    const { core, answer, recorded, killWorker } = deferredCore();
    const { paint } = recordingPainter();
    const ui = mounted();
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    const opening = panel.open(1 as NodeId);
    answer(1, twoOf(10));
    await opening;

    const first = ui.strip.querySelector('button')!;
    first.focus();
    first.click();
    killWorker();
    await recorded();
    await settle();

    expect(ui.stripHeading.textContent).toBe('Cell 1 could not be read.');
    expect(document.activeElement?.getAttribute('aria-label')).toBe('Cell 1, captured');
  });

  it('is left alone when it was somewhere else', async () => {
    const { core, answer } = deferredCore();
    const { paint } = recordingPainter();
    const ui = mounted();
    const panel = createReviewPanel(ui, core, paint);
    panel.show(plan, coverage);
    const other = ui.map.querySelectorAll<HTMLButtonElement>('.cell')[1];
    other.focus();
    const opening = panel.open(1 as NodeId);
    answer(1, twoOf(10));
    await opening;
    expect(document.activeElement).toBe(other);
  });
});
