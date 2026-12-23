/**
 * The camera the page holds: opening it, noticing that it went, stopping it, and its locks.
 *
 * It stays on the page because a `MediaStream` cannot cross to the worker the core runs in
 * (ADR 0019), so everything the core knows about the camera is pushed from here.
 */
import type { CameraOpening, LockReport } from '../../bridge/protocol';
import type { Result } from '../../../../contracts/ts/contracts';
import { createLockWriteChain, type LockWrite } from './lock-writes';
import { describeLocks, type LockModes } from './status';

/** The page's camera adapter, as far as this uses it. */
export interface CameraDevice {
  open(): Promise<Result<CameraOpening>>;
  stream(): MediaStream | null;
  muted(): boolean;
  capabilities(): CameraOpening;
  offeredModes(): LockModes;
  setLocks(wanted: LockReport): Promise<Result<LockReport>>;
}

/** Where the core is told about the camera. */
export interface CameraNews {
  setCamera(opened: CameraOpening | null): void;
  /** What the camera already in hand is doing now. Cannot hand the core one it does not have. */
  refreshCamera(opened: CameraOpening): void;
  setLocks(held: LockReport): void;
}

export interface CameraScreen {
  show(stream: MediaStream | null): void;
  state(line: string): void;
  locks(line: string): void;
}

export type HeldLocks = Result<LockReport>;

export interface CameraHold {
  open(): Promise<Result<CameraOpening>>;
  /**
   * Whether there is a camera now. Asked of the tracks, because a stream whose tracks have all
   * ended is still a stream, and its `ended` event may not have been delivered yet.
   */
  held(): boolean;
  /** Whether it went away without the core asking, which an orderly close is not. */
  takenAway(): boolean;
  /** Whether it is in hand and sends no pictures, as during a phone call. The screen keeps the last one. */
  muted(): boolean;
  /** Which opening this is, so that whoever waited can tell whether the camera is still the same one. */
  current(): MediaStream | null;
  /** Switches the camera off, for the core or for the page. */
  close(): void;
  /** The locks this camera says it can take. Asking for more costs the burst (ADR 0022). */
  lockable(): LockReport;
  /** Asks for these locks, in turn with every other write to the camera's locks. */
  lock(wanted: LockReport): Promise<LockWrite<HeldLocks>>;
  /**
   * Tells the core what a lock request got, and what the camera has become with it: pinning a long
   * exposure can halve the frame rate, and the core paces the burst by that rate (ADR 0045).
   */
  confirm(wanted: LockReport, held: HeldLocks): void;
  /** What the locks row says of the last burst. Record before `release`, which adds to it. */
  record(line: string): void;
  /** Gives the locks back, after a burst or an arm that came to nothing. Resolves once answered. */
  release(): Promise<void>;
}

const NO_LOCKS: LockReport = { exposure: false, whiteBalance: false, focus: false };
const CAMERA_WENT: HeldLocks = {
  ok: false,
  status: { code: 'CameraUnavailable', component: 'CameraHold', detail: 'the camera is closed' },
};

export function createCameraHold(
  device: CameraDevice, core: CameraNews, screen: CameraScreen,
): CameraHold {
  let stream: MediaStream | null = null;
  let taken = false;
  let lockable = NO_LOCKS;
  // Empty where no burst has run on this camera.
  let recorded = '';
  /**
   * One queue for each opened camera, because a write that a lost camera never answers would hold up
   * the next one's for good. What still waits in an old queue says that its camera went, instead of
   * reaching the new one and unlocking a burst there.
   */
  const queueFor = (camera: MediaStream | null) => createLockWriteChain((wanted: LockReport) => (
    stream === camera ? device.setLocks(wanted) : Promise.resolve(CAMERA_WENT)));
  let write = queueFor(null);

  const stop = (which: MediaStream | null) => which?.getTracks().forEach((track) => track.stop());
  const record = (line: string) => {
    recorded = line;
    screen.locks(line);
  };

  return {
    async open() {
      const opened = await device.open();
      if (!opened.ok) {
        core.setCamera(null);
        stream = null;
        lockable = NO_LOCKS;
        screen.state('unavailable');
        return opened;
      }
      // Pushed before the core is asked to begin: it sizes the plan from the lens, through a port
      // that cannot wait for a message.
      core.setCamera(opened.value);
      lockable = {
        exposure: opened.value.supportsExposureLock,
        whiteBalance: opened.value.supportsWhiteBalanceLock,
        focus: opened.value.supportsFocusLock,
      };
      const mine = device.stream();
      stream = mine;
      write = queueFor(mine);
      taken = false;
      // Permission revoked, another app taking the lens, a phone call: the track ends and nobody
      // asked. The old stream's `ended` arrives after a new one is in hand, hence the first line.
      const lose = () => {
        if (mine === null || stream !== mine) return;
        // One track can end while another keeps the camera light on.
        stop(mine);
        taken = true;
        core.setCamera(null);
        screen.state('taken away');
      };
      for (const track of mine?.getTracks() ?? []) track.addEventListener('ended', lose);
      screen.state(`${opened.value.maxWidth}×${opened.value.maxHeight}`);
      screen.show(mine);
      return opened;
    },

    held: () => stream !== null && stream.getTracks().some((track) => track.readyState === 'live'),
    takenAway: () => taken,
    muted: () => stream !== null && device.muted(),
    current: () => stream,

    close() {
      if (stream === null) return;
      stop(stream);
      stream = null;
      recorded = '';
      core.setCamera(null);
      screen.show(null);
      // A camera that was taken away stays said to have been.
      if (!taken) screen.state('off');
    },

    lockable: () => lockable,
    lock: (wanted) => write(wanted),

    confirm(wanted, held) {
      core.setLocks(held.ok ? held.value : NO_LOCKS);
      core.refreshCamera(device.capabilities());
      record(describeLocks(wanted, held, device.offeredModes()));
    },

    record,

    async release() {
      core.setLocks(NO_LOCKS);
      // Taken now, because the camera can be closed, and the record dropped, before the write lands.
      const had = recorded;
      screen.locks(describeRelease(had, await write(NO_LOCKS)));
    },
  };
}

/** The locks row after a release, from what the write came back with rather than from asking. */
function describeRelease(had: string, write: LockWrite<HeldLocks>): string {
  if (had === '') return 'no burst has run yet';
  if (!write.answered) return `${had} · release not answered`;
  if (write.done.ok) return `${had} · released`;
  // A camera that went is not one that would not let go. Only the second leaves the next burst
  // starting with its exposure pinned (ADR 0022).
  return write.done.status.code === 'CameraUnavailable'
    ? `${had} · the camera went before the locks could be given back`
    : `${had} · release refused — ${write.done.status.detail || write.done.status.code}`;
}
