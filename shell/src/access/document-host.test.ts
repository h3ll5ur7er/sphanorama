// The seam between a synchronous core and an asynchronous disk (ADR 0014): reads and writes are
// immediate, saving follows, and a failure to save must not corrupt what the core can see.
import { describe, expect, it, vi } from 'vitest';

import { createDocumentHost, type DocumentStore, issuedAt } from './document-host';

/** A stand-in for the IndexedDB-backed store, with controllable timing and failure. */
function fakeStore(initial: Record<string, string> = {}) {
  const rows = new Map(Object.entries(initial));
  const writes: Array<[string, string]> = [];
  let failNext = false;
  const store: DocumentStore & {
    writes: typeof writes;
    failNextWrite(): void;
    rows: typeof rows;
  } = {
    async loadAll() {
      return Object.fromEntries(rows);
    },
    async put(key, value) {
      if (failNext) {
        failNext = false;
        throw new Error('quota exceeded');
      }
      writes.push([key, value]);
      rows.set(key, value);
    },
    async remove(prefix) {
      for (const key of [...rows.keys()]) if (key.startsWith(prefix)) rows.delete(key);
    },
    writes,
    failNextWrite() {
      failNext = true;
    },
    rows,
  };
  return store;
}

describe('one document that the disk will not take', () => {
  /** A store that refuses the keys in `refused`, and any removal while `keepsProjects`. */
  const pickyStore = () => {
    const store = fakeStore();
    const refused = new Set<string>();
    const state = { refused, keepsProjects: false };
    const { put, remove } = store;
    store.put = async (key, value) => {
      if (refused.has(key)) throw new Error(`${key} is too large`);
      await put(key, value);
    };
    store.remove = async (prefix) => {
      if (state.keepsProjects) throw new Error('not removed');
      await remove(prefix);
    };
    return { store, state };
  };

  it('does not keep the others off it, and is said and tried again', async () => {
    const { store, state } = pickyStore();
    state.refused.add('1/session');
    const host = await createDocumentHost(store);
    host.write(1, 'title', 'kitchen');
    host.write(1, 'session', 'long');
    host.write(1, 'pick/3', '5');
    host.write(2, 'title', 'garden');
    await host.flush();
    expect(Object.fromEntries(store.rows)).toEqual({
      '1/title': 'kitchen',
      '1/pick/3': '5',
      '2/title': 'garden',
    });
    expect(host.persistFailing()).toContain('1/session is too large');

    host.write(2, 'pick/1', '4');
    await host.flush();
    expect(store.rows.get('2/pick/1')).toBe('4');
    expect(host.persistFailing()).toContain('1/session is too large');

    state.refused.clear();
    await host.flush();
    expect(store.rows.get('1/session')).toBe('long');
    expect(host.persistFailing()).toBeNull();
  });

  it('but nothing of a project goes there before its title, or no page would ever list it', async () => {
    const { store, state } = pickyStore();
    state.refused.add('1/title');
    const host = await createDocumentHost(store);
    host.write(1, 'title', 'kitchen');
    host.write(1, 'session', 'long');
    host.write(2, 'title', 'garden');
    host.write(2, 'session', 'short');
    await host.flush();
    expect(Object.fromEntries(store.rows)).toEqual({ '2/title': 'garden', '2/session': 'short' });
    expect(host.persistFailing()).toContain('1/title is too large');

    state.refused.clear();
    await host.flush();
    expect(store.rows.get('1/title')).toBe('kitchen');
    expect(store.rows.get('1/session')).toBe('long');
    expect(host.persistFailing()).toBeNull();
  });

  it('nor does a project that will not go, whose own later documents wait for that', async () => {
    const { store, state } = pickyStore();
    const host = await createDocumentHost(store);
    host.write(1, 'title', 'kitchen');
    await host.flush();
    state.keepsProjects = true;
    host.remove(1);
    host.write(1, 'title', 'again');
    host.write(2, 'title', 'garden');
    await host.flush();
    expect(Object.fromEntries(store.rows)).toEqual({ '1/title': 'kitchen', '2/title': 'garden' });
    expect(host.persistFailing()).toContain('not removed');

    state.keepsProjects = false;
    await host.flush();
    expect(Object.fromEntries(store.rows)).toEqual({ '1/title': 'again', '2/title': 'garden' });
    expect(host.persistFailing()).toBeNull();
  });
});

