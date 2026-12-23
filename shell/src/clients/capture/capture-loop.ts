/**
 * The capture loop: hand the core what the sensor read, ask it for guidance, and show the answer.
 *
 * A burst advances on these ticks and on nothing else (ADR 0018), so a tick that throws must not end
 * the loop, and a loop that ends has to say so.
 */
import type {
  CaptureGuidance, CapturePlan, CoverageState, NodeId, Quat, Result,
} from '../../../../contracts/ts/contracts';
import type { BurstArmer } from './burst-armer';
import { createCoverageRefresh, type CoverageRefresh } from './coverage-refresh';
import type { GuidanceView } from './guidance-view';
import { describeGuidanceFailure } from './status';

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
  /** Hands the core the picture as it is now. Only while a burst can use one: it is megabytes. */
  pushFrame(): void;
  cameraTakenAway(): boolean;
  armer: Pick<BurstArmer, 'arm' | 'state' | 'heard' | 'over'>;
  view: GuidanceView;
  showAttitude(attitude: Quat): void;
  /** Which sensor is feeding the core, and why none is. */
  showSensor(lostReason: string): void;
  /** Draws the coverage map. */
  showCoverage(plan: CapturePlan, coverage: CoverageState): void;
  stage(line: string): void;
  clock: Clock;
}

export interface CaptureLoop {
  /**
   * Starts ticking over a session's plan, in place of whatever was ticking. Without one there is no session, and the loop only keeps
   * the sensor's readout alive under the reason why.
   */
  start(plan: CapturePlan | null, motionRunning: boolean): void;
  /** Whether it has reached a state it does not come back from. */
  stopped(): boolean;
  /** Takes the plan a fill grew. It appends cells and moves none (ADR 0086). */
  replan(plan: CapturePlan): void;
  /** Whether every planned cell is shot and there is a guide to lead to what a fill adds. */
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

interface Run {
  /** Null where the loop started without a session. */
  plan: CapturePlan | null;
  readonly motionRunning: boolean;
  readonly coverage: CoverageRefresh;
  /** The coverage the map was last drawn from, which the markers share. */
  covered: CoverageState | null;
  /** How many cells are done, which outlives `covered` while a grown plan waits for its own. */
  done: number;
  /** The last attitude the sensor gave. A tick without samples has nothing newer. */
  attitude: Quat | null;
  target: NodeId | null;
  holding: number;
  /** Whether the last tick produced a pose. The markers are drawn relative to one. */
  aimed: boolean;
  stopped: boolean;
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
  // A tick holds the ticket it was started with, and does nothing more once another has been taken:
  // two loops would drain one sensor between them.
  let ticket = 0;

  const cells = (run: Run) => run.plan?.nodes.length ?? 0;

  const markers = (run: Run) => {
    const { plan, covered, attitude, target } = run;
    if (run.stopped || !run.aimed) return;
    if (plan === null || covered === null || attitude === null || target === null) return;
    view.markers({ plan, coverage: covered, attitude, targetNode: target, holding: run.holding });
  };

  const stop = (run: Run, line: string, stage: string) => {
    run.stopped = true;
    run.aimed = false;
    view.clear();
    view.write(line);
    ports.stage(stage);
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
          code: 'Internal', component: 'core worker',
          detail: cause instanceof Error ? cause.message : String(cause),
        },
      };
    });
    if (mine !== ticket) return;
    if (guided.ok) {
      const guidance = guided.value;
      run.aimed = true;
      run.unreached = 0;
      run.holding = guidance.heldFraction;
      run.target = guidance.targetNode;
      armer.heard(guidance.action);
      const cone = run.plan?.nodes.find((cell) => cell.id === run.target)?.acceptanceConeDeg ?? 0;
      view.guide(guidance, cone, { cells: run.done, of: cells(run) });
      markers(run);
      if (guidance.action === 'CellDone') void run.coverage.refresh();
      // The dwell is the core's to count, so this tick is what presses the shutter (ADR 0043).
      if (guidance.action === 'Fire') void armer.arm(run.target);
      return;
    }
    if (unreached) {
      // The core never ran, so its burst is still in flight and still needs a frame on every tick.
      run.unreached += 1;
      if (run.unreached >= UNREACHED_LIMIT) {
        stop(run, 'the core stopped answering',
             'the core stopped answering — reload to start again');
        return;
      }
    } else {
      // The core disarms its burst before it fails a tick.
      run.unreached = 0;
      armer.over();
    }
    run.aimed = false;
    view.clear();
    view.write(`guidance failed: ${describeGuidanceFailure(guided.status)}`);
    // The tick can have captured its cell before it failed, and no `CellDone` will say so.
    void run.coverage.refresh();
  };

  const step = async (run: Run, mine: number): Promise<void> => {
    if (mine !== ticket) return;
    // Not for a run without a plan, which can have had no camera from the start.
    if (run.plan !== null && ports.cameraTakenAway()) {
      // The `<video>` keeps its last picture after its track ends, so a burst armed now would file
      // copies of it.
      stop(run, 'the camera was taken away', 'the camera was taken away — reload to start again');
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
    if (run.motionRunning) ports.showSensor(drained.ok ? '' : drained.status.detail);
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
    // the samples stopped. A burst is the exception: it advances here.
    const now = clock.now();
    if (run.plan !== null && (samples.length > 0 || bursting || run.askedAtMs === null
                              || now - run.askedAtMs > QUIET_MS)) {
      run.askedAtMs = now;
      await guide(run, mine);
      if (run.stopped) return;
    }
    clock.frame(() => { void step(run, mine); });
  };

  return {
    start(plan, motionRunning) {
      const run: Run = {
        plan, motionRunning, covered: null, done: 0, attitude: null, target: null, holding: 0,
        aimed: true, stopped: false, askedAtMs: null, unreached: 0,
        coverage: createCoverageRefresh<CoverageState>({
          enabled: () => run.plan !== null,
          read: async () => {
            const state = await core.coverage().catch(() => null);
            return state !== null && state.ok ? state.value : null;
          },
          accept(state) {
            run.covered = state;
            run.done = state.nodesSatisfied;
            // The map whatever state the loop is in, since a captured cell stays captured. The
            // markers look at that themselves.
            if (run.plan !== null) ports.showCoverage(run.plan, state);
            markers(run);
          },
          stopped: () => run.stopped,
          now: () => clock.now(),
          later: (again, ms) => clock.later(again, ms),
          retryMs: COVERAGE_RETRY_MS,
        }),
      };
      current = run;
      armer.over();
      view.begin();
      // Before anything is captured too: that is when the map tells you where to point.
      void run.coverage.refresh();
      ticket += 1;
      const mine = ticket;
      clock.frame(() => { void step(run, mine); });
    },

    stopped: () => current?.stopped ?? true,

    replan(plan) {
      if (current === null || current.plan === null) return;
      current.plan = plan;
      // The old coverage has the new cells in no hole, so they would read as captured.
      current.covered = null;
      void current.coverage.refresh();
    },

    canFill: () => current !== null && !current.stopped && current.plan !== null
      && current.covered !== null && current.done >= cells(current),

    async capture() {
      if (current === null || current.target === null) return false;
      return armer.arm(current.target);
    },
  };
}
