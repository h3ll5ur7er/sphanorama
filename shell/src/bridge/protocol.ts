/**
 * Every message between the page and the worker the core runs in (ADR 0019). Written by hand, so it is in
 * one file that both sides import.
 *
 * A request has a `seq`, and its answer has the same one. A push has none: the core reads what it brought
 * the next time it looks (ADR 0014).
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

/** The locks the camera holds, as read back from its track. */
export interface LockReport {
  exposure: boolean;
  whiteBalance: boolean;
  focus: boolean;
}

export type ToWorker =
  /** The page resolves the address, since it knows the base path. */
  | { kind: 'boot'; seq: number; coreUrl: string }
  | { kind: 'call'; seq: number; method: string; args: Uint8Array }
  | {
      kind: 'capabilities';
      seq: number;
      hardwareConcurrency: number;
      crossOriginIsolated: boolean;
    }
  /** Saves what waits to be saved. The page asks for it when it is hidden or left. */
  | { kind: 'flush'; seq: number }
  | { kind: 'camera'; opened: CameraOpening | null }
  // The camera the page holds is set differently now (ADR 0045). A kind of its own, because it must not be
  // able to open one: see `refreshCamera` in capture-host.ts.
  | { kind: 'camera-refresh'; opened: CameraOpening }
  | { kind: 'motion'; capability: string }
  /** Flat doubles, `MOTION_SAMPLE_DOUBLES` per sample, transferred rather than copied. */
  | { kind: 'imu'; doubles: Float64Array }
  /**
   * What the camera shows, for the tick that follows and no other: the browser's own frame, which the
   * worker reads if the core asks for it (ADR 0099).
   */
  | { kind: 'video-frame'; frame: VideoFrame }
  /**
   * The same from a browser that cannot do that, as pixels that the page read back: RGBA8, tightly packed,
   * transferred (ADR 0021).
   */
  | { kind: 'frame'; width: number; height: number; bytes: Uint8Array }
  /**
   * Sent before a burst is armed, because the core reads it inside `SetLocks`, which cannot wait (ADR
   * 0022).
   */
  | { kind: 'locks'; held: LockReport }
  /** Whether the browser shares files, which only a page can ask it. */
  | { kind: 'can-share'; can: boolean };

export type FromWorker =
  | {
      kind: 'booted';
      seq: number;
      methods: string[];
      /** Whether the browser gives the worker files for photos. */
      spill: boolean;
      /** Null where the core does not name one (ADR 0074). */
      motionSampleLayout: number | null;
      /** Whether the core and this page were generated from the same contracts. */
      sameContracts: boolean;
      /** Why the document store would not load, or null (ADR 0078). */
      storageError: string | null;
      /** Whether this worker can read a `VideoFrame`. */
      readsVideoFrames: boolean;
    }
  | { kind: 'result'; seq: number; bytes: Uint8Array }
  | { kind: 'capabilities'; seq: number; value: RuntimeCapabilities }
  /** Why not everything is saved after the flush, or null (ADR 0079). */
  | { kind: 'flushed'; seq: number; failing: string | null }
  /** What was thrown where an answer was expected: by the module, by a store or by a call. */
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
   * Why the document store is not saving, or null once it is again, which never comes after a lost
   * database. A push, since the save that failed is one nobody asked for (ADR 0079).
   */
  | { kind: 'persisting'; failing: string | null };
