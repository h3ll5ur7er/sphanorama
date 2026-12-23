/**
 * How much more this browser lets the app keep, and the request not to clear it.
 */

/** The parts of `StorageManager` this uses, each of which some browser does not have. */
export type StorageManagerLike = Partial<Pick<StorageManager, 'estimate' | 'persist'>>;

export interface StorageRoom {
  /** Bytes, or null where the browser does not say. */
  free(): Promise<number | null>;
  /**
   * Asks the browser not to clear what is stored when it runs short, once a page, because some ask the
   * person. Nobody waits for the answer.
   */
  keep(): void;
}

/** A capture waits for this answer, and one that does not come must not stop it. */
const ANSWER_DEADLINE_MS = 1000;

export function createStorageRoom(storage: StorageManagerLike | undefined): StorageRoom {
  let asked = false;
  return {
    async free() {
      const estimate = storage?.estimate;
      if (estimate === undefined) return null;
      const late = new Promise<null>((resolve) => {
        setTimeout(resolve, ANSWER_DEADLINE_MS, null);
      });
      try {
        const answer = await Promise.race([estimate.call(storage), late]);
        const left = (answer?.quota ?? NaN) - (answer?.usage ?? NaN);
        return Number.isFinite(left) ? Math.max(0, left) : null;
      } catch {
        return null;
      }
    },
    keep() {
      if (asked) return;
      asked = true;
      // Refused or not there, the photos are kept as long as the browser likes, as before.
      storage?.persist?.().catch(() => {});
    },
  };
}
