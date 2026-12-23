/** What the capture client's tests stand in for the browser and the core with. */
import type {
  CaptureGuidance,
  CapturePlan,
  CoverageState,
  NodeId,
  Quat,
  Result,
  Status,
  StatusCode,
} from '../../../../contracts/ts/contracts';
import type { CameraOpening, LockReport } from '../../bridge/protocol';
import type { CameraDevice } from './camera-hold';

export const ok = <T>(value: T): Result<T> => ({ ok: true, value });
export const refused = <T>(code: StatusCode, detail = '', component = 'Test'): Result<T> => ({
  ok: false,
  status: { code, component, detail } satisfies Status,
});

/** Lets everything that waits on an answer already given go on. */
export async function settle(): Promise<void> {
  for (let i = 0; i < 40; i++) await Promise.resolve();
}

/** An answer the test gives when it wants to. */
export function held<T>() {
  let give!: (value: T) => void;
  let fail!: (cause: unknown) => void;
  const answer = new Promise<T>((resolve, reject) => {
    give = resolve;
    fail = reject;
  });
  return { answer, give, fail };
}

/** A clock that only the test moves. */
export function handClock() {
  let nowMs = 0;
  let frames: (() => void)[] = [];
  let timers: { at: number; run: () => void }[] = [];
  return {
    now: () => nowMs,
    frame: (run: () => void) => {
      frames.push(run);
    },
    later: (run: () => void, ms: number) => {
      timers.push({ at: nowMs + ms, run });
    },
    /** How many callbacks wait for the next paint, which is how many loops are running. */
    waiting: () => frames.length,
    /** Lets `ms` go by and then paints once. */
    async paint(ms = 16) {
      nowMs += ms;
      const due = timers.filter((timer) => timer.at <= nowMs);
      timers = timers.filter((timer) => timer.at > nowMs);
      for (const { run } of due) run();
      const painted = frames;
      frames = [];
      for (const run of painted) run();
      await settle();
    },
  };
}

/** A track as the platform makes one: `stop` ends it without an event, and losing it sends one. */
export class FakeTrack extends EventTarget {
  readyState: 'live' | 'ended' = 'live';
  /** The browser's to change: the camera is still there and sends no pictures. */
  muted = false;
  stop(): void {
    this.readyState = 'ended';
  }
  lose(): void {
    this.readyState = 'ended';
    this.dispatchEvent(new Event('ended'));
  }
}

export function fakeStream(...tracks: FakeTrack[]): MediaStream {
  return { getTracks: () => tracks } as unknown as MediaStream;
}

export const LENS: CameraOpening = {
  maxWidth: 1280,
  maxHeight: 960,
  maxBurstFps: 30,
  supportsTorch: false,
  supportsExposureLock: true,
  supportsWhiteBalanceLock: true,
  supportsFocusLock: true,
};

/** A camera that opens a new track each time and gives whatever locks it is asked for. */
export function fakeDevice() {
  const tracks: FakeTrack[] = [];
  let stream: MediaStream | null = null;
  const writes: LockReport[] = [];
  const device = {
    async open() {
      const track = new FakeTrack();
      tracks.push(track);
      stream = fakeStream(track);
      return ok(LENS);
    },
    stream: () => stream,
    muted: () => tracks[tracks.length - 1]?.muted ?? false,
    capabilities: () => LENS,
    offeredModes: () => ({ exposure: ['manual'], whiteBalance: ['manual'], focus: ['manual'] }),
    async setLocks(wanted: LockReport) {
      writes.push(wanted);
      return ok(wanted);
    },
  } satisfies CameraDevice;
  return { device: device as CameraDevice, writes, tracks, track: () => tracks[tracks.length - 1] };
}

export const LEVEL: Quat = { w: 1, x: 0, y: 0, z: 0 };

export function planOf(...cells: number[]): CapturePlan {
  return {
    nodes: cells.map((id) => ({
      id: id as NodeId,
      targetOrientation: LEVEL,
      acceptanceConeDeg: 4,
      ringIndex: 0,
    })),
    spec: {
      strategy: 'Rings',
      horizontalFovDeg: 66,
      verticalFovDeg: 52,
      overlapTarget: 0.3,
      acceptanceConeDeg: 4,
      coverPoles: true,
      motion: 'GyroAccel',
    },
  } as unknown as CapturePlan;
}

/** Coverage of a plan in which only `done` is captured. */
export function covering(plan: CapturePlan, ...done: number[]): CoverageState {
  return {
    nodesTotal: plan.nodes.length,
    nodesSatisfied: done.length,
    coveredSolidAngleFraction: done.length / plan.nodes.length,
    holes: plan.nodes.map((node) => node.id).filter((id) => !done.includes(id as number)),
    underOverlapped: [],
  };
}

export const guidance = (over: Partial<CaptureGuidance> = {}): CaptureGuidance => ({
  targetNode: 1 as NodeId,
  angularErrorDeg: 12,
  rollErrorDeg: 0,
  stability: 1,
  action: 'Seek',
  aimKnown: true,
  heldFraction: 0,
  cameraStillLocked: false,
  saveState: 'Saved',
  ...over,
});
