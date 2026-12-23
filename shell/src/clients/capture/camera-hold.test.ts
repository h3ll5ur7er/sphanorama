import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import type { CameraOpening, LockReport } from '../../bridge/protocol';
import { createCameraHold } from './camera-hold';
import { fakeDevice, fakeStream, FakeTrack, held, LENS, ok, refused, settle } from './fakes';
import { LOCK_WRITE_TIMEOUT_MS } from './lock-writes';

const ALL: LockReport = { exposure: true, whiteBalance: true, focus: true };
const NONE: LockReport = { exposure: false, whiteBalance: false, focus: false };

function rig() {
  const camera = fakeDevice();
  const core = {
    camera: null as CameraOpening | null,
    locks: NONE,
    refreshed: [] as CameraOpening[],
    setCamera(opened: CameraOpening | null) {
      this.camera = opened;
    },
    refreshCamera(opened: CameraOpening) {
      this.refreshed.push(opened);
    },
    setLocks(held: LockReport) {
      this.locks = held;
    },
  };
  const screen = { stream: null as MediaStream | null, state: '', locks: '' };
  const hold = createCameraHold(camera.device, core, {
    show: (stream) => {
      screen.stream = stream;
    },
    state: (line) => {
      screen.state = line;
    },
    locks: (line) => {
      screen.locks = line;
    },
  });
  return { ...camera, core, screen, hold };
}

describe('the camera in hand', () => {
  it('tells the core what opened, and shows it', async () => {
    const { hold, core, screen, device } = rig();
    expect(hold.held()).toBe(false);
    expect((await hold.open()).ok).toBe(true);
    expect(hold.held()).toBe(true);
    expect(core.camera).toEqual(LENS);
    expect(screen.stream).toBe(device.stream());
    expect(screen.state).toBe('1280×960');
  });

  it('tells the core there is none when it would not open, and can take no lock', async () => {
    const { hold, core, screen, device } = rig();
    await hold.open();
    device.open = async () => refused('SensorPermissionDenied');
    expect((await hold.open()).ok).toBe(false);
    expect(core.camera).toBeNull();
    expect(screen.state).toBe('unavailable');
    expect(hold.lockable()).toEqual(NONE);
  });

  it('tells the core when the camera is taken away, and stops what is left of it', async () => {
    const { hold, core, screen, device } = rig();
    const [picture, other] = [new FakeTrack(), new FakeTrack()];
    device.open = async () => ok(LENS);
    device.stream = () => fakeStreamOf;
    const fakeStreamOf = fakeStream(picture, other);
    await hold.open();
    picture.lose();
    expect(hold.takenAway()).toBe(true);
    expect(hold.held()).toBe(false);
    // One live track keeps the camera light on.
    expect(other.readyState).toBe('ended');
    expect(core.camera).toBeNull();
    expect(screen.state).toBe('taken away');
  });

  it('is muted only while it is in hand', async () => {
    const { hold, track } = rig();
    expect(hold.muted()).toBe(false);
    await hold.open();
    expect(hold.muted()).toBe(false);
    track().muted = true;
    expect(hold.muted()).toBe(true);
    hold.close();
    expect(hold.muted()).toBe(false);
  });

  it('knows a camera that was dead when it arrived, before any event says so', async () => {
    const { hold, device, track } = rig();
    const open = device.open;
    device.open = async () => {
      const opened = await open();
      track().stop();
      return opened;
    };
    await hold.open();
    expect(hold.held()).toBe(false);
  });

  it('does not take the end of an old camera for the end of the new one', async () => {
    const { hold, core, tracks } = rig();
    await hold.open();
    await hold.open();
    tracks[0].lose();
    expect(hold.takenAway()).toBe(false);
    expect(hold.held()).toBe(true);
    expect(core.camera).toEqual(LENS);
  });

  it('switches off, says so to the core, and does not call that taken away', async () => {
    const { hold, core, screen, track } = rig();
    await hold.open();
    hold.close();
    expect(track().readyState).toBe('ended');
    expect(hold.held()).toBe(false);
    expect(hold.takenAway()).toBe(false);
    expect(core.camera).toBeNull();
    expect(screen.stream).toBeNull();
    expect(screen.state).toBe('off');
  });

  it('is still said to have been taken away after it is switched off', async () => {
    const { hold, screen, track } = rig();
    await hold.open();
    track().lose();
    hold.close();
    expect(screen.state).toBe('taken away');
    expect(hold.takenAway()).toBe(true);
  });

  it('holds nothing after an opening that was refused, whatever it held before', async () => {
    const { hold, screen, device } = rig();
    await hold.open();
    device.open = async () => refused('SensorPermissionDenied');
    await hold.open();
    expect(hold.current()).toBeNull();
    hold.close();
    expect(screen.state).toBe('unavailable');
  });
});

