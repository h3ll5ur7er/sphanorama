// The motion adapter's job is to turn a hostile, inconsistent browser API into the contract the
// core declares. What is worth testing is exactly that translation — never that DeviceOrientation
// works, which would be testing the browser.
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { createMotionSensorAccess } from './motion';
import { quaternionFromDeviceOrientation, quaternionFromSensorReading } from './orientation';

interface FakeWindow {
  DeviceOrientationEvent?: unknown;
  DeviceMotionEvent?: unknown;
  AbsoluteOrientationSensor?: unknown;
  screen?: unknown;
  addEventListener: ReturnType<typeof vi.fn>;
  removeEventListener: ReturnType<typeof vi.fn>;
}

/**
 * A phone's window: it answers an orientation listener with a reading at once. `silent` is a laptop's,
 * which has the same constructors and never sends anything.
 */
function fakeWindow(overrides: Partial<FakeWindow> = {}, { silent = false } = {}): FakeWindow {
  return {
    DeviceOrientationEvent: class {},
    DeviceMotionEvent: class {},
    addEventListener: vi.fn((type: string, listener: (event: unknown) => void) => {
      if (type !== 'deviceorientation' || silent) return;
      queueMicrotask(() => listener({ alpha: 0, beta: 0, gamma: 0, timeStamp: 0 }));
    }),
    removeEventListener: vi.fn(),
    ...overrides,
  } as FakeWindow;
}

/** Starts, and leaves the buffer as empty as a test expects to find it. */
async function begin(access: ReturnType<typeof createMotionSensorAccess>) {
  const started = await access.start(60);
  await access.drain(512);
  return started;
}

function listenerFor(host: FakeWindow, type: string) {
  const call = host.addEventListener.mock.calls.find((args) => args[0] === type);
  return call?.[1] as ((event: unknown) => void) | undefined;
}

/**
 * A stand-in for AbsoluteOrientationSensor with its readings under the test's control, apart from
 * the first one: that comes as soon as it is started, unless it is `silent`.
 *
 * The Generic Sensor API delivers by mutating the sensor and firing an event, which is unusual
 * enough that a fake shaped like the real thing is the only way to be sure the adapter reads it
 * at the right moment.
 */
function fakeSensor({ silent = false } = {}) {
  const listeners = new Map<string, () => void>();
  const sensor = {
    quaternion: null as number[] | null,
    timestamp: null as number | null,
    started: false,
    stopped: false,
    addEventListener(type: string, callback: () => void) { listeners.set(type, callback); },
    start() {
      this.started = true;
      if (!silent) queueMicrotask(() => this.emitReading([0, 0, 0, 1], 0));
    },
    stop() { this.stopped = true; },
    emitReading(quaternion: number[], timestamp: number) {
      this.quaternion = quaternion;
      this.timestamp = timestamp;
      listeners.get('reading')?.();
    },
    emitError() { listeners.get('error')?.(); },
  };
  const constructed: { frequency?: number; referenceFrame?: string }[] = [];
  const ctor = function (this: unknown, options: { frequency?: number; referenceFrame?: string }) {
    constructed.push(options);
    return sensor;
  } as unknown as new (options: unknown) => typeof sensor;
  return { sensor, ctor, constructed };
}

/** The reading a level phone held in landscape produces: alpha 90, beta 0, gamma -90. */
const LANDSCAPE_LEVEL: [number, number, number] = [90, 0, -90];
const landscapeReading = [0.5, -0.5, 0.5, 0.5];

describe('capability detection', () => {
  it('reports OrientationOnly when only orientation is available', async () => {
    const access = createMotionSensorAccess(
      fakeWindow({ DeviceMotionEvent: undefined }) as never);
    await expect(access.capabilities()).resolves.toEqual({ ok: true, value: 'OrientationOnly' });
  });

  it('reports None rather than failing when the device has no motion sensors', async () => {
    // An answer and not an error: the core refuses the session for it, and says why (ADR 0044).
    const access = createMotionSensorAccess(
      fakeWindow({ DeviceOrientationEvent: undefined, DeviceMotionEvent: undefined }) as never);
    await expect(access.capabilities()).resolves.toEqual({ ok: true, value: 'None' });
  });
});