describe('hydration', () => {
  it('makes persisted documents visible synchronously once hydrated', async () => {
    // The core reads through a synchronous call, so it cannot see what is not resident by then.
    const host = await createDocumentHost(fakeStore({ '7/title': 'kitchen' }));
    expect(host.read(7, 'title')).toBe('kitchen');
  });

  it('reports the projects it hydrated', async () => {
    const host = await createDocumentHost(fakeStore({ '7/title': 'a', '9/title': 'b' }));
    expect(host.projectIds().sort()).toEqual([7, 9]);
  });

  it('starts empty when there is nothing stored', async () => {
    const host = await createDocumentHost(fakeStore());
    expect(host.projectIds()).toEqual([]);
  });

  it('survives a store that cannot be opened at all', async () => {
    // Private browsing, blocked storage or a broken database: the app still has to run, and remembers
    // nothing.
    const broken: DocumentStore = {
      loadAll: async () => {
        throw new Error('no storage');
      },
      put: async () => {},
      remove: async () => {},
    };
    const host = await createDocumentHost(broken);
    expect(host.projectIds()).toEqual([]);
    expect(() => host.write(1, 'title', 'x')).not.toThrow();
    expect(host.loadError()).toContain('no storage');
  });

  it('starts without a store that never answers, and says so', async () => {
    vi.useFakeTimers();
    try {
      const silent = { ...fakeStore(), loadAll: () => new Promise<never>(() => {}) };
      let host: Awaited<ReturnType<typeof createDocumentHost>> | null = null;
      void createDocumentHost(silent).then((ready) => {
        host = ready;
      });
      await vi.advanceTimersByTimeAsync(5_000);
      expect(host).toBeNull();
      await vi.advanceTimersByTimeAsync(10_000);
      expect(host).not.toBeNull();
      expect(host!.projectIds()).toEqual([]);
      expect(host!.loadError()).toContain('did not answer');
    } finally {
      vi.useRealTimers();
    }
  });

  it('never writes over a store it could not load', async () => {
    // What it could not load may still be there: a capture this host, starting empty, cannot see
    // (ADR 0078).
    let writes = 0;
    let removals = 0;
    const unreadable: DocumentStore = {
      loadAll: async () => {
        throw new Error('version error');
      },
      put: async () => {
        writes += 1;
      },
      remove: async () => {
        removals += 1;
      },
    };
    const host = await createDocumentHost(unreadable);
    host.write(1, 'title', 'new');
    host.write(1, 'session', 'sphanorama-session 3');
    host.remove(1);
    host.write(2, 'title', 'other');
    await host.flush();
    // And without a flush, which is how every real write is saved. A removal too, since removing a
    // project the host could not see would delete the very capture this is protecting.
    host.write(3, 'title', 'after');
    host.remove(3);
    await new Promise((resolve) => setTimeout(resolve, 10));
    expect(writes).toBe(0);
    expect(removals).toBe(0);
    expect(host.read(2, 'title')).toBe('other');
  });

  it('reports no load error for a store that loaded', async () => {
    const host = await createDocumentHost(fakeStore({ '7/title': 'kitchen' }));
    expect(host.loadError()).toBeNull();
  });
});

describe('documents that another tab has changed since they were loaded', () => {
  it('are read again when that is asked for', async () => {
    const store = fakeStore({ '1/title': 'kitchen', '1/session': 'one cell', '2/title': 'garden' });
    const host = await createDocumentHost(store, { now: () => 0, draw: () => 5 });
    store.rows.set('1/session', 'three cells');
    store.rows.delete('2/title');
    const theirs = 7 * 2 ** 20;
    store.rows.set(`${theirs}/title`, 'hall');
    expect(host.read(1, 'session')).toBe('one cell');

    await host.refresh();
    expect(host.read(1, 'title')).toBe('kitchen');
    expect(host.read(1, 'session')).toBe('three cells');
    expect(host.projectIds()).toEqual([1, theirs]);
    expect(host.issueProjectId()).toBeGreaterThan(theirs);
  });

  it('do not take the place of what waits here to be saved, or removed', async () => {
    const store = fakeStore({ '1/title': 'kitchen', '1/pick/3': '4', '2/title': 'garden' });
    const host = await createDocumentHost(store);
    store.put = async () => {
      throw new Error('full');
    };
    store.remove = async () => {
      throw new Error('full');
    };
    host.write(1, 'pick/3', '5');
    host.write(3, 'title', 'hall');
    host.remove(2);
    await host.flush();
    store.rows.set('1/session', 'theirs');

    await host.refresh();
    expect(host.read(1, 'pick/3')).toBe('5');
    expect(host.read(1, 'session')).toBe('theirs');
    expect(host.read(3, 'title')).toBe('hall');
    expect(host.projectIds()).toEqual([1, 3]);
  });

  it('leave the projects in the order they were made, whichever of them waits to be saved', async () => {
    const store = fakeStore({ '1/title': 'kitchen', '2/title': 'garden' });
    const host = await createDocumentHost(store);
    store.put = async () => {
      throw new Error('full');
    };
    host.write(3, 'title', 'hall');
    await host.refresh();
    expect(host.projectIds()).toEqual([1, 2, 3]);
  });

  it('are as they were where the store does not answer, and the caller hears so', async () => {
    const store = fakeStore({ '1/title': 'kitchen' });
    const host = await createDocumentHost(store);
    store.loadAll = async () => {
      throw new Error('closed');
    };
    await expect(host.refresh()).rejects.toThrow('closed');
    await expect(host.refresh(1)).rejects.toThrow('closed');
    expect(host.read(1, 'title')).toBe('kitchen');
    vi.useFakeTimers();
    try {
      store.loadAll = () => new Promise<never>(() => {});
      const asked = expect(host.refresh()).rejects.toThrow('did not answer');
      await vi.advanceTimersByTimeAsync(10_000);
      await asked;
    } finally {
      vi.useRealTimers();
    }
  });

  it('cannot be those of a project that is not on the disk yet, which is not asked about', async () => {
    const store = fakeStore({ '1/title': 'kitchen' });
    const host = await createDocumentHost(store);
    store.put = async () => {
      throw new Error('closed');
    };
    store.loadAll = async () => {
      throw new Error('closed');
    };
    host.write(2, 'title', 'made here');
    await expect(host.refresh(2)).resolves.toBeUndefined();
    await expect(host.refresh(1)).rejects.toThrow('closed');
  });

  it('are not looked for after a store that would not load, or this page would lose its own', async () => {
    const store = fakeStore();
    const { loadAll } = store;
    store.loadAll = async () => {
      throw new Error('version error');
    };
    const host = await createDocumentHost(store);
    host.write(1, 'title', 'kitchen');
    store.loadAll = loadAll;
    await host.refresh();
    expect(host.read(1, 'title')).toBe('kitchen');
  });

  it('are on the disk, for a project, once nothing of it waits here', async () => {
    vi.useFakeTimers();
    try {
      const store = fakeStore();
      const host = await createDocumentHost(store);
      const saved: number[] = [];
      const tell = (project: number) => {
        void host.saved(project).then(() => saved.push(project));
      };
      const { put, remove } = store;
      store.put = async (key, value) => {
        if (key.startsWith('1/')) throw new Error('too large');
        await put(key, value);
      };
      host.write(1, 'title', 'kitchen');
      host.write(2, 'title', 'garden');
      [1, 2, 3].forEach(tell);
      await vi.advanceTimersByTimeAsync(0);
      expect(saved).toEqual([3, 2]);
      store.put = put;
      await vi.advanceTimersByTimeAsync(300);
      expect(saved).toEqual([3, 2, 1]);

      store.remove = async () => {
        throw new Error('busy');
      };
      host.remove(2);
      tell(2);
      await vi.advanceTimersByTimeAsync(0);
      expect(saved).toHaveLength(3);
      store.remove = remove;
      await vi.advanceTimersByTimeAsync(300);
      expect(saved).toEqual([3, 2, 1, 2]);
    } finally {
      vi.useRealTimers();
    }
  });
});

