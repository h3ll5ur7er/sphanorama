/** Whether the phone has room for a whole sphere, asked before the first photo of it is taken. */
import type { CapturePlan } from '../../../../contracts/ts/contracts';
import type { Question } from '../question';

/** How many a burst takes. */
export const PHOTOS_PER_CELL = 5;

/** Bytes of a capture of this whole plan, by what the core says a stored photo takes. */
export function roomFor(
  plan: CapturePlan,
  photo: { width: number; height: number },
  photoBytesPerMegapixel: number,
): number {
  return (plan.nodes.length * PHOTOS_PER_CELL * photo.width * photo.height * photoBytesPerMegapixel) / 1e6;
}

/** In megabytes to the nearest ten, since what it is taken from is an estimate. */
const megabytes = (bytes: number) => Math.round(bytes / 1e7) * 10;

/**
 * What to ask where there is less room than the capture needs, or null where there is enough or nobody
 * can say. A question and never a refusal: a browser's estimate can be far out.
 */
export function askForRoom(needed: number, free: number | null, stored: number): Question | null {
  if (free === null) return null;
  const missing = megabytes(needed) - megabytes(free);
  if (missing <= 0) return null;
  const make =
    stored === 0
      ? 'Free some space on this phone first'
      : 'Delete a capture below, or free some space on this phone';
  return {
    text:
      `A whole sphere needs about ${megabytes(needed)} MB, and there is room for ` +
      `${megabytes(free)} MB: ${missing} MB are missing. ${make}, or the last photos may not be saved.`,
    go: 'Start anyway',
    stay: 'Not now',
  };
}
