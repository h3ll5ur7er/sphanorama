import { describe, expect, it } from 'vitest';
import type {
  CaptureGuidance,
  CapturePlan,
  CoverageState,
  GuidanceAction,
  NodeId,
  Quat,
  Result,
} from '../../../../contracts/ts/contracts';
import type { BurstState } from './burst-armer';
import { createCaptureLoop, type Ending } from './capture-loop';
import { covering, guidance, handClock, held, LEVEL, ok, planOf, refused, settle } from './fakes';

const PLAN = planOf(1, 2);
const SAMPLE = { orientation: LEVEL };
type Drained = Result<{ orientation: Quat }[]>;

function rig() {
  const clock = handClock();
  const seen = {
    /** What the loop did, in order, so that a test can say what came before what. */
    did: [] as string[],
    line: '',
    cleared: 0,
    kept: true,
    sensor: '',
    ended: [] as Ending[],
    map: null as { plan: CapturePlan; coverage: CoverageState } | null,
    markers: null as { coverage: CoverageState; targetNode: NodeId; holding: number } | null,
    progress: null as { nodesSatisfied: number; nodesTotal: number } | null,
    failed: '',
    /** The cells asked for again, as the line and the markers were told of them. */
    asked: { line: [] as readonly NodeId[], markers: [] as readonly NodeId[] },
    armedAt: [] as NodeId[],
    screenOn: false,
  };
  const state: BurstState = { arming: false, armed: false, firing: false };
  const world = {
    samples: [] as { orientation: Quat }[],
    lost: false,
    drained: null as Drained | Promise<Drained> | null,
    /** Answers `onMotion`, and is counted. */
    onMotion: async (): Promise<Result<CaptureGuidance>> => ok(guidance()),
    coverage: async (): Promise<Result<CoverageState>> => ok(covering(PLAN)),
    pushFrame: () => {},
    asked: 0,
  };
  const loop = createCaptureLoop<{ orientation: Quat }>({
    core: {
      onMotion: () => {
        world.asked += 1;
        seen.did.push('ask');
        return world.onMotion();
      },
      coverage: () => world.coverage(),
    },
    async drain() {
      if (world.drained !== null) return world.drained;
      const samples = world.samples;
      world.samples = [];
      return ok(samples);
    },
    pushMotion: () => {
      seen.did.push('motion');
    },
    pushFrame: () => {
      seen.did.push('frame');
      world.pushFrame();
    },
    cameraTakenAway: () => world.lost,
    armer: {
      arm: async (node) => {
        seen.armedAt.push(node);
        return true;
      },
      state: () => state,
      heard: ({ action }) => {
        state.firing = action === 'Firing';
        state.armed = false;
      },
      over: () => {
        state.firing = false;
        state.armed = false;
      },
    },
    view: {
      begin: () => {},
      say: (line) => {
        seen.line = line;
      },
      write: (line) => {
        seen.line = line;
      },
      guide: (said, _cone, progress, asked) => {
        seen.line = said.action;
        seen.progress = progress;
        seen.asked.line = asked;
      },
      markers: (sighted) => {
        seen.markers = sighted;
        seen.asked.markers = sighted.asked;
      },
      clear: () => {
        seen.cleared += 1;
        seen.markers = null;
      },
    },
    showAttitude: () => {},
    showSensor: (lost) => {
      seen.sensor = lost;
    },
    showCoverage: (plan, coverage) => {
      seen.map = { plan, coverage };
    },
    showPhotosKept: (kept) => {
      seen.kept = kept;
    },
    keepScreenOn: (on) => {
      seen.screenOn = on;
    },
    failed: (reason) => {
      seen.failed = reason;
    },
    ended: (why) => {
      seen.ended.push(why);
    },
    clock,
  });
  return {
    loop,
    clock,
    world,
    seen,
    state,
    says(action: GuidanceAction) {
      world.onMotion = async () => ok(guidance({ action }));
    },
    /** One reading from the sensor, and the paint that finds it. */
    async sample(ms = 16) {
      world.samples = [SAMPLE];
      await clock.paint(ms);
    },
  };
}

/** A worker that is gone, or that had no memory for the call: the call throws. */
const throws = async (): Promise<never> => {
  throw new Error('core could not allocate 64 bytes');
};

