import { expect, it } from 'vitest';
import type { ProjectId } from '../../../contracts/ts/contracts';
import { bendAt, createBendMemory, noBends, noteBend } from './compass-bends';

/** A sensor's reading of a phone tilted back this far from lying flat, and turned to the left. */
const reading = (left: number, tilt = 90) => {
  const turn = (left * Math.PI) / 360;
  const back = (tilt * Math.PI) / 360;
  return [
    Math.sin(back) * Math.cos(turn),
    Math.sin(back) * Math.sin(turn),
    Math.cos(back) * Math.sin(turn),
    Math.cos(back) * Math.cos(turn),
  ];
};
const degrees = (radians: number) => (radians * 180) / Math.PI;

it('knows again how far the compass was out where it says the same', () => {
  const bends = noBends();
  noteBend(bends, reading(50), reading(50));
  noteBend(bends, reading(165), reading(140));
  expect(degrees(bendAt(bends, reading(50)))).toBeCloseTo(0, 6);
  expect(degrees(bendAt(bends, reading(165)))).toBeCloseTo(25, 6);
  // The person looks down now, in the same direction.
  expect(degrees(bendAt(bends, reading(165, 40)))).toBeCloseTo(25, 6);
});

it('goes by the nearest direction it knows, round the back too, and by the compass while it knows none', () => {
  const bends = noBends();
  expect(bendAt(bends, reading(10))).toBe(0);
  noteBend(bends, reading(350), reading(340));
  noteBend(bends, reading(120), reading(150));
  expect(degrees(bendAt(bends, reading(15)))).toBeCloseTo(10, 6);
  expect(degrees(bendAt(bends, reading(95)))).toBeCloseTo(-30, 6);
});

it('follows a gyroscope that drifts, and the short way round', () => {
  const bends = noBends();
  noteBend(bends, reading(90), reading(90 + 179));
  for (let i = 0; i < 40; ++i) noteBend(bends, reading(90), reading(90 + 183));
  // 183 to the left is 177 to the right.
  expect(degrees(bendAt(bends, reading(90)))).toBeCloseTo(177, 1);
});

it('is not led off by one reading among many', () => {
  const bends = noBends();
  for (let i = 0; i < 40; ++i) noteBend(bends, reading(90), reading(80));
  noteBend(bends, reading(90), reading(55));
  expect(degrees(bendAt(bends, reading(90)))).toBeLessThan(16);
});

it('goes by where the camera looks, however the phone is held', () => {
  const bends = noBends();
  noteBend(bends, reading(165), reading(140));
  for (const other of [75, 255]) noteBend(bends, reading(other), reading(other));
  // The same phone on its side: turned a quarter about the way it looks.
  const [x, y, z, w] = reading(165);
  const h = Math.SQRT1_2;
  for (const way of [h, -h]) {
    const sideways = [h * x + way * y, h * y - way * x, h * z + way * w, h * w - way * z];
    expect(degrees(bendAt(bends, sideways))).toBeCloseTo(25, 6);
  }
});

it('learns nothing from a phone that looks straight up or down, which faces nowhere', () => {
  const bends = noBends();
  for (const tilt of [1, 179]) noteBend(bends, reading(30, tilt), reading(60, tilt));
  expect(bends).toEqual(noBends());
});

/** What a browser keeps for a page, whatever becomes of the page. */
const kept = () => {
  const items = new Map<string, string>();
  return {
    getItem: (key: string) => items.get(key) ?? null,
    setItem: (key: string, text: string) => void items.set(key, text),
    removeItem: (key: string) => void items.delete(key),
  };
};
const [ONE, OTHER] = [7, 8] as ProjectId[];

it('keeps the notes of each capture, for a page that was closed in between', () => {
  const store = kept();
  const memory = createBendMemory(() => store);
  const bends = memory.open(null);
  memory.belongsTo(ONE);
  noteBend(bends, reading(165), reading(140));
  memory.save();
  // The same page goes on with what it has.
  expect(memory.open(ONE)).toBe(bends);
  memory.open(OTHER);
  memory.save();

  const reloaded = createBendMemory(() => store);
  expect(degrees(bendAt(reloaded.open(ONE), reading(165)))).toBeCloseTo(25, 6);
  expect(reloaded.open(OTHER)).toEqual(noBends());
  expect(reloaded.open(null)).toEqual(noBends());
});

it('forgets a capture that is deleted', () => {
  const store = kept();
  const memory = createBendMemory(() => store);
  noteBend(memory.open(ONE), reading(165), reading(140));
  memory.save();
  memory.forget(ONE);
  expect(createBendMemory(() => store).open(ONE)).toEqual(noBends());
});

it('gives a new capture none of the notes of one that could not be picked up', () => {
  const store = kept();
  const memory = createBendMemory(() => store);
  noteBend(memory.open(ONE), reading(165), reading(140));
  memory.save();
  // The sensors stay on after a refusal, so the new one goes on with the list they write to.
  const bends = memory.open(ONE);
  memory.belongsTo(OTHER);
  expect(bends).toEqual(noBends());
  noteBend(bends, reading(20), reading(10));
  memory.save();
  expect(memory.open(OTHER)).toBe(bends);
  expect(degrees(bendAt(createBendMemory(() => store).open(ONE), reading(165)))).toBeCloseTo(25, 6);
});

it.each([
  ['something else', () => ({ ...kept(), getItem: () => '[1,"x"]' })],
  ['no JSON', () => ({ ...kept(), getItem: () => 'nonsense' })],
  [
    'nothing, as a page without storage',
    () => {
      throw new Error('SecurityError');
    },
  ],
])('starts with none where the browser keeps %s', (_, store) => {
  const memory = createBendMemory(store);
  expect(memory.open(ONE)).toEqual(noBends());
  expect(() => memory.save()).not.toThrow();
  expect(() => memory.forget(ONE)).not.toThrow();
});
