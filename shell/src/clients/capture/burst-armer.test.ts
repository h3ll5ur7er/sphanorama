import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import type { BurstSpec, CaptureGuidance, NodeId, Result } from '../../../../contracts/ts/contracts';
import type { LockReport } from '../../bridge/protocol';
import { createBurstArmer } from './burst-armer';
import { createCameraHold } from './camera-hold';
import { fakeDevice, guidance, held, LENS, ok, refused, settle } from './fakes';
import { LOCK_WRITE_TIMEOUT_MS } from './lock-writes';

const CELL = 7 as NodeId;
const ALL: LockReport = { exposure: true, whiteBalance: true, focus: true };
const NONE: LockReport = { exposure: false, whiteBalance: false, focus: false };

async function rig(lens = LENS) {
  const camera = fakeDevice();
  const open = camera.device.open;
  camera.device.open = async () => ((await open()).ok ? ok(lens) : refused('Internal'));
  const seen = {
    said: [] as string[],
    failed: '',
    locks: '',
    gone: false,
    /** Everything the core was told, in order. */
    core: [] as string[],
    armed: [] as BurstSpec[],
  };
  const hold = createCameraHold(
    camera.device,
    {
      setCamera: () => {},
      refreshCamera: () => {
        seen.core.push('refresh');
      },
      setLocks: (locks) => {
        seen.core.push(`locks ${Object.values(locks).filter(Boolean).length}`);
      },
    },
    {
      show: () => {},
      state: () => {},
      locks: (line) => {
        seen.locks = line;
      },
    },
  );
  await hold.open();
  const core = {
    arm: async (_node: NodeId, burst: BurstSpec): Promise<Result<void>> => {
      seen.core.push('arm');
      seen.armed.push(burst);
      return ok(undefined);
    },
  };
  const armer = createBurstArmer({
    camera: hold,
    arm: (node, burst) => core.arm(node, burst),
    coreGone: () => seen.gone,
    say: (line) => {
      seen.said.push(line);
    },
    failed: (reason) => {
      seen.failed = reason;
    },
  });
  return { ...camera, hold, core, armer, seen, last: () => seen.said[seen.said.length - 1] };
}

