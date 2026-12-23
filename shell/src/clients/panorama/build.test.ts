// The build client's decisions: when a build starts, what the page says while it runs, and what
// it draws when it ends. Never the pixels themselves — `paintPreviewOnCanvas` has its own tests,
// and what is worth asserting here is *whether* it is asked to paint, and with what.
import { afterEach, describe, expect, it, vi } from 'vitest';
import type {
  BuildId, BuildProgress, BuildStage, CaptureRevision, CapturePlan, CoverageGap, FoundGaps,
  FramePreview, Status,
} from '../../../../contracts/ts/contracts';
import {
  type BuildCore, type BuildElements, captureNeedsCore, createBuildClient, yieldWhile,
} from './build';

afterEach(() => { vi.restoreAllMocks(); });

function elements(): BuildElements {
  return {
    button: document.createElement('button'),
    status: document.createElement('p'),
    progress: document.createElement('progress'),
    canvas: document.createElement('canvas'),
    fill: document.createElement('button'),
    keep: { offer: vi.fn(), withdraw: vi.fn() },
  };
}

const ok = { code: 'Ok', component: '', detail: '' } as Status;

/** Every frame matched and in one piece, unless told otherwise. */
function progress(
  stage: BuildStage, fraction: number, failure: Status = ok, placed: Partial<BuildProgress> = {},
): BuildProgress {
  return { id: 1 as BuildId, stage, fraction, tilesReady: 0, tilesTotal: 0, failure,
    framesTotal: 12, framesPlacedBySensor: 0, pieces: 1, ...placed };
}

const preview: FramePreview = {
  frame: 9 as FramePreview['frame'], width: 4, height: 2, format: 'RGBA8',
  pixels: new Uint8Array(4 * 2 * 4),
} as FramePreview;

/** A gap of this share of the sphere; where it is does not reach the page. */
function gap(solidAngleFraction: number): CoverageGap {
  return { target: { w: 1, x: 0, y: 0, z: 0 }, solidAngleFraction } as CoverageGap;
}

/**
 * A core that answers each poll with the next progress it is given, a sphere with nothing missing
 * unless told otherwise, and records every call.
 */
/** The capture a build judged, as its document said; the client hands it back untouched. */
const judged = { project: 2, session: 3, nextCandidate: 41n } as unknown as CaptureRevision;

function scriptedCore(polls: BuildProgress[], gaps: CoverageGap[] = []) {
  const calls: string[] = [];
  const core: BuildCore = {
    start: async () => { calls.push('start'); return { ok: true, value: 1 as BuildId }; },
    poll: async (build) => {
      calls.push(`poll ${build}`);
      const next = polls.shift();
      if (next === undefined) throw new Error('polled past the end of the script');
      return { ok: true, value: next };
    },
    preview: async (build) => { calls.push(`preview ${build}`); return { ok: true, value: preview }; },
    gaps: async (build) => {
      calls.push(`gaps ${build}`);
      return { ok: true, value: { gaps, judged } };
    },
    fill: async (asked) => {
      calls.push(`fill ${asked.gaps.length}`);
      return { ok: true, value: { nodes: [], spec: {} } as unknown as CapturePlan };
    },
  };
  return { core, calls };
}

const immediately = () => Promise.resolve();

/** A painter that draws, as `paintPreviewOnCanvas` does: it marks the canvas it drew on. */
const drawing = () => vi.fn((canvas: HTMLCanvasElement) => { canvas.dataset.preview = 'ready'; });

