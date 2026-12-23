/**
 * The queue that every write to the camera's locks goes through, and the clock that bounds one.
 *
 * An arm and the release after a burst do not wait for each other. Without an order between them, the
 * release after one burst can land in the middle of the next, which the core believes is locked and
 * no read-back can notice (ADR 0022).
 */

/**
 * The camera's answer, or that there was none. A refusal is a known state of the camera and a timeout
 * is not, so only the second must keep a burst from starting.
 */
export type LockWrite<T> = { answered: true; done: T } | { answered: false };

/**
 * How long one write may take before its caller stops waiting. A track that is pulled away in the
 * middle of `applyConstraints` never settles it, and no burst could be armed after that.
 */
export const LOCK_WRITE_TIMEOUT_MS = 3000;

export function createLockWriteChain<W, T>(
  write: (wanted: W) => Promise<T>,
  timeoutMs: number = LOCK_WRITE_TIMEOUT_MS,
): (wanted: W) => Promise<LockWrite<T>> {
  /** Resolves with the last write, whoever still waits for it. */
  let settledSoFar: Promise<unknown> = Promise.resolve();
  /** Resolves when the last caller has been answered, which a timeout does too. */
  let answeredSoFar: Promise<unknown> = Promise.resolve();

  return (wanted: W): Promise<LockWrite<T>> => {
    // The caller stops waiting after the timeout, and the queue does not: a release that overtook a
    // stuck write would be undone by it, and leave the camera locked.
    const settled = settledSoFar.then(() => write(wanted));
    settledSoFar = settled.catch(() => undefined);
    // The clock starts when the caller in front has its answer. Started in the queue, a slow camera
    // would be blamed for the writes in front, and each refusal adds a release to those. Started at
    // the track, nobody behind a write that never settles would ever be answered.
    const answer = Promise.race([
      settled.then((done): LockWrite<T> => ({ answered: true, done })),
      answeredSoFar.then(
        () =>
          new Promise<LockWrite<T>>((resolve) => {
            setTimeout(() => resolve({ answered: false }), timeoutMs);
          }),
      ),
    ]);
    answeredSoFar = answer.catch(() => undefined);
    return answer;
  };
}
