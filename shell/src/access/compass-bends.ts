/**
 * How far the compass is out, by the direction in which it has the phone. Steel bends it indoors, but at
 * one place always the same way, so a capture that goes on can be told by it which way it faces, wherever
 * the phone looks by then (ADR 0109).
 */
import type { ProjectId } from '../../../contracts/ts/contracts';
import { headingFrom } from './orientation';

/** In radians, anticlockwise from above, by tens of degrees of the compass's heading. */
export type Bends = (number | null)[];

const DIRECTIONS = 36;

// A phone that sees more or less straight up has its own top pointing anywhere, and so has no heading:
// the square of the cosine of half of 150 degrees from lying flat.
const LEAST_HEADING = 0.07;

// How much of a new reading is taken. A gyroscope drifts, so what is remembered goes along with it, and
// a compass read during a fast turn is a little behind.
const NEW_SHARE = 0.2;

export const noBends = (): Bends => new Array(DIRECTIONS).fill(null);

/** Within half a turn of zero. */
const shortWay = (radians: number) => Math.atan2(Math.sin(radians), Math.cos(radians));

function direction(compass: ArrayLike<number>): number {
  const turns = Math.atan2(compass[2], compass[3]) / Math.PI;
  return Math.floor((turns - Math.floor(turns)) * DIRECTIONS) % DIRECTIONS;
}

/** Notes what the compass says while the phone really faces as `ours` has it, both `[x, y, z, w]`. */
export function noteBend(bends: Bends, compass: ArrayLike<number>, ours: ArrayLike<number>): void {
  if (compass[2] ** 2 + compass[3] ** 2 < LEAST_HEADING) return;
  const at = direction(compass);
  const known = bends[at];
  const bend = shortWay(headingFrom(ours, compass));
  bends[at] = known === null ? bend : shortWay(known + NEW_SHARE * shortWay(bend - known));
}

/** How far the compass is ahead of the capture's own directions when it says this. */
export function bendAt(bends: Bends, compass: ArrayLike<number>): number {
  const at = direction(compass);
  for (let away = 0; away <= DIRECTIONS / 2; ++away) {
    const known = bends[(at + away) % DIRECTIONS] ?? bends[(at - away + DIRECTIONS) % DIRECTIONS];
    if (known !== null) return known;
  }
  return 0;
}

export interface BendMemory {
  /** What is known for this capture, for the sensors to add to. Nothing for a new one. */
  open(capture: ProjectId | null): Bends;
  /** What was opened last is this capture's, which had no number yet. */
  belongsTo(capture: ProjectId): void;
  save(): void;
}

const KEY = 'sphanorama.compass';

/** Of one capture, the last: an older one was most likely made in another place. */
export function createBendMemory(storage: () => Pick<Storage, 'getItem' | 'setItem'>): BendMemory {
  let owner: ProjectId | null = null;
  let bends = noBends();

  const stored = (capture: ProjectId): Bends => {
    try {
      const kept = JSON.parse(storage().getItem(KEY) ?? 'null');
      const usable =
        kept?.project === capture &&
        Array.isArray(kept.bends) &&
        kept.bends.length === DIRECTIONS &&
        kept.bends.every((bend: unknown) => bend === null || Number.isFinite(bend));
      return usable ? kept.bends : noBends();
    } catch {
      return noBends();
    }
  };

  return {
    open(capture) {
      if (capture === null || capture !== owner) bends = capture === null ? noBends() : stored(capture);
      owner = capture;
      return bends;
    },
    belongsTo(capture) {
      owner = capture;
    },
    save() {
      if (owner === null) return;
      try {
        storage().setItem(KEY, JSON.stringify({ project: owner, bends }));
      } catch {
        // Without storage a page that is closed asks the compass alone.
      }
    },
  };
}