describe('building a preview', () => {
  it('shows nothing when the preview could not be drawn, rather than the last one', async () => {
    // The painter refuses a preview it cannot draw by marking the canvas and leaving its pixels
    // alone — so the canvas still holds the last build's picture, and showing it would put that
    // picture under this build's "built".
    const { core } = scriptedCore([progress('Complete', 1), progress('Complete', 1)]);
    const ui = elements();
    let refuse = false;
    const paint = vi.fn((canvas: HTMLCanvasElement) => {
      canvas.dataset.preview = refuse ? 'malformed' : 'ready';
    });
    const client = createBuildClient(ui, core, paint, immediately);

    await client.build();
    expect(ui.canvas.hidden).toBe(false);
    refuse = true;
    await client.build();

    expect(ui.canvas.hidden).toBe(true);
    expect(ui.status.textContent).toMatch(/could not be drawn/i);
  });

  it('does not take a mark the last build left for this one\'s', async () => {
    const { core } = scriptedCore([progress('Complete', 1), progress('Complete', 1)]);
    const ui = elements();
    const paint = drawing();
    const client = createBuildClient(ui, core, paint, immediately);
    await client.build();
    // A painter that returns without marking anything, after one that marked the canvas ready.
    paint.mockImplementation(() => {});

    await client.build();

    expect(ui.canvas.hidden).toBe(true);
  });

  it('starts a build, polls it to the end, and paints what it made', async () => {
    const { core, calls } = scriptedCore([
      progress('Features', 0.25), progress('GlobalSolve', 0.75), progress('Complete', 1),
    ]);
    const ui = elements();
    const paint = drawing();
    const client = createBuildClient(ui, core, paint, immediately);

    await client.build();

    expect(calls).toEqual(['start', 'poll 1', 'poll 1', 'poll 1', 'preview 1', 'gaps 1']);
    expect(paint).toHaveBeenCalledWith(ui.canvas, preview);
    expect(ui.canvas.hidden).toBe(false);
    expect(ui.progress.value).toBe(1);
    expect(ui.button.disabled).toBe(false);
    expect(ui.status.textContent).toMatch(/built/i);
  });

  it('marks how far the build is beside the line that says it', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core } = scriptedCore([progress('Complete', 1), progress('Failed', 0)], [gap(0.01)]);
    const ui = elements();
    const marks: (string | undefined)[] = [];
    const client = createBuildClient(ui, core, drawing(), async () => { marks.push(ui.status.dataset.build); });
    await client.build();
    // Before the start, the poll, the picture and the gaps.
    expect(marks).toEqual(['building', 'building', 'building', 'built']);
    expect(ui.status.dataset.build).toBe('built');
    await client.fill();
    expect(ui.status.dataset.build).toBe('built');
    await client.build();
    expect(ui.status.dataset.build).toBe('failed');
  });

  it('waits for the page before every call it makes to the core', async () => {
    // A burst needs the core on consecutive ticks, and a press can come in the middle of one: the
    // start and the preview are calls on the core's thread as much as a poll is.
    // Each wait ends on a later task, and says so: a call made before it ended — a wait started
    // and not awaited — lands between the two.
    const { core, calls } = scriptedCore([progress('Features', 0.5), progress('Complete', 1)]);
    const client = createBuildClient(elements(), core, drawing(), async () => {
      calls.push('wait');
      await new Promise((resolve) => { setTimeout(resolve, 0); });
      calls.push('waited');
    });

    await client.build();

    expect(calls).toEqual([
      'wait', 'waited', 'start',
      'wait', 'waited', 'poll 1',
      'wait', 'waited', 'poll 1',
      'wait', 'waited', 'preview 1',
      'wait', 'waited', 'gaps 1',
    ]);
  });

  it('names each stage the build reports', async () => {
    const said: string[] = [];
    const { core } = scriptedCore([
      progress('Queued', 0), progress('Features', 0.2), progress('PairwiseMatching', 0.4),
      progress('GlobalSolve', 0.6), progress('CoverageCheck', 0.7), progress('Projecting', 0.8),
      progress('Complete', 1),
    ]);
    const ui = elements();
    const client = createBuildClient(ui, core, drawing(), async () => {
      said.push(ui.status.textContent ?? '');
    });

    await client.build();

    expect(said).toEqual([
      'Building a preview: starting.',
      'Building a preview: starting.',
      'Building a preview: starting.',
      'Building a preview: finding features in each frame.',
      'Building a preview: matching neighbouring frames.',
      'Building a preview: solving for where each frame points.',
      'Building a preview: checking the sphere for gaps.',
      'Building a preview: drawing the panorama.',
      // And the wait before the preview is read, which says the same until it is drawn, and the
      // one before its gaps are, which says it is drawn.
      'Building a preview: drawing the panorama.',
      'Built: a 4 by 2 preview.',
    ]);
    expect(ui.status.textContent)
      .toBe('Built: a 4 by 2 preview. Nothing the capture planned is missing.');
  });

  it('shows how far the build has got while it runs', async () => {
    let release: () => void = () => {};
    const seen: Array<[number, string]> = [];
    const { core } = scriptedCore([progress('Features', 0.25), progress('Complete', 1)]);
    const ui = elements();
    // The page yields between polls; that is where the progress has to be on screen already. Held
    // at the one after the first step, so the button can be seen disabled mid-build.
    const yieldToPage = () => {
      if (ui.progress.value === 0 || seen.length > 0) return Promise.resolve();
      seen.push([ui.progress.value, ui.status.textContent ?? '']);
      return new Promise<void>((resolve) => { release = resolve; });
    };
    const client = createBuildClient(ui, core, vi.fn(), yieldToPage);

    const running = client.build();
    await vi.waitFor(() => expect(seen).toHaveLength(1));
    expect(seen[0][0]).toBe(0.25);
    expect(seen[0][1]).toContain('finding features in each frame');
    expect(ui.button.disabled).toBe(true);
    release();
    await running;
  });

  it('starts nothing while a build is already running', async () => {
    let release: () => void = () => {};
    const { core, calls } = scriptedCore([progress('Features', 0.5), progress('Complete', 1)]);
    // Held once, after the build has polled, so the second press lands on a build that is running.
    let held = false;
    const client = createBuildClient(elements(), core, vi.fn(), () => {
      if (held || !calls.includes('poll 1')) return Promise.resolve();
      held = true;
      return new Promise<void>((resolve) => { release = resolve; });
    });

    const first = client.build();
    await vi.waitFor(() => expect(calls).toContain('poll 1'));
    await client.build();
    release();
    await first;

    expect(calls.filter((call) => call === 'start')).toHaveLength(1);
  });

  it('starts nothing while the first press is still waiting for the capture', async () => {
    // The wait before the start can last a whole burst, and nothing has reached the core yet.
    let release: () => void = () => {};
    const { core, calls } = scriptedCore([progress('Complete', 1)]);
    let held = false;
    const client = createBuildClient(elements(), core, vi.fn(), () => {
      if (held) return Promise.resolve();
      held = true;
      return new Promise<void>((resolve) => { release = resolve; });
    });

    const first = client.build();
    await client.build();
    release();
    await first;

    expect(calls.filter((call) => call === 'start')).toHaveLength(1);
  });

  it('says why a build was refused, and lets you try again', async () => {
    const logged = vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core, calls } = scriptedCore([progress('Complete', 1)]);
    const started = core.start;
    let refuse = true;
    core.start = async () => {
      if (!refuse) return started();
      calls.push('start');
      return {
        ok: false,
        status: { code: 'FailedPrecondition', component: 'PanoramaBuildManager',
          detail: 'no frame of this capture was taken at a measured pose' } as Status,
      };
    };
    const ui = elements();
    const paint = drawing();
    const client = createBuildClient(ui, core, paint, immediately);

    await client.build();

    expect(ui.status.textContent).toMatch(/^The build did not start\. A photo is missing, or the photos do not go together\./);
    // What the core said is for the console.
    expect(JSON.stringify(logged.mock.calls)).toContain('no frame of this capture was taken');
    expect(paint).not.toHaveBeenCalled();
    expect(calls).toEqual(['start']);
    expect(ui.button.disabled).toBe(false);

    refuse = false;
    await client.build();

    expect(calls).toEqual(['start', 'start', 'poll 1', 'preview 1', 'gaps 1']);
    expect(ui.status.textContent).toMatch(/built/i);
    expect(ui.canvas.hidden).toBe(false);
  });

  it('says why a poll was refused, and asks nothing more of that build', async () => {
    // A build the core no longer holds — a later start took its one slot — answers `NotFound`;
    // asking again would ask forever.
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core, calls } = scriptedCore([progress('Features', 0.25)]);
    const polled = core.poll;
    core.poll = async (build) => {
      if (calls.includes(`poll ${build}`)) {
        calls.push(`poll ${build}`);
        // Asked a third time, the build is being retried: end it here, or the test spins forever.
        if (calls.length > 3) throw new Error('a refused poll was asked again');
        return { ok: false, status: { code: 'NotFound', component: 'PanoramaBuildManager',
          detail: 'no such build' } as Status };
      }
      return polled(build);
    };
    const ui = elements();
    const paint = vi.fn();
    const client = createBuildClient(ui, core, paint, immediately);

    await client.build();

    expect(calls).toEqual(['start', 'poll 1', 'poll 1']);
    expect(ui.status.textContent)
      .toBe('The build stopped. This build is not in the app any more. Build again.');
    expect(paint).not.toHaveBeenCalled();
    expect(ui.canvas.hidden).toBe(true);
    expect(ui.button.disabled).toBe(false);
  });

  it('says why a finished build\'s preview was refused, and shows nothing', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core, calls } = scriptedCore([progress('Complete', 1)]);
    core.preview = async (build) => {
      calls.push(`preview ${build}`);
      return { ok: false, status: { code: 'FailedPrecondition', component: 'PanoramaBuildManager',
        detail: 'the store no longer holds this build\'s panorama; build again' } as Status };
    };
    const ui = elements();
    const paint = vi.fn();
    const client = createBuildClient(ui, core, paint, immediately);

    await client.build();

    expect(calls).toEqual(['start', 'poll 1', 'preview 1']);
    expect(ui.status.textContent).toBe('The build finished, but its picture cannot be shown.'
      + ' This build is not in the app any more. Build again.');
    expect(paint).not.toHaveBeenCalled();
    expect(ui.canvas.hidden).toBe(true);
    expect(ui.button.disabled).toBe(false);
  });

  it('says how much a whole capture leaves open, and what the button would add', async () => {
    // Three targets of one hole are three cells, and not three holes.
    const { core } = scriptedCore([progress('Complete', 1)], [gap(0.012), gap(0.02), gap(0)]);
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.status.textContent).toBe('Built: a 4 by 2 preview. Your photos leave about 3.2% of the'
      + ' sphere open. The button below adds 3 cells to capture there.');
    expect(ui.fill.hidden).toBe(false);
    expect(ui.canvas.hidden).toBe(false);
  });

  it('sends a capture with cells left back to them, and offers no more', async () => {
    const { core } = scriptedCore([progress('Complete', 1)], [gap(0.5), gap(0.47)]);
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately, () => {}, () => false).build();
    expect(ui.status.textContent).toBe('Built: a 4 by 2 preview. About 97.0% of the sphere is still'
      + ' open. Capture the cells that are left, then build again.');
    expect(ui.fill.hidden).toBe(true);
  });

  it('asks a capture that got whole while the build ran to be built again', async () => {
    const { core } = scriptedCore([progress('Complete', 1)], [gap(0.012)]);
    const ui = elements();
    const whole = [false, true, true];
    await createBuildClient(ui, core, drawing(), immediately, () => {}, () => whole.shift()!).build();
    expect(ui.status.textContent).toBe('Built: a 4 by 2 preview. It has none of the cells you'
      + ' captured since it started. Build again to add them.');
    expect(ui.fill.hidden).toBe(true);
  });

  it('asks for no more photos of a whole capture that no photo was matched in', async () => {
    // Every frame is where the sensor said, so on its cell, and those close the sphere by plan.
    const { core } = scriptedCore(
      [progress('Complete', 1, ok, { framesTotal: 38, framesPlacedBySensor: 38, pieces: 38 })],
      [gap(0.001)]);
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.status.textContent).toBe('Built: a 4 by 2 preview.'
      + ' 38 of 38 frames could not be matched and were placed by the sensor.');
    expect(ui.fill.hidden).toBe(true);
  });

  it('says how many frames the sensor placed, and not that nothing is missing', async () => {
    // A frame no photo confirmed the place of is degrees out, so the sphere it closes on paper has
    // not been seen to be closed.
    const { core } = scriptedCore([
      progress('Projecting', 0.9, ok, { framesTotal: 32, framesPlacedBySensor: 8, pieces: 9 }),
      progress('Complete', 1, ok, { framesTotal: 32, framesPlacedBySensor: 8, pieces: 9 }),
    ]);
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.status.textContent).toBe('Built: a 4 by 2 preview.'
      + ' 8 of 32 frames could not be matched and were placed by the sensor.');
    expect(ui.canvas.hidden).toBe(false);
  });

  it('says it of one frame, beside what is open', async () => {
    const { core } = scriptedCore(
      [progress('Complete', 1, ok, { framesTotal: 3, framesPlacedBySensor: 1, pieces: 2 })],
      [gap(0.012)],
    );
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.status.textContent).toBe('Built: a 4 by 2 preview.'
      + ' 1 of 3 frames could not be matched and was placed by the sensor.'
      + ' Your photos leave about 1.2% of the sphere open. The button below adds 1 cell to capture'
      + ' there.');
  });

  it('says it even where the gaps could not be judged', async () => {
    const { core } = scriptedCore(
      [progress('Complete', 1, ok, { framesTotal: 32, framesPlacedBySensor: 8, pieces: 9 })]);
    core.gaps = async () => ({
      ok: false, status: { code: 'Unsupported', component: '', detail: 'no plan' } as Status });
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.status.textContent).toContain('8 of 32 frames could not be matched');
    expect(ui.status.textContent).toMatch(/could not be judged\.$/);
  });

  it('says when the matched frames do not all join up', async () => {
    // Ten pieces, eight of which are the frames already counted: the other two were matched.
    const { core } = scriptedCore(
      [progress('Complete', 1, ok, { framesTotal: 32, framesPlacedBySensor: 8, pieces: 10 })]);
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.status.textContent).toBe('Built: a 4 by 2 preview.'
      + ' 8 of 32 frames could not be matched and were placed by the sensor.'
      + ' The others are in 2 pieces that may not line up.');
  });

  it('says so where every frame was matched, too', async () => {
    const { core } = scriptedCore(
      [progress('Complete', 1, ok, { framesTotal: 32, framesPlacedBySensor: 0, pieces: 2 })]);
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.status.textContent).toBe('Built: a 4 by 2 preview.'
      + ' The frames are in 2 pieces that may not line up.');
  });

  it('says a share too small to round as under a tenth', async () => {
    const { core } = scriptedCore([progress('Complete', 1)], [gap(0.0004)]);
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.status.textContent).toContain('Your photos leave under 0.1% of the sphere open.');
  });

  it('says that the gaps could not be judged, and keeps the preview it drew', async () => {
    // The panorama does not depend on the judgement, so a refused one is said and the picture
    // stays. What the core said of it is for the console.
    const logged = vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core, calls } = scriptedCore([progress('Complete', 1)]);
    core.gaps = async (build) => {
      calls.push(`gaps ${build}`);
      return { ok: false, status: { code: 'InvalidArgument', component: 'RingsCoveragePlanner',
        detail: 'a fill lens has to reach farther than the directions are apart' } as Status };
    };
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(calls).toEqual(['start', 'poll 1', 'preview 1', 'gaps 1']);
    expect(ui.status.textContent)
      .toBe('Built: a 4 by 2 preview. Whether the sphere has gaps could not be judged.');
    expect(JSON.stringify(logged.mock.calls)).toContain('a fill lens has to reach farther');
    expect(ui.canvas.hidden).toBe(false);
  });

  it('keeps the preview it drew when the gaps call does not answer at all', async () => {
    // The first call after the paint: a worker that goes away here takes only the gaps sentence
    // with it, not a build whose panorama is on screen.
    const error = vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core } = scriptedCore([progress('Complete', 1)]);
    core.gaps = async () => { throw new Error('the worker went away'); };
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.status.textContent)
      .toBe('Built: a 4 by 2 preview. Whether the sphere has gaps could not be judged.');
    expect(ui.canvas.hidden).toBe(false);
    expect(ui.button.disabled).toBe(false);
    expect(error).toHaveBeenCalled();
  });

  it('hides the canvas from the start, whatever the markup said', () => {
    const ui = elements();
    ui.canvas.hidden = false;

    createBuildClient(ui, scriptedCore([]).core, vi.fn(), immediately);

    expect(ui.canvas.hidden).toBe(true);
  });

  it('says why a build failed, and draws nothing', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const failure = {
      code: 'FrameStoreExhausted', component: 'MemoryFrameStoreAccess', detail: 'over the ceiling',
    } as Status;
    const { core, calls } = scriptedCore([progress('Features', 0.2), progress('Failed', 0.2, failure)]);
    const ui = elements();
    const paint = vi.fn();
    const client = createBuildClient(ui, core, paint, immediately);

    await client.build();

    expect(ui.status.textContent).toBe('The build stopped. There is not enough memory for it. Close'
      + ' other tabs and apps, then try again.');
    expect(paint).not.toHaveBeenCalled();
    expect(calls).not.toContain('preview 1');
    expect(ui.canvas.hidden).toBe(true);
    expect(ui.button.disabled).toBe(false);
  });

  it('says so when the core stops answering, rather than spinning', async () => {
    const logged = vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core } = scriptedCore([]);
    core.poll = () => Promise.reject(new Error('the worker is gone'));
    const ui = elements();
    const client = createBuildClient(ui, core, vi.fn(), immediately);

    await client.build();

    expect(ui.status.textContent)
      .toBe('The build stopped. The app stopped answering. Reload the page.');
    expect(logged).toHaveBeenCalled();
    expect(ui.button.disabled).toBe(false);
  });

  it('keeps the last preview out of sight while a new build runs', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core } = scriptedCore([progress('Complete', 1), progress('Features', 0.5),
      progress('Failed', 0.5, { code: 'Internal', component: 'x', detail: 'broke' } as Status)]);
    const ui = elements();
    const client = createBuildClient(ui, core, drawing(), immediately);

    await client.build();
    expect(ui.canvas.hidden).toBe(false);
    await client.build();
    // A picture of the last capture under a heading about this one's failure would be read as
    // this one's.
    expect(ui.canvas.hidden).toBe(true);
  });
});

