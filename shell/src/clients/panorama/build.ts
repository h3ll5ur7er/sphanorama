/**
 * The button that turns the capture into a preview panorama, the progress while that runs, and the picture
 * (ADR 0071).
 *
 * What goes into the panorama is the core's to decide (ADR 0070). This decides when to ask and what to say.
 * It also carries the gaps that a build found to `fill`, which is the capture manager's: managers never
 * call each other, so a client is between them (ADR 0086).
 */
import type {
  BuildId,
  BuildProgress,
  BuildStage,
  CapturePlan,
  CoverageGap,
  FoundGaps,
  FramePreview,
} from '../../../../contracts/ts/contracts';
import type { Exporter } from './export';
import { BUILDING, FILLING, READING, refused, STARTING, unanswered, type Answered } from './refusals';

export interface BuildCore {
  start(): Promise<Answered<BuildId>>;
  poll(build: BuildId): Promise<Answered<BuildProgress>>;
  preview(build: BuildId): Promise<Answered<FramePreview>>;
  gaps(build: BuildId): Promise<Answered<FoundGaps>>;
  // Takes the build's answer whole, because the core holds a fill to the capture that was judged.
  fill(found: FoundGaps): Promise<Answered<CapturePlan>>;
}

export interface BuildElements {
  button: HTMLButtonElement;
  /** Its `data-build` says what its line does, as a `Stand`, to whoever waits for that. */
  status: HTMLElement;
  progress: HTMLProgressElement;
  canvas: HTMLCanvasElement;
  /** Offered only while the last build's gaps are there to fill. */
  fill: HTMLButtonElement;
  /** The way to keep the picture, offered exactly while it is on screen. */
  keep: Exporter;
}

/**
 * Draws a preview and marks the canvas `data-preview="ready"`. One that it could not draw it marks
 * otherwise, and this client reads the mark, as `paintPreviewOnCanvas` in the review client writes it.
 */
export type PaintPanorama = (canvas: HTMLCanvasElement, preview: FramePreview) => void;

/** The stages of a preview, in words. The others belong to a full render, which no build does. */
const doing: Partial<Record<BuildStage, string>> = {
  Queued: 'starting',
  Features: 'finding features in each frame',
  PairwiseMatching: 'matching neighbouring frames',
  GlobalSolve: 'solving for where each frame points',
  CoverageCheck: 'checking the sphere for gaps',
  Projecting: 'drawing the panorama',
};

/**
 * How many frames no photo confirmed the place of, and whether the rest hang together. Said because the
 * picture does not: a frame that the sensor placed is degrees out, and looks like a bad stitch. Each of
 * those is a piece of its own in the core's count.
 */
export function describePlacement({ framesTotal, framesPlacedBySensor, pieces }: BuildProgress): string {
  const said: string[] = [];
  if (framesPlacedBySensor > 0) {
    said.push(
      `${framesPlacedBySensor} of ${framesTotal} frames could not be matched and` +
        ` ${framesPlacedBySensor === 1 ? 'was' : 'were'} placed by the sensor.`,
    );
  }
  const matched = pieces - framesPlacedBySensor;
  if (matched > 1) {
    const which = framesPlacedBySensor > 0 ? 'others' : 'frames';
    said.push(`The ${which} are in ${matched} pieces that may not line up.`);
  }
  return said.join(' ');
}

/**
 * What a build's gaps mean to whoever took the photos: how much of the sphere is open, and what to do.
 * `wasWhole` is whether every planned cell was shot when the build read the capture, and `canFill`
 * whether the capture could take more cells now. One gap is one cell to shoot, not one hole (ADR 0084).
 */
export function describeGaps(gaps: readonly CoverageGap[], wasWhole: boolean, canFill: boolean): string {
  if (gaps.length === 0) return 'Nothing the capture planned is missing.';
  if (!wasWhole && canFill) {
    return 'It has none of the cells you captured since it started. Build again to add them.';
  }
  const percent = 100 * gaps.reduce((sum, g) => sum + g.solidAngleFraction, 0);
  // A seam a few directions wide is open all the same, and "0%" would read as nothing.
  const share = percent < 0.05 ? 'under 0.1%' : `about ${percent.toFixed(1)}%`;
  if (!wasWhole) {
    return (
      `${share[0].toUpperCase()}${share.slice(1)} of the sphere is still open.` +
      ' Capture the cells that are left, then build again.'
    );
  }
  const open = `Your photos leave ${share} of the sphere open.`;
  const cells = gaps.length === 1 ? '1 cell' : `${gaps.length} cells`;
  return canFill ? `${open} The button below adds ${cells} to capture there.` : open;
}

