/**
 * Browser implementation of ICameraAccess — the parts of it that are asynchronous.
 *
 * Opening a camera and applying a lock both return promises and both can be refused, so neither
 * fits a synchronous port. They live here, on the page, and what the core reads is the state they
 * established: capabilities after `open`, and which locks are actually held after `setLocks`
 * (ADR 0014, ADR 0022). Pixels take the same route by a different road — grabbed from the
 * viewfinder and transferred (ADR 0021).
 *
 * The mapping from getUserMedia's error names onto StatusCodes is the other substance of this
 * file. A user who declined and a device with no camera need different words on screen, and the
 * difference has to survive the trip to the core.
 */
import { err, ok, type Result } from './result';

const COMPONENT = 'CameraAccess';

export interface CameraOpenSpec {
  preferRearCamera: boolean;
  preferredWidth?: number;
  preferredHeight?: number;
}

export interface CameraCapabilities {
  maxWidth: number;
  maxHeight: number;
  /**
   * Frames per second the track settled on, or 0 when it will not say, which the core reads as "no
   * floor" under a burst's pace (ADR 0018, ADR 0032).
   */
  maxBurstFps: number;
  supportsTorch: boolean;
  /**
   * Whether the track offers a *manual* mode for each. Reported rather than assumed, because a
   * lock this camera cannot take is one a burst would otherwise believe it had: candidates would
   * be compared on sharpness while the camera kept metering between them (ADR 0022).
   */
  supportsExposureLock: boolean;
  supportsWhiteBalanceLock: boolean;
  supportsFocusLock: boolean;
}

/** Which locks are actually held right now — the answer, not the request. */
export interface LockState {
  exposure: boolean;
  whiteBalance: boolean;
  focus: boolean;
}

/**
 * What the track said it can do for each control, as strings to show a reader.
 *
 * `null` is not an empty list. A camera that lists `["continuous"]` has said it has no lock to give; a
 * browser that has no `getCapabilities`, throws from it, or leaves the key out has said nothing, and
 * a refusal has to be read differently in each case. Never consulted: what to ask the camera for is
 * decided without it (ADR 0033).
 */
export interface LockModes {
  exposure: readonly string[] | null;
  whiteBalance: readonly string[] | null;
  focus: readonly string[] | null;
}

// Frozen because every camera that reports nothing hands out this same value.
const NOTHING_REPORTED: LockModes =
  Object.freeze({ exposure: null, whiteBalance: null, focus: null });

export interface CameraAccess {
  open(spec: CameraOpenSpec): Promise<Result<CameraCapabilities>>;
  /**
   * What the track reports now, read live. The core's own camera port answers from what this page last
   * pushed to it, so the page reads this again after it has changed the camera (ADR 0045). Zeros when
   * there is no live track, which is the core's "the platform will not say".
   */
  capabilities(): CameraCapabilities;
  stream(): MediaStream | null;
  /**
   * Whether the camera is still ours and sends no frames, as during a phone call. The viewfinder keeps its
   * last picture meanwhile, so a burst would store copies of it.
   */
  muted(): boolean;
  /**
   * Asks the track for the modes these locks imply and reports what it settled on. Observed and not
   * acknowledged: a browser may resolve `applyConstraints` and leave the mode where it was, and a burst
   * told "applied" would believe its exposure fixed (ADR 0022).
   */
  setLocks(wanted: LockState): Promise<Result<LockState>>;
  /**
   * The mode lists the open track reported, frozen, for a refusal to be read against. Apart from
   * `open`'s capabilities because those cross to the core, which decides nothing with these (ADR 0033).
   */
  offeredModes(): LockModes;
  close(): Promise<Result<void>>;
}

/**
 * The modes that mean "stop adapting", in the order worth asking for them (ADR 0022).
 *
 * `manual` fixes the value, but on Android it generally means "and I will tell you the number", so a
 * camera asked for it with nothing else in the set refuses. `single-shot` converges once and then holds.
 * Both are asked for whatever the capabilities say, because browsers under-report (ADR 0033).
 */
const HOLDING_MODES = ['manual', 'single-shot'] as const;
const ADAPTING_MODE = 'continuous';

/** A capability array offers a lock when it contains any mode that stops the camera adapting. */
function offersManual(modes: unknown): boolean {
  return Array.isArray(modes) && HOLDING_MODES.some((mode) => modes.includes(mode));
}

/** A capability entry as something to report: the modes it lists, or null for no answer. */
function reportedModes(modes: unknown): readonly string[] | null {
  return Array.isArray(modes) ? Object.freeze(modes.map(String)) : null;
}