describe('a project made on this page', () => {
  it('is told from one that was on the disk', async () => {
    const host = await createDocumentHost(fakeStore({ '1/title': 'kitchen' }));
    const made = host.issueProjectId()!;
    expect([made, 1].map((project) => host.madeHere(project))).toEqual([true, false]);
  });
});

describe('reads and writes', () => {
  it('a write is visible to the very next read', async () => {
    const host = await createDocumentHost(fakeStore());
    host.write(3, 'title', 'hallway');
    expect(host.read(3, 'title')).toBe('hallway');
  });

  it('an absent document reads as undefined, never as an empty string', async () => {
    // The port turns undefined into NotFound. An empty string would be a document that was written empty.
    const host = await createDocumentHost(fakeStore());
    expect(host.read(3, 'missing')).toBeUndefined();
  });

  it('keeps projects separate', async () => {
    const host = await createDocumentHost(fakeStore());
    host.write(1, 'title', 'mine');
    host.write(2, 'title', 'theirs');
    expect(host.read(1, 'title')).toBe('mine');
    expect(host.read(2, 'title')).toBe('theirs');
  });

  it('removing a project drops every document under it', async () => {
    const host = await createDocumentHost(fakeStore());
    host.write(4, 'title', 'a');
    host.write(4, 'plan', 'b');
    expect(host.remove(4)).toBe(true);
    expect(host.read(4, 'title')).toBeUndefined();
    expect(host.projectIds()).toEqual([]);
  });

  it('removing something that is not there says so', async () => {
    const host = await createDocumentHost(fakeStore());
    expect(host.remove(99)).toBe(false);
  });
});

