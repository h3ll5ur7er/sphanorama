/**
 * The page half of the project-store port. The core's store contract is synchronous and IndexedDB
 * is not, so every document is resident in memory and saved behind the write (ADR 0014). One that
 * cannot be saved still stands in memory: losing the session in progress would be worse.
 *
 * A store that would not load is never written to: what it holds may still be there, unseen
 * (ADR 0078).
 */
import { within } from './within';

/** The persistence side, kept separate so the resident model can be tested without a database. */
export interface DocumentStore {
  loadAll(): Promise<Record<string, string>>;
  put(key: string, value: string): Promise<void>;
  remove(prefix: string): Promise<void>;
  /**
   * Hears the store lose its database after loading it, as a clear of the site's data does. A
   * save would find out too, but nothing may be written for a long while (ADR 0079).
   */
  onLost?(listener: (reason: string) => void): void;
}

export interface DocumentHost {
  /** In the order they were made, since ids ascend (ADR 0081). */
  projectIds(): number[];
  read(project: number, key: string): string | undefined;
  write(project: number, key: string, value: string): void;
  remove(project: number): boolean;
  /**
   * Reads the documents again, which other tabs may have written since. What waits here to be saved
   * stays: whoever holds a capture's files is the only one who writes it (capture-files.ts).
   *
   * Rejects where the store does not answer. A `project` whose title is still waiting is in no other
   * tab, and so it is not asked about.
   */
  refresh(project?: number): Promise<void>;
  /** Settles once nothing written or removed here for this project waits any more, which may be never. */
  saved(project: number): Promise<void>;
  /**
   * An id for a new project, or null when there is none a double holds exactly. Creates nothing.
   *
   * Seconds since the epoch over twenty random bits, not one past the highest resident: another
   * tab may have written that one since this page loaded. Always above every id this host has held,
   * so a page's ids ascend however its clock moves (ADR 0081).
   */
  issueProjectId(): number | null;
  /** Whether this host issued that project's id, so that no earlier page can have stored anything of it. */
  madeHere(project: number): boolean;
  /**
   * Tries now to save everything waiting, once: whether it went through is `persistFailing()`. The
   * page asks for it when it is hidden or unloaded.
   */
  flush(): Promise<void>;
  /**
   * Why the store would not load, if it would not. An empty listing then says nothing about what
   * is on disk (ADR 0078).
   */
  loadError(): string | null;
  /**
   * Why something is not being saved now, or null once everything is. It clears on recovery, but
   * not after the store lost its database, which it does not get back (ADR 0079). Null after a
   * failed load, which saves nothing.
   */
  persistFailing(): string | null;
  /** Called with `persistFailing()` each time it changes. */
  onPersistChange(listener: (failing: string | null) => void): void;
}

/** How long a failed save waits to be tried again: twice as long each time, up to the longest. */
const FIRST_RETRY_MS = 250;
const LONGEST_RETRY_MS = 30_000;

/**
 * How long the start of the app waits for the saved projects. An IndexedDB that never answers has been
 * seen in Safari, and a reload gets past it.
 */
const LOAD_MS = 10_000;

/** What the core calls a project's name. It lists no project without one. */
export const TITLE = 'title';

const DRAWN_BITS = 20;

