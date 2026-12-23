/**
 * The core as the page has it: a `CoreRuntime` whose calls cross to a worker (ADR 0019). `coreFrom` types
 * it as it types a module in this context, so a client cannot tell the two apart.
 */
import { coreFrom, type CoreRuntime, type HostState, type RuntimeCapabilities, type SphanoramaCore }
  from './core';
import type { ExportedFile } from '../access/export-host';
import type { FrameTaker, GrabbedFrame } from '../access/preview-frame';
import type { CameraOpening, FromWorker, LockReport, ToWorker } from './protocol';

/**
 * A request without the number that pairs it with its answer. Distributive, because a plain `Omit` of a
 * union keeps only the fields that all its members have.
 */
type Unsequenced<T> = T extends { seq: number } ? Omit<T, 'seq'> : never;

/** The bits of `Worker` this uses, so a test can stand in for one without a browser. */
export interface WorkerLike {
  postMessage(message: ToWorker, transfer?: Transferable[]): void;
  addEventListener(type: 'message', listener: (event: MessageEvent<FromWorker>) => void): void;
  /**
   * `error` is a script that would not load or a core that stopped (`CoreStopped`), and `messageerror` a
   * message that could not be read. Neither says which call it is about.
   */
  addEventListener(type: 'error' | 'messageerror', listener: (event: unknown) => void): void;
  terminate?(): void;
}

/** What the page pushes across, and what the worker asks of it. */
export interface RemoteCore extends CoreRuntime, FrameTaker {
  setCamera(opened: CameraOpening | null): void;
  /** How the camera the page holds is set now. Cannot open one: see `refreshCamera` in capture-host.ts. */
  refreshCamera(opened: CameraOpening): void;
  setMotion(capability: string): void;
  pushMotion(doubles: Float64Array): void;
  /**
   * What the camera shows, for the tick asked for next. By transfer, so neither can be used here afterwards
   * (ADR 0021, ADR 0099).
   */
  pushFrame(frame: GrabbedFrame): void;
  pushVideoFrame(frame: VideoFrame): void;
  /**
   * The locks the camera settled on. Sent before a burst is armed, which is when the core reads them (ADR
   * 0022).
   */
  setLocks(held: LockReport): void;
  setCanShare(can: boolean): void;
  flush(): Promise<string | null>;
  /** Fires when `ICameraAccess::Close` reached the host: only the page can stop a MediaStream. */
  onCloseCamera(handler: () => void): void;
  /**
   * Fires when the worker's document store stops saving, when it saves again, and when the worker dies,
   * which is for good. At once if it is not saving when this is registered.
   */
  onPersistChange(handler: (failing: string | null) => void): void;
  /** Fires when the core wants the locks back: only the page can apply constraints to a track. */
  onReleaseLocks(handler: () => void): void;
  /** Fires with each file the core exports, before the call that asked for it is answered. */
  onFile(handler: (file: ExportedFile) => void): void;
  /**
   * Whether the browser gives the worker files for photos. Without them a capture is only in memory, which
   * a person has to hear before starting one (ADR 0097).
   */
  canSpill(): boolean;
  /**
   * Why the worker's document store would not load, or null. Nothing else says it: the core then lists no
   * captures, and a capture may be there all the same (ADR 0078).
   */
  storageError(): string | null;
}

export interface RemoteCoreHandle {
  core: SphanoramaCore;
  remote: RemoteCore;
}