describe('permission', () => {
  it('asks for permission where the platform requires it', async () => {
    // iOS gates motion behind an explicit grant that must follow a user gesture.
    const requestPermission = vi.fn().mockResolvedValue('granted');
    const win = fakeWindow({ DeviceOrientationEvent: { requestPermission } });
    const access = createMotionSensorAccess(win as never);
    await expect(access.start(60)).resolves.toEqual({ ok: true, value: undefined });
    expect(requestPermission).toHaveBeenCalled();
  });

  it('maps a declined grant onto SensorPermissionDenied', async () => {
    const requestPermission = vi.fn().mockResolvedValue('denied');
    const access = createMotionSensorAccess(
      fakeWindow({ DeviceOrientationEvent: { requestPermission } }) as never);
    const result = await access.start(60);
    expect(result.ok).toBe(false);
    if (!result.ok) expect(result.status.code).toBe('SensorPermissionDenied');
  });

  it('maps a rejected permission call onto SensorPermissionDenied too', async () => {
    // Safari rejects rather than resolving "denied" when the call is not user-initiated, and the
    // capture client has to react the same way to both.
    const requestPermission = vi.fn().mockRejectedValue(new Error('not user initiated'));
    const access = createMotionSensorAccess(
      fakeWindow({ DeviceOrientationEvent: { requestPermission } }) as never);
    const result = await access.start(60);
    expect(result.ok).toBe(false);
    if (!result.ok) expect(result.status.code).toBe('SensorPermissionDenied');
  });

  it('starts without asking on platforms that do not gate motion', async () => {
    const win = fakeWindow();
    const access = createMotionSensorAccess(win as never);
    await expect(access.start(60)).resolves.toEqual({ ok: true, value: undefined });
    expect(win.addEventListener).toHaveBeenCalledWith('deviceorientation', expect.any(Function));
  });

  it('refuses to start when there are no sensors to start', async () => {
    const access = createMotionSensorAccess(
      fakeWindow({ DeviceOrientationEvent: undefined, DeviceMotionEvent: undefined }) as never);
    const result = await access.start(60);
    expect(result.ok).toBe(false);
    if (!result.ok) expect(result.status.code).toBe('SensorUnavailable');
  });

  it('rejects a nonsense sample rate', async () => {
    const access = createMotionSensorAccess(fakeWindow() as never);
    const result = await access.start(0);
    expect(result.ok).toBe(false);
    if (!result.ok) expect(result.status.code).toBe('InvalidArgument');
  });
});

