// From a browser's unlike and uneven motion events to the one kind of sample that the core declares.
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { type Bends, noBends, noteBend } from './compass-bends';
import { createMotionSensorAccess } from './motion';
import { quaternionFromDeviceOrientation, quaternionFromSensorReading } from './orientation';

interface FakeWindow {
  DeviceOrientationEvent?: unknown;
  DeviceMotionEvent?: unknown;
  AbsoluteOrientationSensor?: unknown;
  RelativeOrientationSensor?: unknown;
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
  await access.drain();
  return started;
}

function listenerFor(host: FakeWindow, type: string) {
  const call = host.addEventListener.mock.calls.find((args) => args[0] === type);
  return call?.[1] as ((event: unknown) => void) | undefined;
}

/**
 * A stand-in for `AbsoluteOrientationSensor` whose readings come when the test says, apart from the first
 * one: that comes as soon as it is started, unless it is `silent`. The real one also changes its own
 * `quaternion` and then fires an event.
 */
function fakeSensor({ silent = false } = {}) {
  const listeners = new Map<string, () => void>();
  const sensor = {
    quaternion: null as number[] | null,
    timestamp: null as number | null,
    started: false,
    stopped: false,
    addEventListener(type: string, callback: () => void) {
      listeners.set(type, callback);
    },
    start() {
      this.started = true;
      if (!silent) queueMicrotask(() => this.emitReading([0, 0, 0, 1], 0));
    },
    stop() {
      this.stopped = true;
    },
    emitReading(quaternion: number[], timestamp: number) {
      this.quaternion = quaternion;
      this.timestamp = timestamp;
      listeners.get('reading')?.();
    },
    emitError() {
      listeners.get('error')?.();
    },
  };
  const constructed: { frequency?: number; referenceFrame?: string }[] = [];
  const ctor = function (this: unknown, options: { frequency?: number; referenceFrame?: string }) {
    constructed.push(options);
    return sensor;
  } as unknown as new (
    options: unknown,
  ) => typeof sensor;
  return { sensor, ctor, constructed };
}

/** What a start has answered so far, or null while it is still waiting. */
function answerOf(starting: ReturnType<ReturnType<typeof createMotionSensorAccess>['start']>) {
  const seen: { code: string | null } = { code: null };
  void starting.then((started) => {
    seen.code = started.ok ? 'Ok' : started.status.code;
  });
  return seen;
}

type FakeSensor = ReturnType<typeof fakeSensor>['sensor'];

/** The reading a level phone held in landscape produces: alpha 90, beta 0, gamma -90. */
const LANDSCAPE_LEVEL: [number, number, number] = [90, 0, -90];
const landscapeReading = [0.5, -0.5, 0.5, 0.5];