describe('arming a burst', () => {
  beforeEach(() => {
    vi.useFakeTimers();
  });
  afterEach(() => {
    vi.useRealTimers();
  });

  it('locks the camera and tells the core before it asks for the burst', async () => {
    const { armer, seen, writes } = await rig();
    expect(await armer.arm(CELL)).toBe(true);
    expect(writes).toEqual([ALL]);
    expect(seen.core).toEqual(['locks 3', 'refresh', 'arm']);
    expect(seen.armed[0]).toMatchObject({
      frameCount: 5,
      intervalMs: 80,
      settleMs: 150,
      lockExposure: true,
      lockWhiteBalance: true,
      lockFocus: true,
    });
    expect(armer.state()).toMatchObject({ arming: false, armed: true });
  });

  it('asks only for the locks this camera has', async () => {
    const { armer, seen, writes } = await rig({ ...LENS, supportsExposureLock: false });
    expect(await armer.arm(CELL)).toBe(true);
    expect(writes).toEqual([{ ...ALL, exposure: false }]);
    expect(seen.said).toEqual([]);
  });

  // The core refuses a burst that wants a lock it was not told of, so asking for one that the camera
  // turned down would leave such a camera without a single photo.
  it.each([
    ['exposure', 'exposure'],
    ['whiteBalance', 'white balance'],
    ['focus', 'focus'],
  ] as const)(
    'captures without the %s lock when the camera would not give it, and says so',
    async (lock, named) => {
      const { armer, seen, device, last } = await rig();
      device.setLocks = async () => ok({ ...ALL, [lock]: false });
      expect(await armer.arm(CELL)).toBe(true);
      expect(seen.armed[0]).toMatchObject({
        lockExposure: lock !== 'exposure',
        lockWhiteBalance: lock !== 'whiteBalance',
        lockFocus: lock !== 'focus',
      });
      expect(last()).toBe(`capturing without ${named} lock`);
    },
  );

  it('arms one burst at a time, and says so to the second', async () => {
    // Applying the locks again would meter a burst that is running, which nothing could see later.
    const { armer, writes, last } = await rig();
    const first = armer.arm(CELL);
    expect(await armer.arm(CELL)).toBe(false);
    expect(last()).toMatch(/still arming that cell/);
    expect(await first).toBe(true);
    // And not while it fills either.
    expect(await armer.arm(CELL)).toBe(false);
    armer.heard(guidance({ action: 'Firing' }));
    expect(await armer.arm(CELL)).toBe(false);
    expect(writes).toHaveLength(1);
    armer.heard(guidance({ action: 'CellDone' }));
    expect(await armer.arm(CELL)).toBe(true);
  });

  it('keeps a burst that was just armed through a tick that was already on its way', async () => {
    const { armer } = await rig();
    await armer.arm(CELL);
    armer.heard(guidance({ action: 'Seek' }));
    expect(armer.state().armed).toBe(true);
    armer.heard(guidance({ action: 'Firing' }));
    expect(armer.state()).toMatchObject({ armed: false, firing: true });
  });

  it('gives back the locks that the core could not, once at a time', async () => {
    const { armer, device, writes } = await rig();
    await armer.arm(CELL);
    const real = device.setLocks;
    const slow = held<void>();
    device.setLocks = async (wanted) => {
      await slow.answer;
      return real(wanted);
    };
    const stuck = guidance({ action: 'CellDone', cameraStillLocked: true });
    armer.heard(stuck);
    armer.heard(stuck);
    await settle();
    slow.give(undefined);
    await settle();
    expect(writes).toEqual([ALL, NONE]);
    armer.heard(stuck);
    await settle();
    expect(writes).toEqual([ALL, NONE, NONE]);
  });

  it('leaves the locks alone that the next burst needs', async () => {
    const { armer, core, writes } = await rig();
    const stuck = (action: CaptureGuidance['action']) =>
      armer.heard(guidance({ action, cameraStillLocked: true }));
    const answer = held<Result<void>>();
    core.arm = () => answer.answer;
    const arming = armer.arm(CELL);
    stuck('Seek');
    await settle();
    answer.give(ok(undefined));
    await arming;
    stuck('Seek');
    stuck('Firing');
    await settle();
    expect(writes).toEqual([ALL]);
  });

  it('gives the locks back when the core refuses, and keeps why for Diagnostics', async () => {
    const { armer, core, seen, writes, last } = await rig();
    core.arm = async () => refused('FailedPrecondition', 'the camera is not aimed at that cell');
    expect(await armer.arm(CELL)).toBe(false);
    await settle();
    expect(last()).toMatch(/could not capture that cell.*try again/);
    expect(seen.failed).toBe('FailedPrecondition — the camera is not aimed at that cell');
    expect(writes).toEqual([ALL, NONE]);
    expect(seen.core[seen.core.length - 1]).toBe('locks 0');
    expect(seen.locks).toBe('exposure · white balance · focus · released');
    expect(armer.state()).toEqual({ arming: false, armed: false, firing: false });
  });

  it('refuses at once over a camera or a core that is gone', async () => {
    const taken = await rig();
    taken.track().lose();
    expect(await taken.armer.arm(CELL)).toBe(false);
    expect(taken.last()).toMatch(/taken away/);

    const closed = await rig();
    closed.hold.close();
    expect(await closed.armer.arm(CELL)).toBe(false);
    expect(closed.last()).toMatch(/closed/);

    const gone = await rig();
    gone.seen.gone = true;
    expect(await gone.armer.arm(CELL)).toBe(false);
    expect(gone.last()).toMatch(/reload to go on/);

    // The picture on the screen is an old one, and a burst would keep it five times.
    const muted = await rig();
    muted.track().muted = true;
    expect(await muted.armer.arm(CELL)).toBe(false);
    expect(muted.last()).toMatch(/no picture is coming from the camera/);

    for (const { writes, seen } of [taken, closed, gone, muted]) {
      expect(writes).toEqual([]);
      expect(seen.armed).toEqual([]);
    }
  });
});

