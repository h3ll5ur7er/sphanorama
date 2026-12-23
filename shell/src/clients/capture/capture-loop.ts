/**
 * The capture loop: hand the core what the sensor read, ask it for guidance, and show the answer.
 *
 * A burst advances on these ticks and on nothing else (ADR 0018), so a tick that throws must not end
 * the loop, and a loop that ends has to say so.
 */
import type {
  CaptureGuidance,
  CapturePlan,
  CoverageState,
  NodeId,
  Quat,
  Result,
} from '../../../../contracts/ts/contracts';
import { withCaptured } from '../coverage';
import type { BurstArmer } from './burst-armer';
import { createCoverageRefresh, type CoverageRefresh } from './coverage-refresh';
import type { GuidanceView } from './guidance-view';
import { describeGuidanceFailure, describeStatus } from './status';

/** The page's clocks, so that a test can be the one that moves them. */
export interface Clock {
  now(): number;
  /** Before the next paint. */
  frame(run: () => void): void;
  later(run: () => void, ms: number): void;
}

export interface LoopPorts<Sample extends { orientation: Quat }> {
  core: {
    onMotion(): Promise<Result<CaptureGuidance>>;
    coverage(): Promise<Result<CoverageState>>;
  };
  /** What the sensor read since the last call, or why there is nothing. */
  drain(): Promise<Result<Sample[]>>;
  pushMotion(samples: Sample[]): void;
  /** Hands the core the picture as it is now, for the next tick. Only while a burst can use one. */
  pushFrame(): void;
  cameraTakenAway(): boolean;
  armer: Pick<BurstArmer, 'arm' | 'state' | 'heard' | 'over'>;
  view: GuidanceView;
  showAttitude(attitude: Quat): void;
  /** Which sensor is feeding the core, and why none is. */
  showSensor(lostReason: string): void;
  /** Draws the coverage map. */
  showCoverage(plan: CapturePlan, coverage: CoverageState): void;
  /** Says whether the photos taken so far are reaching the disk. */
  showPhotosKept(kept: boolean): void;
  /** Keeps the phone from locking itself, or lets it again. */
  keepScreenOn(on: boolean): void;
  /** Notes for Diagnostics what the core answered to a tick that failed. */
  failed(reason: string): void;
  /** The loop has stopped by itself. */
  ended(why: Ending): void;
  clock: Clock;
}

/** Every planned cell is captured, the camera was taken away, or the core stopped answering. */
export type Ending = 'done' | 'camera' | 'core';

export interface CaptureLoop {
  /** Starts ticking over a new session's plan, in place of whatever was ticking. */
  start(plan: CapturePlan): void;
  /** Ticks again over the plan it had, with what is known of its coverage. */
  goOn(): void;
  /** Captures no more. The photos taken so far still go to the disk. */
  stop(): void;
  running(): boolean;
  /** Whether photos are still on their way to the disk. Not where it refuses them: that has no end. */
  saving(): boolean;
  /** Whether the core stopped answering, which it does not come back from. */
  coreGone(): boolean;
  /** Takes the plan a fill grew. It appends cells and moves none (ADR 0086). */
  replan(plan: CapturePlan): void;
  /** Leads to this cell before the other open ones until it is captured, as the core does (ADR 0106). */
  leadTo(node: NodeId): void;
  /** Whether every planned cell is shot, and a core is there to add more. */
  canFill(): boolean;
  /** Arms a burst at the cell guidance last pointed at. */
  capture(): Promise<boolean>;
}

/** How long guidance may go unasked. Four calls a second, where a sample a frame would be sixty. */
const QUIET_MS = 250;
/** Refused coverage is asked for again after this. */
const COVERAGE_RETRY_MS = 1000;
/** One allocation can fail on a full phone and the next succeed. A core that is gone stays gone. */
const UNREACHED_LIMIT = 3;
/** How often a stopped capture asks whether a disk that refused its photos has room by now. */
const UNSAVED_RETRY_MS = 1000;

interface Run {
  plan: CapturePlan;
  readonly coverage: CoverageRefresh;
  /** The coverage the core last answered with, and the cells finished since. */
  covered: CoverageState | null;
  /** How many cells are done, which outlives `covered` while a grown plan waits for its own. */
  done: number;
  /** The last attitude the sensor gave. A tick without samples has nothing newer. */
  attitude: Quat | null;
  target: NodeId | null;
  /** The cells that were asked for again, also those captured since. */
  asked: Set<NodeId>;
  holding: number;
  /** Whether the last tick produced a pose. The markers are drawn relative to one. */
  aimed: boolean;
  /** Whether photos are waiting to be written, which the core does one a tick (ADR 0093). */
  saving: boolean;
  /** When guidance was last asked for, or null before the first time. */
  askedAtMs: number | null;
  /** Ticks in a row whose call never reached the core. */
  unreached: number;
}

