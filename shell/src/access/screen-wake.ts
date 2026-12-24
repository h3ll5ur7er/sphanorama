/**
 * Keeps the screen on. Nobody touches a phone while it is held still to capture, so it would dim and
 * lock in the middle of a sphere, and a locked phone switches the camera off.
 *
 * Only a comfort: a browser that has no such lock, or refuses it to save the battery, is left to its own
 * ways, and nobody is told.
 */
export interface ScreenWake {
  /** The browser drops the lock when the page is hidden, so it is asked for again after that. */
  keepOn(on: boolean): void;
}

export function createScreenWake(locks: Pick<WakeLock, 'request'> | undefined): ScreenWake {
  let held: WakeLockSentinel | null = null;
  // Which call was the last. An answer to an earlier one is let go of, whatever that asked for.
  let turn = 0;

  const release = async (lock: WakeLockSentinel | null) => lock?.release();
  const ask = async (mine: number) => {
    const lock = (await locks?.request('screen')) ?? null;
    if (mine === turn) held = lock;
    else await release(lock);
  };

  return {
    keepOn(on) {
      turn += 1;
      release(held).catch(() => {});
      held = null;
      if (on) ask(turn).catch(() => {});
    },
  };
}
