/**
 * Browser implementation of IMotionSensorAccess.
 *
 * The platforms' differences end here. iOS and Chrome ask the user, and take the question only during a
 * press; older versions of Chrome do not ask. A desktop has every constructor and no sensor behind
 * them. Above this file, motion is a capability and a stream of samples in the core's frame.
 *
 * Two sources, one sample. `AbsoluteOrientationSensor` reports a quaternion and is preferred;
 * `deviceorientation` reports an Euler triple whose parameterisation is degenerate in this app's
 * primary pose, and is the fallback (ADR 0017).
 */
import type { Quat, Vec3 } from '../../../contracts/ts/contracts';
import { err, ok, type Result, type Status } from './result';
import {
  angularVelocityFromRotationRate,
  quaternionFromDeviceOrientation,
  quaternionFromSensorReading,
} from './orientation';

const COMPONENT = 'MotionSensorAccess';

// A capture loop that stalls must not be able to kill the tab, and an old orientation is worthless.
const MAX_BUFFERED_SAMPLES = 512;

// How far apart in time a rate and an attitude may be, either way round, and still describe the same
// instant: several sensor periods, and much less than a hand takes to change direction. Past it the
// sample goes without a rate, because the engine could not tell that this one belongs to another moment.
const MAX_RATE_SKEW_MS = 200;

// How long a start waits for its first reading. A sensor that works sends one within a few of its
// periods, or in about a second where a compass has to wake up; this is an estimate, not a figure
// taken from a phone. Much longer and the page looks as if the press had been missed.
const FIRST_READING_DEADLINE_MS = 2000;

export type MotionCapability = 'None' | 'OrientationOnly' | 'GyroAccel' | 'GyroAccelMag';

/** Which of the two platform APIs is live. Reported so a phone can be diagnosed from its screen. */
export type MotionSource = 'none' | 'AbsoluteOrientationSensor' | 'DeviceOrientation';

export interface OrientationSample {
  timestampNs: number;
  /** The viewfinder's attitude in the core's frame — already converted (ADR 0017). */
  orientation: Quat;
  /**
   * The gyroscope's rate at that moment, in rad/s in the same frame. Absent rather than zero when nothing
   * measured one, because zero is a real rate: it would report a phone in mid-swing as still (ADR 0025).
   */
  angularVelocity?: Vec3;
  /**
   * The screen angle both halves were converted with. Nothing applies it again; the core needs
   * it to notice that a page turn changed the frame under the estimate it carries (ADR 0074).
   */
  screenAngleDeg: number;
}

export interface MotionSensorAccess {
  capabilities(): Promise<Result<MotionCapability>>;
  source(): MotionSource;
  /**
   * Answers once a reading has arrived, because a laptop has the same constructors as a phone and only
   * a reading tells them apart. `SensorUnavailable` when none comes, `Cancelled` when `stop` or another
   * `start` comes first. Call it inside the press: the questions are asked before it first waits.
   */
  start(requestedHz: number): Promise<Result<void>>;
  /** Hands over every reading there is. What stayed behind would be newer than what the core knows. */
  drain(): Promise<Result<OrientationSample[]>>;
  stop(): Promise<Result<void>>;
}

/**
 * The bits of `window` this adapter uses, so tests can supply them without a DOM. The constructors are
 * `unknown` because the DOM lib declares neither `requestPermission` nor `AbsoluteOrientationSensor`.
 */
export interface MotionWindow {
  DeviceOrientationEvent?: unknown;
  DeviceMotionEvent?: unknown;
  AbsoluteOrientationSensor?: unknown;
  screen?: unknown;
  addEventListener(type: string, listener: (event: Event) => void): void;
  removeEventListener(type: string, listener: (event: Event) => void): void;
}

type PermissionGate = { requestPermission: () => Promise<string> };

/** The shape of an OrientationSensor, which delivers by mutating itself and firing an event. */
interface OrientationSensorLike {
  quaternion: ArrayLike<number> | null;
  timestamp: number | null;
  addEventListener(type: string, listener: () => void): void;
  start(): void;
  stop(): void;
}

type OrientationSensorCtor = new (options: {
  frequency: number;
  referenceFrame: string;
}) => OrientationSensorLike;

function permissionGate(candidate: unknown): PermissionGate | null {
  return typeof (candidate as PermissionGate | undefined)?.requestPermission === 'function'
    ? (candidate as PermissionGate)
    : null;
}

