/**
 * The page half of the project-store port.
 *
 * The core's IProjectStoreAccess contract is synchronous; IndexedDB is not. Rather than make the
 * contract async — which would push V12's volatility upward into every manager that touches
 * storage — the host keeps every document resident in memory and persists behind it (ADR 0014).
 *
 * So: reads and writes are immediate and never block the core, and durability follows shortly
 * after. A write that fails to persist still stands in memory, because losing durability is bad
 * and losing the session in progress is worse.
 *
 * A store that would not load is never written to. What it holds may still be there, and a host
 * that starts empty cannot see it (ADR 0078). Project ids no longer restart at 1 against an empty
 * listing (ADR 0081), so a new capture's documents would land beside those rather than over them;
 * the guard is kept rather than revisited, since this host knows nothing of what that store holds.
 */

/** The persistence side, kept separate so the resident model can be tested without a database. */
export interface DocumentStore {
  loadAll(): Promise<Record<string, string>>;
  put(key: string, value: string): Promise<void>;
  remove(prefix: string): Promise<void>;
  /**
   * Hears the store lose its database after loading it, as a clear of the site's data does. A
   * persist would find out too, but none may come for as long as nothing is written (ADR 0079).
   */
  onLost?(listener: (reason: string) => void): void;
}

export interface DocumentHost {
  projectIds(): number[];
  read(project: number, key: string): string | undefined;
  write(project: number, key: string, value: string): void;
  remove(project: number): boolean;
  /**
   * An id for a new project, or null when there is none a double holds exactly. Creates nothing.
   *
   * Taken from the clock rather than counted from what is resident, because what is resident is
   * what this page loaded: another tab may have written one past the highest id in it since
   * (ADR 0081). Seconds since the epoch over twenty random bits, so tabs issuing in the same
   * second are apart by the draw, and always above every id this host has held, drawn in the next
   * second above it where the clock is behind, so a page's ids ascend however its clock moves.
   */
  issueProjectId(): number | null;
  /** Awaits everything pending. The client calls this when the page is hidden or unloaded. */
  flush(): Promise<void>;
  /**
   * Why the store would not load, if it would not: the host then holds nothing it was given and
   * persists nothing, so an empty listing says nothing about what is on disk (ADR 0078).
   */
  loadError(): string | null;
  /**
   * Why persisting is failing now, or null when the last persist went through. It clears on
   * recovery: it answers "is this being kept", which the page says for the life of the page
   * (ADR 0079). A store that lost its database never recovers, so
   * that loss is kept whatever persists after it. Null after a failed load, which persists nothing.
   */
  persistFailing(): string | null;
  /** Called with `persistFailing()` each time it changes. */
  onPersistChange(listener: (failing: string | null) => void): void;
}

/** How long a failed save waits to be tried again: twice as long each time, up to the longest. */
const FIRST_RETRY_MS = 250;
const LONGEST_RETRY_MS = 30_000;

const DRAWN_BITS = 20;

function drawLowBits(): number {
  const bits = new Uint32Array(1);
  crypto.getRandomValues(bits);
  return bits[0] % 2 ** DRAWN_BITS;
}

/**
 * The project a document key names, or null for a key no id could have written. Past what a double
 * holds exactly too, since such a key is listed and an issued id must be above it.
 */
function projectOf(key: string): number | null {
  const project = Number(key.slice(0, key.indexOf('/')));
  return Number.isInteger(project) && project > 0 ? project : null;
}

function documentKey(project: number, key: string): string {
  return `${project}/${key}`;
}

