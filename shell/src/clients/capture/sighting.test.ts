// Where a cell falls in the viewfinder, and which way to turn when it does not. x grows right and y grows
// down, both as fractions of the viewfinder, as CSS takes them.
import { describe, expect, it } from 'vitest';

import { intoViewfinder, sight } from './sighting';
import type { Quat } from '../../../../contracts/ts/contracts';

const LENS = { horizontalFovDeg: 66, verticalFovDeg: 52 };

/** A cell aimed by azimuth then elevation, as the core's FromAzimuthElevation builds one. */
function attitude(azimuthDeg: number, elevationDeg: number): Quat {
  const yaw = (azimuthDeg * Math.PI) / 360;
  const pitch = (elevationDeg * Math.PI) / 360;
  const [cy, sy] = [Math.cos(yaw), Math.sin(yaw)];
  const [cp, sp] = [Math.cos(pitch), Math.sin(pitch)];
  return { w: cy * cp, x: cy * sp, y: sy * cp, z: -sy * sp };
}

const ahead = attitude(0, 0);

/** The attitude of a phone turned to look at a cell that far away, used as the cell's own. */
const turned = attitude;

describe('sight', () => {
  it('puts the cell you are looking at in the middle of the viewfinder', () => {
    const seen = sight(ahead, ahead, LENS);
    expect(seen.onScreen).toBe(true);
    if (!seen.onScreen) return;
    expect(seen.x).toBeCloseTo(0.5, 6);
    expect(seen.y).toBeCloseTo(0.5, 6);
  });

  it('puts a cell you turn right to reach on the right of the viewfinder', () => {
    // Turning right makes the azimuth smaller, so a cell on the right has a negative one. Whatever draws
    // azimuth from left to right would otherwise show the world mirrored.
    const seen = sight(ahead, attitude(-20, 0), LENS);
    expect(seen.onScreen).toBe(true);
    if (!seen.onScreen) return;
    expect(seen.x).toBeGreaterThan(0.5);
    expect(sight(ahead, attitude(20, 0), LENS)).toMatchObject({ onScreen: true });
    const left = sight(ahead, attitude(20, 0), LENS);
    if (left.onScreen) expect(left.x).toBeLessThan(0.5);
  });

  it('puts a cell above you at the top, where y is smaller', () => {
    const seen = sight(ahead, attitude(0, 15), LENS);
    expect(seen.onScreen).toBe(true);
    if (!seen.onScreen) return;
    expect(seen.y).toBeLessThan(0.5);
    expect(seen.x).toBeCloseTo(0.5, 6);
  });

  it('reaches the edge of the frame at half the field of view', () => {
    // The planner and the viewfinder read the same two angles, so a cell at the edge of the lens is at the
    // edge of the picture.
    const edge = sight(ahead, attitude(-LENS.horizontalFovDeg / 2, 0), LENS);
    expect(edge.onScreen).toBe(true);
    if (!edge.onScreen) return;
    expect(edge.x).toBeCloseTo(1, 6);
  });

  it('does not claim a cell is on screen once it is past the edge', () => {
    expect(sight(ahead, attitude(-LENS.horizontalFovDeg, 0), LENS).onScreen).toBe(false);
    expect(sight(ahead, attitude(0, LENS.verticalFovDeg), LENS).onScreen).toBe(false);
  });

  it('knows a cell behind you is not on screen, and still says which way to turn', () => {
    // Divided by the distance ahead without a look at its sign, this one would be in the picture, mirrored,
    // and lead away from the cell.
    const behind = sight(ahead, attitude(180, 0), LENS);
    expect(behind.onScreen).toBe(false);
    expect(Number.isFinite(behind.bearingDeg)).toBe(true);
  });

  it('points the way you would actually turn', () => {
    // Bearing is degrees clockwise from straight up, so 90 is right and 270 is left.
    const toTheRight = sight(ahead, attitude(-100, 0), LENS);
    expect(toTheRight.bearingDeg).toBeCloseTo(90, 4);
    const toTheLeft = sight(ahead, attitude(100, 0), LENS);
    expect(toTheLeft.bearingDeg).toBeCloseTo(270, 4);
    const above = sight(ahead, attitude(0, 80), LENS);
    expect(above.bearingDeg).toBeCloseTo(0, 4);
  });

  it('turns the picture with the phone rather than leaving it upright', () => {
    // The marks roll with the phone, or they slide off their cells when somebody tilts a hand. Seen through
    // a phone rolled a quarter turn, a cell straight above is off to one side.
    const rolled: Quat = { w: Math.cos(Math.PI / 4), x: 0, y: 0, z: Math.sin(Math.PI / 4) };
    const seen = sight(rolled, attitude(0, 15), LENS);
    expect(seen.onScreen).toBe(true);
    if (!seen.onScreen) return;
    expect(Math.abs(seen.x - 0.5)).toBeGreaterThan(Math.abs(seen.y - 0.5));
  });
});