/**
 * A wait before each call to the core, for as long as `busy` says that the capture needs it.
 *
 * Each call is work on the core's one thread, and a tick of the capture waits behind it. A burst takes one
 * frame a tick (ADR 0018), so with build steps in between its frames would no longer be alike. Only a call
 * that is under way when a burst is armed gets in its way (ADR 0071). It waits once in any case, for the
 * page to paint the progress.
 */
export function yieldWhile(busy: () => boolean, retryMs = 50): () => Promise<void> {
  return () =>
    new Promise((resolve) => {
      const check = () => {
        if (busy()) setTimeout(check, retryMs);
        else resolve();
      };
      setTimeout(check, 0);
    });
}

/** Where the capture is, as far as whether a build may take the core's thread. */
export interface CaptureState {
  readonly stopped: boolean;
  readonly saving: boolean;
  readonly arming: boolean;
  readonly armed: boolean;
  readonly firing: boolean;
}

/**
 * Whether a burst is under way that the build's next call would split. Not in a capture that has stopped,
 * which has no next tick to end a burst that a lost camera left in the middle.
 *
 * Nor before the last burst's photos are written, stopped or not: a build reads what is written down, and
 * would leave their cell out (ADR 0093).
 */
export function captureNeedsCore(capture: CaptureState): boolean {
  return capture.saving || (!capture.stopped && (capture.arming || capture.armed || capture.firing));
}

/** How far the build is. What a fill came to is said of one that is built. */
type Stand = 'building' | 'built' | 'failed';

/**
 * Builds when asked, and says how it is going. `yieldToPage` runs before every call to the core, which is
 * held for one step of the build at a time (ADR 0070): see `yieldWhile`.
 */
