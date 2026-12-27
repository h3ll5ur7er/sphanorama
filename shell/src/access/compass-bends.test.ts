import { expect, it, vi } from 'vitest';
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

it('learns nothing from a phone that looks straight up, which faces nowhere', () => {
  const bends = noBends();
  noteBend(bends, reading(30, 179), reading(60, 179));
  expect(bends).toEqual(noBends());
});

it('remembers the last capture, for a page that was closed in between', () => {
  const kept = new Map<string, string>();
  const store = {
    getItem: (key: string) => kept.get(key) ?? null,
    setItem: (key: string, text: string) => void kept.set(key, text),
  };
  const memory = createBendMemory(() => store);
  const bends = memory.open(null);
  noteBend(bends, reading(165), reading(140));
  memory.belongsTo(7 as ProjectId);
  memory.save();
  // The same page goes on with what it has.
  expect(memory.open(7 as ProjectId)).toBe(bends);

  const reloaded = createBendMemory(() => store);
  expect(degrees(bendAt(reloaded.open(7 as ProjectId), reading(165)))).toBeCloseTo(25, 6);
  // Another capture was made in another place.
  expect(reloaded.open(8 as ProjectId)).toEqual(noBends());
  expect(createBendMemory(() => store).open(null)).toEqual(noBends());
});

it.each([
  ['something else', () => ({ getItem: () => '{"project":7,"bends":[1,"x"]}', setItem: vi.fn() })],
  ['no JSON', () => ({ getItem: () => 'nonsense', setItem: vi.fn() })],
  [
    'nothing, as a page without storage',
    () => {
      throw new Error('SecurityError');
    },
  ],
])('starts with none where the browser keeps %s', (_, store) => {
  const memory = createBendMemory(store);
  expect(memory.open(7 as ProjectId)).toEqual(noBends());
  expect(() => memory.save()).not.toThrow();
});