export async function connectCore(worker: WorkerLike, coreUrl: string): Promise<RemoteCoreHandle> {
  const pending = new Map<number, { resolve: (m: FromWorker) => void; reject: (e: Error) => void }>();
  let closeCamera: () => void = () => {};
  let releaseLocks: () => void = () => {};
  let takeFile: (file: ExportedFile) => void = () => {};
  let persistChange: (failing: string | null) => void = () => {};
  // For a handler that is registered after it was pushed: only a change is pushed, so it would never hear.
  let persisting: string | null = null;
  let readsVideoFrames = false;
  let seq = 0;
  // For good: a call after that has to fail at once, and not wait for an answer that nobody will send.
  let dead: Error | null = null;

  /**
   * Fails every call that waits and every later one. They would wait for ever, and the page with them on
   * its first screen, since what writes the failure there comes after the boot.
   */
  const die = (reason: string): void => {
    if (dead) return;
    dead = new Error(reason);
    for (const waiting of pending.values()) waiting.reject(dead);
    pending.clear();
    worker.terminate?.();
    // The documents it had not saved went with it, and no push will say so.
    persisting = reason;
    persistChange(reason);
  };

  worker.addEventListener('error', (event: unknown) => {
    const message = (event as { message?: string } | null)?.message;
    die(`the core worker failed: ${message ?? 'no detail'}`);
  });
  worker.addEventListener('messageerror', () => {
    die('the core worker sent a message this page could not deserialise');
  });

  worker.addEventListener('message', (event: MessageEvent<FromWorker>) => {
    const message = event.data;
    if (message.kind === 'closeCamera') {
      closeCamera();
      return;
    }
    if (message.kind === 'releaseLocks') {
      releaseLocks();
      return;
    }
    if (message.kind === 'unreadableFrame') {
      readsVideoFrames = false;
      return;
    }
    if (message.kind === 'file') {
      takeFile(message.file);
      return;
    }
    if (message.kind === 'persisting') {
      // The death said it is not saving, and what a dead worker last sent cannot take that back.
      if (dead) return;
      persisting = message.failing;
      persistChange(message.failing);
      return;
    }
    const waiting = pending.get(message.seq);
    if (!waiting) return;
    pending.delete(message.seq);
    if (message.kind === 'failed') waiting.reject(new Error(message.detail));
    else waiting.resolve(message);
  });

  const ask = (message: Unsequenced<ToWorker>, transfer?: Transferable[]) =>
    new Promise<FromWorker>((resolve, reject) => {
      if (dead) {
        reject(dead);
        return;
      }
      const id = ++seq;
      pending.set(id, { resolve, reject });
      worker.postMessage({ ...message, seq: id } as ToWorker, transfer);
    });

  // A worker that did not start is ended here, since nobody will have it to end it later.
  let booted: FromWorker;
  try {
    booted = await ask({ kind: 'boot', coreUrl });
  } catch (cause) {
    die(`the core worker failed to boot: ${cause instanceof Error ? cause.message : String(cause)}`);
    throw cause;
  }
  if (booted.kind !== 'booted') {
    die('the worker answered boot with something else');
    throw new Error('the worker answered boot with something else');
  }
  const methodNames = booted.methods;
  readsVideoFrames = booted.readsVideoFrames ?? false;

  const motionSampleLayout = booted.motionSampleLayout ?? null;
  const sameContracts = booted.sameContracts;
  const runtime: CoreRuntime = {
    methods: () => methodNames,
    motionSampleLayout: () => motionSampleLayout,
    sameContracts: () => sameContracts,

    async capabilities(host: HostState): Promise<RuntimeCapabilities> {
      const answer = await ask({
        kind: 'capabilities',
        hardwareConcurrency: host.hardwareConcurrency,
        crossOriginIsolated: host.crossOriginIsolated,
      });
      if (answer.kind !== 'capabilities') throw new Error('the worker answered with something else');
      return answer.value;
    },

    async call(method: string, args: Uint8Array): Promise<Uint8Array> {
      const answer = await ask({ kind: 'call', method, args });
      if (answer.kind !== 'result') throw new Error('the worker answered a call with something else');
      return answer.bytes;
    },
  };

  const remote: RemoteCore = {
    ...runtime,
    setCamera: (opened) => worker.postMessage({ kind: 'camera', opened }),
    refreshCamera: (opened) => worker.postMessage({ kind: 'camera-refresh', opened }),
    setMotion: (capability) => worker.postMessage({ kind: 'motion', capability }),
    pushMotion: (doubles) => worker.postMessage({ kind: 'imu', doubles }, [doubles.buffer]),
    pushFrame: ({ width, height, bytes }) =>
      worker.postMessage({ kind: 'frame', width, height, bytes }, [bytes.buffer]),
    pushVideoFrame: (frame) => worker.postMessage({ kind: 'video-frame', frame }, [frame]),
    readsVideoFrames: () => readsVideoFrames,
    setLocks: (held) => worker.postMessage({ kind: 'locks', held }),
    setCanShare: (can) => worker.postMessage({ kind: 'can-share', can }),
    async flush(): Promise<string | null> {
      const answer = await ask({ kind: 'flush' });
      if (answer.kind !== 'flushed') {
        throw new Error('the worker answered a flush with something else');
      }
      return answer.failing;
    },
    onCloseCamera(handler: () => void) {
      closeCamera = handler;
    },
    onPersistChange(handler: (failing: string | null) => void) {
      persistChange = handler;
      if (persisting !== null) handler(persisting);
    },
    onReleaseLocks(handler: () => void) {
      releaseLocks = handler;
    },
    onFile(handler: (file: ExportedFile) => void) {
      takeFile = handler;
    },
    canSpill: () => booted.spill,
    storageError: () => booted.storageError ?? null,
  };

  return { core: coreFrom(runtime), remote };
}