describe('what a tick does', () => {
  it('hands over what the sensor read before it asks where to go', async () => {
    const { loop, seen, sample } = rig();
    loop.start(PLAN);
    await sample();
    expect(seen.did).toEqual(['motion', 'ask']);
    expect(seen.line).toBe('Seek');
    expect(seen.markers?.targetNode).toBe(1);
  });

  it('draws the whole plan as holes before anything is captured', async () => {
    const { loop, seen } = rig();
    loop.start(PLAN);
    await settle();
    expect(seen.map?.coverage.holes).toHaveLength(2);
  });

  it('asks at once, and then only now and then while the sensor is quiet', async () => {
    // Without a reading the answer mostly cannot have moved, and each ask is a call into the core.
    const { loop, clock, world } = rig();
    loop.start(PLAN);
    await clock.paint();
    expect(world.asked).toBe(1);
    for (let i = 0; i < 10; i++) await clock.paint(16);
    expect(world.asked).toBe(1);
    await clock.paint(100);
    expect(world.asked).toBe(2);
  });

  it('ticks on every paint while a burst fills, each with a picture ready before it', async () => {
    // A burst advances on these ticks and nothing else, with the camera's locks on (ADR 0018).
    const { loop, clock, seen, says } = rig();
    loop.start(PLAN);
    says('Firing');
    await clock.paint();
    seen.did.length = 0;
    await clock.paint();
    await clock.paint();
    expect(seen.did).toEqual(['frame', 'ask', 'frame', 'ask']);
  });

  it('keeps the ring full while the burst it earned is taken', async () => {
    // The dwell is over by then, so the core says that nothing is being held.
    const { loop, world, seen, sample } = rig();
    loop.start(PLAN);
    for (const [action, heldFraction, drawn] of [
      ['HoldStill', 0.4, 0.4],
      ['Fire', 1, 1],
      ['Firing', 0, 1],
      ['TooFast', 0, 0],
    ] as const) {
      world.onMotion = async () => ok(guidance({ action, heldFraction }));
      await sample();
      expect(seen.markers?.holding, action).toBe(drawn);
    }
  });

  it('ticks on every paint while photos wait to be written', async () => {
    const { loop, clock, world } = rig();
    loop.start(PLAN);
    world.onMotion = async () => ok(guidance({ saveState: 'Saving' }));
    await clock.paint();
    await clock.paint();
    await clock.paint();
    expect(world.asked).toBe(3);
    world.onMotion = async () => ok(guidance());
    await clock.paint();
    await clock.paint();
    expect(world.asked).toBe(4);
  });

  it('says when photos are not reaching the disk, also on the tick that ends the sphere', async () => {
    const { loop, clock, seen, world } = rig();
    world.coverage = async () => ok(covering(PLAN, 1, 2));
    world.onMotion = async () => ok(guidance({ action: 'SphereDone', saveState: 'NotSaving' }));
    loop.start(PLAN);
    await clock.paint();
    expect(seen.ended).toEqual(['done']);
    expect(seen.kept).toBe(false);
  });

  it('takes no picture while nothing is being captured', async () => {
    const { loop, seen, sample } = rig();
    loop.start(PLAN);
    await sample();
    await sample();
    expect(seen.did).not.toContain('frame');
  });

  it('arms at the cell the core fired at', async () => {
    const { loop, world, seen, sample } = rig();
    loop.start(PLAN);
    world.onMotion = async () => ok(guidance({ action: 'Fire', targetNode: 2 as NodeId }));
    await sample();
    expect(seen.armedAt).toEqual([2]);
  });

  it('can be asked to capture only once it has somewhere to aim', async () => {
    const { loop, seen, sample } = rig();
    expect(await loop.capture()).toBe(false);
    loop.start(PLAN);
    expect(await loop.capture()).toBe(false);
    await sample();
    expect(await loop.capture()).toBe(true);
    expect(seen.armedAt).toEqual([1]);
  });

  it('says why no reading comes', async () => {
    const { loop, world, seen, clock } = rig();
    world.drained = refused('SensorUnavailable', 'no orientation events on this device');
    loop.start(PLAN);
    await clock.paint();
    expect(seen.sensor).toBe('no orientation events on this device');
  });
});