describe('waiting for the first reading', () => {
  // A laptop has every constructor a phone has, so only a reading tells the two apart.
  const pastTheDeadline = 2_500;
  const reading = { alpha: 10, beta: 20, gamma: 30, timeStamp: 5 };

  beforeEach(() => { vi.useFakeTimers(); });
  afterEach(() => { vi.useRealTimers(); });

  /** What a start has answered so far, or null while it is still waiting. */
  function answerOf(starting: ReturnType<ReturnType<typeof createMotionSensorAccess>['start']>) {
    const seen: { code: string | null } = { code: null };
    void starting.then((started) => { seen.code = started.ok ? 'Ok' : started.status.code; });
    return seen;
  }

  it('answers once the orientation event has carried an attitude, and keeps that sample', async () => {
    const host = fakeWindow({}, { silent: true });
    const access = createMotionSensorAccess(host as never);
    const answer = answerOf(access.start(60));

    await vi.advanceTimersByTimeAsync(1_000);
    expect(answer.code, 'a start was reported before anything had been measured').toBeNull();
    listenerFor(host, 'deviceorientation')!(reading);
    await vi.advanceTimersByTimeAsync(0);
    expect(answer.code).toBe('Ok');

    // And the deadline goes with the wait: a session that is running is not stopped by it.
    await vi.advanceTimersByTimeAsync(pastTheDeadline);
    expect(access.source()).toBe('DeviceOrientation');
    const drained = await access.drain(8);
    expect(drained.ok && drained.value.map((sample) => sample.timestampNs)).toEqual([5_000_000]);
  });

  it('answers once the quaternion sensor has carried one', async () => {
    const { sensor, ctor } = fakeSensor({ silent: true });
    const access = createMotionSensorAccess(fakeWindow({ AbsoluteOrientationSensor: ctor }) as never);
    const answer = answerOf(access.start(60));

    await vi.advanceTimersByTimeAsync(1_000);
    expect(answer.code).toBeNull();
    sensor.emitReading(landscapeReading, 4);
    await vi.advanceTimersByTimeAsync(0);
    expect(answer.code).toBe('Ok');
    expect(access.source()).toBe('AbsoluteOrientationSensor');
  });

  it('says there is no sensor when only empty events come, and lets go of everything', async () => {
    const host = fakeWindow({}, { silent: true });
    const access = createMotionSensorAccess(host as never);
    const answer = answerOf(access.start(60));
    await vi.advanceTimersByTimeAsync(0);
    const listener = listenerFor(host, 'deviceorientation')!;
    listener({ alpha: null, beta: null, gamma: null, timeStamp: 1 });

    await vi.advanceTimersByTimeAsync(pastTheDeadline);
    expect(answer.code).toBe('SensorUnavailable');
    expect(access.source()).toBe('none');
    expect(host.removeEventListener).toHaveBeenCalledWith('deviceorientation', listener);
    expect(host.removeEventListener).toHaveBeenCalledWith(
      'devicemotion', listenerFor(host, 'devicemotion'));
  });

  it('gives a sensor that starts and stays silent no longer than that', async () => {
    const { sensor, ctor } = fakeSensor({ silent: true });
    const access = createMotionSensorAccess(fakeWindow({ AbsoluteOrientationSensor: ctor }) as never);
    const answer = answerOf(access.start(60));

    await vi.advanceTimersByTimeAsync(pastTheDeadline);
    expect(answer.code).toBe('SensorUnavailable');
    expect(sensor.stopped).toBe(true);
  });

  it('holds the fallback to the same deadline', async () => {
    const { sensor, ctor } = fakeSensor({ silent: true });
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor }, { silent: true });
    const access = createMotionSensorAccess(host as never);
    const answer = answerOf(access.start(60));
    await vi.advanceTimersByTimeAsync(1_900);
    sensor.emitError();
    expect(access.source()).toBe('DeviceOrientation');
    expect(answer.code).toBeNull();

    await vi.advanceTimersByTimeAsync(600);
    expect(answer.code).toBe('SensorUnavailable');
    expect(access.source()).toBe('none');
  });

  it('does not wait out the deadline when nothing is left to listen to', async () => {
    const { sensor, ctor } = fakeSensor({ silent: true });
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor, DeviceOrientationEvent: undefined });
    const access = createMotionSensorAccess(host as never);
    const starting = access.start(60);
    await vi.advanceTimersByTimeAsync(0);
    sensor.emitError();

    const started = await starting;
    expect(started.ok).toBe(false);
    if (!started.ok) {
      expect(started.status.code).toBe('SensorUnavailable');
      expect(started.status.detail).toMatch(/orientation events/i);
    }
  });

  it('does not count the time a person takes over the question', async () => {
    let grant: (answer: string) => void = () => {};
    const requestPermission = () => new Promise<string>((resolve) => { grant = resolve; });
    const host = fakeWindow({ DeviceOrientationEvent: { requestPermission } });
    const access = createMotionSensorAccess(host as never);
    const answer = answerOf(access.start(60));

    await vi.advanceTimersByTimeAsync(30_000);
    expect(answer.code).toBeNull();
    grant('granted');
    await vi.advanceTimersByTimeAsync(0);
    expect(answer.code).toBe('Ok');
  });

  it('answers a start that is stopped while it waits, and leaves nothing running', async () => {
    const host = fakeWindow({}, { silent: true });
    const access = createMotionSensorAccess(host as never);
    const answer = answerOf(access.start(60));
    await vi.advanceTimersByTimeAsync(0);
    const listener = listenerFor(host, 'deviceorientation')!;

    await access.stop();
    await vi.advanceTimersByTimeAsync(0);
    expect(answer.code).toBe('Cancelled');
    expect(access.source()).toBe('none');
    expect(host.removeEventListener).toHaveBeenCalledWith('deviceorientation', listener);
  });

  it('does not begin listening for a start that was stopped during the question', async () => {
    let grant: (answer: string) => void = () => {};
    const answered = new Promise<string>((resolve) => { grant = resolve; });
    const requestPermission = () => answered;
    const host = fakeWindow({
      DeviceOrientationEvent: { requestPermission }, DeviceMotionEvent: { requestPermission },
    });
    const access = createMotionSensorAccess(host as never);
    const answer = answerOf(access.start(60));
    await access.stop();
    grant('granted');
    await vi.advanceTimersByTimeAsync(0);

    expect(answer.code).toBe('Cancelled');
    expect(host.addEventListener).not.toHaveBeenCalled();
  });

  it('does not begin listening for rates once it was stopped', async () => {
    let grant: (answer: string) => void = () => {};
    const requestPermission = () => new Promise<string>((resolve) => { grant = resolve; });
    const host = fakeWindow({ DeviceMotionEvent: { requestPermission } });
    const access = createMotionSensorAccess(host as never);
    expect((await access.start(60)).ok, 'the question about rates held up the start').toBe(true);
    await access.stop();
    grant('granted');
    await vi.advanceTimersByTimeAsync(0);

    expect(listenerFor(host, 'devicemotion')).toBeUndefined();
  });

  it('gives the sensor to the last start, and lets the one it replaced go', async () => {
    const host = fakeWindow({}, { silent: true });
    const access = createMotionSensorAccess(host as never);
    const replaced = answerOf(access.start(60));
    await vi.advanceTimersByTimeAsync(1_500);
    const last = answerOf(access.start(60));
    // Past the first start's deadline and before the second's.
    await vi.advanceTimersByTimeAsync(1_000);
    expect(replaced.code).toBe('Cancelled');
    expect(access.source()).toBe('DeviceOrientation');

    host.addEventListener.mock.calls.filter(([type]) => type === 'deviceorientation')
      .at(-1)![1](reading);
    await vi.advanceTimersByTimeAsync(0);
    expect(last.code).toBe('Ok');
  });
});

describe('a browser with both the quaternion sensor and a permission to ask for', () => {
  // Chrome, since it began asking. A sensor started without the permission fails and stays failed,
  // and the question is only taken during the press.
  function gated(answer: Promise<string>) {
    const asked: string[] = [];
    const { sensor, ctor, constructed } = fakeSensor();
    const host = fakeWindow({
      AbsoluteOrientationSensor: ctor,
      DeviceOrientationEvent: {
        requestPermission: () => { asked.push('orientation'); return answer; },
      },
      DeviceMotionEvent: { requestPermission: () => { asked.push('motion'); return answer; } },
    });
    return { access: createMotionSensorAccess(host as never), asked, constructed, sensor, host };
  }

  it('asks both questions during the press, and starts the sensor on the answer', async () => {
    let grant: (answer: string) => void = () => {};
    const { access, asked, constructed } = gated(new Promise((resolve) => { grant = resolve; }));
    const starting = access.start(60);
    expect([...asked].sort()).toEqual(['motion', 'orientation']);

    await Promise.resolve();
    expect(constructed, 'the sensor was started before it was allowed').toHaveLength(0);
    grant('granted');
    expect((await starting).ok).toBe(true);
    expect(access.source()).toBe('AbsoluteOrientationSensor');
  });

  it('says so when the answer is no, and starts nothing', async () => {
    const { access, constructed, host } = gated(Promise.resolve('denied'));
    const started = await access.start(60);
    expect(started.ok).toBe(false);
    if (!started.ok) expect(started.status.code).toBe('SensorPermissionDenied');
    expect(constructed).toHaveLength(0);
    expect(host.addEventListener).not.toHaveBeenCalled();
  });

  it('does not ask again when the sensor dies and the event takes over', async () => {
    const { access, asked, sensor } = gated(Promise.resolve('granted'));
    await begin(access);
    asked.length = 0;
    sensor.emitError();

    expect(access.source()).toBe('DeviceOrientation');
    expect(asked).toEqual([]);
  });
});

