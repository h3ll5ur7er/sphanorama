/**
 * Browser implementation of IMotionSensorAccess.
 *
 * The platforms' differences end here. iOS and Chrome ask the user, and take the question only during a
 * press; older versions of Chrome do not ask. A desktop has every constructor and no sensor behind
 * them. Above this file, motion is a capability and a stream of samples in the core's frame.
 *
 * Three sources, one sample. `RelativeOrientationSensor` is a gyroscope and gravity, reports a quaternion
 * and is preferred. `AbsoluteOrientationSensor` also follows the compass, which steel bends indoors, so
 * it only tells a capture that goes on which way it faces, and is followed only where there is no other
 * (ADR 0109).
 * `deviceorientation` reports an Euler triple whose parameterisation is degenerate in this app's primary
 * pose, and is the fallback (ADR 0017).
 */
import type { Quat, Vec3 } from '../../../contracts/ts/contracts';
import { bendAt, noBends, noteBend, type Bends } from './compass-bends';
import { err, ok, type Result, type Status } from './result';
import {
  angularVelocityFromRotationRate,
  headingFrom,
  turnBetween,
  quaternionFromDeviceOrientation,
  quaternionFromSensorReading,
  turnedAboutUp,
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

// How long the compass has been read before its word is taken. Its heading moves while the platform makes
// up its mind, and whatever is taken stands until the next start. An estimate, and time that a person
// waits after pressing start.
const NORTH_SETTLES_MS = 500;

// How long a start waits for the compass's first word, once the gyroscope has spoken. Also an estimate.
const COMPASS_WAKES_MS = 1500;

// Often enough to see every ten degrees of a turn, and no work for the phone.
const COMPASS_HZ = 10;

// How far a phone may turn between two words of the compass and count as held still. A compass is behind
// a phone that turns, and nobody knows by how much.
const STILL_RADIANS = (2 * Math.PI) / 180;

export type MotionCapability = 'None' | 'OrientationOnly' | 'GyroAccel' | 'GyroAccelMag';

/** Which of the platform's APIs is live. Reported so a phone can be diagnosed from its screen. */
export type MotionSource = 'none' | QuaternionSource | 'DeviceOrientation';

type QuaternionSource = 'RelativeOrientationSensor' | 'AbsoluteOrientationSensor';

export interface OrientationSample {
  timestampNs: number;
  /** The viewfinder's attitude in the core's frame — already converted (ADR 0017). */
  orientation: Quat;
  /**
   * The gyroscope's rate at that moment, in rad/s in the same frame. Absent rather than zero when nothing
   * measured one, because zero is a real rate: it would report a phone in mid-swing as still (ADR 0025).
   */
  angularVelocity?: Vec3;
  /** Whether the turn about the vertical is a compass's, which steel bends. */
  headingFromCompass: boolean;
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
   *
   * `bends` is what earlier starts of the same capture learned about the compass. It is added to while
   * the sensors run, and keeps this start facing as they did.
   */
  start(requestedHz: number, bends?: Bends): Promise<Result<void>>;
  /** Hands over every reading there is. What stayed behind would be newer than what the core knows. */
  drain(): Promise<Result<OrientationSample[]>>;
  stop(): Promise<Result<void>>;
}

/**
 * The bits of `window` this adapter uses, so tests can supply them without a DOM. The constructors are
 * `unknown` because the DOM lib declares neither `requestPermission` nor the orientation sensors.
 */
export interface MotionWindow {
  DeviceOrientationEvent?: unknown;
  DeviceMotionEvent?: unknown;
  RelativeOrientationSensor?: unknown;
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
  // Running beside it, not followed.
  let compass: OrientationSensorLike | null = null;
  let bends = noBends();
  let deadline: ReturnType<typeof setTimeout> | undefined;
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
    const attitude =
      host.RelativeOrientationSensor || host.AbsoluteOrientationSensor || host.DeviceOrientationEvent;
    if (!attitude) return 'None';
    return host.DeviceMotionEvent ? 'GyroAccel' : 'OrientationOnly';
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
    stopExpecting();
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

  /** From the first source on, and not anew for one that takes over before anything was read. */
  function expectReading() {
    deadline ??= setTimeout(
      () => answerStart(err('SensorUnavailable', COMPONENT, 'the motion sensor sent no reading')),
      FIRST_READING_DEADLINE_MS,
    );
  }

  function stopExpecting() {
    clearTimeout(deadline);
    deadline = undefined;
  }

  function stopSensor() {
    live = 'none';
    stopCompass();
    sensor = letGo(sensor);
  }

  function stopCompass() {
    compass = letGo(compass);
  }

  /** What a sensor last read, or null: an event without a quaternion comes before the first fix. */
  function quaternionOf({ quaternion }: OrientationSensorLike): ArrayLike<number> | null {
    return quaternion && quaternion.length >= 4 ? quaternion : null;
  }

  function letGo(running: OrientationSensorLike | null): null {
    try {
      running?.stop();
    } catch {
      /* already dead; nothing here can act on it */
    }
    return null;
  }

  /**
   * Starts a quaternion sensor, or reports that there is none to start: the one that is a gyroscope and
   * gravity, and only without it the one that also follows the compass (ADR 0109).
   *
   * A sensor can fail two ways and only one of them is synchronous: the constructor throws a
   * SecurityError where the permissions policy forbids it, and `start()` reports a missing
   * gyroscope later, through an error event. Both land on the next source.
   */
  function startSensor(requestedHz: number): boolean {
    return (
      follow('RelativeOrientationSensor', requestedHz) || follow('AbsoluteOrientationSensor', requestedHz)
    );
  }

  function follow(source: QuaternionSource, requestedHz: number): boolean {
    const started = open(source, requestedHz);
    if (!started) return false;
    // How far its readings are turned to face as the capture does. Nothing is handed over before that is
    // known, or the first photos would face elsewhere than the rest.
    let north: number | null = null;
    // A sensor that has been replaced keeps its listeners, and one whose `stop` threw keeps sending. Its
    // readings and its failure are not the live sensor's.
    const hand = () => {
      const reading = sensor === started ? quaternionOf(started) : null;
      if (reading === null || north === null) return;
      const screen = screenAngleDeg();
      push(
        {
          timestampNs: Math.round((started.timestamp ?? 0) * 1e6),
          orientation: quaternionFromSensorReading(turnedAboutUp(reading, north), screen),
          headingFromCompass: source === 'AbsoluteOrientationSensor',
        },
        screen,
      );
    };

    if (source === 'AbsoluteOrientationSensor') {
      started.addEventListener('reading', () => {
        const reading = quaternionOf(started);
        // Once, and not for each direction: the turn of the whole capture is what must not change here.
        if (reading !== null) north ??= -bendAt(bends, reading);
        hand();
      });
    } else {
      // What the gyroscope calls ahead is wherever it was switched on, and only the compass can tell how
      // that lies to what an earlier start called ahead.
      const asked = open('AbsoluteOrientationSensor', COMPASS_HZ);
      compass = asked;
      // The compass's last word, how far it was ahead of the gyroscope at that moment, and where that was.
      let said: { compass: ArrayLike<number>; ahead: number; gyroscope: ArrayLike<number> } | null = null;
      let waiting = false;
      let settling = false;

      const face = () => {
        const reading = sensor === started ? quaternionOf(started) : null;
        if (reading === null || north !== null) return;
        if (said === null) {
          north = 0;
          // What was known is about the directions of an earlier start, which this one could not find.
          bends.fill(null);
        } else north = said.ahead - bendAt(bends, said.compass);
        hand();
      };
      // By the clock and not by the next reading: a phone that lies still sends one and no more.
      const waitForCompass = () => {
        if (sensor !== started || quaternionOf(started) === null) return;
        if (!waiting) {
          waiting = true;
          stopExpecting();
          setTimeout(() => said === null && face(), COMPASS_WAKES_MS);
        }
        if (said !== null && !settling) {
          settling = true;
          setTimeout(face, NORTH_SETTLES_MS);
        }
      };

      // Both as they are now, since the phone may be turning.
      const listen = () => {
        const reading = asked !== null && compass === asked ? quaternionOf(asked) : null;
        const ours = quaternionOf(started);
        if (reading === null || ours === null) return;
        const still = said !== null && turnBetween(said.gyroscope, ours) < STILL_RADIANS;
        said = {
          compass: Array.from(reading),
          ahead: headingFrom(ours, reading),
          gyroscope: Array.from(ours),
        };
        if (north !== null && still) noteBend(bends, reading, turnedAboutUp(ours, north));
      };

      started.addEventListener('reading', () => {
        // A compass that lies still speaks once, and that can be before the gyroscope does.
        if (said === null) listen();
        if (north !== null) hand();
        else if (compass === null) face();
        else waitForCompass();
      });
      asked?.addEventListener('reading', () => {
        listen();
        if (north === null) waitForCompass();
      });
      asked?.addEventListener('error', () => {
        if (compass !== asked) return;
        stopCompass();
        face();
      });
    }
    started.addEventListener('error', () => {
      if (sensor !== started) return;
      stopSensor();
      expectReading();
      if (source === 'RelativeOrientationSensor' && follow('AbsoluteOrientationSensor', requestedHz)) return;
      listenForAttitude();
    });
    // Before `start`, which may report a failure from inside the call.
    sensor = started;
    live = source;
    try {
      compass?.start();
      started.start();
    } catch {
      stopSensor();
      return false;
    }
    return true;
  }

  /** One of the two quaternion sensors, or null where there is none or the page may not have it. */
  function open(source: QuaternionSource, requestedHz: number): OrientationSensorLike | null {
    const ctor = host[source] as OrientationSensorCtor | undefined;
    if (!ctor) return null;
    try {
      // The device's frame and not the screen's, so that every source gets the screen's rotation from
      // orientation.ts and the tests can hold them to one answer.
      return new ctor({ frequency: requestedHz, referenceFrame: 'device' });
    } catch {
      return null;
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
          // Firefox's is, and the others' is not.
          headingFromCompass: event.absolute === true,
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

    async start(requestedHz: number, known: Bends = noBends()) {
      if (requestedHz <= 0) {
        return err('InvalidArgument', COMPONENT, 'sample rate must be positive');
      }
      if (detect() === 'None') {
        return err('SensorUnavailable', COMPONENT, 'no motion sensors on this device');
      }

      // A start may come while another is running, and two sources in one buffer cannot be told apart.
      teardown();

      bends = known;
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
      expectReading();
      if (!startSensor(requestedHz)) listenForAttitude();
      void rates.then((granted) => {
        if (granted && !superseded()) listenForRates();
      });

      const started = await first;
      if (superseded()) return started;
      stopExpecting();
      if (!started.ok) teardown();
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