describe('the locks a burst gets', () => {
  it('reports what holds, and what the camera has become with it', async () => {
    // A pinned exposure can halve the frame rate, and the core paces the burst by it (ADR 0045).
    const { hold, core, screen, device } = rig();
    await hold.open();
    device.capabilities = () => ({ ...LENS, maxBurstFps: 15 });
    hold.confirm(ALL, ok({ ...ALL, exposure: false }));
    expect(core.locks).toEqual({ ...ALL, exposure: false });
    expect(core.refreshed).toEqual([{ ...LENS, maxBurstFps: 15 }]);
    expect(screen.locks).toBe('white balance · focus · exposure refused (offers manual)');
  });

  it('claims none for a camera that could not be asked', async () => {
    const { hold, core, screen } = rig();
    await hold.open();
    hold.confirm(ALL, refused('CameraUnavailable', 'no live camera track'));
    expect(core.locks).toEqual(NONE);
    expect(screen.locks).toBe('unknown — no live camera track');
  });
});

describe('the locks of the next camera', () => {
  it('do not wait for a write that the last camera never answered', async () => {
    const { hold, device, writes } = rig();
    await hold.open();
    const setLocks = device.setLocks;
    device.setLocks = () => new Promise(() => {});
    void hold.lock(ALL);
    await settle();
    device.setLocks = setLocks;
    hold.close();
    await hold.open();
    expect(await hold.lock(ALL)).toEqual({ answered: true, done: ok(ALL) });
    expect(writes).toEqual([ALL]);
  });

  it('are not touched by what was still waiting for the last one', async () => {
    const { hold, device, writes } = rig();
    await hold.open();
    const stuck = held<ReturnType<typeof ok<LockReport>>>();
    const setLocks = device.setLocks;
    device.setLocks = () => stuck.answer;
    void hold.lock(ALL);
    const release = hold.release();
    await settle();
    device.setLocks = setLocks;
    hold.close();
    await hold.open();
    await hold.lock(ALL);
    stuck.give(ok(ALL));
    await release;
    expect(writes, 'the late release would unlock a burst on the new camera').toEqual([ALL]);
  });
});

describe('the locks row after a release', () => {
  beforeEach(() => {
    vi.useFakeTimers();
  });
  afterEach(() => {
    vi.useRealTimers();
  });

  it('still names the locks that were given back', async () => {
    const { hold, core, screen, writes } = rig();
    await hold.open();
    hold.confirm(ALL, ok(ALL));
    hold.release();
    await settle();
    expect(screen.locks).toBe('exposure · white balance · focus · released');
    expect(core.locks).toEqual(NONE);
    expect(writes).toEqual([NONE]);
  });

  it('remembers them when the camera is closed before the release lands', async () => {
    // Ending a session does both, in this order.
    const { hold, screen, device } = rig();
    await hold.open();
    hold.confirm(ALL, ok(ALL));
    device.setLocks = async () => refused('CameraUnavailable', 'no live camera track');
    hold.release();
    hold.close();
    await settle();
    expect(screen.locks).toBe(
      'exposure · white balance · focus · the camera went before the locks could be given back',
    );
  });

  it('tells a camera that will not let go from one that went away', async () => {
    const { hold, screen, device } = rig();
    await hold.open();
    hold.record('focus');
    device.setLocks = async () => refused('Internal', 'the constraint failed');
    hold.release();
    await settle();
    expect(screen.locks).toBe('focus · release refused — the constraint failed');
  });

  it('does not claim a release that nothing has answered', async () => {
    const { hold, screen, device } = rig();
    await hold.open();
    hold.record('focus');
    device.setLocks = () => new Promise(() => {});
    hold.release();
    await vi.advanceTimersByTimeAsync(LOCK_WRITE_TIMEOUT_MS);
    expect(screen.locks).toBe('focus · release not answered');
  });

  it('says that nothing has run where nothing has', async () => {
    const { hold, screen } = rig();
    await hold.open();
    hold.release();
    await settle();
    expect(screen.locks).toBe('no burst has run yet');
  });
});