describe('waiting between polls', () => {
  it('waits while the capture is busy, however long, and goes on once it is not', async () => {
    // A burst advances one frame per capture tick, and a build step holds the core's one thread:
    // polling while a burst runs spreads the burst's frames across build steps, its locks held.
    // Ten minutes, so a wait that gives up — or that read `busy` once and slept — is told apart
    // from one that asks until the answer changes.
    vi.useFakeTimers();
    try {
      let busy = true;
      let resolved = false;
      void yieldWhile(() => busy, 50)().then(() => { resolved = true; });
      await vi.advanceTimersByTimeAsync(10 * 60 * 1000);
      expect(resolved).toBe(false);
      busy = false;
      await vi.advanceTimersByTimeAsync(50);
      expect(resolved).toBe(true);
    } finally {
      vi.useRealTimers();
    }
  });

  it('yields once even when nothing is busy, so the page can paint', async () => {
    vi.useFakeTimers();
    try {
      let resolved = false;
      void yieldWhile(() => false, 50)().then(() => { resolved = true; });
      // A page paints between tasks, never between microtasks: a yield that a run of microtasks
      // can see through has not let it paint.
      for (let i = 0; i < 20; i += 1) await Promise.resolve();
      expect(resolved).toBe(false);
      await vi.advanceTimersByTimeAsync(0);
      expect(resolved).toBe(true);
    } finally {
      vi.useRealTimers();
    }
  });
});