export async function createDocumentHost(
  store: DocumentStore,
  options: {
    /** Milliseconds since the epoch. */
    now?: () => number;
    /** A whole number under 2^20. */
    draw?: () => number;
  } = {},
): Promise<DocumentHost> {
  const now = options.now ?? Date.now;
  const draw = options.draw ?? drawLowBits;
  const resident = new Map<string, string>();
  // Boxed, so one written again while it is being put is told from the one that was, whatever it says.
  const pending = new Map<string, { value: string }>();
  const removed = new Set<number>();
  let loadError: string | null = null;
  // The highest id issued, loaded or written, removed or not: what an issued id must be above.
  let highest = 0;
  let failing: string | null = null;
  // Kept for good once heard: the database the documents were in is gone, so a persist that goes
  // through after it, even one with nothing in it, says nothing about them (ADR 0079).
  let lost: string | null = null;
  const listeners: Array<(failing: string | null) => void> = [];
  function setFailing(now: string | null): void {
    if (now === failing) return;
    failing = now;
    // A listener is the page's business and durability is this host's: one that throws is
    // reported and does not unwind the persist that told it.
    for (const listener of listeners) {
      try {
        listener(now);
      } catch (cause) {
        console.warn('sphanorama: a persist listener threw —', String(cause));
      }
    }
  }
  let saving: Promise<void> | null = null;
  let retry: ReturnType<typeof setTimeout> | null = null;
  let retryDelayMs = FIRST_RETRY_MS;

  try {
    for (const [key, value] of Object.entries(await store.loadAll())) {
      resident.set(key, value);
      highest = Math.max(highest, projectOf(key) ?? 0);
    }
  } catch (cause) {
    // Private browsing, blocked storage, a corrupt database: the app runs, it just does not
    // remember anything. Refusing to start would be a worse trade.
    loadError = String(cause);
  }
  if (loadError === null) {
    store.onLost?.((reason) => {
      lost = reason;
      setFailing(reason);
    });
  }

  /**
   * Saves what is waiting, one at a time, until nothing is or one fails. Each stays waiting until
   * it is on disk, so a failure loses nothing and needs nothing put back.
   */
  async function saveWaiting(): Promise<void> {
    let failure: string | null = null;
    try {
      while (removed.size > 0 || pending.size > 0) {
        // Removals first: whatever is waiting under a removed project was written after it.
        const [project] = removed;
        if (project !== undefined) {
          await store.remove(`${project}/`);
          removed.delete(project);
          continue;
        }
        const [[key, waiting]] = pending;
        await store.put(key, waiting.value);
        // Replaced while it was being put, the newer value is still waiting.
        if (pending.get(key) === waiting) pending.delete(key);
      }
    } catch (cause) {
      failure = String(cause);
    }
    saving = null;
    if (failure === null) {
      retryDelayMs = FIRST_RETRY_MS;
    } else if (lost === null) {
      retry = setTimeout(() => void save(), retryDelayMs);
      retryDelayMs = Math.min(retryDelayMs * 2, LONGEST_RETRY_MS);
    }
    // A loss stays the reason: what follows from it says less about why than it does.
    setFailing(lost ?? failure);
  }

  /** One save at a time, always: a slow older put landing after a newer one restores stale data. */
  function save(): Promise<void> {
    if (retry !== null) clearTimeout(retry);
    retry = null;
    // From a microtask, because the core is on the stack, inside the call that wrote this.
    saving ??= Promise.resolve().then(saveWaiting);
    return saving;
  }

  return {
    projectIds(): number[] {
      const ids = new Set<number>();
      for (const key of resident.keys()) {
        const project = Number(key.slice(0, key.indexOf('/')));
        if (Number.isFinite(project)) ids.add(project);
      }
      return [...ids];
    },

    read(project: number, key: string): string | undefined {
      return resident.get(documentKey(project, key));
    },

    write(project: number, key: string, value: string): void {
      // Called from inside a synchronous C++ call. Nothing here may await, or the core would be
      // blocked on storage in the middle of a capture.
      const full = documentKey(project, key);
      resident.set(full, value);
      highest = Math.max(highest, projectOf(full) ?? 0);
      if (loadError !== null) return;
      // To the back of the queue, replacing the value waiting there: a slow disk is behind by at
      // most one value a document, and none lands before one written earlier.
      pending.delete(full);
      pending.set(full, { value });
      void save();
    },

    remove(project: number): boolean {
      const prefix = `${project}/`;
      let found = false;
      for (const key of [...resident.keys()]) {
        if (key.startsWith(prefix)) {
          resident.delete(key);
          pending.delete(key);
          found = true;
        }
      }
      if (found && loadError === null) {
        removed.add(project);
        void save();
      }
      return found;
    },

    issueProjectId(): number | null {
      const drawn = draw();
      const timed = Math.floor(now() / 1000) * 2 ** DRAWN_BITS + drawn;
      // Where an id held is ahead of the clock, or the clock gives no id a double holds, the next
      // second's ids above it, still drawn: every tab that loaded it holds the same one, and one
      // past it is the same id in all of them. Past the last second, one past it, undrawn.
      const above = (Math.floor(highest / 2 ** DRAWN_BITS) + 1) * 2 ** DRAWN_BITS + drawn;
      let id = Number.isSafeInteger(timed) && timed > highest ? timed : above;
      if (id > Number.MAX_SAFE_INTEGER) id = highest + 1;
      if (id > Number.MAX_SAFE_INTEGER) return null;
      highest = id;
      return id;
    },

    flush(): Promise<void> {
      return save();
    },

    loadError(): string | null {
      return loadError;
    },

    persistFailing(): string | null {
      return failing;
    },

    onPersistChange(listener: (failing: string | null) => void): void {
      listeners.push(listener);
    },
  };
}
