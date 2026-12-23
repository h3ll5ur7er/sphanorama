import { describe, expect, it } from 'vitest';
import type { BurstSpec, NodeId } from '../../../../contracts/ts/contracts';
import { createBurstArmer } from './burst-armer';
import { createCameraHold } from './camera-hold';
import { fakeDevice, ok, planOf } from './fakes';
import { askForRoom, PHOTOS_PER_CELL, roomFor } from './room';

describe('the room a capture needs', () => {
  it('is every photo of every cell of the plan, uncompressed', () => {
    const plan = planOf(...Array.from({ length: 38 }, (_, i) => i + 1));
    expect(roomFor(plan, { width: 1280, height: 960 })).toBe(38 * PHOTOS_PER_CELL * 4_915_200);
    expect(roomFor(planOf(1), { width: 640, height: 480 })).toBe(PHOTOS_PER_CELL * 1_228_800);
  });

  it('counts as many photos a cell as the page takes', async () => {
    const armed: BurstSpec[] = [];
    const camera = createCameraHold(fakeDevice().device,
      { setCamera: () => {}, refreshCamera: () => {}, setLocks: () => {} },
      { show: () => {}, state: () => {}, locks: () => {} });
    await camera.open();
    await createBurstArmer({
      camera, arm: async (_cell, burst) => { armed.push(burst); return ok(undefined); },
      coreGone: () => false, say: () => {}, failed: () => {},
    }).arm(1 as NodeId);
    expect(armed.map((burst) => burst.frameCount)).toEqual([PHOTOS_PER_CELL]);
  });
});

describe('the question where there is too little', () => {
  it('is not asked where there is enough, or where the browser does not say', () => {
    expect(askForRoom(100, 100, 3)).toBeNull();
    expect(askForRoom(100, null, 3)).toBeNull();
  });

  it('says how much is missing and where to make room, and still lets the capture start', () => {
    const asked = askForRoom(934e6, 404e6, 3);
    expect(asked?.text).toMatch(/needs about 930 MB.*room for 400 MB: 530 MB are missing/);
    expect(asked?.text).toMatch(/delete a capture below/i);
    expect(asked).toMatchObject({ go: 'Start anyway', stay: 'Not now' });
    // There is nothing to delete for somebody whose first capture this is.
    expect(askForRoom(934e6, 0, 0)?.text).not.toMatch(/delete/i);
  });
});
