/**
 * Turning core and adapter outcomes into words.
 *
 * This is the capture client's only judgement. Everything else it does is render what a manager
 * told it — reticle placement, coverage, acceptance are all business decisions that live behind
 * contracts, not here.
 */
import type { RuntimeCapabilities } from '../../bridge/core';
import type { Result, Status } from '../../../../contracts/ts/contracts';
import type { LockReport } from '../../bridge/protocol';

/**
 * A page and a core from different updates: the core's URL does not change between deploys, so
 * the first launch after one can pair this page with the core before it, and neither can read
 * the other (ADR 0092). Nothing is wrong with the device, and the sensors are not consulted;
 * reloading once the update has finished arriving is the whole remedy — a moment later, because
 * until the new service worker has cached the new core it can serve the old one again (ADR 0074).
 */
export const CORE_FROM_ANOTHER_UPDATE =
  'This page and the app behind it are from different updates. Wait a moment, then reload to '
  + 'finish updating.';

const SETTINGS = 'this site\'s settings (the icon beside the address)';

/** A device with no interface to a motion sensor, so that nobody was asked for one (ADR 0044). */
export const NO_MOTION_SENSOR =
  'Capture needs motion sensors, and this browser offers none. Without them the app cannot tell which '
  + 'way the camera points. Open this page on a phone. If this is one, check that '
  + `${SETTINGS} allow motion sensors, and reload.`;

const MOTION_DECLINED =
  'Capture needs motion sensors, and the permission to use them was declined. Allow motion sensors in '
  + `${SETTINGS} and reload. On an iPhone, close the browser completely and open this page again.`;

/** One that is slow to wake up looks the same as a laptop, which has the interfaces and no sensor. */
const MOTION_SILENT =
  'Capture needs motion sensors, and no motion sensor has answered. On a phone, try again: it can '
  + `take a moment to wake up. If it does not, check that ${SETTINGS} allow motion sensors, and `
  + 'reload. A computer has none, and cannot capture a sphere.';

// One sentence for both: a disk that takes no photo fills the memory next. Not a reload, which loses
// the photos that are only in memory.
const NO_ROOM = 'There is no room for more photos. Free some space on this phone, close other tabs and '
  + 'apps, and leave this page open.';

/**
 * A refusal in words that hold whatever was asked. Read off the code and never off the component's
 * name: where one code means two things to a person, the function for what was asked tells them apart.
 */
export function describeFailure(status: Status): string {
  switch (status.code) {
    case 'StorageQuotaExceeded':
    case 'FrameStoreExhausted':
      return NO_ROOM;
    case 'SensorUnavailable':
      return 'The app cannot use this device\'s motion sensors. Reload the page to ask for them again.';
    default:
      // The raw reason, since it is all that a report of this can be read from.
      return `Something in the app failed: ${
        (status.detail || `${status.component} (${status.code})`).replace(/\.$/, '')}.`;
  }
}

/** Why the camera did not open. */
export function describeCameraRefusal(status: Status): string {
  switch (status.code) {
    case 'SensorPermissionDenied':
      return 'Camera permission was declined. Allow the camera in your browser settings, then try '
        + 'again.';
    case 'CameraUnavailable':
      return 'No usable camera. Another tab of this app, or another app, may be holding it: close '
        + 'them and try again. Otherwise this device has no camera facing that way.';
    case 'Busy':
      return 'Another tab or another app is using the camera. Close it, then try again.';
    case 'Unsupported':
      return 'The camera needs a secure address. Open this page at an address that begins with '
        + 'https://.';
    default:
      return describeFailure(status);
  }
}

export const OPEN_IN_ANOTHER_TAB =
  'It is open in another tab of this app. Close that tab, then try again.';

/** Why a capture is still there after somebody asked to delete it. */
export function describeDeleteRefusal(status: Status): string {
  return `That capture was not deleted. ${
    status.code === 'Busy' ? OPEN_IN_ANOTHER_TAB : describeFailure(status)}`;
}

/** Why the sensor did not start, on a device that has the interfaces for one. */
export function describeMotionRefusal(status: Status): string {
  switch (status.code) {
    case 'SensorPermissionDenied': return MOTION_DECLINED;
    case 'SensorUnavailable': return MOTION_SILENT;
    default: return describeFailure(status);
  }
}

/** A failed tick, for the line beside the circle. The next one may do better, unless it is full. */
export function describeGuidanceFailure(status: Status): string {
  switch (status.code) {
    case 'StorageQuotaExceeded':
    case 'FrameStoreExhausted':
      return describeFailure(status);
    case 'CameraUnavailable':
      return 'No picture came from the camera. Keep aiming to try again.';
    default:
      return 'Something went wrong. Keep aiming to try again.';
  }
}

/**
 * The same for someone reading Diagnostics. The detail too, because one code can cover opposite
 * problems: a sphere too large for the device, or a disk that would not take a frame (ADR 0023).
 */
export function describeStatus(status: Status): string {
  return status.detail ? `${status.code} — ${status.detail}` : status.code;
}

export function formatCapabilities(capabilities: RuntimeCapabilities, canSpill: boolean,
                                   saving: boolean): string {
  const parts: string[] = [];
  parts.push(capabilities.threads
    ? `${capabilities.hardwareConcurrency} threads`
    : 'single-threaded');
  parts.push(capabilities.simd ? 'SIMD' : 'no SIMD');
  if (!capabilities.sharedMemory) parts.push('no shared memory');
  // Only when it is missing. A capture with nowhere to spill is capped at what fits in RAM and
  // will refuse partway through a sphere (ADR 0020); saying so beforehand is the difference
  // between a known limit and an inexplicable failure. Naming the ordinary case would be noise.
  if (!canSpill) parts.push('no spill tier');
  // Here as well as on the stage line, because the stage line is rewritten by the capture it warns
  // about: one begun on a store that would not load runs to the end looking kept (ADR 0078).
  if (!saving) parts.push('not saving projects');
  return parts.join(' · ');
}