describe('starting again', () => {
  it('leaves one loop, however often it is started', async () => {
    // Two would drain one sensor between them, and each would see half of the turn.
    const { loop, seen, clock, sample } = rig();
    loop.start(PLAN);
    loop.start(PLAN);
    await sample();
    expect(clock.waiting()).toBe(1);
    expect(seen.did).toEqual(['motion', 'ask']);
    const grown = planOf(1, 2, 3);
    loop.start(grown);
    await sample();
    await sample();
    expect(clock.waiting()).toBe(1);
    expect(seen.progress?.nodesTotal).toBe(3);
  });

  it('drops what the old loop was still waiting for', async () => {
    const { loop, world, seen, state, clock, sample } = rig();
    const samples = held<Drained>();
    world.drained = samples.answer;
    loop.start(PLAN);
    await clock.paint();
    const answer = held<Result<CaptureGuidance>>();
    world.onMotion = () => answer.answer;
    world.drained = null;
    loop.start(PLAN);
    samples.give(ok([SAMPLE]));
    await settle();
    expect(seen.did).toEqual([]);
    await sample();
    world.onMotion = async () => ok(guidance({ action: 'HoldStill' }));
    loop.start(PLAN);
    await sample();
    answer.give(ok(guidance({ action: 'Firing', targetNode: 2 as NodeId })));
    await settle();
    expect(seen.line).toBe('HoldStill');
    expect(seen.markers?.targetNode).toBe(1);
    expect(state.firing).toBe(false);
  });
});

describe('stopping and going on', () => {
  it('ticks no more, and drops the burst that no tick would finish', async () => {
    const { loop, world, seen, state, says, clock, sample } = rig();
    loop.start(PLAN);
    says('Firing');
    await sample();
    loop.stop();
    expect(state.firing).toBe(false);
    expect(seen.markers).toBeNull();
    expect(loop.running()).toBe(false);
    await sample();
    await sample();
    // Once more after the stop, to hear that no photo is waiting.
    expect(world.asked).toBe(2);
    expect(clock.waiting()).toBe(0);
    expect(seen.ended).toEqual([]);
  });

  it('keeps the screen on while it captures, and at no other time', async () => {
    // Nobody touches the phone meanwhile, so it would lock itself in the middle of a sphere.
    const { loop, world, seen, sample } = rig();
    loop.start(PLAN);
    expect(seen.screenOn).toBe(true);
    loop.stop();
    expect(seen.screenOn).toBe(false);
    loop.goOn();
    expect(seen.screenOn).toBe(true);
    world.lost = true;
    await sample();
    expect(seen.ended).toEqual(['camera']);
    expect(seen.screenOn).toBe(false);
  });

  it('knows on the first tick what it had captured', async () => {
    const { loop, world, seen, clock, sample } = rig();
    world.coverage = async () => ok(covering(PLAN, 1));
    loop.start(PLAN);
    await sample();
    loop.stop();
    world.coverage = () => new Promise(() => {});
    loop.goOn();
    loop.goOn();
    await sample();
    expect(seen.progress).toEqual({ nodesSatisfied: 1, nodesTotal: 2 });
    expect(seen.markers).not.toBeNull();
    expect(clock.waiting()).toBe(1);
  });
});