describe('sample delivery', () => {
  let win: FakeWindow;
  let listener: (event: unknown) => void;
  let access: ReturnType<typeof createMotionSensorAccess>;

  beforeEach(async () => {
    win = fakeWindow();
    access = createMotionSensorAccess(win as never);
    await begin(access);
    listener = listenerFor(win, 'deviceorientation')!;
  });

  it('buffers samples until drained', async () => {
    listener({ alpha: 10, beta: 0, gamma: 0, timeStamp: 1 });
    listener({ alpha: 20, beta: 0, gamma: 0, timeStamp: 2 });
    const drained = await access.drain(8);
    expect(drained.ok).toBe(true);
    if (drained.ok) expect(drained.value.length).toBe(2);
  });

  it('a restarted session does not drain the previous one\'s samples', async () => {
    // It would anchor its pose where the phone was, not where it is.
    listener({ alpha: 10, beta: 0, gamma: 0, timeStamp: 1 });
    listener({ alpha: 20, beta: 0, gamma: 0, timeStamp: 2 });

    await access.start(60);
    const drained = await access.drain(8);
    expect(drained.ok && drained.value.map((sample) => sample.timestampNs)).toEqual([0]);
  });

  it('drain consumes rather than repeats', async () => {
    listener({ alpha: 10, beta: 0, gamma: 0, timeStamp: 1 });
    await access.drain(8);
    const second = await access.drain(8);
    if (second.ok) expect(second.value.length).toBe(0);
  });

  it('never returns more than the caller asked for', async () => {
    for (let i = 0; i < 10; i++) listener({ alpha: i, beta: 0, gamma: 0, timeStamp: i });
    const drained = await access.drain(3);
    if (drained.ok) expect(drained.value.length).toBe(3);
  });

  it('drops the oldest samples when the caller stops draining', async () => {
    // The capture loop can stall behind a slow frame. An unbounded buffer would grow until the
    // tab dies; stale orientation is worthless anyway, so the newest samples win.
    for (let i = 0; i < 5000; i++) listener({ alpha: i, beta: 0, gamma: 0, timeStamp: i });
    const drained = await access.drain(10_000);
    if (drained.ok) {
      expect(drained.value.length).toBeLessThan(5000);
      expect(drained.value.at(-1)!.orientation)
        .toEqual(quaternionFromDeviceOrientation(4999, 0, 0, 0));
    }
  });

  it('stops delivering after stop()', async () => {
    await access.stop();
    expect(win.removeEventListener).toHaveBeenCalledWith('deviceorientation', listener);
  });

  it('refuses to drain before start', async () => {
    const fresh = createMotionSensorAccess(fakeWindow() as never);
    const result = await fresh.drain(4);
    expect(result.ok).toBe(false);
    if (!result.ok) expect(result.status.code).toBe('FailedPrecondition');
  });
});

