/**
 * Every message that crosses between the page and the worker the core runs in (ADR 0019).
 *
 * One file, imported by both sides, because this is the crossing that is *not* generated. The
 * facade's is: a method id and a byte array in, a byte array out, knowing nothing about names, so
 * it cannot drift. This one carries the host — camera capabilities, IMU batches and the latest
 * preview frame — and a hand written protocol is exactly what ADR 0009 built a generator to avoid
 * for the other boundary.
 * Keeping it in one file that both sides import is the cheap half of that discipline; if it grows
 * past a handful of messages it wants the expensive half too.
 *
 * Requests that expect an answer carry a `seq`. Pushes do not, because the core reads them from
 * resident state whenever it next looks and there is nothing to wait for (ADR 0014).
 */
import type { ExportedFile } from '../access/export-host';
import type { RuntimeCapabilities } from './core';

export interface CameraOpening {
  maxWidth: number;
  maxHeight: number;
  /** Frames per second the track settled on, or 0 when it will not say. */
  maxBurstFps: number;
  supportsTorch: boolean;
  supportsExposureLock: boolean;
  supportsWhiteBalanceLock: boolean;
  supportsFocusLock: boolean;
}

/** Which locks the page confirmed are held, read back off the track rather than assumed. */
export interface LockReport {
  exposure: boolean;
  whiteBalance: boolean;
  focus: boolean;
}

export type ToWorker =
  /** The core module is fetched at runtime, so the page passes the URL it resolved. */
  | { kind: 'boot'; seq: number; coreUrl: string }
  | { kind: 'call'; seq: number; method: string; args: Uint8Array }
  | {
      kind: 'capabilities';
      seq: number;
      hardwareConcurrency: number;
      crossOriginIsolated: boolean;
    }
  /** Awaits the document host's pending writes. The client calls it when hidden and on unload. */
  | { kind: 'flush'; seq: number }
  | { kind: 'camera'; opened: CameraOpening | null }
  // The camera the page is holding has changed, rather than been opened or lost (ADR 0045). A
  // separate kind because it must not be able to create one: see `refreshCamera` in capture-host.
  | { kind: 'camera-refresh'; opened: CameraOpening }
  | { kind: 'motion'; capability: string }
  /** Flat doubles, `MOTION_SAMPLE_DOUBLES` per sample, transferred rather than copied. */
  | { kind: 'imu'; doubles: Float64Array }
  /**
   * What the camera shows, for the tick that follows and no other. As the browser's own frame, which the
   * worker reads if the core asks for it (ADR 0099).
   */
  | { kind: 'video-frame'; frame: VideoFrame }
  /**
   * The same as pixels that the page read back, from a browser that cannot do that: RGBA8, tightly
   * packed, transferred (ADR 0021).
   */
  | { kind: 'frame'; width: number; height: number; bytes: Uint8Array }
  /**
   * What the camera's locks actually settled on (ADR 0022).
   *
   * A push rather than a reply, because the core reads it as resident state: `SetLocks` is
   * synchronous and has nothing to wait with, so the page applies and confirms *before* arming
   * and this is what the port reads back.
   */
  | { kind: 'locks'; held: LockReport }
  /** Whether the browser shares files, which only a page can ask it. */
  | { kind: 'can-share'; can: boolean };

export type FromWorker =
  // `spill` says whether the browser gives the worker files. It is not a capability the core reads —
  // the composition root inside the module decides that from the same fact — but a page that
  // cannot spill will hit a ceiling early, and the client has to be able to say so rather than
  // present it as a mysterious refusal (ADR 0020).
  | {
    kind: 'booted'; seq: number; methods: string[]; spill: boolean;
    /** Absent from a worker from before it was sent, which is a page from before it too. */
    motionSampleLayout?: number | null;
    /** Whether the core and this page were generated from the same contracts. */
    sameContracts: boolean;
    /** Why the document store would not load, if it would not (ADR 0078). Absent as above. */
    storageError?: string | null;
    /** Whether this worker can read a `VideoFrame`. Absent as above, which is no. */
    readsVideoFrames?: boolean;
  }
  | { kind: 'result'; seq: number; bytes: Uint8Array }
  | { kind: 'capabilities'; seq: number; value: RuntimeCapabilities }
  /**
   * Whether the documents are kept as of the flush: why the store would not load, or why a
   * persist is failing now, and null once everything committed (ADR 0079).
   */
  | { kind: 'flushed'; seq: number; failing: string | null }
  /**
   * Anything that threw where a reply was expected. Startup is three failures now — the worker
   * boots, the module loads inside it, the store opens — so the detail travels rather than being
   * flattened into one message the client cannot act on.
   */
  | { kind: 'failed'; seq: number; detail: string }
  /** `ICameraAccess::Close` reached the host. Only the page can stop a MediaStream. */
  | { kind: 'closeCamera' }
  /** The core wants the camera's locks back. Only the page can apply constraints to a track. */
  | { kind: 'releaseLocks' }
  /** A camera's frame could not be read here after all. The page sends pixels from then on. */
  | { kind: 'unreadableFrame' }
  /** A file for the person who asked for one, before the answer to the call that wrote it. */
  | { kind: 'file'; file: ExportedFile }
  /**
   * Whether the document store is saving changed: why it is failing, or null once everything is
   * saved again, which after a lost database never comes. Pushed, since the persist that fails is
   * one nobody asked for (ADR 0079).
   */
  | { kind: 'persisting'; failing: string | null };