describe('the photos that are still to be written when a capture stops', () => {
  /** Answers these one after another, and then that everything is saved. */
  const answering = (world: ReturnType<typeof rig>['world'], ...states: CaptureGuidance['saveState'][]) => {
    world.onMotion = async () => ok(guidance({ saveState: states.shift() ?? 'Saved' }));
  };

  it('go out without a paint, which a page out of sight does not get', async () => {
    const { loop, world, sample } = rig();
    loop.start(PLAN);
    answering(world, 'Saving', 'Saving', 'Saving', 'Saving');
    await sample();
    expect(loop.saving()).toBe(true);
    loop.stop();
    expect(loop.saving()).toBe(true);
    await settle();
    expect(world.asked).toBe(5);
    expect(loop.saving()).toBe(false);
  });

  it('are waited for from the stop on, before the core has said that there are any', async () => {
    const { loop, world, sample } = rig();
    loop.start(PLAN);
    await sample();
    expect(loop.saving()).toBe(false);
    answering(world);
    loop.stop();
    expect(loop.saving()).toBe(true);
    await settle();
    expect(loop.saving()).toBe(false);
  });

  it('are left to the capture where it goes on, whatever an older answer says', async () => {
    const { loop, world, seen, sample } = rig();
    loop.start(PLAN);
    await sample();
    const late = held<Result<CaptureGuidance>>();
    world.onMotion = () => late.answer;
    loop.stop();
    await settle();
    loop.goOn();
    const asked = world.asked;
    late.give(ok(guidance({ saveState: 'NotSaving' })));
    await settle();
    expect(seen.kept).toBe(true);
    expect(world.asked).toBe(asked);
  });

  it('go out where the cell finished on a tick that the stop did not wait for', async () => {
    const { loop, world, sample } = rig();
    loop.start(PLAN);
    const answer = held<Result<CaptureGuidance>>();
    world.onMotion = () => answer.answer;
    await sample();
    answering(world, 'Saving', 'Saving');
    loop.stop();
    answer.give(ok(guidance({ action: 'CellDone', saveState: 'Saving' })));
    await settle();
    expect(world.asked).toBe(4);
  });

  it('are offered to a full disk until it takes them, also after the last cell', async () => {
    const { loop, world, seen, clock, sample } = rig();
    world.coverage = async () => ok(covering(PLAN, 1, 2));
    world.onMotion = async () => ok(guidance({ action: 'SphereDone', saveState: 'NotSaving' }));
    loop.start(PLAN);
    await sample();
    expect(seen.ended).toEqual(['done']);
    expect(loop.saving(), 'a build must not wait for room on the disk').toBe(false);
    for (let i = 0; i < 20; i++) await clock.paint(1000);
    expect(world.asked).toBeGreaterThan(10);
    expect(seen.kept).toBe(false);
    answering(world);
    await clock.paint(1000);
    expect(seen.kept).toBe(true);
    const asked = world.asked;
    for (let i = 0; i < 5; i++) await clock.paint(1000);
    expect(world.asked).toBe(asked);
  });

  it('are asked about again after a tick that failed, and not for ever', async () => {
    const { loop, world, clock, sample } = rig();
    loop.start(PLAN);
    await sample();
    world.onMotion = async () => {
      answering(world, 'Saving');
      return refused('CameraUnavailable');
    };
    loop.stop();
    await settle();
    await clock.paint(1000);
    expect(world.asked).toBe(4);

    world.onMotion = throws;
    loop.goOn();
    loop.stop();
    for (let i = 0; i < 20; i++) await clock.paint(1000);
    expect(world.asked).toBe(7);
    expect(loop.saving()).toBe(false);
  });

  it('are left to the loop when the capture goes on', async () => {
    const { loop, world, seen, clock, sample } = rig();
    loop.start(PLAN);
    await sample();
    world.onMotion = async () => ok(guidance({ saveState: 'NotSaving' }));
    loop.stop();
    await settle();
    loop.goOn();
    seen.did.length = 0;
    await sample(1000);
    expect(seen.did).toEqual(['motion', 'ask']);
    expect(clock.waiting()).toBe(1);
  });
});