describe('events the platform could not fill in', () => {
  it('drops an event whose angles the platform could not supply', async () => {
    // DeviceOrientationEvent's angles are nullable, and a browser that cannot produce an attitude
    // sends nulls rather than not firing. Coercing those to zero and marking the sample
    // hasOrientation hands PoseEngine a fabricated attitude — level, facing north — with the
    // confidence of a real measurement.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    listenerFor(host, 'deviceorientation')!({ timeStamp: 1, alpha: null, beta: null, gamma: null } as unknown as Event);

    const drained = await access.drain(8);
    expect(drained.ok && drained.value).toEqual([]);
  });

  it('drops an event that is missing only one angle', async () => {
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    listenerFor(host, 'deviceorientation')!({ timeStamp: 1, alpha: 10, beta: null, gamma: 30 } as unknown as Event);
    const drained = await access.drain(8);
    expect(drained.ok && drained.value).toEqual([]);
  });

  it('keeps an event whose angles are all present, including zeros', async () => {
    // Zero is a real angle. Only null means "not available".
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    listenerFor(host, 'deviceorientation')!({ timeStamp: 1, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);
    const drained = await access.drain(8);
    expect(drained.ok && drained.value).toHaveLength(1);
  });
});

describe('starting twice', () => {
  // `enable` runs a second time when a refused resume puts its offer back and the camera has since
  // gone away, so `start` is reachable with one already running. It used to leave the first alive.
  it('stops the sensor it is replacing rather than leaving it reading', async () => {
    const first = fakeSensor();
    const second = fakeSensor();
    let built = 0;
    const host = fakeWindow({
      AbsoluteOrientationSensor: function (this: unknown, options: unknown) {
        built += 1;
        return built === 1 ? first.ctor.call(this, options) : second.ctor.call(this, options);
      } as unknown,
    });
    const motion = createMotionSensorAccess(host as unknown as Window);

    expect((await motion.start(60)).ok).toBe(true);
    expect((await motion.start(60)).ok).toBe(true);

    expect(built).toBe(2);
    expect(first.sensor.stopped, 'the first sensor was left constructed and reading').toBe(true);
  });

  it('does not leave the orphan able to stop the live one', async () => {
    // The symptom that made this worth fixing rather than noting. The orphan keeps its `error`
    // handler, and that handler calls the adapter's own stop — which acts on whichever sensor is
    // *live*. So a phone with a working quaternion sensor was demoted to the Euler triple ADR 0017
    // calls degenerate in this app's primary pose, because a sensor nobody was reading failed.
    const first = fakeSensor();
    const second = fakeSensor();
    let built = 0;
    const host = fakeWindow({
      AbsoluteOrientationSensor: function (this: unknown, options: unknown) {
        built += 1;
        return built === 1 ? first.ctor.call(this, options) : second.ctor.call(this, options);
      } as unknown,
    });
    const motion = createMotionSensorAccess(host as unknown as Window);

    await begin(motion);
    await begin(motion);
    expect(motion.source()).toBe('AbsoluteOrientationSensor');

    first.sensor.emitError();

    expect(motion.source(), 'a dead orphan took the live sensor down with it')
      .toBe('AbsoluteOrientationSensor');
  });

  it('does not let the orphan feed the buffer the live sensor is filling', async () => {
    // The other half of the ownership question, and the half that does not need the platform to
    // have cooperated. `teardown` calls `stop()` on the sensor it is replacing, so a well behaved
    // orphan goes quiet — but `stopSensor` swallows a `stop()` that throws and drops the handle
    // anyway, which leaves a sensor nothing can stop again. Its `reading` listener is still
    // installed, and what it pushes goes into the same buffer the live sensor is filling: one
    // stream carrying two attitudes, which `Drain` has no way to tell apart and the pose engine
    // integrates as a phone that teleported.
    const first = fakeSensor();
    const second = fakeSensor();
    let built = 0;
    const host = fakeWindow({
      AbsoluteOrientationSensor: function (this: unknown, options: unknown) {
        built += 1;
        return built === 1 ? first.ctor.call(this, options) : second.ctor.call(this, options);
      } as unknown,
    });
    const motion = createMotionSensorAccess(host as unknown as Window);

    await begin(motion);
    await begin(motion);

    first.sensor.emitReading(landscapeReading, 4);
    second.sensor.emitReading(landscapeReading, 9);

    const drained = await motion.drain(8);
    expect(drained.ok && drained.value, 'a sensor nobody is reading got a sample into the stream')
      .toHaveLength(1);
    if (drained.ok) expect(drained.value[0].timestampNs).toBe(9_000_000);
  });

  it('removes the orientation listener it is replacing, so one event is one sample', async () => {
    // The fallback path has the same shape: a second `addEventListener` with no removal meant one
    // platform event produced two samples. The pose survived that only by accident — `Integrate`
    // compares timestamps strictly, so the twin was skipped — which is not a guard, it is luck.
    const host = fakeWindow();
    const motion = createMotionSensorAccess(host as unknown as Window);

    await begin(motion);
    await begin(motion);

    // The listener that was installed, not merely some listener. `expect.anything()` here passed
    // against a teardown that removed the wrong function, which a reviewer showed by making it do
    // exactly that — the older `stops delivering after stop()` test pins identity and this one did
    // not, in the same file.
    const installed = host.addEventListener.mock.calls
      .filter(([type]) => type === 'deviceorientation').map(([, fn]) => fn);
    expect(installed.length).toBe(2);
    expect(host.removeEventListener).toHaveBeenCalledWith('deviceorientation', installed[0]);
  });
});

describe('choosing a source', () => {
  it('prefers the quaternion sensor, so the primary pose is off the Euler singularity', () => {
    // Camera at the horizon means the screen plane contains gravity, which is beta near ±90 —
    // exactly where the Z-X'-Y'' triple stops having a unique decomposition and alpha and gamma
    // start trading places between samples. A quaternion has no such pose.
    const { ctor, constructed } = fakeSensor();
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor });
    const access = createMotionSensorAccess(host as never);
    return access.start(60).then((started) => {
      expect(started.ok).toBe(true);
      expect(access.source()).toBe('AbsoluteOrientationSensor');
      expect(constructed[0]).toEqual({ frequency: 60, referenceFrame: 'device' });
      // And the event is not also subscribed: two sources at once would interleave two attitudes
      // of differing latency into one buffer.
      expect(host.addEventListener).not.toHaveBeenCalledWith(
        'deviceorientation', expect.any(Function));
    });
  });

  it('turns a sensor reading into a sample in the core frame', async () => {
    const { sensor, ctor } = fakeSensor();
    const access = createMotionSensorAccess(fakeWindow({ AbsoluteOrientationSensor: ctor }) as never);
    await begin(access);
    sensor.emitReading(landscapeReading, 4);

    const drained = await access.drain(8);
    expect(drained.ok && drained.value).toHaveLength(1);
    if (drained.ok) {
      expect(drained.value[0].timestampNs).toBe(4_000_000);
      const expected = quaternionFromDeviceOrientation(...LANDSCAPE_LEVEL, 0);
      for (const key of ['w', 'x', 'y', 'z'] as const) {
        expect(drained.value[0].orientation[key]).toBeCloseTo(expected[key], 12);
      }
    }
  });

  it('falls back to the orientation event when the sensor fails to start', async () => {
    // The sensor needs permissions the page may not have and hardware the device may not carry,
    // and it reports both the same way: asynchronously, after start() has already returned.
    const { sensor, ctor } = fakeSensor({ silent: true });
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor });
    const access = createMotionSensorAccess(host as never);
    const starting = access.start(60);
    await vi.waitFor(() => expect(sensor.started).toBe(true));
    sensor.emitError();

    expect((await starting).ok).toBe(true);
    expect(sensor.stopped).toBe(true);
    expect(access.source()).toBe('DeviceOrientation');
    expect(host.addEventListener).toHaveBeenCalledWith('deviceorientation', expect.any(Function));
  });

  it('falls back when the sensor constructor throws outright', async () => {
    // Constructing one is a SecurityError where the permissions policy forbids it, which is a
    // throw rather than an event, and happens before there is a sensor to listen to.
    const ctor = function () { throw new Error('SecurityError'); } as unknown as new () => unknown;
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor });
    const access = createMotionSensorAccess(host as never);
    const started = await access.start(60);

    expect(started.ok).toBe(true);
    expect(access.source()).toBe('DeviceOrientation');
    expect(host.addEventListener).toHaveBeenCalledWith('deviceorientation', expect.any(Function));
  });

  it('falls back when the sensor refuses during start rather than afterwards', async () => {
    // Chromium reports a missing gyroscope by firing error from inside start(), before the call
    // returns — early enough that the adapter is still mid-way through installing the source it
    // is about to abandon.
    const { sensor, ctor } = fakeSensor();
    sensor.start = function () { this.started = true; this.emitError(); };
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor });
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    expect(access.source()).toBe('DeviceOrientation');
    expect(host.addEventListener).toHaveBeenCalledWith('deviceorientation', expect.any(Function));
  });

  it('reports nothing live when the sensor dies and there is no event to fall back to', async () => {
    // A device with the Generic Sensor API and no DeviceOrientationEvent — and a sensor that
    // errors. The fallback has nowhere to go, and a source left reading
    // AbsoluteOrientationSensor would have drain succeeding forever on a buffer nothing fills:
    // the capture loop reads no samples, the readout names a sensor that has been stopped, and
    // there is nothing on screen to say the phone stopped tracking.
    const { sensor, ctor } = fakeSensor();
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor, DeviceOrientationEvent: undefined });
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    expect(access.source()).toBe('AbsoluteOrientationSensor');

    sensor.emitError();

    expect(access.source()).toBe('none');
    // And it says which of the two failed. The fallback happens with no caller left to return to
    // — start() returned ok long before — so drain is the only channel left, and a generic
    // "sensor is not running" would leave the phone's screen unable to tell "this device has no
    // orientation events" from "you declined the grant".
    const drained = await access.drain(8);
    expect(drained.ok).toBe(false);
    if (!drained.ok) {
      expect(drained.status.code).toBe('SensorUnavailable');
      expect(drained.status.detail).toMatch(/orientation events/i);
    }
  });

  it('stops blaming a dead sensor once the caller has stopped the session itself', async () => {
    // A stop() is not a failure. Keeping the last one would have the readout of a session the
    // user ended still accusing the hardware, which is the sort of thing a device report is
    // built on.
    const { sensor, ctor } = fakeSensor();
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor, DeviceOrientationEvent: undefined });
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    sensor.emitError();

    await access.stop();

    const drained = await access.drain(8);
    expect(drained.ok).toBe(false);
    if (!drained.ok) expect(drained.status.code).toBe('FailedPrecondition');
  });

  it('uses the orientation event where there is no sensor at all', async () => {
    // iOS: no Generic Sensor API, and the event behind a permission gate.
    const access = createMotionSensorAccess(fakeWindow() as never);
    await begin(access);
    expect(access.source()).toBe('DeviceOrientation');
  });

  it('reports no source before it is started, and none again after it is stopped', async () => {
    const { ctor } = fakeSensor();
    const access = createMotionSensorAccess(fakeWindow({ AbsoluteOrientationSensor: ctor }) as never);
    expect(access.source()).toBe('none');
    await begin(access);
    await access.stop();
    expect(access.source()).toBe('none');
  });

  it('stops the sensor rather than leaving it draining the battery', async () => {
    const { sensor, ctor } = fakeSensor();
    const access = createMotionSensorAccess(fakeWindow({ AbsoluteOrientationSensor: ctor }) as never);
    await begin(access);
    await access.stop();
    expect(sensor.stopped).toBe(true);
  });
});

