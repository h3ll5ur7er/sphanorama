import { describe, expect, it } from 'vitest';
import { createScreenWake } from './screen-wake';

/** The browser's side: each request waits until the test answers it. */
function rig() {
  const asked: { answer(): void; refuse(): void }[] = [];
  const state = { on: 0, released: 0 };
  const screen = createScreenWake({
    request: () =>
      new Promise<WakeLockSentinel>((resolve, reject) => {
        asked.push({
          answer() {
            state.on += 1;
            resolve({
              release: async () => {
                state.on -= 1;
                state.released += 1;
              },
            } as unknown as WakeLockSentinel);
          },
          refuse: () => reject(new DOMException('battery saver', 'NotAllowedError')),
        });
      }),
  });
  const settle = async () => {
    for (let i = 0; i < 10; i += 1) await Promise.resolve();
  };
  return { screen, asked, state, settle };
}

describe('keeping the screen on', () => {
  it('holds one lock while it is asked to, and lets it go', async () => {
    const { screen, asked, state, settle } = rig();
    screen.keepOn(true);
    asked[0].answer();
    await settle();
    expect(state.on).toBe(1);
    screen.keepOn(false);
    await settle();
    expect(state.on).toBe(0);
  });

  it('asks again after the browser took the lock, which it does when the page is hidden', async () => {
    const { screen, asked, state, settle } = rig();
    screen.keepOn(true);
    asked[0].answer();
    await settle();
    screen.keepOn(false);
    screen.keepOn(true);
    asked[1].answer();
    await settle();
    expect(state.on).toBe(1);
  });

  it('never holds two, however often it is asked', async () => {
    const { screen, asked, state, settle } = rig();
    screen.keepOn(true);
    screen.keepOn(true);
    asked[1].answer();
    asked[0].answer();
    await settle();
    expect(state.on).toBe(1);
    screen.keepOn(false);
    await settle();
    expect(state.on).toBe(0);
  });

  it('lets go of a lock that arrives once nobody wants it', async () => {
    const { screen, asked, state, settle } = rig();
    screen.keepOn(true);
    screen.keepOn(false);
    asked[0].answer();
    await settle();
    expect(state).toEqual({ on: 0, released: 1 });
  });

  it('carries on without one where the browser refuses, and can ask again', async () => {
    const { screen, asked, state, settle } = rig();
    screen.keepOn(true);
    asked[0].refuse();
    await settle();
    screen.keepOn(false);
    screen.keepOn(true);
    asked[1].answer();
    await settle();
    expect(state.on).toBe(1);
  });

  it('does nothing in a browser that has no such lock, or throws at being asked', async () => {
    const { settle } = rig();
    const none = createScreenWake(undefined);
    expect(() => {
      none.keepOn(true);
      none.keepOn(false);
    }).not.toThrow();
    const throwing = createScreenWake({
      request: () => {
        throw new TypeError('no');
      },
    });
    expect(() => throwing.keepOn(true)).not.toThrow();
    await settle();
  });
});
