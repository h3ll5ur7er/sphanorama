/**
 * What the core's refusals mean to whoever is building a panorama. What the core said of one goes to the
 * console, where a report of it can be read from.
 */
import type { Status, StatusCode } from '../../../../contracts/ts/contracts';

type Meanings = Partial<Record<StatusCode, string>>;

/** A value, or the core's refusal of it. */
export type Answered<T> =
  { readonly ok: true; readonly value: T } | { readonly ok: false; readonly status?: Status };

const NO_MEMORY = 'There is not enough memory for it. Close other tabs and apps, then try again.';
const GONE = 'This build is not in the app any more. Build again.';
const NOTHING_CAPTURED = 'No cell has been captured yet. Capture one first.';
// A photo that is found damaged is given up, and its cell is open the next time the capture is opened.
const DAMAGED =
  'Some photos may be damaged. Reload the page and open this capture again. A cell ' +
  'that lost its photos can be captured again.';

// Five things, of which a missing photo is one that a reload mends: its cell is open again after it. Two
// cameras in one capture, or no photo with a direction, stay as they are.
const UNFIT =
  'A photo is missing, or the photos do not go together. Reload the page and open this capture ' +
  'again. If it still does not start, start a new capture.';

/** A build that would not start. */
export const STARTING: Meanings = {
  InsufficientCoverage: NOTHING_CAPTURED,
  NotFound: NOTHING_CAPTURED,
  FailedPrecondition: UNFIT,
  FrameStoreExhausted: NO_MEMORY,
};
/** One that stopped, whether the build says so or there is none to ask. */
export const BUILDING: Meanings = {
  NotFound: GONE,
  Cancelled: GONE,
  FrameStoreExhausted: NO_MEMORY,
  Internal: DAMAGED,
};
/** The panorama of a finished one, to be shown or written. */
export const READING: Meanings = {
  NotFound: GONE,
  FailedPrecondition: GONE,
  FrameStoreExhausted: NO_MEMORY,
};
export const FILLING: Meanings = {
  FailedPrecondition: 'The capture has changed since this build. Build again first.',
  Busy: 'Wait until the photos are taken, then try again.',
};

/** What was refused, and what to do about it. */
export function refused(what: string, status: Status | undefined, meanings: Meanings = {}): string {
  console.error(`sphanorama: ${what}`, status);
  return `${what} ${
    (status && meanings[status.code]) ??
    'Something in the app failed. Try again, and reload the page if that does not help.'
  }`;
}

/** The same for a call that never came back, which is a core that has stopped. */
export function unanswered(what: string, reason: unknown): string {
  console.error(`sphanorama: ${what}`, reason);
  return `${what} The app stopped answering. Reload the page.`;
}