/**
 * Whether a track is still there. A function because TypeScript narrows `readyState` after one check in a
 * scope and calls a second one pointless, and the property changes under every `await`.
 */
function stillLive(track: { readyState?: string } | undefined): boolean {
  return track !== undefined && track.readyState !== 'ended';
}

const MODE_OF: Record<keyof LockState, string> = {
  exposure: 'exposureMode',
  whiteBalance: 'whiteBalanceMode',
  focus: 'focusMode',
};

/** Whether the settings this track reports say the camera has stopped moving this control. */
function holding(settings: Record<string, unknown>, key: keyof LockState): boolean {
  return HOLDING_MODES.includes(settings[MODE_OF[key]] as typeof HOLDING_MODES[number]);
}

/**
 * One constraint set: this lock, this mode, and whatever that mode needs. One lock to a set, because a
 * set is applied only if all of it can be: with the three in one, a refused exposure loses the focus.
 */
function constraintFor(key: keyof LockState, mode: string,
                       settings: Record<string, unknown>): Record<string, unknown> {
  const set: Record<string, unknown> = { [MODE_OF[key]]: mode };
  // What the camera is metering at now, which is the exposure the cell was framed at.
  if (key === 'exposure' && mode === 'manual' && typeof settings.exposureTime === 'number') {
    set.exposureTime = settings.exposureTime;
  }
  return set;
}

/** getUserMedia's failure vocabulary, translated once. */
function statusFor(name: string) {
  switch (name) {
    case 'NotAllowedError':
    case 'SecurityError':
      return 'SensorPermissionDenied' as const;
    case 'NotFoundError':
    case 'OverconstrainedError':
    case 'NotReadableError':   // the camera exists but another app holds it
      return 'CameraUnavailable' as const;
    default:
      return 'Internal' as const;
  }
}

/** One reading of a track, so `open` and `capabilities` cannot answer differently about a camera. */
function describe(settings: Record<string, unknown>,
                  capabilities: Record<string, unknown>): CameraCapabilities {
  const rate = settings.frameRate;
  return {
    maxWidth: (settings.width as number | undefined) ?? 0,
    maxHeight: (settings.height as number | undefined) ?? 0,
    // Not guessed at: an invented rate would slow every burst on a browser that does not answer.
    maxBurstFps: typeof rate === 'number' && Number.isFinite(rate) && rate > 0 ? rate : 0,
    supportsTorch: 'torch' in capabilities,
    supportsExposureLock: offersManual(capabilities.exposureMode),
    supportsWhiteBalanceLock: offersManual(capabilities.whiteBalanceMode),
    supportsFocusLock: offersManual(capabilities.focusMode),
  };
}

