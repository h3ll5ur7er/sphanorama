/**
 * Arming a burst: the camera's locks first, then the core, and one at a time.
 *
 * The locks are applied and confirmed before the core is asked, because the burst's first frame
 * comes on the very next tick and the core reads the lock state through a port that cannot wait for
 * the camera (ADR 0022).
 */
import type { BurstSpec, CaptureGuidance, NodeId, Result } from '../../../../contracts/ts/contracts';
import type { LockReport } from '../../bridge/protocol';
import type { CameraHold, HeldLocks } from './camera-hold';
import { describeStatus } from './status';

export interface ArmerPorts {
  camera: Pick<
    CameraHold,
    'held' | 'takenAway' | 'muted' | 'current' | 'lockable' | 'lock' | 'confirm' | 'record' | 'release'
  >;
  arm(node: NodeId, burst: BurstSpec): Promise<Result<void>>;
  /** Whether the core stopped answering, which no tick or press changes any more. */
  coreGone(): boolean;
  /** Shows a line long enough to be read. */
  say(line: string): void;
  /** Notes for Diagnostics what the core or the camera answered. */
  failed(reason: string): void;
}

export interface BurstState {
  /** The locks may be applied and the core has not answered yet. */
  arming: boolean;
  /** The core took the burst, and guidance has not spoken for it yet. */
  armed: boolean;
  /** The last guidance said the burst is filling. */
  firing: boolean;
}

export interface BurstArmer {
  /** Whether a burst was armed. Every way it can fail ends as `false` and a line on the screen. */
  arm(node: NodeId): Promise<boolean>;
  state(): Readonly<BurstState>;
  /** What a tick said of the burst, and of the locks of the last one. */
  heard(guidance: Pick<CaptureGuidance, 'action' | 'cameraStillLocked'>): void;
  /** The core has no burst any more. */
  over(): void;
}

/** Why nothing is captured: the line on the screen, and the locks row in Diagnostics. */
interface Reason {
  say: string;
  row: string;
}

const LOCK_WORDS: [keyof LockReport, string][] = [
  ['exposure', 'exposure'],
  ['whiteBalance', 'white balance'],
  ['focus', 'focus'],
];

export function createBurstArmer(ports: ArmerPorts): BurstArmer {
  const { camera, say } = ports;
  const now: BurstState = { arming: false, armed: false, firing: false };
  let releasing = false;

  /**
   * Why there is nothing left to capture with on this camera, or null: the most telling reason first,
   * since each of them also closes the camera.
   *
   * An arm hands the core the camera's locks and capabilities. Landing those after a close would give
   * it a camera that is not there, and after the next opening, locks that the new one does not have.
   */
  const whatWent = (on: MediaStream | null): Reason | null => {
    if (ports.coreGone()) {
      return {
        say: 'the app stopped working — reload to go on',
        row: 'the core stopped answering mid-arm',
      };
    }
    if (camera.takenAway()) {
      return {
        say: 'the camera was taken away — not capturing',
        row: 'the camera was taken away mid-arm',
      };
    }
    if (!camera.held() || camera.current() !== on) {
      return { say: 'the camera is closed — not capturing', row: 'the camera was closed mid-arm' };
    }
    return null;
  };

  /**
   * Why an arm on this camera must not go ahead, or null when it may. A muted camera leaves its last
   * picture on the screen, and a burst would keep that one five times.
   */
  const cannotArm = (on: MediaStream | null): Reason | null =>
    whatWent(on) ??
    (camera.muted()
      ? {
          say: 'no picture is coming from the camera — end a phone call, or close other apps that use it',
          row: 'the camera sent no picture mid-arm',
        }
      : null);

  /**
   * An arm that came to nothing. The core releases the locks when a burst ends, and here there was
   * none, so they are given back from here. Recorded first: the release says what it releases.
   */
  const giveUp = (line: string, row?: string): false => {
    if (row !== undefined) camera.record(row);
    void camera.release();
    say(line);
    return false;
  };

  const refused = (reason: string): false => {
    ports.failed(reason);
    return giveUp('could not capture that cell — keep the circle on it to try again');
  };

  const armOnce = async (node: NodeId, on: MediaStream | null): Promise<boolean> => {
    const wanted = camera.lockable();
    let held: HeldLocks;
    let answer: Result<void>;
    try {
      const write = await camera.lock(wanted);
      // The camera and the core can both have gone while the write was out, and nothing awaits
      // between here and the two calls to the core.
      const cannot = cannotArm(on);
      if (cannot !== null) return giveUp(cannot.say, cannot.row);
      if (!write.answered) {
        // The write is still on its way to the track, so a burst now would straddle whatever it
        // changes, and the core would have been told that nothing was locked.
        return giveUp(
          'the camera is not answering — not capturing',
          'the camera did not answer the lock request',
        );
      }
      held = write.done;
      camera.confirm(wanted, held);
      const got = held.ok ? held.value : { exposure: false, whiteBalance: false, focus: false };
      answer = await ports.arm(node, {
        frameCount: 5,
        intervalMs: 80,
        // A camera that has just taken a focus lock focuses again to honour it (ADR 0032).
        settleMs: 150,
        // What came back held, never what was asked for: a burst that believes in a lock it does not
        // have compares frames on sharpness while the exposure moves under them (ADR 0022).
        lockExposure: got.exposure,
        lockWhiteBalance: got.whiteBalance,
        lockFocus: got.focus,
      });
    } catch (cause) {
      const gone = whatWent(on);
      return gone !== null
        ? giveUp(gone.say, gone.row)
        : refused(cause instanceof Error ? cause.message : String(cause));
    }
    // The core has the burst, and no tick is coming that would finish it or release its locks. One is
    // where the camera is only muted, and it finds no picture.
    const lost = whatWent(on);
    if (lost !== null) return giveUp(lost.say);
    if (!answer.ok) return refused(describeStatus(answer.status));
    now.armed = true;
    const got = held;
    const missing = LOCK_WORDS.filter(([key]) => wanted[key] && !(got.ok && got.value[key]));
    if (missing.length > 0) {
      say(`capturing without ${missing.map(([, word]) => word).join(', ')} lock`);
    }
    return true;
  };

  return {
    async arm(node) {
      const on = camera.current();
      const cannot = cannotArm(on);
      if (cannot !== null) {
        say(cannot.say);
        return false;
      }
      if (now.arming || now.armed || now.firing) {
        // The core offers the cell again after two seconds, and a lock write may take three. Said,
        // because the ring has started over by then.
        say('still arming that cell — the camera has not answered yet');
        return false;
      }
      now.arming = true;
      try {
        return await armOnce(node, on);
      } finally {
        now.arming = false;
      }
    },
    state: () => now,
    heard({ action, cameraStillLocked }) {
      now.firing = action === 'Firing';
      // `Seek` can be the answer to a tick that was on its way before the burst was armed.
      if (action !== 'Seek') now.armed = false;
      // The core could not give the last burst's locks back. Not while another one needs them, and
      // once at a time, because this comes on every tick.
      if (!cameraStillLocked || releasing || now.arming || now.armed || now.firing) return;
      releasing = true;
      void camera.release().finally(() => {
        releasing = false;
      });
    },
    over() {
      now.armed = false;
      now.firing = false;
    },
  };
}