describe('fitting the frame into the box it is painted in', () => {
  // `object-fit: cover` scales the picture until it fills its box and crops the rest, so a fraction of the
  // one is not a fraction of the other.
  const box = { boxWidth: 900, boxHeight: 1650 };

  it('leaves a point alone when the frame and the box are the same shape', () => {
    const square = { frameWidth: 100, frameHeight: 100, boxWidth: 400, boxHeight: 400 };
    expect(intoViewfinder(0.25, 0.75, square)).toEqual({ x: 0.25, y: 0.75 });
  });

  it('spreads a point outward on the axis the fit cropped', () => {
    // In a box taller than the picture, `cover` fills the height and cuts about a quarter off the width.
    // What is still seen is further from the middle than its fraction of the picture.
    const fit = { frameWidth: 960, frameHeight: 1280, ...box };
    const seen = intoViewfinder(0.75, 0.5, fit);

    expect(seen.y).toBeCloseTo(0.5, 6);
    expect(seen.x).toBeGreaterThan(0.75);
  });

  it('keeps the middle of the frame in the middle of the box', () => {
    // The middle stays where it is under any crop, and it is where the circle is.
    const fit = { frameWidth: 960, frameHeight: 1280, ...box };
    expect(intoViewfinder(0.5, 0.5, fit)).toEqual({ x: 0.5, y: 0.5 });
  });

  it('crops the other axis when the box is the wider one', () => {
    const fit = { frameWidth: 1280, frameHeight: 960, boxWidth: 1600, boxHeight: 600 };
    const seen = intoViewfinder(0.5, 0.75, fit);

    expect(seen.x).toBeCloseTo(0.5, 6);
    expect(seen.y).toBeGreaterThan(0.75);
  });

  it('passes the point through rather than dividing by a box nothing has measured yet', () => {
    // The first readings come before the video has a size and before layout has run. A scale made from a
    // zero would send every mark to infinity.
    const unmeasured = { frameWidth: 0, frameHeight: 0, boxWidth: 900, boxHeight: 1650 };
    expect(intoViewfinder(0.3, 0.4, unmeasured)).toEqual({ x: 0.3, y: 0.4 });
    expect(
      intoViewfinder(0.3, 0.4, { frameWidth: 960, frameHeight: 1280, boxWidth: 0, boxHeight: 0 }),
    ).toEqual({ x: 0.3, y: 0.4 });
  });
});

describe('how far away a sighting is', () => {
  it('is zero for the cell you are looking straight at', () => {
    expect(sight(ahead, ahead, LENS).awayDeg).toBeCloseTo(0, 6);
  });

  it('is the angle you have to turn through, not the offset across the picture', () => {
    // A cell 20° to the right and one 160° to the right point the same way.
    expect(sight(ahead, turned(20, 0), LENS).awayDeg).toBeCloseTo(20, 4);
    expect(sight(ahead, turned(160, 0), LENS).awayDeg).toBeCloseTo(160, 4);
  });

  it('reaches 180 for the cell directly behind you', () => {
    expect(sight(ahead, turned(180, 0), LENS).awayDeg).toBeCloseTo(180, 4);
  });
});
