import { describe, expect, it } from 'vitest';
import type { BurstSpec, NodeId } from '../../../../contracts/ts/contracts';
import { createBurstArmer } from './burst-armer';
import { createCameraHold } from './camera-hold';
import { fakeDevice, ok, planOf } from './fakes';
import { askForRoom, PHOTOS_PER_CELL, roomFor } from './room';

describe('the room a capture needs', () => {
  it('is every photo of every cell of the plan, at the size that the core stores one', () => {
    const plan = planOf(...Array.from({ length: 38 }, (_, i) => i + 1));
    expect(roomFor(plan, { width: 1280, height: 960 }, 1_500_000)).toBe(38 * PHOTOS_PER_CELL * 1_843_200);
    expect(roomFor(planOf(1), { width: 500, height: 400 }, 4_000_000)).toBe(PHOTOS_PER_CELL * 800_000);
    // A core that does not say leaves nothing to ask about.
    expect(roomFor(plan, { width: 1280, height: 960 }, 0)).toBe(0);
  });

  it('counts as many photos a cell as the page takes', async () => {
    const armed: BurstSpec[] = [];
    const camera = createCameraHold(
      fakeDevice().device,
      { setCamera: () => {}, refreshCamera: () => {}, setLocks: () => {} },
      { show: () => {}, state: () => {}, locks: () => {} },
    );
    await camera.open();
    await createBurstArmer({
      camera,
      arm: async (_cell, burst) => {
        armed.push(burst);
        return ok(undefined);
      },
      coreGone: () => false,
      say: () => {},
      failed: () => {},
    }).arm(1 as NodeId);
    expect(armed.map((burst) => burst.frameCount)).toEqual([PHOTOS_PER_CELL]);
  });
});

describe('the question where there is too little', () => {
  it('is not asked where there is enough, or where the browser does not say', () => {
    expect(askForRoom(100, 100, 3)).toBeNull();
    expect(askForRoom(100, null, 3)).toBeNull();
  });

  it('is asked only about megabytes that it can name, and they add up', () => {
    expect(askForRoom(350e6, 346e6, 3)).toBeNull();
    expect(askForRoom(354e6, 96e6, 3)?.text).toMatch(/350 MB.*room for 100 MB: 250 MB are missing/);
  });

  it('says how much is missing and where to make room, and still lets the capture start', () => {
    const asked = askForRoom(354e6, 104e6, 3);
    expect(asked?.text).toMatch(/needs about 350 MB.*room for 100 MB: 250 MB are missing/);
    expect(asked?.text).toMatch(/delete a capture below/i);
    expect(asked).toMatchObject({ go: 'Start anyway', stay: 'Not now' });
    // There is nothing to delete for somebody whose first capture this is.
    expect(askForRoom(354e6, 0, 0)?.text).not.toMatch(/delete/i);
  });
});