/**
 * The panel toggle's label: the press it offers, and whether anything is being saved.
 *
 * It is the one control that is on the screen all the time, folded or open, through the capture that a
 * store which would not load is not keeping (ADR 0078).
 */
export function panelToggleLabel(open: boolean, saving: boolean): string {
  const press = open ? 'hide' : 'details';
  return saving ? press : `${press} · not saving`;
}

// The shape the page confirmed and pushed to the core, not a third copy of it. `ICameraAccess`
// takes the three locks as positional booleans, so the contract generates no struct to share and
// the camera adapter keeps its own `LockState` — a client must not depend on a resource access,
// which is the one edge naming the same fields twice buys.
const LOCK_NAMES: [keyof LockReport, string][] = [
  ['exposure', 'exposure'],
  ['whiteBalance', 'white balance'],
  ['focus', 'focus'],
];

/**
 * What the camera said it can do for each control, or null where the browser did not say.
 *
 * Named here rather than imported from the camera adapter for the same reason `LockReport` is:
 * a client must not depend on a resource access. Nothing pushes this to the core — the contract
 * has no field for it and no component would decide anything with one — so unlike the lock report
 * there is no crossing type to borrow, and the client states the shape it renders (ADR 0033).
 */
export interface LockModes {
  exposure: readonly string[] | null;
  whiteBalance: readonly string[] | null;
  focus: readonly string[] | null;
}

/**
 * What one control offers, as a phrase for a refusal to be read against.
 *
 * The modes are named rather than summarised. "Offers continuous" and "offers continuous, manual"
 * are the two halves of the question a refusal raises — is there a lock here at all, or is this
 * camera contradicting itself? — and any wording that decides which of those the reader is
 * looking at is a guess this row exists to stop making.
 */
function offering(modes: readonly string[] | null): string {
  if (modes === null) return 'not reported';
  if (modes.length === 0) return 'offers nothing';
  return `offers ${modes.join(', ')}`;
}

/**
 * What the camera actually let this burst hold still, against what it was asked for.
 *
 * A burst of five frames at 80 ms spans about a third of a second, and with nothing locked that is
 * the camera's to spend re-exposing and refocusing. Frames from one cell can then differ by more
 * than the scene does — which showed up on a Pixel as a burst whose sharpness ran 1186, 1180, 459,
 * 458, 458: two frames from one regime and three from another, in a strip that gave no way to tell
 * whether that was the camera hunting or something the selection policy did.
 *
 * Held and refused are told apart on purpose. A refused lock is a camera that advertised a manual
 * mode and then did not take it, which is the case ADR 0022's read-back exists for; a lock that
 * was never asked for is a camera that said up front it has no manual mode. Reporting both as
 * absence would hide the first behind the second.
 *
 * `offered` is what the camera said it can do, and a refusal is written against it because
 * "refused" on its own does not say which of those two a reader is looking at — that ambiguity is
 * what left a Pixel guessed at twice (ADR 0033). It is evidence for the sentence and nothing more:
 * what to ask the camera for is decided without it, by asking.
 */
export function describeLocks(wanted: LockReport, held: Result<LockReport>,
                              offered: LockModes): string {
  // Asking is itself fallible — there is no camera to put a question to once a track has been
  // pulled away — and a failure rendered as three absent locks reads as "this camera has no
  // manual modes". That is the one sentence this row exists to make trustworthy, and it would
  // send the next reader after bracketing for a camera nothing ever asked. The burst is still
  // armed, with no locks claimed: whether a camera that cannot answer can capture at all is the
  // manager's to decide, and it abandons the burst on the first tick that yields no frame.
  if (!held.ok) return `unknown — ${held.status.detail || held.status.code}`;

  const holding = LOCK_NAMES.filter(([key]) => held.value[key]).map(([, name]) => name);
  // Read off `held` rather than `wanted`: `advanced` constraints are best-effort in both
  // directions, and a camera is free to settle on manual for its own reasons. The burst is armed
  // with what actually holds, so this line has to be that and not a copy of the request.
  //
  // And carrying what the camera says it has, because "refused" alone is the reading that sent us
  // guessing: a camera that lists a manual mode and will not take it and a camera that lists none
  // are opposite problems, and the row said the same word for both. Only refusals carry it — a
  // lock that is holding raises no question worth the width.
  const refused = LOCK_NAMES.filter(([key]) => wanted[key] && !held.value[key])
    .map(([key, name]) => `${name} refused (${offering(offered[key])})`);

  const parts = [...holding, ...refused];
  if (parts.length > 0) return parts.join(' · ');

  // Nothing held and nothing asked for, which is a camera with no manual modes — or a browser
  // that was never going to say. The second is not the first: these keys are optional and a
  // browser fills them in as it likes, so a row concluding "this camera offers no manual modes"
  // from that silence is the same invention one line up, made about the whole camera at once.
  const lists = LOCK_NAMES.map(([key]) => offered[key]);
  if (lists.every((modes) => modes === null)) {
    return 'none — this browser does not report what the camera offers';
  }
  if (lists.every((modes) => modes !== null)) return 'none — this camera offers no manual modes';
  // Answered for some controls and not others. Neither sentence above is true of this camera, so
  // the row says which is which rather than rounding to whichever is closer.
  return `none — ${LOCK_NAMES.map(([key, name]) => `${name} ${offering(offered[key])}`).join(' · ')}`;
}