describe('persistence', () => {
  it('writes through to the store', async () => {
    const store = fakeStore();
    const host = await createDocumentHost(store);
    host.write(5, 'title', 'garden');
    await host.flush();
    expect(store.writes).toContainEqual(['5/title', 'garden']);
  });

  it('does not make the core wait for the disk', async () => {
    const store = fakeStore();
    const host = await createDocumentHost(store);
    host.write(5, 'title', 'garden');
    expect(store.writes.length).toBe(0); // not yet — persistence is behind the read model
    await host.flush();
    expect(store.writes.length).toBe(1);
  });

  it('keeps serving reads when persistence fails', async () => {
    // Out of quota is common on phones, and losing the session in progress is worse than not saving
    // it, so the resident copy stands and the failure is reported separately.
    const store = fakeStore();
    store.failNextWrite();
    const host = await createDocumentHost(store);
    host.write(6, 'title', 'attic');
    await host.flush();
    expect(host.read(6, 'title')).toBe('attic');
    expect(host.persistFailing()).toMatch(/quota/i);
  });

  it('coalesces repeated writes to the same document', async () => {
    // One call into the core can write a document more than once, and only the last is worth a put.
    const store = fakeStore();
    const host = await createDocumentHost(store);
    host.write(7, 'state', 'one');
    host.write(7, 'state', 'two');
    host.write(7, 'state', 'three');
    await host.flush();
    expect(store.writes).toEqual([['7/state', 'three']]);
  });

  it('flushing with nothing pending is harmless', async () => {
    const store = fakeStore();
    const host = await createDocumentHost(store);
    await expect(host.flush()).resolves.toBeUndefined();
    expect(store.writes.length).toBe(0);
  });

  it('starts saving a document as soon as it is put, on no timer', async () => {
    // Chromium does not deliver a flush asked for on a reload, so what is only waiting for a timer
    // is lost: a pick made just before a reload was kept 9 times in 15 behind one of 250 ms.
    const store = fakeStore();
    const host = await createDocumentHost(store);
    host.write(8, 'title', 'shed');
    await Promise.resolve(); // microtasks only: no timer can have fired
    expect(store.writes).toEqual([['8/title', 'shed']]);
  });
});

describe('a slow disk', () => {
  /** A store whose puts each wait to be let through, in the order they were made. */
  function slowStore() {
    const puts: string[] = [];
    const waiting: Array<() => void> = [];
    const store: DocumentStore = {
      loadAll: async () => ({}),
      put: (key, value) => {
        puts.push(`${key}=${value}`);
        return new Promise((resolve) => {
          waiting.push(resolve);
        });
      },
      remove: async (prefix) => {
        puts.push(`remove ${prefix}`);
      },
    };
    const settle = () => new Promise((resolve) => setTimeout(resolve, 0));
    return {
      store,
      puts,
      async letOneThrough() {
        await settle();
        waiting.shift()?.();
        await settle();
      },
    };
  }

  it('is behind by the newest value of each document, in the order they were written', async () => {
    const { store, puts, letOneThrough } = slowStore();
    const host = await createDocumentHost(store);
    host.write(1, 'title', 'one');
    await Promise.resolve(); // being put
    host.write(1, 'session', 'first');
    host.write(1, 'selection/3', '7');
    host.write(1, 'session', 'second');
    host.write(1, 'session', 'third');
    for (let i = 0; i < 6; i += 1) await letOneThrough();
    expect(puts).toEqual(['1/title=one', '1/selection/3=7', '1/session=third']);
  });

  it('still saves a value written over the one being put', async () => {
    const { store, puts, letOneThrough } = slowStore();
    const host = await createDocumentHost(store);
    host.write(1, 'session', 'old');
    await Promise.resolve(); // being put
    host.write(1, 'session', 'new');
    for (let i = 0; i < 3; i += 1) await letOneThrough();
    expect(puts).toEqual(['1/session=old', '1/session=new']);
  });

  it('saves a document written again after its project was removed, even with the same words', async () => {
    const { store, puts, letOneThrough } = slowStore();
    const host = await createDocumentHost(store);
    host.write(1, 'title', 'same');
    await Promise.resolve(); // being put
    host.remove(1);
    host.write(1, 'title', 'same');
    for (let i = 0; i < 3; i += 1) await letOneThrough();
    expect(puts).toEqual(['1/title=same', 'remove 1/', '1/title=same']);
  });
});