describe('capability detection', () => {
  it('reports OrientationOnly when only orientation is available', async () => {
    const access = createMotionSensorAccess(fakeWindow({ DeviceMotionEvent: undefined }) as never);
    await expect(access.capabilities()).resolves.toEqual({ ok: true, value: 'OrientationOnly' });
  });

  it('reports None rather than failing when the device has no motion sensors', async () => {
    // An answer and not an error: the core refuses the session for it, and says why (ADR 0044).
    const access = createMotionSensorAccess(
      fakeWindow({ DeviceOrientationEvent: undefined, DeviceMotionEvent: undefined }) as never,
    );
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
      fakeWindow({ DeviceOrientationEvent: { requestPermission } }) as never,
    );
    const result = await access.start(60);
    expect(result.ok).toBe(false);
    if (!result.ok) expect(result.status.code).toBe('SensorPermissionDenied');
  });

  it('maps a rejected permission call onto SensorPermissionDenied too', async () => {
    // Safari rejects, where others resolve "denied", when the call does not come from a press.
    const requestPermission = vi.fn().mockRejectedValue(new Error('not user initiated'));
    const access = createMotionSensorAccess(
      fakeWindow({ DeviceOrientationEvent: { requestPermission } }) as never,
    );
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
      fakeWindow({ DeviceOrientationEvent: undefined, DeviceMotionEvent: undefined }) as never,
    );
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

  beforeEach(() => {
    vi.useFakeTimers();
  });
  afterEach(() => {
    vi.useRealTimers();
  });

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
    const drained = await access.drain();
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
    expect(host.removeEventListener).toHaveBeenCalledWith('devicemotion', listenerFor(host, 'devicemotion'));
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
    const requestPermission = () =>
      new Promise<string>((resolve) => {
        grant = resolve;
      });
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
    const answered = new Promise<string>((resolve) => {
      grant = resolve;
    });
    const requestPermission = () => answered;
    const host = fakeWindow({
      DeviceOrientationEvent: { requestPermission },
      DeviceMotionEvent: { requestPermission },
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
    const requestPermission = () =>
      new Promise<string>((resolve) => {
        grant = resolve;
      });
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

    host.addEventListener.mock.calls
      .filter(([type]) => type === 'deviceorientation')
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
        requestPermission: () => {
          asked.push('orientation');
          return answer;
        },
      },
      DeviceMotionEvent: {
        requestPermission: () => {
          asked.push('motion');
          return answer;
        },
      },
    });
    return { access: createMotionSensorAccess(host as never), asked, constructed, sensor, host };
  }

  it('asks both questions during the press, and starts the sensor on the answer', async () => {
    let grant: (answer: string) => void = () => {};
    const { access, asked, constructed } = gated(
      new Promise((resolve) => {
        grant = resolve;
      }),
    );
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
    const drained = await access.drain();
    expect(drained.ok).toBe(true);
    if (drained.ok) expect(drained.value.length).toBe(2);
  });

  it("a restarted session does not drain the previous one's samples", async () => {
    // It would anchor its pose where the phone was, not where it is.
    listener({ alpha: 10, beta: 0, gamma: 0, timeStamp: 1 });
    listener({ alpha: 20, beta: 0, gamma: 0, timeStamp: 2 });

    await access.start(60);
    const drained = await access.drain();
    expect(drained.ok && drained.value.map((sample) => sample.timestampNs)).toEqual([0]);
  });

  it('drain consumes rather than repeats', async () => {
    listener({ alpha: 10, beta: 0, gamma: 0, timeStamp: 1 });
    await access.drain();
    const second = await access.drain();
    if (second.ok) expect(second.value.length).toBe(0);
  });

  it('hands over all that came during a stall', async () => {
    for (let i = 0; i < 300; i++) listener({ alpha: i, beta: 0, gamma: 0, timeStamp: i });
    const drained = await access.drain();
    expect(drained.ok && drained.value.length).toBe(300);
  });

  it('drops the oldest samples when the caller stops draining', async () => {
    // The capture loop can stall behind a slow frame. The oldest go, because an old orientation is worth
    // nothing.
    for (let i = 0; i < 5000; i++) listener({ alpha: i, beta: 0, gamma: 0, timeStamp: i });
    const drained = await access.drain();
    if (drained.ok) {
      expect(drained.value.length).toBeLessThan(5000);
      expect(drained.value.at(-1)!.orientation).toEqual(quaternionFromDeviceOrientation(4999, 0, 0, 0));
    }
  });

  it('stops delivering after stop()', async () => {
    await access.stop();
    expect(win.removeEventListener).toHaveBeenCalledWith('deviceorientation', listener);
  });

  it('refuses to drain before start', async () => {
    const fresh = createMotionSensorAccess(fakeWindow() as never);
    const result = await fresh.drain();
    expect(result.ok).toBe(false);
    if (!result.ok) expect(result.status.code).toBe('FailedPrecondition');
  });
});

describe('events the platform could not fill in', () => {
  it('drops an event whose angles the platform could not supply', async () => {
    // A browser that cannot tell the attitude sends nulls. Taken for zeros, they would be a phone that is
    // level and faces north, measured.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    listenerFor(host, 'deviceorientation')!({
      timeStamp: 1,
      alpha: null,
      beta: null,
      gamma: null,
    } as unknown as Event);

    const drained = await access.drain();
    expect(drained.ok && drained.value).toEqual([]);
  });

  it('drops an event that is missing only one angle', async () => {
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    listenerFor(host, 'deviceorientation')!({
      timeStamp: 1,
      alpha: 10,
      beta: null,
      gamma: 30,
    } as unknown as Event);
    const drained = await access.drain();
    expect(drained.ok && drained.value).toEqual([]);
  });

  it('keeps an event whose angles are all present, including zeros', async () => {
    // Zero is a real angle. Only null means "not available".
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    listenerFor(host, 'deviceorientation')!({
      timeStamp: 1,
      alpha: 0,
      beta: 0,
      gamma: 0,
    } as unknown as Event);
    const drained = await access.drain();
    expect(drained.ok && drained.value).toHaveLength(1);
  });
});