export function createBuildClient(
  ui: BuildElements,
  core: BuildCore,
  paint: PaintPanorama,
  yieldToPage: () => Promise<void> = yieldWhile(() => false),
  filled: (plan: CapturePlan) => void = () => {},
  // Whether the capture could act on a fill now: the core still answers, so a fill starts a capture
  // again that had stopped, and every planned cell is shot, so a gap is not a cell the guide already
  // leads to (ADR 0086). Asked as a build starts, when its offer is made and when the fill has
  // answered. Between those a retake can open a cell again.
  canFill: () => boolean = () => true,
): { build(): Promise<void>; fill(): Promise<void> } {
  // One of the two at a time, and either holds both buttons: a build started under a fill judges
  // a plan the fill is changing, and a fill pressed under a build fills the last build's gaps.
  let running = false;
  // The last build's gaps, and only while its offer stands.
  let found: FoundGaps | null = null;
  const say = (stand: Stand, line: string) => {
    ui.status.dataset.build = stand;
    ui.status.textContent = line;
  };
  const showPicture = (of: BuildId | null) => {
    ui.canvas.hidden = of === null;
    if (of === null) ui.keep.withdraw();
    else ui.keep.offer(of);
  };
  showPicture(null);
  ui.fill.hidden = true;

  const withdraw = () => {
    found = null;
    ui.fill.hidden = true;
  };

  const hold = (held: boolean) => {
    ui.button.disabled = held;
    ui.fill.disabled = held;
  };

  async function run(): Promise<void> {
    ui.progress.value = 0;
    say('building', 'Building a preview: starting.');
    await yieldToPage();
    // Asked of the capture `start` reads, which is the one the gaps are judged against: a cell shot
    // while the build runs is a gap in them, and filling it would lead back to where it was shot.
    const couldFill = canFill();
    const started = await core.start();
    if (!started.ok) {
      say('failed', refused('The build did not start.', started.status, STARTING));
      return;
    }
    let placement = '';
    let matched = true;
    for (;;) {
      await yieldToPage();
      const polled = await core.poll(started.value);
      if (!polled.ok) {
        say('failed', refused('The build stopped.', polled.status, BUILDING));
        return;
      }
      const { stage, fraction, failure } = polled.value;
      ui.progress.value = fraction;
      if (stage === 'Failed') {
        say('failed', refused('The build stopped.', failure, BUILDING));
        return;
      }
      if (stage === 'Complete') {
        placement = describePlacement(polled.value);
        matched = polled.value.framesPlacedBySensor < polled.value.framesTotal;
        break;
      }
      say('building', `Building a preview: ${doing[stage] ?? stage}.`);
    }
    await yieldToPage();
    const preview = await core.preview(started.value);
    if (!preview.ok) {
      say('failed', refused('The build finished, but its picture cannot be shown.', preview.status, READING));
      return;
    }
    paint(ui.canvas, preview.value);
    if (ui.canvas.dataset.preview !== 'ready') {
      say('failed', 'The build finished, but its preview could not be drawn.');
      return;
    }
    showPicture(started.value);
    const size = `Built: a ${preview.value.width} by ${preview.value.height} preview.`;
    const built = placement === '' ? size : `${size} ${placement}`;
    say('built', built);
    await yieldToPage();
    // Caught here rather than by `build`: the panorama is on screen, and a worker that goes away
    // now takes only this sentence with it, as a refused judgement does (ADR 0085).
    const gaps = await core
      .gaps(started.value)
      .catch((reason: unknown) => ({ ok: false, status: reason }) as const);
    if (!gaps.ok) {
      console.error('sphanorama: the gaps of a build could not be judged', gaps.status);
      say('built', `${built} Whether the sphere has gaps could not be judged.`);
      return;
    }
    const open = gaps.value.gaps;
    // The plan closes the sphere with every photo on its cell, which is where the sensor put them all.
    if (couldFill && !matched) return;
    const fillable = canFill();
    // A sphere closed by frames that are degrees out has not been seen to be closed.
    if (open.length > 0 || placement === '') {
      say('built', `${built} ${describeGaps(open, couldFill, fillable)}`);
    }
    if (open.length > 0 && couldFill && fillable) {
      found = gaps.value;
      ui.fill.hidden = false;
    }
  }

  async function fillFound(offered: FoundGaps): Promise<void> {
    await yieldToPage();
    const answer = await core.fill(offered);
    if (!answer.ok && !canFill()) {
      // Withdrawn for good, because the photos of the retake will be newer than these gaps.
      withdraw();
      say('built', 'The cell you are retaking has to be captured first. Then press "Build a preview" again.');
      return;
    }
    if (!answer.ok) {
      say('built', refused('No cells were added.', answer.status, FILLING));
      return;
    }
    const count = offered.gaps.length;
    const cells = count === 1 ? '1 cell' : `${count} cells`;
    // Asked again, since a core that stopped meanwhile leads nowhere, though a resume leads to the cells it
    // wrote down. And before `filled`, which adds cells that are not shot yet, so that no fill is possible
    // after it.
    const toThem = canFill() ? 'follow the guide to them' : 'reload to be guided to them';
    withdraw();
    filled(answer.value);
    say('built', `Added ${cells} to the capture's plan: ${toThem}, then build again.`);
  }

  return {
    async build() {
      if (running) return;
      running = true;
      hold(true);
      // What the last build showed would be read as this one's: its picture, the mark on the canvas and its
      // gaps.
      showPicture(null);
      delete ui.canvas.dataset.preview;
      withdraw();
      try {
        await run();
      } catch (reason: unknown) {
        say('failed', unanswered('The build stopped.', reason));
      } finally {
        running = false;
        hold(false);
      }
    },
    async fill() {
      if (running || found === null) return;
      running = true;
      hold(true);
      try {
        await fillFound(found);
      } catch (reason: unknown) {
        // The offer stands: nothing was added that the core said, and pressing again asks again.
        say('built', unanswered('No cells were added.', reason));
      } finally {
        running = false;
        hold(false);
      }
    },
  };
}