describe('coverage', () => {
  it('is read when a cell finishes, and fills its marker without another reading', async () => {
    const { loop, world, seen, says, sample } = rig();
    loop.start(PLAN);
    await sample();
    world.coverage = async () => ok(covering(PLAN, 1));
    says('CellDone');
    await sample();
    expect(seen.map?.coverage.nodesSatisfied).toBe(1);
    expect(seen.markers?.coverage.nodesSatisfied).toBe(1);
  });

  it('counts a cell on the tick that finishes it, and marks it, before the core is asked', async () => {
    const { loop, world, seen, clock, sample } = rig();
    loop.start(PLAN);
    await sample();
    world.coverage = () => new Promise(() => {});
    world.onMotion = async () => ok(guidance({ action: 'CellDone', targetNode: 2 as NodeId }));
    await sample();
    expect(seen.progress).toEqual({ nodesSatisfied: 1, nodesTotal: 2 });
    expect(seen.markers?.coverage.holes).toEqual([1]);

    // A cell shot a second time is one cell.
    await clock.paint(300);
    expect(seen.progress).toEqual({ nodesSatisfied: 1, nodesTotal: 2 });
  });

  it('that was refused is asked for again, on a phone with nothing else to say', async () => {
    const { loop, world, seen, clock } = rig();
    world.coverage = async () => refused('Internal');
    loop.start(PLAN);
    await clock.paint();
    world.coverage = async () => ok(covering(PLAN));
    await clock.paint(500);
    expect(seen.map).toBeNull();
    await clock.paint(600);
    expect(seen.map).not.toBeNull();
  });

  it('follows a plan a fill has grown, and draws no marker from the old one', async () => {
    const { loop, world, seen, clock, sample } = rig();
    world.coverage = async () => ok(covering(PLAN, 1, 2));
    loop.start(PLAN);
    await sample();
    expect(loop.canFill()).toBe(true);
    const grown = planOf(1, 2, 3);
    const answer = held<Result<CoverageState>>();
    world.coverage = () => answer.answer;
    loop.replan(grown);
    seen.markers = null;
    await sample();
    expect(seen.markers).toBeNull();
    expect(seen.progress).toEqual({ nodesSatisfied: 2, nodesTotal: 3 });
    expect(loop.canFill()).toBe(false);
    answer.give(ok(covering(grown, 1, 2)));
    await clock.paint();
    expect(seen.map?.plan).toBe(grown);
    expect(seen.markers).not.toBeNull();
  });

  it('leads back to a cell that was asked for again until it is captured', async () => {
    const { loop, world, seen, sample } = rig();
    world.coverage = async () => ok(covering(PLAN, 1));
    loop.start(PLAN);
    await sample();
    expect(seen.asked).toEqual({ line: [], markers: [] });

    const answer = held<Result<CoverageState>>();
    world.coverage = () => answer.answer;
    loop.leadTo(1 as NodeId);
    loop.replan(PLAN);
    await sample();
    expect(seen.asked.line, 'before the core has said that it is open').toEqual([1]);
    answer.give(ok(covering(PLAN)));
    await sample();
    await sample();
    expect(seen.asked).toEqual({ line: [1], markers: [1] });

    world.coverage = async () => ok(covering(PLAN, 1));
    world.onMotion = async () => ok(guidance({ action: 'CellDone' }));
    await sample();
    world.onMotion = async () => ok(guidance({ action: 'AlreadyCaptured' }));
    await sample();
    expect(seen.asked).toEqual({ line: [], markers: [] });

    world.coverage = async () => ok(covering(PLAN));
    loop.leadTo(1 as NodeId);
    loop.replan(PLAN);
    await sample();
    expect(seen.asked.line, 'asked for a second time').toEqual([1]);

    loop.start(PLAN);
    await sample();
    expect(seen.asked.line, 'another session was asked for nothing').toEqual([]);
  });

  it('allows a fill only once every planned cell is shot', async () => {
    const { loop, world, clock } = rig();
    expect(loop.canFill()).toBe(false);
    world.coverage = async () => ok(covering(PLAN, 1));
    loop.start(PLAN);
    await clock.paint();
    expect(loop.canFill()).toBe(false);
  });
});