export function createCameraAccess(media: MediaDevices | undefined): CameraAccess {
  let active: MediaStream | null = null;
  // What this camera has already said no to. Locks are asked for before every burst, and each attempt
  // is a round trip between framing a cell and capturing it.
  let hopeless = new Set<keyof LockState>();
  // What this track said it can do. Like the refusals, it goes when the camera does.
  let offered: LockModes = NOTHING_REPORTED;

  return {
    async open(spec: CameraOpenSpec) {
      if (!media?.getUserMedia) {
        // No mediaDevices means an insecure origin far more often than a device without a camera.
        return err<CameraCapabilities>('Unsupported', COMPONENT,
          'no media devices — the page must be served over https');
      }

      // `ideal` is scored rather than obeyed: getUserMedia picks the device with the best combined score.
      const size = {
        width: spec.preferredWidth ? { ideal: spec.preferredWidth } : undefined,
        height: spec.preferredHeight ? { ideal: spec.preferredHeight } : undefined,
      };
      const facing = spec.preferRearCamera ? 'environment' : 'user';

      try {
        // `exact` keeps the direction out of that score. As one more `ideal`, a front camera whose size
        // fits better wins, and a Pixel 9 Pro XL then shot the sphere as a selfie.
        let stream: MediaStream;
        try {
          stream = await media.getUserMedia({
            video: { ...size, facingMode: { exact: facing } },
            audio: false,
          });
        } catch (cause) {
          // No camera faces that way. A laptop should still see its only lens.
          if ((cause as { name?: string }).name !== 'OverconstrainedError') throw cause;
          stream = await media.getUserMedia({
            video: { ...size, facingMode: { ideal: facing } },
            audio: false,
          });
        }
        // Nothing else holds the old stream, so left running it would keep the camera light on. What the
        // old camera refused or offered says nothing about this one.
        active?.getTracks().forEach((track) => track.stop());
        hopeless = new Set();
        offered = NOTHING_REPORTED;
        active = stream;

        // What the track settled on, not what was asked for: the plan is sized from it.
        const track = stream.getVideoTracks()[0];
        const settings = track?.getSettings() ?? {};
        // Caught, because a camera that has just opened is not unavailable over a question asked for a
        // status line.
        let capabilities: Record<string, unknown> = {};
        try {
          capabilities = (track?.getCapabilities?.() ?? {}) as Record<string, unknown>;
        } catch {
          // Nothing reported, as where there is no such method.
        }
        // Frozen rather than copied for each caller: the row that shows it is drawn on every tick.
        offered = Object.freeze({
          exposure: reportedModes(capabilities.exposureMode),
          whiteBalance: reportedModes(capabilities.whiteBalanceMode),
          focus: reportedModes(capabilities.focusMode),
        });
        return ok(describe(settings as unknown as Record<string, unknown>, capabilities));
      } catch (cause) {
        const error = cause as { name?: string; message?: string };
        return err<CameraCapabilities>(statusFor(error.name ?? ''), COMPONENT,
          `${error.name ?? 'Error'}: ${error.message ?? String(cause)}`);
      }
    },

    capabilities(): CameraCapabilities {
      const track = active?.getVideoTracks()[0];
      // An ended track stays in its stream and answers unevenly: no width or height, and still every lock
      // it had. The core would plan from the one and pace a burst on the other.
      if (!track || !stillLive(track)) return describe({}, {});
      let offered: Record<string, unknown> = {};
      try {
        offered = ((track as MediaStreamTrack & {
          getCapabilities?: () => MediaTrackCapabilities;
        }).getCapabilities?.() ?? {}) as Record<string, unknown>;
      } catch {
        // Nothing reported, as in `open`.
      }
      return describe(track.getSettings() as unknown as Record<string, unknown>, offered);
    },

    stream() {
      return active;
    },

    muted() {
      return active?.getVideoTracks()[0]?.muted === true;
    },

    offeredModes() {
      // Nothing clears `offered` when a track simply ends.
      return stillLive(active?.getVideoTracks()[0]) ? offered : NOTHING_REPORTED;
    },

    async setLocks(wanted: LockState) {
      const track = active?.getVideoTracks()[0] as (MediaStreamTrack & {
        applyConstraints?(constraints: unknown): Promise<void>;
      }) | undefined;
      // The core asks for its locks back without knowing whether the camera is still there.
      if (!track || !stillLive(track)) {
        return err<LockState>('CameraUnavailable', COMPONENT, 'no live camera track');
      }

      // A refusal is not a failure of this call: it is what the returned state is for.
      const ask = async (set: Record<string, unknown>) => {
        try {
          await track.applyConstraints?.({ advanced: [set] });
        } catch {
          // Silence and refusal look the same from here, and the read-back tells them apart.
        }
      };

      for (const key of Object.keys(MODE_OF) as (keyof LockState)[]) {
        if (!wanted[key]) {
          await ask({ [MODE_OF[key]]: ADAPTING_MODE });
          continue;
        }
        if (hopeless.has(key)) continue;

        for (const mode of HOLDING_MODES) {
          const settings = track.getSettings() as Record<string, unknown>;
          if (holding(settings, key)) break;
          await ask(constraintFor(key, mode, settings));
        }
        if (!holding(track.getSettings() as Record<string, unknown>, key)) hopeless.add(key);
      }

      // Read back rather than trust, and only from a track that is still alive. The writes above take most
      // of a second, and a track that ends meanwhile keeps the last lock's modes in its settings, so it
      // would report locks held by a camera that is gone.
      if (!stillLive(track)) {
        return err<LockState>('CameraUnavailable', COMPONENT,
                              'the camera went away while its locks were being written');
      }
      const settled = track.getSettings() as Record<string, unknown>;
      return ok<LockState>({
        exposure: holding(settled, 'exposure'),
        whiteBalance: holding(settled, 'whiteBalance'),
        focus: holding(settled, 'focus'),
      });
    },

    async close() {
      // Every track, not just video: any one left running keeps the camera light on.
      active?.getTracks().forEach((track) => track.stop());
      active = null;
      hopeless = new Set();
      offered = NOTHING_REPORTED;
      return ok(undefined);
    },
  };
}
