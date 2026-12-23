import { describe, expect, it, vi } from 'vitest';

import { createLockWriteChain } from './lock-writes';

/** A camera that takes a stated time to answer, and records the order it was asked in. */
function slowCamera(ms: number) {
  const asked: string[] = [];
  const answered: string[] = [];
  return {
    asked,
    answered,
    write: (wanted: string) => {
      asked.push(wanted);
      return new Promise<string>((resolve) => {
        setTimeout(() => {
          answered.push(wanted);
          resolve(`${wanted} ok`);
        }, ms);
      });
    },
  };
}

describe('the lock write chain', () => {
  it('spends a write budget on the track, not in the queue', async () => {
    // Each takes two thirds of the budget, and the third reaches the track four seconds in.
    vi.useFakeTimers();
    try {
      const camera = slowCamera(2000);
      const writeLocks = createLockWriteChain(camera.write, 3000);

      const first = writeLocks('one');
      const second = writeLocks('two');
      const third = writeLocks('three');

      await vi.advanceTimersByTimeAsync(6000);

      expect(await first).toEqual({ answered: true, done: 'one ok' });
      expect(await second).toEqual({ answered: true, done: 'two ok' });
      expect(await third, 'the third write spent its budget waiting for the first two').toEqual({
        answered: true,
        done: 'three ok',
      });
      expect(camera.answered, 'the writes reached the track out of order').toEqual(['one', 'two', 'three']);
    } finally {
      vi.useRealTimers();
    }
  });

  it('gives up on a write the track never answers, and says it did not answer', async () => {
    vi.useFakeTimers();
    try {
      const writeLocks = createLockWriteChain(() => new Promise<string>(() => {}), 3000);
      const stuck = writeLocks('one');

      await vi.advanceTimersByTimeAsync(2999);
      let settled = false;
      void stuck.then(() => {
        settled = true;
      });
      await Promise.resolve();
      expect(settled, 'gave up before the budget was spent').toBe(false);

      await vi.advanceTimersByTimeAsync(2);
      expect(await stuck).toEqual({ answered: false });
    } finally {
      vi.useRealTimers();
    }
  });

  it('does not let the queue advance past a write nobody is waiting for any more', async () => {
    // A release that overtook the stuck write would be undone by it.
    vi.useFakeTimers();
    try {
      const asked: string[] = [];
      let releaseStuck: (value: string) => void = () => {};
      const writeLocks = createLockWriteChain((wanted: string) => {
        asked.push(wanted);
        return wanted === 'stuck'
          ? new Promise<string>((resolve) => {
              releaseStuck = resolve;
            })
          : Promise.resolve(`${wanted} ok`);
      }, 3000);

      const stuck = writeLocks('stuck');
      const behind = writeLocks('release');

      await vi.advanceTimersByTimeAsync(5000);
      expect(await stuck).toEqual({ answered: false });
      expect(asked, 'the release overtook the write it was queued behind').toEqual(['stuck']);

      releaseStuck('stuck ok');
      await vi.advanceTimersByTimeAsync(1);
      expect(await behind).toEqual({ answered: true, done: 'release ok' });
      expect(asked).toEqual(['stuck', 'release']);
    } finally {
      vi.useRealTimers();
    }
  });

  it('answers whoever waits behind a write that never settles', async () => {
    vi.useFakeTimers();
    try {
      const asked: string[] = [];
      const writeLocks = createLockWriteChain((wanted: string) => {
        asked.push(wanted);
        return new Promise<string>(() => {});
      }, 3000);
      const waiting = Promise.all([writeLocks('one'), writeLocks('two'), writeLocks('three')]);
      await vi.advanceTimersByTimeAsync(9000);
      expect(await waiting).toEqual([1, 2, 3].map(() => ({ answered: false })));
      expect(asked).toEqual(['one']);
    } finally {
      vi.useRealTimers();
    }
  });

  it('carries on after a write the camera rejected', async () => {
    const asked: string[] = [];
    const writeLocks = createLockWriteChain((wanted: string) => {
      asked.push(wanted);
      return wanted === 'bad' ? Promise.reject(new Error('no')) : Promise.resolve(`${wanted} ok`);
    }, 3000);

    const refused = writeLocks('bad').catch(() => 'threw');
    const after = writeLocks('good');

    expect(await refused).toBe('threw');
    expect(await after).toEqual({ answered: true, done: 'good ok' });
    expect(asked).toEqual(['bad', 'good']);
  });
});
