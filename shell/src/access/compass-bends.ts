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

// A camera that looks more or less straight up or down faces nowhere: the sine of 15 degrees.
const LEAST_LEVEL = 0.26;

// How much of a new reading is taken. A gyroscope drifts, so what is remembered goes along with it, and
// one reading that is off counts for little.
const NEW_SHARE = 0.2;

export const noBends = (): Bends => new Array(DIRECTIONS).fill(null);

/** Within half a turn of zero. */
const shortWay = (radians: number) => Math.atan2(Math.sin(radians), Math.cos(radians));

/** The part along the ground of where the camera looks, eastward and northward, as the compass has it. */
function facing([x, y, z, w]: number[]): [east: number, north: number] {
  return [-2 * (x * z + w * y), -2 * (y * z - w * x)];
}

function direction(compass: ArrayLike<number>): number {
  const [east, north] = facing(Array.from(compass));
  const turns = Math.atan2(north, east) / (2 * Math.PI);
  return Math.floor((turns - Math.floor(turns)) * DIRECTIONS) % DIRECTIONS;
}

/** Notes what the compass says while the phone really faces as `ours` has it, both `[x, y, z, w]`. */
export function noteBend(bends: Bends, compass: ArrayLike<number>, ours: ArrayLike<number>): void {
  if (Math.hypot(...facing(Array.from(compass))) < LEAST_LEVEL) return;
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
  /** What was opened last is this capture's from now on, and starts empty where it was another's. */
  belongsTo(capture: ProjectId): void;
  save(): void;
  forget(capture: ProjectId): void;
}

const keyOf = (capture: ProjectId) => `sphanorama.compass.${capture}`;

export function createBendMemory(
  storage: () => Pick<Storage, 'getItem' | 'setItem' | 'removeItem'>,
): BendMemory {
  let owner: ProjectId | null = null;
  let bends = noBends();

  const stored = (capture: ProjectId): Bends => {
    try {
      const kept = JSON.parse(storage().getItem(keyOf(capture)) ?? 'null');
      const usable =
        Array.isArray(kept) &&
        kept.length === DIRECTIONS &&
        kept.every((bend) => bend === null || Number.isFinite(bend));
      return usable ? kept : noBends();
    } catch {
      return noBends();
    }
  };

  return {
    open(capture) {
      if (capture === null) bends = noBends();
      else if (capture !== owner) bends = stored(capture);
      owner = capture;
      return bends;
    },
    belongsTo(capture) {
      if (owner !== null && owner !== capture) bends.fill(null);
      owner = capture;
    },
    save() {
      if (owner === null) return;
      try {
        storage().setItem(keyOf(owner), JSON.stringify(bends));
      } catch {
        // Without storage a page that is closed asks the compass alone.
      }
    },
    forget(capture) {
      try {
        storage().removeItem(keyOf(capture));
      } catch {
        // Then nothing was kept either.
      }
    },
  };
}