describe('which way up the page is', () => {
  function screenAt(angle: number) {
    return { orientation: { angle } };
  }

  it('reads the screen angle at the moment of the sample, from either source', async () => {
    // Not once at start: the user turns the phone mid-session, and a cached angle would leave the
    // horizon a quarter turn out until the next capture.
    const screen = screenAt(0);
    const host = fakeWindow({ screen });
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    const listener = listenerFor(host, 'deviceorientation')!;

    listener({ alpha: 90, beta: 0, gamma: -90, timeStamp: 1 });
    screen.orientation.angle = 90;
    listener({ alpha: 90, beta: 0, gamma: -90, timeStamp: 2 });

    const drained = await access.drain(8);
    expect(drained.ok && drained.value).toHaveLength(2);
    if (!drained.ok) return;
    expect(drained.value[0].orientation)
      .toEqual(quaternionFromDeviceOrientation(...LANDSCAPE_LEVEL, 0));
    expect(drained.value[1].orientation)
      .toEqual(quaternionFromDeviceOrientation(...LANDSCAPE_LEVEL, 90));
    // And says which it used, so the core can carry what it holds into the new frame (ADR 0074).
    expect(drained.value.map((sample) => sample.screenAngleDeg)).toEqual([0, 90]);
  });

  it('treats a platform with no Screen Orientation API as unrotated', async () => {
    // Desktop Safari in a window, and every non-browser host the adapter is faked out in.
    const host = fakeWindow({ screen: undefined });
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    const listener = listenerFor(host, 'deviceorientation')!;
    listener({ alpha: 90, beta: 0, gamma: -90, timeStamp: 1 });

    const drained = await access.drain(8);
    expect(drained.ok).toBe(true);
    if (drained.ok) {
      expect(drained.value[0].orientation)
        .toEqual(quaternionFromDeviceOrientation(...LANDSCAPE_LEVEL, 0));
      expect(drained.value[0].screenAngleDeg).toBe(0);
    }
  });
});