describe('starting twice', () => {
  // `start` can come with one already running: the page starts again after a camera that was lost.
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
    // The replaced sensor keeps its `error` handler. If that stopped whichever sensor is live, a phone with
    // a working one would drop to the Euler triple, which is degenerate in this app's main pose (ADR 0017).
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

    expect(motion.source(), 'a dead orphan took the live sensor down with it').toBe(
      'AbsoluteOrientationSensor',
    );
  });

  it('does not let the orphan feed the buffer the live sensor is filling', async () => {
    // A sensor whose `stop` threw cannot be stopped again and keeps sending. In the live sensor's buffer
    // its readings would look like a phone that teleported.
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

    const drained = await motion.drain();
    expect(
      drained.ok && drained.value,
      'a sensor nobody is reading got a sample into the stream',
    ).toHaveLength(1);
    if (drained.ok) expect(drained.value[0].timestampNs).toBe(9_000_000);
  });

  it('removes the orientation listener it is replacing, so one event is one sample', async () => {
    // Left in place, the first listener would make two samples of every event.
    const host = fakeWindow();
    const motion = createMotionSensorAccess(host as unknown as Window);

    await begin(motion);
    await begin(motion);

    // The listener that was installed, and not merely some listener.
    const installed = host.addEventListener.mock.calls
      .filter(([type]) => type === 'deviceorientation')
      .map(([, fn]) => fn);
    expect(installed.length).toBe(2);
    expect(host.removeEventListener).toHaveBeenCalledWith('deviceorientation', installed[0]);
  });
});

