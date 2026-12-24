import { describe, expect, it, vi } from 'vitest';

import { createCoverageRefresh } from './coverage-refresh';

/**
 * A core whose reads are held open until a test lets them answer, so two can overlap.
 * Every read is recorded, which is what the storm cases count.
 */
function heldReads() {
  const pending: Array<(answer: number | null) => void> = [];
  const rejects: Array<(cause: unknown) => void> = [];
  let asks = 0;
  return {
    get asks() {
      return asks;
    },
    pending,
    read: () => {
      asks += 1;
      return new Promise<number | null>((resolve, reject) => {
        pending.push(resolve);
        rejects.push(reject);
      });
    },
    /** Fails the oldest outstanding read, the way a port that throws would. */
    reject: (cause: unknown) => {
      const fail = rejects.shift();
      if (fail === undefined) throw new Error('nothing was asked');
      fail(cause);
    },
    /** Answers the oldest outstanding read. */
    answer: async (value: number | null) => {
      const resolve = pending.shift();
      if (resolve === undefined) throw new Error('nothing was asked');
      resolve(value);
      // Two turns: one for the awaiting `refresh`, one for whatever it starts.
      await Promise.resolve();
      await Promise.resolve();
    },
  };
}

function refresher(
  core: ReturnType<typeof heldReads>,
  accepted: number[],
  options: {
    stopped?: () => boolean;
  } = {},
) {
  return createCoverageRefresh<number>({
    read: core.read,
    accept: (state) => {
      accepted.push(state);
    },
    stopped: options.stopped ?? (() => false),
    now: () => Date.now(),
    later: (run, ms) => {
      setTimeout(run, ms);
    },
    retryMs: 1000,
  });
}

describe('the coverage refresh', () => {
  it('issues the refresh that was asked for while a read was out', async () => {
    // The core answers in order, so the read that is out does not know of the cell yet.
    const core = heldReads();
    const accepted: number[] = [];
    const coverage = refresher(core, accepted);

    void coverage.refresh();
    expect(core.asks).toBe(1);

    // The `CellDone`, arriving while that one is still open.
    void coverage.refresh();
    expect(core.asks, 'a second read went out on top of the first').toBe(1);

    // The stale answer lands.
    await core.answer(0);
    expect(accepted).toEqual([0]);
    expect(core.asks, 'the deferred refresh was dropped').toBe(2);

    await core.answer(1);
    expect(accepted, 'the bank was never read back').toEqual([0, 1]);
  });

  it('defers at most one refresh per completed read', async () => {
    const core = heldReads();
    const accepted: number[] = [];
    const coverage = refresher(core, accepted);

    void coverage.refresh();
    void coverage.refresh();
    void coverage.refresh();
    void coverage.refresh();
    expect(core.asks).toBe(1);

    await core.answer(0);
    expect(core.asks).toBe(2);

    await core.answer(1);
    expect(core.asks, 'a deferral outlived the read it was deferred behind').toBe(2);
  });

  it('does not put a second read on top of a slow refusal', async () => {
    vi.useFakeTimers();
    try {
      const core = heldReads();
      const accepted: number[] = [];
      const coverage = refresher(core, accepted);

      // A refusal first, because only that makes a retry due.
      void coverage.refresh();
      await core.answer(null);
      expect(core.asks).toBe(1);

      // Five seconds of frames, over four intervals, while the retry is still out.
      for (let frame = 0; frame < 300; frame += 1) {
        vi.advanceTimersByTime(16);
        if (coverage.isDue()) void coverage.refresh();
      }
      expect(core.asks, 'a slow read was asked again while it was still out').toBe(2);
    } finally {
      vi.useRealTimers();
    }
  });

  it('retries a refused read, but not before the interval', async () => {
    vi.useFakeTimers();
    try {
      const core = heldReads();
      const accepted: number[] = [];
      const coverage = refresher(core, accepted);

      void coverage.refresh();
      await core.answer(null);
      expect(accepted, 'a refusal was recorded as an answer').toEqual([]);
      expect(coverage.isDue(), 'the retry fired inside its own interval').toBe(false);

      vi.advanceTimersByTime(1000);
      expect(coverage.isDue()).toBe(true);
      void coverage.refresh();
      expect(core.asks).toBe(2);

      // And an answer ends it: nothing is owed once the map is right.
      await core.answer(7);
      vi.advanceTimersByTime(5000);
      expect(coverage.isDue(), 'an answered read left the retry armed').toBe(false);
    } finally {
      vi.useRealTimers();
    }
  });

  it('measures the interval from the ask, not from the answer', async () => {
    vi.useFakeTimers();
    try {
      const core = heldReads();
      const accepted: number[] = [];
      const coverage = refresher(core, accepted);

      void coverage.refresh();
      vi.advanceTimersByTime(900);
      await core.answer(null);
      expect(coverage.isDue(), 'the retry fired inside its own interval').toBe(false);

      vi.advanceTimersByTime(100);
      expect(coverage.isDue(), 'the interval was measured from the answer rather than the ask').toBe(true);
    } finally {
      vi.useRealTimers();
    }
  });

  it('gives a stopped loop one late retry and only one', async () => {
    vi.useFakeTimers();
    try {
      const core = heldReads();
      const accepted: number[] = [];
      const coverage = refresher(core, accepted, { stopped: () => true });

      void coverage.refresh();
      await core.answer(null);
      expect(core.asks).toBe(1);

      await vi.advanceTimersByTimeAsync(1000);
      expect(core.asks, 'the stopped loop got no retry at all').toBe(2);

      await core.answer(null);
      await vi.advanceTimersByTimeAsync(10000);
      expect(core.asks, 'the one retry was not latched').toBe(2);
    } finally {
      vi.useRealTimers();
    }
  });

  it('gives each stop its retry, where the loop went on in between', async () => {
    vi.useFakeTimers();
    try {
      const core = heldReads();
      const coverage = refresher(core, [], { stopped: () => true });
      for (const asks of [2, 4]) {
        void coverage.refresh();
        await core.answer(null);
        await vi.advanceTimersByTimeAsync(1000);
        expect(core.asks).toBe(asks);
        await core.answer(1);
      }
    } finally {
      vi.useRealTimers();
    }
  });

  it('does not let a deferred ask spend a second retry on a stopped loop', async () => {
    vi.useFakeTimers();
    try {
      const core = heldReads();
      const accepted: number[] = [];
      const coverage = refresher(core, accepted, { stopped: () => true });

      void coverage.refresh();
      // The `CellDone` that arrives while the first read is still out.
      void coverage.refresh();
      expect(core.asks).toBe(1);

      await core.answer(null); // the first read refuses
      await vi.advanceTimersByTimeAsync(1000);
      expect(core.asks, 'the latched retry did not go out').toBe(2);

      await core.answer(7); // the retry answers
      await vi.advanceTimersByTimeAsync(10000);
      expect(core.asks, 'a deferred ask spent a second retry past the latch').toBe(2);
      expect(accepted).toEqual([7]);
    } finally {
      vi.useRealTimers();
    }
  });

  it('recovers when a read rejects rather than answering', async () => {
    const core = heldReads();
    const accepted: number[] = [];
    const coverage = refresher(core, accepted);

    const first = coverage.refresh();
    core.reject(new Error('the worker went away'));
    await expect(first).rejects.toThrow('the worker went away');

    // The next ask must actually go out rather than being deferred behind a read that ended.
    void coverage.refresh();
    expect(core.asks, 'a rejected read wedged the in-flight flag').toBe(2);
  });
});