describe('a tick that fails', () => {
  it('takes down what it drew, says so, and goes on', async () => {
    const { loop, world, seen, says, sample } = rig();
    loop.start(PLAN);
    await sample();
    world.onMotion = async () => refused('FailedPrecondition', 'no session');
    await sample();
    expect(seen.line).toBe('Something went wrong. Keep aiming to try again.');
    expect(seen.failed).toBe('FailedPrecondition — no session');
    expect(seen.markers).toBeNull();
    says('HoldStill');
    await sample();
    expect(seen.line).toBe('HoldStill');
    expect(seen.markers).not.toBeNull();
  });

  it('does not end the loop by throwing', async () => {
    const { loop, world, seen, says, sample } = rig();
    loop.start(PLAN);
    world.onMotion = throws;
    await sample();
    expect(seen.line).toMatch(/something went wrong/i);
    expect(seen.failed).toMatch(/could not allocate/);
    says('Seek');
    await sample();
    expect(seen.line).toBe('Seek');
  });

  it('keeps the burst going where the call never reached the core, and lets it go where it did', async () => {
    const { loop, world, state, says, clock, sample } = rig();
    loop.start(PLAN);
    says('Firing');
    await sample();
    world.onMotion = throws;
    await clock.paint();
    expect(state.firing).toBe(true);
    // The core disarms its burst before it fails a tick.
    world.onMotion = async () => refused('CameraUnavailable');
    await clock.paint();
    expect(state.firing).toBe(false);
  });

  it('still shows the cell it captured, and puts no marker back over the failure', async () => {
    const { loop, world, seen, sample } = rig();
    loop.start(PLAN);
    await sample();
    world.coverage = async () => ok(covering(PLAN, 1));
    world.onMotion = async () => refused('Internal', 'the locks would not come off');
    await sample();
    await settle();
    expect(seen.map?.coverage.nodesSatisfied).toBe(1);
    expect(seen.markers).toBeNull();
  });
});

describe('a loop that ends', () => {
  it('ends when three calls in a row never reach the core, and not before', async () => {
    const { loop, world, seen, clock, says, sample } = rig();
    world.coverage = async () => ok(covering(PLAN, 1, 2));
    loop.start(PLAN);
    for (let pair = 0; pair < 3; pair++) {
      world.onMotion = throws;
      await sample();
      await sample();
      says('Seek');
      await sample();
      expect(loop.running()).toBe(true);
    }
    expect(loop.canFill()).toBe(true);
    world.onMotion = throws;
    for (let i = 0; i < 3; i++) await sample();
    expect(loop.running()).toBe(false);
    expect(loop.coreGone()).toBe(true);
    expect(seen.ended).toEqual(['core']);
    expect(seen.markers).toBeNull();
    // A dead worker is not fed pictures for the life of the page.
    expect(clock.waiting()).toBe(0);
    expect(loop.canFill()).toBe(false);
  });

  it('ends when the camera is taken away, before another picture of the past is captured', async () => {
    const { loop, world, seen, says, clock, sample } = rig();
    loop.start(PLAN);
    says('Firing');
    await sample();
    seen.did.length = 0;
    world.lost = true;
    await sample();
    // No picture, only the question whether the photos are saved.
    expect(seen.did).toEqual(['ask']);
    expect(seen.line).toMatch(/taken away/);
    expect(seen.ended).toEqual(['camera']);
    expect(seen.markers).toBeNull();
    expect(loop.running()).toBe(false);
    expect(clock.waiting()).toBe(0);
  });

  it('still maps the cell whose burst finished as the camera went', async () => {
    const { loop, world, seen, says, sample } = rig();
    loop.start(PLAN);
    await sample();
    const answer = held<Result<CoverageState>>();
    world.coverage = () => answer.answer;
    says('CellDone');
    await sample();
    world.lost = true;
    await sample();
    answer.give(ok(covering(PLAN, 1)));
    await settle();
    expect(seen.map?.coverage.nodesSatisfied).toBe(1);
    expect(seen.markers).toBeNull();
  });

  it('ends when every cell is captured, and not before that is known', async () => {
    const { loop, world, seen, says, clock, sample } = rig();
    world.coverage = async () => ok(covering(PLAN, 2));
    loop.start(PLAN);
    says('SphereDone');
    await sample();
    await sample();
    expect(loop.running()).toBe(true);
    // The last cell's own word is enough, however long the core's count is on its way.
    world.coverage = () => new Promise(() => {});
    says('CellDone');
    await sample();
    says('SphereDone');
    await sample();
    expect(seen.ended).toEqual(['done']);
    expect(seen.line).toBe('SphereDone');
    expect(seen.markers).toBeNull();
    expect(clock.waiting()).toBe(0);
    // Which is when a fill has something to add to.
    expect(loop.canFill()).toBe(true);
  });

  it('survives a picture that could not be handed over', async () => {
    const { loop, world, says, sample } = rig();
    loop.start(PLAN);
    says('Firing');
    await sample();
    world.pushFrame = () => {
      throw new Error('the worker is gone');
    };
    await sample();
    await sample();
    expect(world.asked).toBe(3);
  });
});