describe('a save that failed', () => {
  /** A store that refuses until told otherwise, counting what it was asked. */
  function refusingStore() {
    const state = { refusing: true, asked: 0, rows: new Map<string, string>() };
    let lose: (reason: string) => void = () => {};
    const store: DocumentStore = {
      loadAll: async () => ({}),
      put: async (key, value) => {
        state.asked += 1;
        if (state.refusing) throw new Error('quota exceeded');
        state.rows.set(key, value);
      },
      remove: async () => {},
      onLost: (listener) => {
        lose = listener;
      },
    };
    return { store, state, lose: (reason: string) => lose(reason) };
  }

  it('is tried again by itself, and says it is not saving until it goes through', async () => {
    // The last write of a finished sphere has no other write after it to carry it.
    vi.useFakeTimers();
    try {
      const { store, state } = refusingStore();
      const host = await createDocumentHost(store);
      const heard: Array<string | null> = [];
      host.onPersistChange((failing) => heard.push(failing));
      host.write(1, 'session', 'the last cell');
      await vi.advanceTimersByTimeAsync(2000);
      expect(state.asked).toBeGreaterThan(2);
      expect(heard).toEqual(['Error: quota exceeded']);
      state.refusing = false;
      await vi.advanceTimersByTimeAsync(2000);
      expect(state.rows.get('1/session')).toBe('the last cell');
      expect(heard).toEqual(['Error: quota exceeded', null]);
      // And then it stops.
      const asked = state.asked;
      await vi.advanceTimersByTimeAsync(600_000);
      expect(state.asked).toBe(asked);
    } finally {
      vi.useRealTimers();
    }
  });

  it('is tried less and less often, but never more than half a minute apart', async () => {
    vi.useFakeTimers();
    try {
      const { store, state } = refusingStore();
      const host = await createDocumentHost(store);
      // Several writes into the same outage are one thing to try again, not one each.
      for (const value of ['u', 'v', 'w', 'x']) {
        host.write(1, 'session', value);
        await vi.advanceTimersByTimeAsync(0);
      }
      await vi.advanceTimersByTimeAsync(600_000);
      expect(state.asked).toBeLessThan(30);
      const asked = state.asked;
      await vi.advanceTimersByTimeAsync(30_000);
      expect(state.asked).toBe(asked + 1);
      // Once it has recovered the next failure is tried again soon, not after the longest wait.
      state.refusing = false;
      await host.flush();
      state.refusing = true;
      host.write(1, 'session', 'y');
      await vi.advanceTimersByTimeAsync(0);
      state.refusing = false;
      await vi.advanceTimersByTimeAsync(1000);
      expect(state.rows.get('1/session')).toBe('y');
    } finally {
      vi.useRealTimers();
    }
  });

  it('is tried at once by a flush, which the page asks for when it is hidden', async () => {
    const { store, state } = refusingStore();
    const host = await createDocumentHost(store);
    host.write(1, 'session', 'x');
    await host.flush();
    expect(host.persistFailing()).not.toBeNull();
    state.refusing = false;
    await host.flush();
    expect(state.rows.get('1/session')).toBe('x');
    expect(host.persistFailing()).toBeNull();
  });

  it('is not tried again once the database is lost', async () => {
    vi.useFakeTimers();
    try {
      const { store, state, lose } = refusingStore();
      const host = await createDocumentHost(store);
      lose('the database was closed');
      host.write(1, 'session', 'x');
      await vi.advanceTimersByTimeAsync(600_000);
      expect(state.asked).toBe(1);
      expect(host.persistFailing()).toBe('the database was closed');
    } finally {
      vi.useRealTimers();
    }
  });
});

describe('whether it is saving now', () => {
  it('says when persisting starts failing and when it recovers, and only then', async () => {
    // "Is this being kept now", not "did anything ever fail" (ADR 0079).
    const store = fakeStore();
    const host = await createDocumentHost(store);
    const heard: Array<string | null> = [];
    host.onPersistChange((failing) => heard.push(failing));
    expect(host.persistFailing()).toBeNull();

    host.write(1, 'title', 'kept');
    await host.flush();
    expect(heard).toEqual([]);

    store.failNextWrite();
    host.write(1, 'title', 'refused');
    await host.flush();
    expect(heard).toHaveLength(1);
    expect(heard[0]).toContain('quota exceeded');
    expect(host.persistFailing()).toContain('quota exceeded');

    // Failing again is not news: an outage is one change, not a flicker between refusals.
    store.failNextWrite();
    host.write(1, 'title', 'refused again');
    await host.flush();
    expect(heard).toHaveLength(1);
    expect(host.persistFailing()).toContain('quota exceeded');

    host.write(1, 'title', 'kept again');
    await host.flush();
    expect(heard).toHaveLength(2);
    expect(heard[1]).toBeNull();
    expect(host.persistFailing()).toBeNull();
  });

  it('is not failing for a store that would not load, since it never tries', async () => {
    // A failed load is said through `loadError`, and nothing is attempted after it.
    let lose: (reason: string) => void = () => {};
    const host = await createDocumentHost({
      loadAll: async () => {
        throw new Error('no storage');
      },
      // Refusing too, so that a host which did try would be heard failing.
      put: async () => {
        throw new Error('no storage');
      },
      remove: async () => {
        throw new Error('no storage');
      },
      // And losing its database after, which a store that opened and then would not read can do.
      onLost: (listener) => {
        lose = listener;
      },
    });
    const heard: Array<string | null> = [];
    host.onPersistChange((failing) => heard.push(failing));
    host.write(1, 'title', 'x');
    await host.flush();
    lose('the database was closed');
    expect(heard).toEqual([]);
    expect(host.persistFailing()).toBeNull();
  });
});