describe('an arm whose camera or core goes while it waits', () => {
  beforeEach(() => {
    vi.useFakeTimers();
  });
  afterEach(() => {
    vi.useRealTimers();
  });

  /** An arm waiting for the camera to answer the lock request. */
  const parkedOnTheLocks = async () => {
    const made = await rig();
    const answer = held<Result<LockReport>>();
    const setLocks = made.device.setLocks;
    let first = true;
    made.device.setLocks = (wanted) => {
      if (!first) return setLocks(wanted);
      first = false;
      return answer.answer;
    };
    const arming = made.armer.arm(CELL);
    await settle();
    return { ...made, arming, answer: () => answer.give(ok(ALL)) };
  };

  /** An arm waiting for the core to take the burst, with the locks on. */
  const parkedInTheCore = async () => {
    const made = await rig();
    const answer = held<Result<void>>();
    made.core.arm = () => answer.answer;
    const arming = made.armer.arm(CELL);
    await settle();
    return { ...made, arming, ...answer };
  };

  it('arms on the next camera after two arms that the old one never answered', async () => {
    const { armer, device, hold, track, seen } = await rig();
    const setLocks = device.setLocks;
    device.setLocks = () => new Promise(() => {});
    void armer.arm(CELL);
    await vi.advanceTimersByTimeAsync(LOCK_WRITE_TIMEOUT_MS);
    void armer.arm(CELL);
    await settle();
    track().lose();
    device.setLocks = setLocks;
    await hold.open();
    await vi.advanceTimersByTimeAsync(3 * LOCK_WRITE_TIMEOUT_MS);
    expect(armer.state().arming).toBe(false);
    expect(await armer.arm(CELL)).toBe(true);
    expect(seen.armed).toHaveLength(1);
  });

  it('arms nothing over a camera taken away while it was asked for its locks', async () => {
    const { arming, answer, track, seen, last } = await parkedOnTheLocks();
    track().lose();
    answer();
    expect(await arming).toBe(false);
    await settle();
    expect(seen.armed).toEqual([]);
    expect(last()).toMatch(/taken away/);
    expect(seen.locks).toMatch(/^the camera was taken away mid-arm/);
  });

  it('arms nothing on a camera that stopped sending pictures meanwhile, and lets it go', async () => {
    const { arming, answer, track, seen, writes, last, armer } = await parkedOnTheLocks();
    track().muted = true;
    answer();
    expect(await arming).toBe(false);
    await settle();
    expect(seen.armed).toEqual([]);
    expect(last()).toMatch(/no picture is coming from the camera/);
    expect(writes).toEqual([NONE]);
    expect(seen.locks).toBe('the camera sent no picture mid-arm · released');
    // It is the same camera when the picture is back.
    track().muted = false;
    expect(await armer.arm(CELL)).toBe(true);
  });

  it('leaves a burst that the core has to the next tick, when the picture stops', async () => {
    // It ends for want of a frame then, and gives its own locks back.
    const { arming, give, track, writes, armer } = await parkedInTheCore();
    track().muted = true;
    give(ok(undefined));
    expect(await arming).toBe(true);
    expect(armer.state().armed).toBe(true);
    expect(writes).toEqual([ALL]);
  });

  it('does not hand the core back a camera it closed', async () => {
    // With one, the next session would be planned for a lens nobody measured (ADR 0045).
    const { arming, answer, hold, seen, last } = await parkedOnTheLocks();
    hold.close();
    answer();
    expect(await arming).toBe(false);
    expect(seen.core).toEqual(['locks 0']);
    expect(last()).toMatch(/closed/);
    expect(seen.locks).toBe('the camera was closed mid-arm');
  });

  it('does not give the locks of one camera to the next', async () => {
    // As when the page is hidden and shown again before the first one has answered.
    const { arming, answer, hold, seen } = await parkedOnTheLocks();
    hold.close();
    await hold.open();
    answer();
    expect(await arming).toBe(false);
    expect(seen.armed).toEqual([]);
    expect(seen.core).toEqual(['locks 0']);
  });

  it('arms nothing on a camera that did not answer, which could change in the middle of a burst', async () => {
    const { arming, answer, seen, writes, last } = await parkedOnTheLocks();
    await vi.advanceTimersByTimeAsync(LOCK_WRITE_TIMEOUT_MS);
    expect(await arming).toBe(false);
    expect(seen.armed).toEqual([]);
    expect(last()).toMatch(/not answering/);
    expect(seen.locks).toBe('the camera did not answer the lock request');
    // The write lands after all, and the release that was queued behind it undoes it.
    answer();
    await settle();
    expect(writes).toEqual([NONE]);
    expect(seen.locks).toBe('the camera did not answer the lock request · released');
  });

  it('has the camera going as its last word, and not what it would have said of the burst', async () => {
    const { arming, give, track, last } = await parkedInTheCore();
    track().lose();
    give(refused('FailedPrecondition', 'the camera is not aimed at that cell'));
    expect(await arming).toBe(false);
    expect(last()).toBe('the camera was taken away — not capturing');
  });

  it('gives the camera its locks back when the core stops, since no tick will', async () => {
    const { arming, give, seen, writes, last } = await parkedInTheCore();
    seen.gone = true;
    give(ok(undefined));
    expect(await arming).toBe(false);
    await settle();
    expect(writes).toEqual([ALL, NONE]);
    expect(seen.locks).toMatch(/released$/);
    expect(last()).toMatch(/reload to go on/);
  });

  it('says that the core stopped, rather than what the call threw', async () => {
    const { arming, fail, seen, last } = await parkedInTheCore();
    seen.gone = true;
    fail(new Error('core could not allocate 96 bytes'));
    expect(await arming).toBe(false);
    expect(last()).toMatch(/reload to go on/);
  });

  it('can arm again after a call that threw, while the core goes on', async () => {
    const { arming, fail, armer, core, seen, last } = await parkedInTheCore();
    fail(new Error('core could not allocate 96 bytes'));
    expect(await arming).toBe(false);
    expect(last()).toMatch(/could not capture that cell/);
    expect(seen.failed).toMatch(/could not allocate/);
    core.arm = async () => ok(undefined);
    expect(await armer.arm(CELL)).toBe(true);
  });
});