export function createCaptureLoop<Sample extends { orientation: Quat }>(
  ports: LoopPorts<Sample>,
): CaptureLoop {
  const { core, armer, view, clock } = ports;
  let current: Run | null = null;
  let running = false;
  let coreGone = false;
  // A tick holds the ticket it was started with, and does nothing more once another has been taken:
  // two loops would drain one sensor between them.
  let ticket = 0;

  /** Those not captured since. All of them before the coverage is known, which says so. */
  const stillAsked = ({ asked, covered }: Run) =>
    [...asked].filter((node) => covered === null || covered.holes.includes(node));

  const markers = (run: Run) => {
    const { plan, covered, attitude, target } = run;
    if (!run.aimed || covered === null || attitude === null || target === null) return;
    view.markers({
      plan,
      coverage: covered,
      attitude,
      targetNode: target,
      holding: run.holding,
      asked: stillAsked(run),
    });
  };

  const goOn = (run: Run) => {
    running = true;
    ticket += 1;
    const mine = ticket;
    ports.keepScreenOn(true);
    view.begin();
    // Before anything is captured too: that is when the map tells you where to point.
    void run.coverage.refresh();
    clock.frame(() => {
      void step(run, mine);
    });
  };

  /**
   * Goes on asking the core until the last photos are on the disk: it writes them on these calls and on
   * no others (ADR 0093). They need no camera, no sensor, and no paint, which a page out of sight
   * does not get.
   */
  const saveTheRest = async (run: Run, mine: number): Promise<void> => {
    // The answer that says so can be one the stop did not wait for.
    run.saving = true;
    let missed = 0;
    while (missed < UNREACHED_LIMIT) {
      const asked = await core.onMotion().catch(() => null);
      if (mine !== ticket) return;
      const state = asked?.ok ? asked.value.saveState : null;
      run.saving = state === 'Saving';
      missed = state === null ? missed + 1 : 0;
      if (state !== null) ports.showPhotosKept(state !== 'NotSaving');
      if (state === 'Saved') return;
      if (state !== 'Saving') {
        await new Promise<void>((again) => {
          clock.later(again, UNSAVED_RETRY_MS);
        });
        if (mine !== ticket) return;
      }
    }
  };

  const stop = () => {
    if (!running) return;
    running = false;
    ticket += 1;
    ports.keepScreenOn(false);
    // No tick is coming that would finish a burst.
    armer.over();
    view.clear();
    if (current === null) return;
    current.aimed = false;
    if (!coreGone) void saveTheRest(current, ticket);
  };

  const end = (why: Ending) => {
    stop();
    ports.ended(why);
  };

  /** Asks the core for guidance and shows it, or says why there is none. */
  const guide = async (run: Run, mine: number): Promise<void> => {
    let unreached = false;
    // A failure in the worker arrives as a rejection: the worker is gone, or it had no memory for
    // the call's arguments.
    const guided = await core.onMotion().catch((cause: unknown): Result<CaptureGuidance> => {
      unreached = true;
      return {
        ok: false,
        status: {
          code: 'Internal',
          component: 'core worker',
          detail: cause instanceof Error ? cause.message : String(cause),
        },
      };
    });
    if (mine !== ticket) return;
    if (guided.ok) {
      const guidance = guided.value;
      run.aimed = true;
      run.unreached = 0;
      // A burst follows a dwell that was served, and a ring that emptied under it would say it was lost.
      run.holding = guidance.action === 'Firing' ? 1 : guidance.heldFraction;
      run.target = guidance.targetNode;
      run.saving = guidance.saveState === 'Saving';
      ports.showPhotosKept(guidance.saveState !== 'NotSaving');
      armer.heard(guidance);
      if (guidance.action === 'CellDone') {
        // Counted now, or the line that says so would leave it out: the core's answer comes later.
        if (run.covered !== null) {
          run.covered = withCaptured(run.covered, run.target);
          run.done = run.covered.nodesSatisfied;
        }
        void run.coverage.refresh();
      }
      const cells = run.plan.nodes;
      const cone = cells.find((cell) => cell.id === run.target)?.acceptanceConeDeg ?? 0;
      view.guide(guidance, cone, { nodesSatisfied: run.done, nodesTotal: cells.length }, stillAsked(run));
      // Not before the count agrees: a plan that a fill has grown can still wait for its coverage.
      if (guidance.action === 'SphereDone' && run.covered !== null && run.done >= cells.length) {
        end('done');
        return;
      }
      markers(run);
      // The dwell is the core's to count, so this tick is what presses the shutter (ADR 0043).
      if (guidance.action === 'Fire') void armer.arm(run.target);
      return;
    }
    if (unreached) {
      // The core never ran, so its burst is still in flight and still needs a frame on every tick.
      run.unreached += 1;
      if (run.unreached >= UNREACHED_LIMIT) {
        coreGone = true;
        view.write('the app stopped working');
        end('core');
        return;
      }
    } else {
      // The core disarms its burst before it fails a tick.
      run.unreached = 0;
      armer.over();
    }
    run.aimed = false;
    view.clear();
    view.say(describeGuidanceFailure(guided.status));
    ports.failed(describeStatus(guided.status));
    // The tick can have captured its cell before it failed, and no `CellDone` will say so.
    void run.coverage.refresh();
  };

  const step = async (run: Run, mine: number): Promise<void> => {
    if (mine !== ticket) return;
    if (ports.cameraTakenAway()) {
      // The `<video>` keeps its last picture after its track ends, so a burst armed now would file
      // copies of it.
      view.write('the camera was taken away');
      end('camera');
      // The last tick can have captured a cell.
      void run.coverage.refresh();
      return;
    }
    const drained = await ports.drain();
    if (mine !== ticket) return;
    const samples = drained.ok ? drained.value : [];
    if (samples.length > 0) {
      ports.pushMotion(samples);
      run.attitude = samples[samples.length - 1].orientation;
      ports.showAttitude(run.attitude);
    }
    // On every tick, because the source can change and a sensor can die in the middle of a session.
    ports.showSensor(drained.ok ? '' : drained.status.detail);
    if (run.coverage.isDue()) void run.coverage.refresh();

    const burst = armer.state();
    const bursting = burst.armed || burst.firing;
    if (bursting) {
      // Before the tick that uses it. A worker that is gone throws here, and the tick below says so.
      try {
        ports.pushFrame();
      } catch {
        // Counted with the tick's own failure.
      }
    }
    // Without a new sample guidance cannot have moved, so it is asked for only now and then, however
    // the samples stopped. A burst and the photos it leaves are the exceptions: they advance here.
    const now = clock.now();
    if (
      samples.length > 0 ||
      bursting ||
      run.saving ||
      run.askedAtMs === null ||
      now - run.askedAtMs > QUIET_MS
    ) {
      run.askedAtMs = now;
      await guide(run, mine);
      if (mine !== ticket) return;
    }
    clock.frame(() => {
      void step(run, mine);
    });
  };

  return {
    start(plan) {
      const run: Run = {
        plan,
        covered: null,
        done: 0,
        attitude: null,
        target: null,
        asked: new Set(),
        holding: 0,
        aimed: false,
        saving: false,
        askedAtMs: null,
        unreached: 0,
        coverage: createCoverageRefresh<CoverageState>({
          read: async () => {
            const state = await core.coverage().catch(() => null);
            return state?.ok ? state.value : null;
          },
          accept(state) {
            run.covered = state;
            run.done = state.nodesSatisfied;
            // The map whether or not the loop still runs, since a captured cell stays captured. The
            // markers look at that themselves.
            ports.showCoverage(run.plan, state);
            markers(run);
          },
          stopped: () => !running,
          now: () => clock.now(),
          later: (again, ms) => clock.later(again, ms),
          retryMs: COVERAGE_RETRY_MS,
        }),
      };
      current = run;
      goOn(run);
    },

    goOn() {
      if (current !== null) goOn(current);
    },

    stop,
    running: () => running,
    saving: () => !coreGone && current !== null && current.saving,
    coreGone: () => coreGone,

    replan(plan) {
      if (current === null) return;
      current.plan = plan;
      // The old coverage has the new cells in no hole, so they would read as captured.
      current.covered = null;
      void current.coverage.refresh();
    },

    leadTo(node) {
      current?.asked.add(node);
    },

    canFill: () =>
      !coreGone && current !== null && current.covered !== null && current.done >= current.plan.nodes.length,

    async capture() {
      if (current === null || current.target === null) return false;
      return armer.arm(current.target);
    },
  };
}
