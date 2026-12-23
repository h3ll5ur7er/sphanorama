import { afterEach, expect, it, vi } from 'vitest';
import { createStorageRoom, type StorageManagerLike } from './storage-room';

afterEach(() => {
  vi.useRealTimers();
});

const answering = (estimate: StorageEstimate) => createStorageRoom({ estimate: async () => estimate });

it('says what is left of what the browser allows', async () => {
  expect(await answering({ quota: 1000, usage: 400 }).free()).toBe(600);
  // More than it allows is what a browser reports after it has lowered its limit.
  expect(await answering({ quota: 400, usage: 1000 }).free()).toBe(0);
});

it('does not know, rather than none, where the browser does not say', async () => {
  const silent: (StorageManagerLike | undefined)[] = [
    undefined,
    {},
    { estimate: async () => ({}) },
    { estimate: async () => ({ quota: 1000 }) },
    {
      estimate: async () => {
        throw new Error('refused');
      },
    },
  ];
  for (const storage of silent) expect(await createStorageRoom(storage).free()).toBeNull();
});

it('does not wait for good for an answer', async () => {
  vi.useFakeTimers();
  const answer = createStorageRoom({ estimate: () => new Promise(() => {}) }).free();
  await vi.advanceTimersByTimeAsync(1000);
  expect(await answer).toBeNull();
});

it('asks the browser itself, whose methods refuse any other caller, and to keep things once', async () => {
  class Manager {
    #kept = 0;
    async estimate() {
      return { quota: 2, usage: this.#kept };
    }
    async persist() {
      this.#kept += 1;
      return true;
    }
  }
  const room = createStorageRoom(new Manager());
  room.keep();
  room.keep();
  expect(await room.free()).toBe(1);
});

it('takes a no, or no answer at all, about keeping it', () => {
  createStorageRoom({
    persist: async () => {
      throw new Error('refused');
    },
  }).keep();
  createStorageRoom({}).keep();
  createStorageRoom(undefined).keep();
});