describe('a store that loses its database', () => {
  it('says it is not saving at once, without waiting for a write to find out', async () => {
    // A capture being reviewed writes nothing, so no save is coming to find out (ADR 0079).
    let lose: (reason: string) => void = () => {};
    const host = await createDocumentHost({
      loadAll: async () => ({ '1/title': 'kept' }),
      // Succeeding, which says nothing of the disk the documents were on, since that is gone.
      put: async () => {},
      remove: async () => {},
      onLost: (listener) => {
        lose = listener;
      },
    });
    const heard: Array<string | null> = [];
    host.onPersistChange((failing) => heard.push(failing));
    lose('the database was closed');
    expect(heard).toEqual(['the database was closed']);
    expect(host.persistFailing()).toBe('the database was closed');
    // And it stays lost, though a later save goes through: the documents before it are gone.
    host.write(1, 'title', 'after');
    await host.flush();
    expect(host.persistFailing()).toBe('the database was closed');
    expect(heard).toEqual(['the database was closed']);
  });

  it('keeps saying so through a flush with nothing to save', async () => {
    let lose: (reason: string) => void = () => {};
    const host = await createDocumentHost({
      loadAll: async () => ({}),
      put: async () => {},
      remove: async () => {},
      onLost: (listener) => {
        lose = listener;
      },
    });
    lose('the database was closed');
    await host.flush();
    expect(host.persistFailing()).toBe('the database was closed');
  });

  it('gives the loss as the reason, not the failures it causes', async () => {
    // Every save after a loss fails with an error that says less than the loss did about why.
    let lose: (reason: string) => void = () => {};
    let closed = false;
    const host = await createDocumentHost({
      loadAll: async () => ({}),
      put: async () => {
        if (closed) throw new Error('InvalidStateError');
      },
      remove: async () => {},
      onLost: (listener) => {
        lose = listener;
      },
    });
    const heard: Array<string | null> = [];
    host.onPersistChange((failing) => heard.push(failing));
    closed = true;
    lose('the database was closed');
    host.write(1, 'title', 'refused');
    await host.flush();
    expect(host.persistFailing()).toBe('the database was closed');
    expect(heard).toEqual(['the database was closed']);
  });

  it('still drains a flush whose persists go through', async () => {
    // A flush stops at a save that failed, which is not what a loss is.
    const rows = new Map<string, string>();
    let lose: (reason: string) => void = () => {};
    let host: Awaited<ReturnType<typeof createDocumentHost>> | null = null;
    let writeDuring = true;
    host = await createDocumentHost({
      loadAll: async () => ({}),
      put: async (key, value) => {
        if (writeDuring) {
          writeDuring = false;
          host!.write(1, 'late', 'written during the persist');
        }
        rows.set(key, value);
      },
      remove: async () => {},
      onLost: (listener) => {
        lose = listener;
      },
    });
    lose('the database was closed');
    host.write(1, 'title', 'first');
    await host.flush();
    expect(rows.get('1/late')).toBe('written during the persist');
  });
});

describe('a flush', () => {
  it('drains writes that arrive during a persist that went through', async () => {
    // A flush that returned with work still queued would be answered "durable" (ADR 0079). Checked
    // after a failure it recovered from too, which must not be mistaken for one now.
    const rows = new Map<string, string>();
    let host: Awaited<ReturnType<typeof createDocumentHost>> | null = null;
    let failNext = true;
    let writeDuring = false;
    host = await createDocumentHost({
      loadAll: async () => ({}),
      put: async (key, value) => {
        if (failNext) {
          failNext = false;
          throw new Error('quota exceeded');
        }
        if (writeDuring) {
          writeDuring = false;
          host!.write(1, 'session', 'written while the title persisted');
        }
        rows.set(key, value);
      },
      remove: async () => {},
    });
    host.write(1, 'title', 'refused');
    await host.flush();
    expect(host.persistFailing()).not.toBeNull();
    writeDuring = true;
    host.write(1, 'title', 'first');
    await host.flush();
    expect(rows.get('1/session')).toBe('written while the title persisted');
    expect(host.persistFailing()).toBeNull();
  });
});

describe('a listener that throws', () => {
  it('does not cost the writes that failed, nor the persists after it', async () => {
    const store = fakeStore();
    const host = await createDocumentHost(store);
    host.onPersistChange(() => {
      throw new Error('listener broke');
    });
    // Nor cost the listeners after it the news.
    const heard: Array<string | null> = [];
    host.onPersistChange((failing) => heard.push(failing));
    store.failNextWrite();
    host.write(1, 'title', 'kept in the end');
    await host.flush();
    host.write(2, 'title', 'next');
    await host.flush();
    expect(store.rows.get('1/title')).toBe('kept in the end');
    expect(store.rows.get('2/title')).toBe('next');
    expect(heard).toHaveLength(2);
    expect(heard[1]).toBeNull();
  });
});

describe('a project removed while its persist is failing', () => {
  it('is not written back by the retry', async () => {
    // Otherwise a deleted project comes back on disk with nothing but a title.
    let release: () => void = () => {};
    const gate = new Promise<void>((resolve) => {
      release = resolve;
    });
    let entered: () => void = () => {};
    const parkedInPut = new Promise<void>((resolve) => {
      entered = resolve;
    });
    let parkNext = true;
    const rows = new Map<string, string>();
    const store: DocumentStore = {
      loadAll: async () => ({}),
      put: async (key, value) => {
        if (parkNext) {
          parkNext = false;
          entered();
          await gate;
          throw new Error('quota exceeded');
        }
        rows.set(key, value);
      },
      remove: async (prefix) => {
        for (const key of [...rows.keys()]) if (key.startsWith(prefix)) rows.delete(key);
      },
    };
    const host = await createDocumentHost(store);
    host.write(1, 'title', 'doomed');
    const parked = host.flush();
    await parkedInPut;
    host.remove(1);
    release();
    await parked;
    await host.flush();
    await new Promise((resolve) => setTimeout(resolve, 10));
    expect(host.projectIds()).toEqual([]);
    expect([...rows.keys()]).toEqual([]);
  });
});