describe('whether the capture needs the core', () => {
  const idle = { stopped: false, saving: false, arming: false, armed: false, firing: false };

  it('does while a burst is arming, armed or firing', () => {
    expect(captureNeedsCore({ ...idle, arming: true })).toBe(true);
    expect(captureNeedsCore({ ...idle, armed: true })).toBe(true);
    expect(captureNeedsCore({ ...idle, firing: true })).toBe(true);
  });

  it('does not when no burst is under way', () => {
    expect(captureNeedsCore(idle)).toBe(false);
  });

  it('does not once the capture has stopped, whatever its last tick left', () => {
    // A stopped capture has no next tick to finish a burst with, so a flag it left set would hold
    // a build for the life of the tab — a camera taken away mid-burst leaves `firing` true.
    expect(captureNeedsCore({ ...idle, stopped: true, arming: true, armed: true, firing: true }))
      .toBe(false);
  });

  it('does until the photos of the last burst are written, stopped or not', () => {
    // A build reads what is written down, and would leave that cell out (ADR 0093).
    expect(captureNeedsCore({ ...idle, saving: true })).toBe(true);
    expect(captureNeedsCore({ ...idle, saving: true, stopped: true })).toBe(true);
  });
});

describe('filling the gaps a build found', () => {
  it('offers to fill only when the build found gaps', async () => {
    for (const [found, offered] of [[[gap(0.01), gap(0.02)], true], [[], false]] as const) {
      const { core } = scriptedCore([progress('Complete', 1)], [...found]);
      const ui = elements();
      ui.fill.hidden = !offered;
      await createBuildClient(ui, core, drawing(), immediately).build();
      expect(ui.fill.hidden).toBe(!offered);
    }
    // Nor when the gaps could not be judged: there is nothing to fill with.
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core } = scriptedCore([progress('Complete', 1)]);
    core.gaps = async () => ({ ok: false, status: { detail: 'no' } as Status });
    const ui = elements();
    await createBuildClient(ui, core, drawing(), immediately).build();
    expect(ui.fill.hidden).toBe(true);
  });

  it('fills the gaps it found, and hands the plan that results on', async () => {
    const { core, calls } = scriptedCore([progress('Complete', 1)], [gap(0.01), gap(0.02)]);
    const ui = elements();
    const filled = vi.fn();
    const waits: string[] = [];
    // Each wait records the call before it, so the last says what the fill's own wait came after.
    const client = createBuildClient(ui, core, drawing(), async () => {
      waits.push(calls.at(-1) ?? '');
    }, filled);
    // The core's answer and no other: a plan made up here, an empty one say, would pass a check
    // that `filled` was called, and the page would take it as the plan.
    const grown = { nodes: [{ id: 7 }], spec: {} } as unknown as CapturePlan;
    const asking = core.fill;
    // And handed the build's answer whole: the revision is what the core holds the fill to.
    let handed: FoundGaps | null = null;
    const answered = core.gaps;
    let answer: FoundGaps | null = null;
    core.gaps = async (build) => {
      const result = await answered(build);
      if (result.ok) answer = result.value;
      return result;
    };
    core.fill = async (asked) => {
      handed = asked;
      await asking(asked);
      return { ok: true, value: grown };
    };
    await client.build();
    await client.fill();
    expect(calls.at(-1)).toBe('fill 2');
    expect(waits.at(-1)).toBe('gaps 1');
    expect(filled).toHaveBeenCalledTimes(1);
    expect(filled.mock.calls[0][0]).toBe(grown);
    expect(handed).not.toBeNull();
    expect(handed).toBe(answer);
    expect((handed as FoundGaps | null)?.judged).toBe(judged);
    expect(ui.status.textContent).toBe(
      'Added 2 cells to the capture\'s plan: follow the guide to them, then build again.');
    expect(ui.fill.hidden).toBe(true);
    expect(ui.button.disabled).toBe(false);
  });

  it('says why a fill was refused, and leaves it to press again', async () => {
    const { core, calls } = scriptedCore([progress('Complete', 1)], [gap(0.01)]);
    const succeed = core.fill;
    vi.spyOn(console, 'error').mockImplementation(() => {});
    core.fill = async () => ({ ok: false, status: { code: 'FailedPrecondition',
      detail: 'these gaps were found in another capture' } as Status });
    const ui = elements();
    const filled = vi.fn();
    const client = createBuildClient(ui, core, drawing(), immediately, filled);
    await client.build();
    await client.fill();
    expect(ui.status.textContent).toBe(
      'No cells were added. The capture has changed since this build. Build again first.');
    expect(filled).not.toHaveBeenCalled();
    expect(ui.fill.hidden).toBe(false);
    expect(ui.fill.disabled).toBe(false);
    // And a press does ask again, with the gaps the refusal left in place.
    core.fill = succeed;
    await client.fill();
    expect(calls.at(-1)).toBe('fill 1');
    expect(filled).toHaveBeenCalledTimes(1);
    expect(ui.status.textContent).toBe(
      'Added 1 cell to the capture\'s plan: follow the guide to them, then build again.');
  });

  it('says so when the fill call does not answer, and leaves it to press again', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core, calls } = scriptedCore([progress('Complete', 1)], [gap(0.01)]);
    const succeed = core.fill;
    core.fill = async () => { throw new Error('the worker went away'); };
    const ui = elements();
    const client = createBuildClient(ui, core, drawing(), immediately);
    await client.build();
    await client.fill();
    expect(ui.status.textContent)
      .toBe('No cells were added. The app stopped answering. Reload the page.');
    expect(ui.fill.hidden).toBe(false);
    expect(ui.button.disabled).toBe(false);
    core.fill = succeed;
    await client.fill();
    expect(calls.at(-1)).toBe('fill 1');
    expect(ui.fill.hidden).toBe(true);
  });

  it('withdraws the offer when a new build starts, whose gaps it may not find', async () => {
    const { core } = scriptedCore(
      [progress('Complete', 1), progress('Features', 0.5), progress('Complete', 1)], [gap(0.01)]);
    const ui = elements();
    let shownDuring: boolean | null = null;
    let polls = 0;
    const client = createBuildClient(ui, core, drawing(), async () => {
      polls += 1;
      if (polls === 5) shownDuring = !ui.fill.hidden;
    });
    await client.build();
    expect(ui.fill.hidden).toBe(false);
    await client.build();
    expect(shownDuring).toBe(false);
  });

  it('fills once however often it is pressed, and builds nothing meanwhile', async () => {
    const { core, calls } = scriptedCore([progress('Complete', 1)], [gap(0.01)]);
    let release: () => void = () => {};
    const ui = elements();
    const client = createBuildClient(ui, core, drawing(), immediately);
    await client.build();
    core.fill = async (asked) => {
      calls.push(`fill ${asked.gaps.length}`);
      await new Promise<void>((resolve) => { release = resolve; });
      return { ok: true, value: { nodes: [], spec: {} } as unknown as CapturePlan };
    };
    const first = client.fill();
    await Promise.resolve();
    void client.fill();
    void client.build();
    expect(ui.button.disabled).toBe(true);
    expect(ui.fill.disabled).toBe(true);
    release();
    await first;
    expect(calls.filter((c) => c.startsWith('fill'))).toEqual(['fill 1']);
    expect(calls.filter((c) => c === 'start')).toEqual(['start']);
  });

  it('offers to fill only while the capture can act on it', async () => {
    // A capture with cells still to shoot is led to them already, and one that has stopped has no
    // guide to lead anywhere: either way a press would be refused or answered with nothing to do.
    const { core, calls } = scriptedCore([progress('Complete', 1), progress('Complete', 1)],
      [gap(0.01)]);
    const ui = elements();
    let can = false;
    const client = createBuildClient(ui, core, drawing(), immediately, () => {}, () => can);
    await client.build();
    expect(ui.fill.hidden).toBe(true);
    await client.fill();
    expect(calls.some((c) => c.startsWith('fill'))).toBe(false);
    can = true;
    await client.build();
    expect(ui.fill.hidden).toBe(false);
  });

  it('sends a press after a retake to the cell first, and to a new build after it', async () => {
    // The core refuses both before the cell is captured and after, since its photos are newer than the gaps.
    const { core } = scriptedCore([progress('Complete', 1)], [gap(0.01)]);
    core.fill = async () => ({ ok: false, status: { code: 'FailedPrecondition',
      detail: '1 cell of the plan is still to shoot; fill once it is' } as Status });
    const ui = elements();
    let can = true;
    const filled = vi.fn();
    const client = createBuildClient(ui, core, drawing(), immediately, filled, () => can);
    await client.build();
    can = false;
    await client.fill();
    expect(ui.status.textContent).toMatch(/retaking has to be captured first.*"Build a preview" again/);
    expect(ui.fill.hidden).toBe(true);
    expect(ui.button.disabled).toBe(false);
    expect(filled).not.toHaveBeenCalled();
  });

  it('blames no retake for a core that is gone', async () => {
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const { core } = scriptedCore([progress('Complete', 1)], [gap(0.01)]);
    core.fill = async () => { throw new Error('the worker went away'); };
    const ui = elements();
    let can = true;
    const client = createBuildClient(ui, core, drawing(), immediately, () => {}, () => can);
    await client.build();
    can = false;
    await client.fill();
    expect(ui.status.textContent).toMatch(/stopped answering/);
  });

  it('offers nothing from a build started before the capture could act on it', async () => {
    // The gaps are judged against the capture `start` read, so a cell shot while the build ran is
    // a gap in them: offered because the capture is whole by the answer, it would send the guide
    // back to the direction just shot. Asked as the build starts, then, and again at the answer.
    const { core } = scriptedCore([progress('Features', 0.5), progress('Complete', 1)],
      [gap(0.01)]);
    const ui = elements();
    let can = false;
    const shootTheLastCell = core.poll;
    core.poll = async (build) => { can = true; return shootTheLastCell(build); };
    const client = createBuildClient(ui, core, drawing(), immediately, () => {}, () => can);
    await client.build();
    expect(can).toBe(true);
    expect(ui.fill.hidden).toBe(true);
  });

  it('offers nothing when the capture can no longer act on it once the gaps come', async () => {
    // The mirror of the one above: a loop that stops while the build runs has no guide for the
    // gaps it finds, so they are not offered, though the capture could take them when it began.
    const { core } = scriptedCore([progress('Features', 0.5), progress('Complete', 1)],
      [gap(0.01)]);
    const ui = elements();
    let can = true;
    const stopTheLoop = core.poll;
    core.poll = async (build) => { can = false; return stopTheLoop(build); };
    const client = createBuildClient(ui, core, drawing(), immediately, () => {}, () => can);
    await client.build();
    expect(can).toBe(false);
    expect(ui.fill.hidden).toBe(true);
  });

  it('says to follow the guide while the capture runs, though the plan just grew', async () => {
    // The page's `canFill` asks whether every cell is shot, and `filled` hands it a plan whose new
    // cells are not: asked after the plan is taken, it would answer for the plan rather than the
    // loop, and send a running capture to reload.
    const { core } = scriptedCore([progress('Complete', 1)], [gap(0.01)]);
    const ui = elements();
    let grown = false;
    const client = createBuildClient(ui, core, drawing(), immediately, () => { grown = true; },
      () => !grown);
    await client.build();
    await client.fill();
    expect(grown).toBe(true);
    expect(ui.status.textContent).toBe(
      'Added 1 cell to the capture\'s plan: follow the guide to them, then build again.');
  });

  it('says how to reach the new cells when the capture stopped during the fill', async () => {
    // The plan did grow and is written down, so it is still handed on; only the guide is gone.
    const { core } = scriptedCore([progress('Complete', 1)], [gap(0.01)]);
    const ui = elements();
    let can = true;
    const filled = vi.fn();
    const asking = core.fill;
    core.fill = async (asked) => {
      const answer = await asking(asked);
      can = false;
      return answer;
    };
    const client = createBuildClient(ui, core, drawing(), immediately, filled, () => can);
    await client.build();
    await client.fill();
    expect(filled).toHaveBeenCalledTimes(1);
    expect(ui.status.textContent).toBe(
      'Added 1 cell to the capture\'s plan: reload to be guided to them, then build again.');
  });
});

describe('keeping the picture', () => {
  it('is offered for the build on screen, and exactly while it is there', async () => {
    const ui = elements();
    const log: string[] = [];
    vi.spyOn(console, 'error').mockImplementation(() => {});
    ui.keep = {
      offer(build) { log.push(`offer ${build}, picture ${ui.canvas.hidden ? 'hidden' : 'shown'}`); },
      withdraw() { log.push(`withdraw, picture ${ui.canvas.hidden ? 'hidden' : 'shown'}`); },
    };
    const { core, calls } = scriptedCore([progress('Complete', 1), progress('Failed', 0)]);
    const { start } = core;
    core.start = async () => { log.push('start'); return start(); };
    const client = createBuildClient(ui, core, drawing(), immediately);
    expect(log).toEqual(['withdraw, picture hidden']);
    await client.build();
    expect(log.slice(1)).toEqual(['withdraw, picture hidden', 'start', 'offer 1, picture shown']);
    // Gone with the last picture as the next build starts, and still gone when that one fails.
    await client.build();
    expect(log.slice(4)).toEqual(['withdraw, picture hidden', 'start']);
    expect(calls).toContain('gaps 1');
  });
});
