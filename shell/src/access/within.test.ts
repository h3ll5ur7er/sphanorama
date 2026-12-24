import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { within } from './within';

describe('a promise that may never settle', () => {
  beforeEach(() => {
    vi.useFakeTimers();
  });
  afterEach(() => {
    vi.useRealTimers();
  });

  it('is passed on when it settles in time', async () => {
    await expect(within(1000, 'it', Promise.resolve(7))).resolves.toBe(7);
    await expect(within(1000, 'it', Promise.reject(new Error('no')))).rejects.toThrow('no');
    expect(vi.getTimerCount()).toBe(0);
  });

  it('is given up on after that, and what comes late is handed over', async () => {
    let settle = (_: string) => {};
    const late = vi.fn();
    const waited = within(
      1000,
      'the disk',
      new Promise<string>((done) => {
        settle = done;
      }),
      late,
    );
    const refused = expect(waited).rejects.toThrow('the disk did not answer in 1 seconds');
    await vi.advanceTimersByTimeAsync(1000);
    await refused;
    expect(late).not.toHaveBeenCalled();
    settle('a handle');
    await vi.advanceTimersByTimeAsync(0);
    expect(late).toHaveBeenCalledExactlyOnceWith('a handle');
  });
});