describe('durability under failure and concurrency', () => {
  it('keeps failed writes pending so a later flush can retry them', async () => {
    // The caller has no way to know which documents to write again.
    let failing = true;
    const written = new Map<string, string>();
    const store: DocumentStore = {
      loadAll: async () => ({}),
      put: async (key, value) => {
        if (failing) throw new Error('QuotaExceededError');
        written.set(key, value);
      },
      remove: async () => {},
    };

    const host = await createDocumentHost(store);
    host.write(1, 'title', 'kitchen');
    await host.flush();
    expect(host.persistFailing()).toContain('Quota');
    expect(written.size).toBe(0);

    failing = false;
    await host.flush();
    expect(written.get('1/title')).toBe('kitchen');
  });

  it('does not let a retry undo a newer value', async () => {
    let failing = true;
    const written = new Map<string, string>();
    const store: DocumentStore = {
      loadAll: async () => ({}),
      put: async (key, value) => {
        if (failing) throw new Error('nope');
        written.set(key, value);
      },
      remove: async () => {},
    };

    const host = await createDocumentHost(store);
    host.write(1, 'title', 'old');
    await host.flush();
    host.write(1, 'title', 'new');
    failing = false;
    await host.flush();

    expect(written.get('1/title')).toBe('new');
    expect(host.read(1, 'title')).toBe('new');
  });

  it('never runs two persists at once', async () => {
    // Two would race, and the slower older one can finish last and restore stale data over the
    // newer one.
    let running = 0;
    let overlapped = false;
    const store: DocumentStore = {
      loadAll: async () => ({}),
      put: async () => {
        running += 1;
        if (running > 1) overlapped = true;
        await new Promise((resolve) => setTimeout(resolve, 20));
        running -= 1;
      },
      remove: async () => {},
    };

    const host = await createDocumentHost(store);
    host.write(1, 'a', '1');
    await new Promise((resolve) => setTimeout(resolve, 5)); // the first persist is now running
    host.write(1, 'b', '2');
    await host.flush();
    expect(overlapped).toBe(false);
  });

  it('flush waits for work queued while an earlier flush was running', async () => {
    const written = new Map<string, string>();
    const store: DocumentStore = {
      loadAll: async () => ({}),
      put: async (key, value) => {
        await new Promise((resolve) => setTimeout(resolve, 5));
        written.set(key, value);
      },
      remove: async () => {},
    };

    const host = await createDocumentHost(store);
    host.write(1, 'a', '1');
    const pending = host.flush();
    host.write(1, 'b', '2');
    await pending;
    await host.flush();
    expect(written.get('1/a')).toBe('1');
    expect(written.get('1/b')).toBe('2');
  });
});