export function createMotionSensorAccess(host: MotionWindow): MotionSensorAccess {
  let buffered: OrientationSample[] = [];
  let live: MotionSource = 'none';
  let listener: ((event: Event) => void) | null = null;
  let motionListener: ((event: Event) => void) | null = null;
  let sensor: OrientationSensorLike | null = null;
  // Why nothing is running, when something used to be. A sensor that dies in the middle of a session has
  // no caller to tell, so `drain` hands this out.
  let lost: Status | null = null;
  // The most recent measured rate, in the event's own milliseconds. Kept in the chassis frame it came in
  // and converted when it is attached: the user turns the phone during a session, and both halves of a
  // sample have to be converted with one screen angle.
  let latestRate: { alpha: number; beta: number; gamma: number; atMs: number } | null = null;
  // Answers the start that is waiting for its first reading. Calling it again does nothing.
  let answerStart: (outcome: Result<void>) => void = () => {};
  // Moves on with every teardown, so a start that was waiting for a person knows it has been replaced.
  let turn = 0;

  /**
   * How far the page is turned under the device. Read for every sample, because the user turns the phone
   * during a session. A host with no Screen Orientation API is unrotated.
   */
  function screenAngleDeg(): number {
    const orientation = (host.screen as { orientation?: { angle?: number } } | undefined)?.orientation;
    return typeof orientation?.angle === 'number' ? orientation.angle : 0;
  }

  /**
   * The rate to attach to an attitude taken at this moment, if there is a fresh one. Attached, and not a
   * sample of its own, because the engine fuses a prediction and a reading of the same instant.
   */
  function rateFor(timestampNs: number, screenAngleDeg: number): Vec3 | undefined {
    if (!latestRate) return undefined;
    const skewMs = Math.abs(timestampNs / 1e6 - latestRate.atMs);
    if (skewMs > MAX_RATE_SKEW_MS) return undefined;
    return angularVelocityFromRotationRate(
      latestRate.alpha,
      latestRate.beta,
      latestRate.gamma,
      screenAngleDeg,
    );
  }

  function push(sample: Omit<OrientationSample, 'screenAngleDeg'>, screenAngleDeg: number) {
    const rate = rateFor(sample.timestampNs, screenAngleDeg);
    buffered.push(
      rate ? { ...sample, angularVelocity: rate, screenAngleDeg } : { ...sample, screenAngleDeg },
    );
    if (buffered.length > MAX_BUFFERED_SAMPLES) {
      buffered = buffered.slice(-MAX_BUFFERED_SAMPLES);
    }
    answerStart(ok(undefined));
  }

  function detect(): MotionCapability {
    // What the platform has an API for. Each sample says for itself whether its rate was measured
    // (ADR 0025), so claiming too much here does no harm.
    if (host.DeviceMotionEvent && (host.AbsoluteOrientationSensor || host.DeviceOrientationEvent)) {
      return 'GyroAccel';
    }
    if (host.AbsoluteOrientationSensor || host.DeviceOrientationEvent) return 'OrientationOnly';
    return 'None';
  }

  /**
   * Asks for the motion grant, and reports whether there is one. A no is not a failed start: iOS has a
   * gate for each event, and a session without rates still runs on its attitudes.
   */
  async function askForRates(): Promise<boolean> {
    if (!host.DeviceMotionEvent) return false;
    const gate = permissionGate(host.DeviceMotionEvent);
    if (!gate) return true;
    try {
      return (await gate.requestPermission()) === 'granted';
    } catch {
      // Rejected where the call did not follow a press, which comes to the same as a no.
      return false;
    }
  }

  function listenForRates(): void {
    motionListener = (rawEvent: Event) => {
      const event = rawEvent as DeviceMotionEvent;
      const rate = event.rotationRate;
      // Null is what a device without a gyroscope sends. Zero is a real rate, so a missing axis is not
      // filled in with one.
      if (
        !rate ||
        rate.alpha === null ||
        rate.beta === null ||
        rate.gamma === null ||
        rate.alpha === undefined ||
        rate.beta === undefined ||
        rate.gamma === undefined
      ) {
        // The platform has stopped measuring, so the last rate is no longer one.
        latestRate = null;
        return;
      }
      latestRate = {
        alpha: rate.alpha,
        beta: rate.beta,
        gamma: rate.gamma,
        atMs: event.timeStamp ?? 0,
      };
    };
    host.addEventListener('devicemotion', motionListener);
  }

  async function askForAttitude(): Promise<Result<void>> {
    const gate = permissionGate(host.DeviceOrientationEvent);
    if (!gate) return ok(undefined);
    try {
      const outcome = await gate.requestPermission();
      return outcome === 'granted'
        ? ok(undefined)
        : err('SensorPermissionDenied', COMPONENT, `permission ${outcome}`);
    } catch (cause) {
      // Rejected where the call did not follow a press, which comes to the same as a no.
      return err('SensorPermissionDenied', COMPONENT, String(cause));
    }
  }

  /**
   * Stops listening to everything and forgets what was heard: a session must not begin with where the
   * phone was during the last one.
   */
  function teardown() {
    stopSensor();
    if (listener) host.removeEventListener('deviceorientation', listener);
    if (motionListener) host.removeEventListener('devicemotion', motionListener);
    listener = null;
    motionListener = null;
    latestRate = null;
    live = 'none';
    turn += 1;
    answerStart(err('Cancelled', COMPONENT, 'stopped before the first reading'));
    buffered = [];
  }

  function stopSensor() {
    live = 'none';
    if (!sensor) return;
    try {
      sensor.stop();
    } catch {
      /* already dead; nothing here can act on it */
    }
    sensor = null;
  }

  /**
   * Starts the quaternion sensor, or reports that there is none to start.
   *
   * A sensor can fail two ways and only one of them is synchronous: the constructor throws a
   * SecurityError where the permissions policy forbids it, and `start()` reports a missing
   * gyroscope later, through an error event. Both land on the fallback.
   */
  function startSensor(requestedHz: number): boolean {
    const ctor = host.AbsoluteOrientationSensor as OrientationSensorCtor | undefined;
    if (!ctor) return false;

    try {
      // The device's frame and not the screen's, so that both sources get the screen's rotation from
      // orientation.ts and the tests can hold them to one answer.
      const started = new ctor({ frequency: requestedHz, referenceFrame: 'device' });
      started.addEventListener('reading', () => {
        // A sensor that has been replaced keeps its listeners, and one whose `stop` threw keeps sending. Its
        // readings and its failure are not the live sensor's.
        if (sensor !== started) return;
        const reading = started.quaternion;
        // A reading event with no quaternion is what a sensor fires before its first fix.
        if (!reading || reading.length < 4) return;
        const screen = screenAngleDeg();
        push(
          {
            timestampNs: Math.round((started.timestamp ?? 0) * 1e6),
            orientation: quaternionFromSensorReading(reading, screen),
          },
          screen,
        );
      });
      started.addEventListener('error', () => {
        if (sensor !== started) return;
        stopSensor();
        listenForAttitude();
      });
      // Before `start`, which may report a failure from inside the call.
      sensor = started;
      live = 'AbsoluteOrientationSensor';
      started.start();
      return true;
    } catch {
      stopSensor();
      return false;
    }
  }

  /**
   * Listens to the orientation event, which is what there is without a quaternion sensor. Where there is
   * no such event either, `drain` says so from then on: a sensor that dies in the middle of a session
   * has no caller left to tell.
   */
  function listenForAttitude(): void {
    if (!host.DeviceOrientationEvent) {
      lost = {
        code: 'SensorUnavailable',
        component: COMPONENT,
        detail: 'no orientation events on this device',
      };
      answerStart(err(lost.code, lost.component, lost.detail));
      return;
    }

    listener = (rawEvent: Event) => {
      const event = rawEvent as DeviceOrientationEvent;
      const { alpha, beta, gamma } = event;
      // Null is how a browser says that it has no attitude. Read as zero it would be a level phone facing
      // north, with a measurement's confidence (ADR 0015); a missing sample is a dropout, which the pose
      // engine handles. Zero itself is a real angle.
      if (
        alpha === null ||
        beta === null ||
        gamma === null ||
        alpha === undefined ||
        beta === undefined ||
        gamma === undefined
      ) {
        return;
      }
      const screen = screenAngleDeg();
      push(
        {
          timestampNs: Math.round((event.timeStamp ?? 0) * 1e6),
          orientation: quaternionFromDeviceOrientation(alpha, beta, gamma, screen),
        },
        screen,
      );
    };

    host.addEventListener('deviceorientation', listener);
    live = 'DeviceOrientation';
  }

  return {
    async capabilities() {
      return ok(detect());
    },

    source() {
      return live;
    },

    async start(requestedHz: number) {
      if (requestedHz <= 0) {
        return err('InvalidArgument', COMPONENT, 'sample rate must be positive');
      }
      if (detect() === 'None') {
        return err('SensorUnavailable', COMPONENT, 'no motion sensors on this device');
      }

      // A start may come while another is running, and two sources in one buffer cannot be told apart.
      teardown();

      const mine = turn;
      const superseded = () => mine !== turn;

      // Both questions before the first wait. A browser that asks takes them only during the press, and
      // waiting for an answer ends it.
      const attitude = askForAttitude();
      const rates = askForRates();
      const permitted = await attitude;
      if (superseded()) return err('Cancelled', COMPONENT, 'stopped before permission was given');
      if (!permitted.ok) return permitted;

      const first = new Promise<Result<void>>((resolve) => {
        answerStart = resolve;
      });
      if (!startSensor(requestedHz)) listenForAttitude();
      void rates.then((granted) => {
        if (granted && !superseded()) listenForRates();
      });

      const deadline = setTimeout(
        () => answerStart(err('SensorUnavailable', COMPONENT, 'the motion sensor sent no reading')),
        FIRST_READING_DEADLINE_MS,
      );
      const started = await first;
      clearTimeout(deadline);
      if (!started.ok && !superseded()) teardown();
      return started;
    },

    async drain() {
      if (live === 'none') {
        return lost
          ? err(lost.code, lost.component, lost.detail)
          : err('FailedPrecondition', COMPONENT, 'sensor is not running');
      }
      const taken = buffered;
      buffered = [];
      return ok(taken);
    },

    async stop() {
      teardown();
      // A session the caller ended is not one the sensor lost.
      lost = null;
      return ok(undefined);
    },
  };
}
