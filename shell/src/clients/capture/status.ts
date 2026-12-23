/** What the core and the adapters answer, in words for the person with the phone. */
import type { RuntimeCapabilities } from '../../bridge/core';
import type { Result, Status } from '../../../../contracts/ts/contracts';
import type { LockReport } from '../../bridge/protocol';

/**
 * A page and a core built from different contracts, so that neither can read the other (ADR 0092). A
 * deployed page names its own core, so a phone should never see this (ADR 0100). If one does, a reload
 * is all it can do, and nothing is wrong with the device.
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
      return 'This device has no camera facing that way.';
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
  // Said only where it is missing: a capture is then held in memory, and refuses partway through a sphere
  // (ADR 0020).
  if (!canSpill) parts.push('no spill tier');
  // On the line at the top too, but a capture writes over that one (ADR 0078).
  if (!saving) parts.push('not saving projects');
  return parts.join(' · ');
}

/**
 * The panel toggle's label: what a press does, and whether anything is being saved. It is the one control
 * that is on the screen all the time, also in a capture that nothing is kept of (ADR 0078).
 */
export function panelToggleLabel(open: boolean, saving: boolean): string {
  const press = open ? 'hide' : 'details';
  return saving ? press : `${press} · not saving`;
}

const LOCK_NAMES: [keyof LockReport, string][] = [
  ['exposure', 'exposure'],
  ['whiteBalance', 'white balance'],
  ['focus', 'focus'],
];

/**
 * What the camera said it can do for each control, or null where the browser did not say (ADR 0033).
 * Declared here because a client may not import from a resource access.
 */
export interface LockModes {
  exposure: readonly string[] | null;
  whiteBalance: readonly string[] | null;
  focus: readonly string[] | null;
}

/**
 * What one control offers, to read a refusal against. The modes by name: whether there is no lock here, or
 * a camera that contradicts itself, is for the reader to see.
 */
function offering(modes: readonly string[] | null): string {
  if (modes === null) return 'not reported';
  if (modes.length === 0) return 'offers nothing';
  return `offers ${modes.join(', ')}`;
}

/**
 * What the camera let this burst hold still, against what it was asked for. A camera that goes on focusing
 * and metering makes the photos of one cell differ by more than the scene does.
 *
 * A lock that was refused is told apart from one that was never asked for, and is shown with what the
 * camera says it offers: one that lists a manual mode and does not take it, and one that lists none, are
 * opposite problems (ADR 0022, ADR 0033).
 */
export function describeLocks(wanted: LockReport, held: Result<LockReport>,
                              offered: LockModes): string {
  // There was no camera to ask. Three absent locks would say that this camera has none to give.
  if (!held.ok) return `unknown — ${held.status.detail || held.status.code}`;

  const holding = LOCK_NAMES.filter(([key]) => held.value[key]).map(([, name]) => name);
  const refused = LOCK_NAMES.filter(([key]) => wanted[key] && !held.value[key])
    .map(([key, name]) => `${name} refused (${offering(offered[key])})`);

  const parts = [...holding, ...refused];
  if (parts.length > 0) return parts.join(' · ');

  // Nothing held and nothing asked for: a camera with no manual modes, or a browser that does not say,
  // which is another thing.
  const lists = LOCK_NAMES.map(([key]) => offered[key]);
  if (lists.every((modes) => modes === null)) {
    return 'none — this browser does not report what the camera offers';
  }
  if (lists.every((modes) => modes !== null)) return 'none — this camera offers no manual modes';
  return `none — ${LOCK_NAMES.map(([key, name]) => `${name} ${offering(offered[key])}`).join(' · ')}`;
}