describe('issuing a project id', () => {
  // The ids a tab can see are those it loaded, not what another tab has written since, so an id is
  // taken from the clock, with random low bits (ADR 0081).
  const SECOND = 1000;

  it('issues a tab that loaded earlier an id above one another tab issued since', async () => {
    // One past the highest id either could see is the same id in both, and the second capture would
    // overwrite the first. The draws are equal, so the clock is what separates them.
    const store = fakeStore({ '1/title': 'old' });
    let clock = 1_000 * SECOND;
    const options = { now: () => clock, draw: () => 7 };
    const first = await createDocumentHost(store, options);
    const second = await createDocumentHost(store, options);

    const theirs = second.issueProjectId();
    clock += SECOND;
    const mine = first.issueProjectId();
    expect(theirs).not.toBeNull();
    expect(mine).toBeGreaterThan(theirs as number);
  });

  it('issues ids that say when, whatever was drawn', async () => {
    const at = 1_700_000_123 * SECOND;
    for (const drawn of [0, 2 ** 20 - 1]) {
      const host = await createDocumentHost(fakeStore(), { now: () => at + 999, draw: () => drawn });
      expect(issuedAt(host.issueProjectId() as number)).toEqual(new Date(at));
    }
    // One that was counted: captures on phones still have such ids.
    expect(issuedAt(7)).toBeNull();
  });

  it('keeps tabs issuing in the same second apart by the draw', async () => {
    const store = fakeStore();
    const first = await createDocumentHost(store, { now: () => 5 * SECOND, draw: () => 1 });
    const second = await createDocumentHost(store, { now: () => 5 * SECOND, draw: () => 2 });
    expect(first.issueProjectId()).not.toBe(second.issueProjectId());
  });

  it('keeps tabs apart by the draw when an id they hold is ahead of the clock', async () => {
    // Left by a project created before the clock stepped back. Both tabs loaded it, so one past it
    // is the same id in both.
    const ahead = 2_000 * SECOND * 2 ** 20;
    const store = fakeStore({ [`${ahead}/title`]: 'from a fast clock' });
    const first = await createDocumentHost(store, { now: () => 1_000 * SECOND, draw: () => 1 });
    const second = await createDocumentHost(store, { now: () => 1_000 * SECOND, draw: () => 2 });
    const mine = first.issueProjectId() as number;
    const theirs = second.issueProjectId() as number;
    expect(mine).toBeGreaterThan(ahead);
    expect(theirs).toBeGreaterThan(ahead);
    expect(mine).not.toBe(theirs);
    // A held id on a second's boundary, and a draw of zero: the next second, not that id again.
    const third = await createDocumentHost(store, { now: () => 1_000 * SECOND, draw: () => 0 });
    expect(third.issueProjectId()).toBeGreaterThan(ahead);
  });

  it('keeps tabs apart by the draw on a clock no id can come from', async () => {
    const store = fakeStore({ '5/title': 'a' });
    const first = await createDocumentHost(store, { now: () => 2 ** 60, draw: () => 1 });
    const second = await createDocumentHost(store, { now: () => 2 ** 60, draw: () => 2 });
    expect(first.issueProjectId()).not.toBe(second.issueProjectId());
  });

  it('ascends within a tab, in the same second and when the clock steps back', async () => {
    // Newest is the largest id, which is how the page picks the capture to offer back.
    let clock = 1_000 * SECOND;
    const host = await createDocumentHost(fakeStore(), { now: () => clock, draw: () => 900 });
    const first = host.issueProjectId() as number;
    const second = host.issueProjectId() as number;
    clock -= 3600 * SECOND;
    const third = host.issueProjectId() as number;
    expect(second).toBeGreaterThan(first);
    expect(third).toBeGreaterThan(second);
  });

  it('is above every id it loaded, written or removed, and never zero', async () => {
    // Zero is every id's "unset".
    const host = await createDocumentHost(fakeStore({ '3/title': 'counted' }), {
      now: () => 0,
      draw: () => 0,
    });
    expect(host.issueProjectId()).toBeGreaterThan(3);
    const written = 5 * 2 ** 20 + 7;
    host.write(written, 'title', 'written');
    host.remove(written);
    expect(host.issueProjectId()).toBeGreaterThan(written);
  });

  it('issues no zero from an empty store at the epoch with a draw of zero', async () => {
    const host = await createDocumentHost(fakeStore(), { now: () => 0, draw: () => 0 });
    expect(host.issueProjectId()).toBeGreaterThan(0);
  });

  it('creates nothing', async () => {
    const host = await createDocumentHost(fakeStore());
    expect(host.issueProjectId()).toBeGreaterThan(0);
    expect(host.projectIds()).toEqual([]);
  });

  it('issues only an id a double holds exactly, and refuses when there is none', async () => {
    // A clock centuries out still needs ids, issued above the highest held. Past 2^53 two ids are
    // one number.
    const broken = await createDocumentHost(fakeStore({ '5/title': 'a' }), {
      now: () => 2 ** 60,
      draw: () => 0,
    });
    expect(broken.issueProjectId()).toBe(2 ** 20);
    // In the last second a double holds, the next second's ids are past it, so one past what is
    // held, undrawn; and past that, nothing.
    const last = Number.MAX_SAFE_INTEGER - 1;
    const nearly = await createDocumentHost(fakeStore({ [`${last}/title`]: 'a' }));
    expect(nearly.issueProjectId()).toBe(Number.MAX_SAFE_INTEGER);
    expect(nearly.issueProjectId()).toBeNull();
    const full = await createDocumentHost(fakeStore({ [`${Number.MAX_SAFE_INTEGER}/title`]: 'a' }));
    expect(full.issueProjectId()).toBeNull();
    // A key past that, which only an edited database holds, is still one the listing reports.
    const past = await createDocumentHost(fakeStore({ '1000000000000000000/title': 'a' }));
    expect(past.issueProjectId()).toBeNull();
  });

  it('draws the low bits at random by default', async () => {
    // What keeps two tabs in the same second apart, and nothing else here would see it constant.
    // All twenty bits, too: sixteen draws from 2^20 repeat twice about once in 150 million runs,
    // and the largest falls below 2^19 once in 65,536; a draw of fewer bits fails one or the other.
    const store = fakeStore();
    const low = new Set<number>();
    for (let tab = 0; tab < 16; tab += 1) {
      const host = await createDocumentHost(store, { now: () => 7 * SECOND });
      const drawn = (host.issueProjectId() as number) - 7 * 2 ** 20;
      expect(drawn).toBeGreaterThanOrEqual(0);
      expect(drawn).toBeLessThan(2 ** 20);
      low.add(drawn);
    }
    expect(low.size).toBeGreaterThanOrEqual(15);
    expect(Math.max(...low)).toBeGreaterThanOrEqual(2 ** 19);
  });

  it('draws from the real clock and a random source by default', async () => {
    const before = Math.floor(Date.now() / SECOND) * 2 ** 20;
    const host = await createDocumentHost(fakeStore());
    const id = host.issueProjectId() as number;
    expect(Number.isSafeInteger(id)).toBe(true);
    expect(id).toBeGreaterThanOrEqual(before);
    expect(id).toBeLessThan(before + 2 * 2 ** 20);
  });
});