/** When a project's id was issued, or null for one from before they were made of the time. */
export function issuedAt(project: number): Date | null {
  const seconds = Math.floor(project / 2 ** DRAWN_BITS);
  return seconds > 0 ? new Date(seconds * 1000) : null;
}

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
  // Boxed, so a value written while another is being put is told from it even when they are equal.
  const pending = new Map<string, { value: string }>();
  const removed = new Set<number>();
  const issued = new Set<number>();
  let loadError: string | null = null;
  // The highest id issued, loaded or written, removed or not: what an issued id must be above.
  let highest = 0;
  let failing: string | null = null;
  // Kept for good once heard: the documents already saved went with the database, so nothing that
  // succeeds after it means they are safe (ADR 0079).
  let lost: string | null = null;
  const listeners: Array<(failing: string | null) => void> = [];
  function setFailing(now: string | null): void {
    if (now === failing) return;
    failing = now;
    // One that throws must not unwind the save that told it.
    for (const listener of listeners) {
      try {
        listener(now);
      } catch (cause) {
        console.warn('sphanorama: a persist listener threw —', String(cause));
      }
    }
  }
  let saving: Promise<void> | null = null;
  /** Who waits for a project to be saved, asked again after each round of saves. */
  let waiters: Array<() => void> = [];
  const isWaiting = (project: number) =>
    removed.has(project) || [...pending.keys()].some((key) => projectOf(key) === project);
  let retry: ReturnType<typeof setTimeout> | null = null;
  let retryDelayMs = FIRST_RETRY_MS;

  const load = async (): Promise<void> => {
    const loaded = await within(LOAD_MS, 'the browser\'s storage', store.loadAll());
    for (const key of [...resident.keys()]) if (!pending.has(key)) resident.delete(key);
    for (const [key, value] of Object.entries(loaded)) {
      const project = projectOf(key) ?? 0;
      highest = Math.max(highest, project);
      if (!pending.has(key) && !removed.has(project)) resident.set(key, value);
    }
  };
  try {
    await load();
  } catch (cause) {
    // Private browsing, blocked storage, a corrupt database: running without remembering beats not
    // running.
    loadError = String(cause);
  }
  if (loadError === null) {
    store.onLost?.((reason) => {
      lost = reason;
      setFailing(reason);
    });
  }

  /**
   * Saves what is waiting, one at a time, and goes on past what is refused: one document that is too
   * large must not keep the others off the disk. Each stays waiting until it is on disk, so a failure
   * loses nothing and needs nothing put back.
   */
  async function saveWaiting(): Promise<void> {
    let failure: string | null = null;
    const refused = new Set<number | { value: string }>();
    const next = (): (() => Promise<void>) | null => {
      for (const project of removed) {
        if (refused.has(project)) continue;
        return async () => {
          try {
            await store.remove(`${project}/`);
            removed.delete(project);
          } catch (cause) {
            refused.add(project);
            throw cause;
          }
        };
      }
      for (const [key, waiting] of pending) {
        const project = projectOf(key) ?? 0;
        // Written after its project was removed, so the removal has to go first.
        if (refused.has(waiting) || removed.has(project)) continue;
        // On the disk without its title, a capture would be there and never be listed.
        const title = documentKey(project, TITLE);
        if (key !== title && pending.has(title)) continue;
        return async () => {
          try {
            await store.put(key, waiting.value);
            // Replaced while it was being put, the newer value is still waiting.
            if (pending.get(key) === waiting) pending.delete(key);
          } catch (cause) {
            refused.add(waiting);
            throw cause;
          }
        };
      }
      return null;
    };
    for (let step = next(); step !== null; step = next()) {
      try {
        await step();
      } catch (cause) {
        failure ??= String(cause);
      }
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
    const asking = waiters;
    waiters = [];
    asking.forEach((ask) => ask());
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
      return [...ids].sort((a, b) => a - b);
    },

    read(project: number, key: string): string | undefined {
      return resident.get(documentKey(project, key));
    },

    write(project: number, key: string, value: string): void {
      // Called from inside a synchronous C++ call, so nothing here may wait for the disk.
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

    async refresh(project?: number): Promise<void> {
      if (loadError !== null) return;
      if (project !== undefined && pending.has(documentKey(project, TITLE))) return;
      await load();
    },

    saved(project: number): Promise<void> {
      return new Promise((resolve) => {
        const ask = () => {
          if (isWaiting(project)) waiters.push(ask);
          else resolve();
        };
        ask();
      });
    },

    issueProjectId(): number | null {
      const drawn = draw();
      const timed = Math.floor(now() / 1000) * 2 ** DRAWN_BITS + drawn;
      // For an id held that is ahead of the clock, or a clock no id can come from: the next second
      // above it, still drawn, because one past it is the same id in every tab that loaded it.
      const above = (Math.floor(highest / 2 ** DRAWN_BITS) + 1) * 2 ** DRAWN_BITS + drawn;
      let id = Number.isSafeInteger(timed) && timed > highest ? timed : above;
      if (id > Number.MAX_SAFE_INTEGER) id = highest + 1;
      if (id > Number.MAX_SAFE_INTEGER) return null;
      highest = id;
      issued.add(id);
      return id;
    },

    madeHere(project: number): boolean {
      return issued.has(project);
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