describe('choosing a source', () => {
  it('prefers the quaternion sensor, so the primary pose is off the Euler singularity', () => {
    // A camera that looks at the horizon has beta near ±90, where the Z-X'-Y'' triple has no single answer
    // and alpha and gamma trade places between samples. A quaternion has no such pose.
    const { ctor, constructed } = fakeSensor();
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor });
    const access = createMotionSensorAccess(host as never);
    return access.start(60).then((started) => {
      expect(started.ok).toBe(true);
      expect(access.source()).toBe('AbsoluteOrientationSensor');
      expect(constructed[0]).toEqual({ frequency: 60, referenceFrame: 'device' });
      // Two sources at once would mix two attitudes of unlike age in one buffer.
      expect(host.addEventListener).not.toHaveBeenCalledWith('deviceorientation', expect.any(Function));
    });
  });

  it('turns a sensor reading into a sample in the core frame', async () => {
    const { sensor, ctor } = fakeSensor();
    const access = createMotionSensorAccess(fakeWindow({ AbsoluteOrientationSensor: ctor }) as never);
    await begin(access);
    sensor.emitReading(landscapeReading, 4);

    const drained = await access.drain();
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
    // A permission that the page lacks and hardware that the phone lacks are both reported in this way:
    // later, after `start()` has returned.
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
    // Where the permissions policy forbids it, the constructor throws, before there is a sensor to listen
    // to.
    const ctor = class {
      constructor() {
        throw new Error('SecurityError');
      }
    };
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor });
    const access = createMotionSensorAccess(host as never);
    const started = await access.start(60);

    expect(started.ok).toBe(true);
    expect(access.source()).toBe('DeviceOrientation');
    expect(host.addEventListener).toHaveBeenCalledWith('deviceorientation', expect.any(Function));
  });

  it('falls back when the sensor refuses during start rather than afterwards', async () => {
    // Chromium reports a missing gyroscope from inside `start()`, while the adapter is still putting in the
    // source that it is about to give up.
    const { sensor, ctor } = fakeSensor();
    sensor.start = function () {
      this.started = true;
      this.emitError();
    };
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor });
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    expect(access.source()).toBe('DeviceOrientation');
    expect(host.addEventListener).toHaveBeenCalledWith('deviceorientation', expect.any(Function));
  });

  it('reports nothing live when the sensor dies and there is no event to fall back to', async () => {
    // Still named as the source, a dead sensor would have `drain` succeed for ever on a buffer nothing
    // fills, with nothing on screen to say that the phone had stopped tracking.
    const { sensor, ctor } = fakeSensor();
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor, DeviceOrientationEvent: undefined });
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    expect(access.source()).toBe('AbsoluteOrientationSensor');

    sensor.emitError();

    expect(access.source()).toBe('none');
    // `start()` returned long ago, so only `drain` can still say why: this device has no orientation
    // events, or somebody said no.
    const drained = await access.drain();
    expect(drained.ok).toBe(false);
    if (!drained.ok) {
      expect(drained.status.code).toBe('SensorUnavailable');
      expect(drained.status.detail).toMatch(/orientation events/i);
    }
  });

  it('stops blaming a dead sensor once the caller has stopped the session itself', async () => {
    // A `stop()` is no failure, and Diagnostics must not go on blaming the sensor for the last one.
    const { sensor, ctor } = fakeSensor();
    const host = fakeWindow({ AbsoluteOrientationSensor: ctor, DeviceOrientationEvent: undefined });
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    sensor.emitError();

    await access.stop();

    const drained = await access.drain();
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

it('says of an orientation event whether its heading is a compass, as the event does', async () => {
  // Firefox's is. On an iPhone, where there is nothing else, it is not, and it is followed quickly.
  const host = fakeWindow({}, { silent: true });
  const access = createMotionSensorAccess(host as never);
  const starting = access.start(60);
  await vi.waitFor(() => expect(listenerFor(host, 'deviceorientation')).toBeDefined());
  for (const absolute of [true, false, undefined]) {
    listenerFor(host, 'deviceorientation')!({ alpha: 0, beta: 90, gamma: 0, timeStamp: 1, absolute });
  }
  await starting;
  const drained = await access.drain();
  expect(drained.ok && drained.value.map((sample) => sample.headingFromCompass)).toEqual([
    true,
    false,
    false,
  ]);
});

describe('a phone with a compass beside its gyroscope', () => {
  beforeEach(() => {
    vi.useFakeTimers();
  });
  afterEach(() => {
    vi.useRealTimers();
  });

  /** A sensor's reading of a phone held upright and turned this far to the left, as `[x, y, z, w]`. */
  const turnedLeft = (degrees: number) => {
    const half = (degrees * Math.PI) / 360;
    const h = Math.SQRT1_2;
    return [h * Math.cos(half), h * Math.sin(half), h * Math.sin(half), h * Math.cos(half)];
  };

  /** Which way the core is told the camera looks, in degrees to the left of north. */
  const heading = ({ orientation: q }: { orientation: { w: number; x: number; y: number; z: number } }) => {
    const x = -2 * (q.x * q.z + q.w * q.y);
    const z = -(1 - 2 * (q.x * q.x + q.y * q.y));
    return (Math.atan2(-x, -z) * 180) / Math.PI;
  };

  /** Each start makes sensors of its own, as in a browser. */
  function phone(bends?: Bends) {
    const made = { gyroscope: [] as FakeSensor[], compass: [] as FakeSensor[] };
    const options = { gyroscope: [] as unknown[], compass: [] as unknown[] };
    const make = (which: 'gyroscope' | 'compass') =>
      function (this: unknown, asked: unknown) {
        const { sensor } = fakeSensor({ silent: true });
        made[which].push(sensor);
        options[which].push(asked);
        return sensor;
      };
    const host = fakeWindow({
      RelativeOrientationSensor: make('gyroscope'),
      AbsoluteOrientationSensor: make('compass'),
    });
    const access = createMotionSensorAccess(host as never);
    const known = bends ?? noBends();
    return {
      host,
      access,
      options,
      made,
      gyroscope: () => made.gyroscope[made.gyroscope.length - 1],
      compass: () => made.compass[made.compass.length - 1],
      /** The compass says this twice in a row, and the gyroscope the same as before. */
      holdStill(compass: number) {
        for (const at of [3000, 3100])
          made.compass[made.compass.length - 1].emitReading(turnedLeft(compass), at);
      },
      /** Presses start, and answers what the start has answered so far. */
      async press() {
        const answer = answerOf(access.start(60, known));
        await vi.advanceTimersByTimeAsync(0);
        return answer;
      },
    };
  }

  /** Starts it where the gyroscope says 10 degrees and the compass 50. */
  async function begun(bends?: Bends) {
    const it = phone(bends);
    const answer = await it.press();
    it.compass().emitReading(turnedLeft(50), 1000);
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    await vi.advanceTimersByTimeAsync(500);
    expect(answer.code).toBe('Ok');
    return it;
  }

  const drained = async (access: ReturnType<typeof createMotionSensorAccess>) => {
    const samples = await access.drain();
    if (!samples.ok) throw new Error(samples.status.detail);
    return samples.value;
  };
  const headings = async (access: ReturnType<typeof createMotionSensorAccess>) =>
    (await drained(access)).map(heading);

  it('is read through the gyroscope, which starts out facing as the compass has it', async () => {
    const { access, options } = await begun();
    expect(access.source()).toBe('RelativeOrientationSensor');
    expect(options.gyroscope[0]).toEqual({ frequency: 60, referenceFrame: 'device' });
    const [first] = await drained(access);
    expect(heading(first)).toBeCloseTo(50, 6);
    expect(first.headingFromCompass).toBe(false);
  });

  it('does not follow the compass from then on, however far that is bent', async () => {
    // Indoors the compass is out by tens of degrees, differently in each direction, and markers that
    // followed it drifted as the person turned.
    const { access, gyroscope, compass } = await begun();
    await access.drain();
    compass().emitReading(turnedLeft(120), 1700);
    gyroscope().emitReading(turnedLeft(45), 1716);
    const [next] = await headings(access);
    expect(next).toBeCloseTo(85, 6);
  });

  it('goes on in the same directions after a stop, wherever it looks by then', async () => {
    const it = await begun();
    // A quarter turn to the left, to where the compass is out by 25 degrees.
    it.gyroscope().emitReading(turnedLeft(100), 3000);
    it.holdStill(165);
    await it.access.stop();

    const answer = await it.press();
    // Nobody has moved, and the gyroscope calls another direction ahead now.
    it.gyroscope().emitReading(turnedLeft(-70), 9000);
    it.compass().emitReading(turnedLeft(165), 9000);
    await vi.advanceTimersByTimeAsync(500);
    expect(answer.code).toBe('Ok');
    it.gyroscope().emitReading(turnedLeft(-160), 9900);
    expect((await headings(it.access)).map(Math.round)).toEqual([140, 50]);
  });

  it('goes on in directions of its own where the compass had been silent at first', async () => {
    const it = phone();
    let answer = await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    await vi.advanceTimersByTimeAsync(1500);
    expect(answer.code).toBe('Ok');
    it.holdStill(50);
    await it.access.stop();

    answer = await it.press();
    it.gyroscope().emitReading(turnedLeft(130), 9000);
    it.compass().emitReading(turnedLeft(50), 9000);
    await vi.advanceTimersByTimeAsync(500);
    expect((await headings(it.access)).map(Math.round)).toEqual([10]);
  });

  it('notes nothing while the phone turns, when a compass is behind', async () => {
    const bends = noBends();
    const it = await begun(bends);
    for (const turned of [30, 50, 70, 90]) {
      it.gyroscope().emitReading(turnedLeft(turned), 3000);
      it.compass().emitReading(turnedLeft(turned + 40 - 9), 3000);
    }
    expect(bends).toEqual(noBends());
  });

  it('faces the same way where the phone turned while it started', async () => {
    const it = phone();
    const answer = await it.press();
    // At 90 degrees a second, with seven readings of one sensor to one of the other.
    for (let ms = 0; ms <= 600; ms += 100 / 6) {
      const turned = (90 * ms) / 1000;
      it.gyroscope().emitReading(turnedLeft(10 + turned), 1000 + ms);
      if (Math.round(ms / (100 / 6)) % 7 === 0) it.compass().emitReading(turnedLeft(50 + turned), 1000 + ms);
      await vi.advanceTimersByTimeAsync(100 / 6);
    }
    expect(answer.code).toBe('Ok');
    it.gyroscope().emitReading(turnedLeft(10), 2000);
    expect((await headings(it.access)).at(-1)).toBeCloseTo(50, 6);
  });

  it('forgets what it knew where it had to start without the compass, which was about another north', async () => {
    const bends = noBends();
    noteBend(bends, turnedLeft(165), turnedLeft(140));
    const it = phone(bends);
    await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    await vi.advanceTimersByTimeAsync(1500);
    expect(bends).toEqual(noBends());
  });

  it('hands nothing over before it knows which way it faces, or the first photos would face elsewhere', async () => {
    const it = phone();
    const answer = await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    // The compass settles for a moment after it is switched on, so its first word is not taken.
    it.compass().emitReading(turnedLeft(200), 1010);
    await vi.advanceTimersByTimeAsync(300);
    it.gyroscope().emitReading(turnedLeft(20), 1300);
    await vi.advanceTimersByTimeAsync(100);
    expect(answer.code).toBeNull();

    it.compass().emitReading(turnedLeft(60), 1400);
    await vi.advanceTimersByTimeAsync(100);
    expect(answer.code).toBe('Ok');
    expect((await headings(it.access)).map(Math.round)).toEqual([60]);
  });

  it('waits for a compass that has to wake up', async () => {
    const it = phone();
    const answer = await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    await vi.advanceTimersByTimeAsync(700);
    it.compass().emitReading(turnedLeft(50), 1700);
    await vi.advanceTimersByTimeAsync(499);
    expect(answer.code).toBeNull();
    await vi.advanceTimersByTimeAsync(1);
    expect(answer.code).toBe('Ok');
    expect((await headings(it.access)).map(Math.round)).toEqual([50]);
  });

  it('lets a compass settle that wakes late', async () => {
    const it = phone();
    const answer = await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    await vi.advanceTimersByTimeAsync(1400);
    it.compass().emitReading(turnedLeft(110), 2400);
    await vi.advanceTimersByTimeAsync(300);
    it.compass().emitReading(turnedLeft(50), 2700);
    await vi.advanceTimersByTimeAsync(200);
    expect(answer.code).toBe('Ok');
    expect((await headings(it.access)).map(Math.round)).toEqual([50]);
  });

  it('counts the wait for the compass apart from that for a first reading', async () => {
    const it = phone();
    const answer = await it.press();
    // An event without a quaternion comes before the first fix, and is no reading.
    it.gyroscope().emitReading([], 100);
    it.compass().emitReading([], 100);
    await vi.advanceTimersByTimeAsync(1600);
    it.gyroscope().emitReading(turnedLeft(10), 1700);
    it.compass().emitReading(turnedLeft(50), 1700);
    await vi.advanceTimersByTimeAsync(500);
    expect(answer.code).toBe('Ok');
    expect((await headings(it.access)).map(Math.round)).toEqual([50]);
  });

  it('starts on a table, where a sensor sends one reading and no more', async () => {
    const { access } = await begun();
    expect(await headings(access)).toHaveLength(1);
  });

  it.each([
    ['has no compass', (host: FakeWindow) => delete host.AbsoluteOrientationSensor],
    [
      'may not use it',
      (host: FakeWindow) => {
        host.AbsoluteOrientationSensor = class {
          constructor() {
            throw new Error('SecurityError');
          }
        };
      },
    ],
  ])('starts at once where it %s, facing as the gyroscope has it', async (_, without) => {
    const it = phone();
    without(it.host);
    const answer = await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    await vi.advanceTimersByTimeAsync(0);
    expect(answer.code).toBe('Ok');
    expect((await headings(it.access))[0]).toBeCloseTo(10, 6);
  });

  it('starts at once with what a compass said that fails', async () => {
    for (const [said, faces] of [
      [null, 10],
      [50, 50],
    ] as const) {
      const it = phone();
      const answer = await it.press();
      it.gyroscope().emitReading(turnedLeft(10), 1000);
      if (said !== null) it.compass().emitReading(turnedLeft(said), 1000);
      it.compass().emitError();
      await vi.advanceTimersByTimeAsync(0);
      expect(answer.code).toBe('Ok');
      expect((await headings(it.access))[0]).toBeCloseTo(faces, 6);
      expect(it.access.source()).toBe('RelativeOrientationSensor');
    }
  });

  it('is read through the compass where the gyroscope will not start, and says so', async () => {
    const it = phone();
    const answer = await it.press();
    it.gyroscope().emitError();
    it.compass().emitReading(turnedLeft(50), 1000);
    await vi.advanceTimersByTimeAsync(0);
    expect(answer.code).toBe('Ok');
    expect(it.access.source()).toBe('AbsoluteOrientationSensor');
    const [first] = await drained(it.access);
    expect(heading(first)).toBeCloseTo(50, 6);
    expect(first.headingFromCompass).toBe(true);
  });

  it('turns the compass the way the capture faces when the gyroscope dies in the middle', async () => {
    const it = await begun();
    it.gyroscope().emitReading(turnedLeft(100), 3000);
    it.holdStill(165);
    it.gyroscope().emitReading(turnedLeft(115), 3000);
    it.holdStill(175);
    await it.access.drain();
    it.gyroscope().emitError();
    it.compass().emitReading(turnedLeft(165), 3100);
    it.compass().emitReading(turnedLeft(175), 3200);
    expect(it.access.source()).toBe('AbsoluteOrientationSensor');
    expect((await headings(it.access)).map(Math.round)).toEqual([140, 150]);
  });

  it('says that there is no sensor when the gyroscope fails and nothing else answers', async () => {
    const it = phone();
    const answer = await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    it.gyroscope().emitError();
    await vi.advanceTimersByTimeAsync(2000);
    expect(answer.code).toBe('SensorUnavailable');
  });

  it('lets both go when it is stopped, while it waits and after', async () => {
    const it = phone();
    const answer = await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    it.compass().emitReading(turnedLeft(50), 1000);
    await it.access.stop();
    await vi.advanceTimersByTimeAsync(0);
    expect(answer.code).toBe('Cancelled');
    for (const sensor of [it.gyroscope(), it.compass()]) expect(sensor.stopped).toBe(true);

    const running = await begun();
    await running.access.stop();
    for (const sensor of [running.gyroscope(), running.compass()]) expect(sensor.stopped).toBe(true);
  });

  it('says that there is no sensor, though one that was stopped keeps sending', async () => {
    const it = phone();
    await it.press();
    const old = it.gyroscope();
    old.emitReading(turnedLeft(10), 1000);
    await it.access.stop();
    const answer = await it.press();
    old.emitReading(turnedLeft(10), 1100);
    await vi.advanceTimersByTimeAsync(2000);
    expect(answer.code).toBe('SensorUnavailable');
  });

  it('is not hurried or stopped by what an earlier start left behind', async () => {
    const it = phone();
    await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1000);
    it.compass().emitReading(turnedLeft(50), 1000);
    await vi.advanceTimersByTimeAsync(400);
    const left = it.compass();
    await it.access.stop();

    const answer = await it.press();
    it.gyroscope().emitReading(turnedLeft(10), 1400);
    it.compass().emitReading(turnedLeft(200), 1400);
    // The first start's timer runs out here, and its compass reports that it was stopped.
    await vi.advanceTimersByTimeAsync(200);
    left.emitError();
    expect(answer.code).toBeNull();
    it.compass().emitReading(turnedLeft(50), 1800);
    await vi.advanceTimersByTimeAsync(300);
    expect(answer.code).toBe('Ok');
    expect((await headings(it.access)).map(Math.round)).toEqual([50]);
  });
});

describe('which way up the page is', () => {
  function screenAt(angle: number) {
    return { orientation: { angle } };
  }

  it('reads the screen angle at the moment of the sample, from either source', async () => {
    // Read for every sample, because the phone is turned in the middle of a session.
    const screen = screenAt(0);
    const host = fakeWindow({ screen });
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    const listener = listenerFor(host, 'deviceorientation')!;

    listener({ alpha: 90, beta: 0, gamma: -90, timeStamp: 1 });
    screen.orientation.angle = 90;
    listener({ alpha: 90, beta: 0, gamma: -90, timeStamp: 2 });

    const drained = await access.drain();
    expect(drained.ok && drained.value).toHaveLength(2);
    if (!drained.ok) return;
    expect(drained.value[0].orientation).toEqual(quaternionFromDeviceOrientation(...LANDSCAPE_LEVEL, 0));
    expect(drained.value[1].orientation).toEqual(quaternionFromDeviceOrientation(...LANDSCAPE_LEVEL, 90));
    // And says which it used, so the core can carry what it holds into the new frame (ADR 0074).
    expect(drained.value.map((sample) => sample.screenAngleDeg)).toEqual([0, 90]);
  });

  it('treats a platform with no Screen Orientation API as unrotated', async () => {
    const host = fakeWindow({ screen: undefined });
    const access = createMotionSensorAccess(host as never);
    await begin(access);
    const listener = listenerFor(host, 'deviceorientation')!;
    listener({ alpha: 90, beta: 0, gamma: -90, timeStamp: 1 });

    const drained = await access.drain();
    expect(drained.ok).toBe(true);
    if (drained.ok) {
      expect(drained.value[0].orientation).toEqual(quaternionFromDeviceOrientation(...LANDSCAPE_LEVEL, 0));
      expect(drained.value[0].screenAngleDeg).toBe(0);
    }
  });
});

describe('rates, where the platform measures them', () => {
  const spinning = { alpha: 90, beta: 0, gamma: 0 };

  it('attaches a measured rate to the samples that follow it', async () => {
    // Two kinds of event, one sample: an attitude makes one, and the newest rate goes with it, as the pose
    // engine fuses them.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.({ timeStamp: 1, rotationRate: spinning } as unknown as Event);
    listenerFor(
      host,
      'deviceorientation',
    )?.({ timeStamp: 2, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain();
    expect(drained.ok && drained.value).toHaveLength(1);
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    // 90 deg/s about the device's Z, in radians, in the viewfinder's frame.
    expect(sample.angularVelocity).toBeDefined();
    expect((sample.angularVelocity as { z: number }).z).toBeCloseTo(Math.PI / 2, 6);
  });

  it('leaves a sample without rates when the platform fires an event with none', async () => {
    // Chrome on a desktop fires `devicemotion` with a null rotationRate. As a zero, a phone that is being
    // swung would read as perfectly still.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.({ timeStamp: 1, rotationRate: null } as unknown as Event);
    listenerFor(
      host,
      'deviceorientation',
    )?.({ timeStamp: 2, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain();
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('drops a rate whose axes the platform could not all supply', async () => {
    // Zero is a real rate and only null is none, so a reading in part is not filled up with zeros.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(
      host,
      'devicemotion',
    )?.({ timeStamp: 1, rotationRate: { alpha: 90, beta: null, gamma: 0 } } as unknown as Event);
    listenerFor(
      host,
      'deviceorientation',
    )?.({ timeStamp: 2, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain();
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('does not attach a rate that has gone stale', async () => {
    // A rate from a second ago is of a motion that is over, and nothing in the sample would show it.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.({ timeStamp: 0, rotationRate: spinning } as unknown as Event);
    listenerFor(
      host,
      'deviceorientation',
    )?.({ timeStamp: 5_000, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain();
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('does not attach a rate measured well after the attitude either', async () => {
    // The fusion it feeds cannot tell a rate from the future from one of the past either.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.({ timeStamp: 5_000, rotationRate: spinning } as unknown as Event);
    listenerFor(
      host,
      'deviceorientation',
    )?.({ timeStamp: 0, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain();
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('still attaches a rate a few milliseconds newer than the attitude', async () => {
    // Two events on one clock arrive a few milliseconds apart, in either order.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.({ timeStamp: 8, rotationRate: spinning } as unknown as Event);
    listenerFor(
      host,
      'deviceorientation',
    )?.({ timeStamp: 0, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain();
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeDefined();
  });

  it('converts the rate in the frame the attitude it rides with is in', async () => {
    // The screen can turn between the two events. A rate converted on arrival would then be a quarter turn
    // from the attitude it rides with, and the engine would correct about the wrong axis.
    let angle = 0;
    const host = fakeWindow({
      screen: {
        orientation: {
          get angle() {
            return angle;
          },
        },
      },
    });
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(
      host,
      'devicemotion',
    )?.({ timeStamp: 1, rotationRate: { alpha: 0, beta: 90, gamma: 0 } } as unknown as Event);
    angle = 90; // the user turns the phone between the two events
    listenerFor(
      host,
      'deviceorientation',
    )?.({ timeStamp: 2, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain();
    const sample = (drained as { value: { angularVelocity?: { x: number; y: number } }[] }).value[0];
    // 90 deg/s about the case's X, seen from a viewfinder that is turned by 90 degrees, is about the
    // picture's Y.
    expect(sample.angularVelocity).toBeDefined();
    expect(sample.angularVelocity?.x).toBeCloseTo(0, 6);
    expect(Math.abs(sample.angularVelocity?.y ?? 0)).toBeCloseTo(Math.PI / 2, 6);
    expect((sample as { screenAngleDeg?: number }).screenAngleDeg).toBe(90);
  });

  it('says which way up the page was on the sensor path too, rates and all', async () => {
    // The path a phone with a gyroscope takes. The angle a sample names is the one both its halves were
    // converted with, and the core carries its estimate across the change (ADR 0074).
    let angle = 0;
    const { sensor, ctor } = fakeSensor();
    const host = fakeWindow({
      AbsoluteOrientationSensor: ctor,
      screen: {
        orientation: {
          get angle() {
            return angle;
          },
        },
      },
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

    const drained = await access.drain();
    expect(drained.ok).toBe(true);
    if (!drained.ok) return;
    expect(drained.value.map((sample) => sample.screenAngleDeg)).toEqual([0, 90]);
    expect(drained.value.every((sample) => sample.angularVelocity !== undefined)).toBe(true);
    expect(drained.value[1].orientation).toEqual(quaternionFromSensorReading(landscapeReading, 90));
  });

  it('forgets a rate when the platform stops reporting one', async () => {
    // A device that reported rates and then a null one has stopped. The last rate must not go on as
    // measured until it is too old.
    const host = fakeWindow();
    const access = createMotionSensorAccess(host as never);
    await begin(access);

    listenerFor(host, 'devicemotion')?.({ timeStamp: 1, rotationRate: spinning } as unknown as Event);
    listenerFor(host, 'devicemotion')?.({ timeStamp: 2, rotationRate: null } as unknown as Event);
    listenerFor(
      host,
      'deviceorientation',
    )?.({ timeStamp: 3, alpha: 0, beta: 0, gamma: 0 } as unknown as Event);

    const drained = await access.drain();
    const sample = (drained as { value: { angularVelocity?: unknown }[] }).value[0];
    expect(sample.angularVelocity).toBeUndefined();
  });

  it('asks for both iOS grants inside the gesture that started the session', async () => {
    // Safari wants each `requestPermission` inside the press, and awaiting the first one ends that. Asked
    // one after the other, the second would be refused.
    const order: string[] = [];
    let releaseOrientation: (value: string) => void = () => {};
    const orientationGate = vi.fn().mockImplementation(() => {
      order.push('orientation asked');
      return new Promise<string>((resolve) => {
        releaseOrientation = resolve;
      });
    });
    const motionGate = vi.fn().mockImplementation(() => {
      order.push('motion asked');
      return Promise.resolve('granted');
    });
    const host = fakeWindow({
      DeviceOrientationEvent: class {
        static requestPermission = orientationGate;
      },
      DeviceMotionEvent: class {
        static requestPermission = motionGate;
      },
    });
    const access = createMotionSensorAccess(host as never);
    const started = access.start(60);

    // Both asked before either answer is in. In which order does not matter.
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
    expect(host.removeEventListener.mock.calls.map((args) => args[0])).toContain('devicemotion');
  });

  it('reports GyroAccel where the platform can report rates', async () => {
    // A sample says for itself whether its rate was measured, so this describes the platform.
    const access = createMotionSensorAccess(fakeWindow() as never);
    await expect(access.capabilities()).resolves.toEqual({ ok: true, value: 'GyroAccel' });
  });

  it('still asks for the motion grant iOS keeps separate from the orientation one', async () => {
    // Two questions, and a no to motion is not a failed start: a session can run on attitudes alone.
    const motionGate = vi.fn().mockResolvedValue('denied');
    const host = fakeWindow({
      DeviceOrientationEvent: class {
        static requestPermission = vi.fn().mockResolvedValue('granted');
      },
      DeviceMotionEvent: class {
        static requestPermission = motionGate;
      },
    });
    const access = createMotionSensorAccess(host as never);
    const started = await access.start(60);
    expect(started.ok).toBe(true);
    expect(motionGate).toHaveBeenCalled();
  });
});
