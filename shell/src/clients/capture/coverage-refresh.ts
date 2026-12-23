/**
 * Reads the coverage again when a cell was captured, and makes sure that the read gets there.
 *
 * `CellDone` comes once for a cell, so a read that is refused, dropped or older than the cell would
 * leave it drawn as a hole for the rest of the session.
 */

export interface CoverageRefreshPorts<S> {
  /** One read. `null` is a refusal, whatever produced it: a rejection, or a `Status` that said no. */
  read: () => Promise<S | null>;
  /** What an answer means: record it, draw it. Called only for answers. */
  accept: (state: S) => void;
  /** Whether the capture loop has stopped, which is what earns the one late retry below. */
  stopped: () => boolean;
  now: () => number;
  later: (run: () => void, ms: number) => void;
  /** How long between *asks*, not between answers. */
  retryMs: number;
}

export interface CoverageRefresh {
  refresh: () => Promise<void>;
  /** Whether a refused read is owed a retry by now. The render loop asks this once a tick. */
  isDue: () => boolean;
}

export function createCoverageRefresh<S>(ports: CoverageRefreshPorts<S>): CoverageRefresh {
  // The last read was refused.
  let stale = false;
  // When a refused read may be tried again. Without it that is on every frame.
  let retryAtMs = 0;
  let inFlight = false;
  // Whether a loop that has stopped has had its one late retry.
  let lastRetried = false;
  // Something asked while a read was out. Not the same as `stale`, which that read would clear when it
  // comes back, although it was answered before the cell it is asked about.
  let askedAgain = false;

  const refresh = async (): Promise<void> => {
    if (inFlight) {
      askedAgain = true;
      return;
    }
    inFlight = true;
    retryAtMs = ports.now() + ports.retryMs;
    let state: S | null;
    try {
      state = await ports.read();
    } finally {
      // Also when the read throws, or nothing would ever be read again.
      inFlight = false;
    }

    if (state === null) {
      stale = true;
      // The retry looks again anyway.
      askedAgain = false;
      // `isDue` is asked by the loop, so a loop that has stopped gets one retry from here. One, because a
      // core that is gone refuses that too.
      if (ports.stopped() && !lastRetried) {
        lastRetried = true;
        ports.later(() => {
          void refresh();
        }, ports.retryMs);
      }
      return;
    }

    stale = false;
    lastRetried = false;
    ports.accept(state);

    if (askedAgain) {
      askedAgain = false;
      void refresh();
    }
  };

  return {
    refresh,
    isDue: () => stale && ports.now() >= retryAtMs,
  };
}