describe('rates, where the platform measures them', () => {
  const spinning = { alpha: 90, beta: 0, gamma: 0 };

  it('attaches a measured rate to the samples that follow it', async () => {
    // Two event streams, one sample. The attitude decides when a sample exists and the most
    // recent rate rides along with it, because that is the shape PoseEngine fuses: a prediction
    // and a reading describing the same instant.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.(
      { timeStamp: 1, rotationRate: spinning } as unknown as Event);
    listenerFor(host, 'deviceorientation')?.(
      { timeStamp: 2, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain(8);
    expect(drained.ok && drained.value).toHaveLength(1);
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    // 90 deg/s about the device's Z, in radians, in the viewfinder's frame.
    expect(sample.angularVelocity).toBeDefined();
    expect((sample.angularVelocity as { z: number }).z).toBeCloseTo(Math.PI / 2, 6);
  });

  it('leaves a sample without rates when the platform fires an event with none', async () => {
    // Desktop Chrome fires devicemotion with a null rotationRate. Carrying a zeroed rate as
    // though it were measured is what makes a phone mid-swing read as perfectly still.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.(
      { timeStamp: 1, rotationRate: null } as unknown as Event);
    listenerFor(host, 'deviceorientation')?.(
      { timeStamp: 2, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain(8);
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('drops a rate whose axes the platform could not all supply', async () => {
    // Same rule the angles already follow: zero is a real rate and only null is unavailable, so a
    // partial reading is not completed with zeros.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.(
      { timeStamp: 1, rotationRate: { alpha: 90, beta: null, gamma: 0 } } as unknown as Event);
    listenerFor(host, 'deviceorientation')?.(
      { timeStamp: 2, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain(8);
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('does not attach a rate that has gone stale', async () => {
    // A rate from a second ago describes a motion that is over. Attaching it to a current
    // attitude would have the engine correcting against a prediction made from history, and the
    // staleness is invisible: both halves of the sample look equally like measurements.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.(
      { timeStamp: 0, rotationRate: spinning } as unknown as Event);
    listenerFor(host, 'deviceorientation')?.(
      { timeStamp: 5_000, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain(8);
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('does not attach a rate measured well after the attitude either', async () => {
    // The bound was one-sided, on the reasoning that a rate newer than the attitude is just the
    // two streams interleaving. True for the few milliseconds of skew between two DOM events, and
    // not a reason to accept any amount of it: a rate from five seconds in the future is
    // mis-associated for exactly the same reason one from five seconds ago is, and the fusion it
    // feeds cannot tell either way.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.(
      { timeStamp: 5_000, rotationRate: spinning } as unknown as Event);
    listenerFor(host, 'deviceorientation')?.(
      { timeStamp: 0, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain(8);
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('still attaches a rate a few milliseconds newer than the attitude', async () => {
    // The case the one-sided bound was protecting, and it survives: two DOM events on the same
    // clock arrive a few milliseconds apart in either order, and that is interleaving rather than
    // mis-association.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.(
      { timeStamp: 8, rotationRate: spinning } as unknown as Event);
    listenerFor(host, 'deviceorientation')?.(
      { timeStamp: 0, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain(8);
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeDefined();
  });

  it('converts the rate in the frame the attitude it rides with is in', async () => {
    // The two events carry the screen angle at their own moment, and the screen can turn between
    // them — the adapter reads it per sample for exactly that reason. Converting the rate when it
    // arrives freezes it in the old frame, so a sample that straddles a rotation has its two
    // halves ninety degrees apart, and the engine corrects along an axis the device is not
    // turning about.
    let angle = 0;
    const host = fakeWindow({ screen: { orientation: { get angle() { return angle; } } } });
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.(
      { timeStamp: 1, rotationRate: { alpha: 0, beta: 90, gamma: 0 } } as unknown as Event);
    angle = 90;   // the user turns the phone between the two events
    listenerFor(host, 'deviceorientation')?.(
      { timeStamp: 2, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain(8);
    const sample = (drained as { value: { angularVelocity?: { x: number; y: number } }[] }).value[0];
    // 90 deg/s about the chassis' X, seen from a viewfinder itself turned 90 degrees: the axis of
    // the picture it turns about is Y, not X.
    expect(sample.angularVelocity).toBeDefined();
    expect(sample.angularVelocity?.x).toBeCloseTo(0, 6);
    expect(Math.abs(sample.angularVelocity?.y ?? 0)).toBeCloseTo(Math.PI / 2, 6);
    expect((sample as { screenAngleDeg?: number }).screenAngleDeg).toBe(90);
  });

  it('says which way up the page was on the sensor path too, rates and all', async () => {
    // The path a phone with a gyroscope takes: the quaternion sensor for the attitude, and
    // devicemotion for the rate attached to it. The angle each sample names is the one both halves
    // were converted with, read at that sample — the core carries its estimate across the change.
    let angle = 0;
    const { sensor, ctor } = fakeSensor();
    const host = fakeWindow({
      AbsoluteOrientationSensor: ctor,
      screen: { orientation: { get angle() { return angle; } } },
    });
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    const motion = listenerFor(host, 'devicemotion');
    expect(motion).toBeDefined();

    motion?.({ timeStamp: 1, rotationRate: { alpha: 0, beta: 90, gamma: 0 } } as unknown as Event);
    sensor.emitReading(landscapeReading, 2);
    angle = 90;
    motion?.({ timeStamp: 3, rotationRate: { alpha: 0, beta: 90, gamma: 0 } } as unknown as Event);
    sensor.emitReading(landscapeReading, 4);

    const drained = await access.drain(8);
    expect(drained.ok).toBe(true);
    if (!drained.ok) return;
    expect(drained.value.map((sample) => sample.screenAngleDeg)).toEqual([0, 90]);
    expect(drained.value.every((sample) => sample.angularVelocity !== undefined)).toBe(true);
    expect(drained.value[1].orientation)
      .toEqual(quaternionFromSensorReading(landscapeReading, 90));
  });

  it('forgets a rate when the platform stops reporting one', async () => {
    // A device that reported rates and then reports a null rotationRate is saying it has stopped.
    // Keeping the last one alive until the staleness window closes hands the engine a measurement
    // the platform explicitly withdrew, marked as measured.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.(
      { timeStamp: 1, rotationRate: spinning } as unknown as Event);
    listenerFor(host, 'devicemotion')?.(
      { timeStamp: 2, rotationRate: null } as unknown as Event);
    listenerFor(host, 'deviceorientation')?.(
      { timeStamp: 3, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain(8);
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('asks for both iOS grants inside the gesture that started the session', async () => {
    // Safari requires each requestPermission to happen during transient user activation, and
    // awaiting the first one spends it. Asking in sequence therefore works for orientation and is
    // rejected for motion — on the one platform where the whole permission dance exists.
    const order: string[] = [];
    let releaseOrientation: (value: string) => void = () => {};
    const orientationGate = vi.fn().mockImplementation(() => {
      order.push('orientation asked');
      return new Promise<string>((resolve) => { releaseOrientation = resolve; });
    });
    const motionGate = vi.fn().mockImplementation(() => {
      order.push('motion asked');
      return Promise.resolve('granted');
    });
    const host = fakeWindow({
      DeviceOrientationEvent: class { static requestPermission = orientationGate; },
      DeviceMotionEvent: class { static requestPermission = motionGate; },
    });
    const access = createMotionSensorAccess(host as never);
    const started = access.start(60);

    // Both asked before either answer is in, which is what "inside the same activation" means.
    // The order between them does not matter and is not pinned; the awaiting does.
    await Promise.resolve();
    expect(order).toHaveLength(2);
    expect(motionGate).toHaveBeenCalled();
    expect(orientationGate).toHaveBeenCalled();
    releaseOrientation('granted');
    expect((await started).ok).toBe(true);
  });

  it('stops listening for rates when the sensor stops', async () => {
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    await access.stop();
    expect(host.removeEventListener.mock.calls.map((args) => args[0]))
      .toContain('devicemotion');
  });

  it('reports GyroAccel where the platform can report rates', async () => {
    // Now that a sample says for itself whether its rate was measured, the capability can go back
    // to describing the platform. An over-claim costs nothing: the engine reads the sample.
    const access = createMotionSensorAccess(fakeWindow() as never);
    await expect(access.capabilities()).resolves.toEqual({ ok: true, value: 'GyroAccel' });
  });

  it('still asks for the motion grant iOS keeps separate from the orientation one', async () => {
    // Two gates, and granting one says nothing about the other. A denied motion grant is not a
    // failed start: the session runs on attitudes alone, which is what it did before rates
    // existed.
    const motionGate = vi.fn().mockResolvedValue('denied');
    const host = fakeWindow({
      DeviceOrientationEvent: class { static requestPermission = vi.fn().mockResolvedValue('granted'); },
      DeviceMotionEvent: class { static requestPermission = motionGate; },
    });
    const access = createMotionSensorAccess(host as never);
    const started = await access.start(60);
    expect(started.ok).toBe(true);
    expect(motionGate).toHaveBeenCalled();
  });
});
