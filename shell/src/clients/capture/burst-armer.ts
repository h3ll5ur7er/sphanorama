/**
 * Arming a burst: the camera's locks first, then the core, and one at a time.
 *
 * The locks are applied and confirmed before the core is asked, because the burst's first frame
 * comes on the very next tick and the core reads the lock state through a port that cannot wait for
 * the camera (ADR 0022).
 */
import type {
  BurstSpec, CaptureGuidance, NodeId, Result,
} from '../../../../contracts/ts/contracts';
import type { LockReport } from '../../bridge/protocol';
import type { CameraHold, HeldLocks } from './camera-hold';

export interface ArmerPorts {
  camera: Pick<CameraHold,
    'held' | 'takenAway' | 'lockable' | 'lock' | 'confirm' | 'record' | 'release'>;
  arm(node: NodeId, burst: BurstSpec): Promise<Result<void>>;
  /** Whether the capture loop has stopped. A burst advances on its ticks and on nothing else. */
  loopStopped(): boolean;
  /** Shows a line long enough to be read. */
  say(line: string): void;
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
  /** What a tick said of the burst. */
  heard(action: CaptureGuidance['action']): void;
  /** The core has no burst any more. */
  over(): void;
}

const LOCK_WORDS: [keyof LockReport, string][] = [
  ['exposure', 'exposure'], ['whiteBalance', 'white balance'], ['focus', 'focus'],
];

export function createBurstArmer(ports: ArmerPorts): BurstArmer {
  const { camera, say } = ports;
  const now: BurstState = { arming: false, armed: false, firing: false };

  /**
   * Why an arm must not go ahead, or null when it may: the most telling reason first, since a camera
   * that was taken away is also closed, and either stops the loop.
   *
   * Asked of the camera as well as the loop, because an arm hands the core the camera's locks and
   * capabilities, and landing those after a close would give it a camera that is not there.
   */
  const cannotArm = (): { say: string; row: string } | null => {
    if (camera.takenAway()) {
      return {
        say: 'the camera was taken away — not capturing',
        row: 'the camera was taken away mid-arm',
      };
    }
    if (!camera.held()) {
      return { say: 'the camera is closed — not capturing', row: 'the camera was closed mid-arm' };
    }
    if (ports.loopStopped()) {
      return {
        say: 'the core stopped answering — reload to start again',
        row: 'the core stopped answering mid-arm',
      };
    }
    return null;
  };

  /**
   * An arm that came to nothing. The core releases the locks when a burst ends, and here there was
   * none, so they are given back from here. Recorded first: the release says what it releases.
   */
  const giveUp = (line: string, row?: string): false => {
    if (row !== undefined) camera.record(row);
    camera.release();
    say(line);
    return false;
  };

  const armOnce = async (node: NodeId): Promise<boolean> => {
    const wanted = camera.lockable();
    let held: HeldLocks;
    let answer: Result<void>;
    try {
      const write = await camera.lock(wanted);
      // The camera and the loop can both have gone while the write was out, and nothing awaits
      // between here and the two calls to the core.
      const gone = cannotArm();
      if (gone !== null) return giveUp(gone.say, gone.row);
      if (!write.answered) {
        // The write is still on its way to the track, so a burst now would straddle whatever it
        // changes, and the core would have been told that nothing was locked.
        return giveUp('the camera is not answering — not capturing',
                      'the camera did not answer the lock request');
      }
      held = write.done;
      camera.confirm(wanted, held);
      const got = held.ok ? held.value : { exposure: false, whiteBalance: false, focus: false };
      answer = await ports.arm(node, {
        frameCount: 5, intervalMs: 80,
        // A camera that has just taken a focus lock focuses again to honour it (ADR 0032).
        settleMs: 150,
        // What came back held, never what was asked for: a burst that believes in a lock it does not
        // have compares frames on sharpness while the exposure moves under them (ADR 0022).
        lockExposure: got.exposure, lockWhiteBalance: got.whiteBalance, lockFocus: got.focus,
      });
    } catch (cause) {
      const gone = cannotArm();
      return gone !== null ? giveUp(gone.say, gone.row)
        : giveUp(`arming failed: ${cause instanceof Error ? cause.message : String(cause)}`);
    }
    // The core has the burst, and no tick is coming that would finish it or release its locks.
    const lost = cannotArm();
    if (lost !== null) return giveUp(lost.say);
    if (!answer.ok) {
      // The detail too: one code covers a burst already in flight and a camera off the cell, and
      // only the second is something the person holding the phone can do anything about.
      return giveUp(`arming failed: ${answer.status.code} — ${answer.status.detail}`);
    }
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
      const cannot = cannotArm();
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
        return await armOnce(node);
      } finally {
        now.arming = false;
      }
    },
    state: () => now,
    heard(action) {
      now.firing = action === 'Firing';
      // `Seek` can be the answer to a tick that was on its way before the burst was armed.
      if (action !== 'Seek') now.armed = false;
    },
    over() {
      now.armed = false;
      now.firing = false;
    },
  };
}
