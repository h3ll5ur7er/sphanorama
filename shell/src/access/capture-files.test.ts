import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import {
  NoCaptureFiles,
  openCaptureFiles,
  sinkWithoutAnswers,
  type CaptureDirectory,
  type CaptureFiles,
  type CaptureFilesOptions,
} from './capture-files';
import { fakeDisk, fromALaterVersion, hashOf, HELD_AS, photo, type FakeDisk } from './fake-files';

/** As long as the ids that the app issues, and so is a file named after one. */
const KITCHEN = 1_871_000_000_001_001;
const GARDEN = 1_871_000_000_001_002;

const filesOf = (project: number) =>
  ['', '.index-a', '.index-b'].map((end) => `sphanorama-capture-${project}${end}`);

/** Documents that name these projects, each with its session document. All of it is saved at once. */
const documents = (
  sessions: Record<number, string> = { [KITCHEN]: '', [GARDEN]: '' },
  loadError: string | null = null,
) => ({
  projectIds: () => Object.keys(sessions).map(Number),
  read: (project: number, key: string): string | undefined =>
    project in sessions ? { title: 'a title', session: sessions[project] }[key] : undefined,
  loadError: () => loadError,
  refresh: async (_project?: number) => {},
  saved: async (_project: number) => {},
  remove: (project: number) => delete sessions[project],
});

const at = async (disk: FakeDisk, options: CaptureFilesOptions = {}, known = documents()) => {
  const files = await openCaptureFiles({
    directory: disk.directory(),
    sleep: async () => {},
    answerMs: 50,
    ...options,
  });
  files.recognise(known);
  await settled();
  return files;
};

/** Leaves the disk no more room than its files take. */
const fill = (disk: FakeDisk) =>
  disk.setRoom(disk.names().reduce((sum, name) => sum + disk.bytes(name).length, 0));

/** Lets what goes on behind a call end. */
const settled = () => new Promise((done) => setTimeout(done, 0));

/** What the core does in each of the three calls. */
const begin = (files: CaptureFiles, project: number) =>
  files.around(project, true, async () => {
    const removed = files.sink.remove(project);
    return removed === 'ok' ? files.sink.open(project) : removed;
  });
const resume = (files: CaptureFiles, project: number) =>
  files.around(project, true, async () => files.sink.open(project));
const remove = async (files: CaptureFiles, project: number) => {
  const said = await files.around(project, false, async () => files.sink.remove(project));
  await settled();
  return said;
};

const put = (files: CaptureFiles, frame: number, fill: number) =>
  files.sink.write(frame, photo(fill), hashOf(photo(fill)));
const get = (files: CaptureFiles, frame: number) => {
  const into = photo(0);
  return files.sink.read(frame, into) === null ? null : into[0];
};

let warned: string[] = [];
beforeEach(() => {
  warned = [];
  vi.spyOn(console, 'warn').mockImplementation((...said) => {
    warned.push(said.join(' '));
  });
});
afterEach(() => {
  vi.restoreAllMocks();
});

describe('the photos of each project', () => {
  it('are in files of its own, which another capture leaves alone', async () => {
    const files = await at(fakeDisk());
    expect(await begin(files, KITCHEN)).toBe('ok');
    expect(put(files, 1, 0xa1)).toBe(true);
    expect(await begin(files, GARDEN)).toBe('ok');
    expect(get(files, 1)).toBeNull();
    expect(put(files, 2, 0xb2)).toBe(true);

    expect(await resume(files, KITCHEN)).toBe('ok');
    expect(get(files, 1)).toBe(0xa1);
    expect(files.sink.has(1, 16)).toBe(true);
    expect(files.sink.has(2, 16)).toBe(false);
  });

  it('are there after a reload', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    disk.endWorkers();

    const after = await at(disk);
    expect(after.sink.hasPhotosOf(KITCHEN)).toBe(true);
    expect(await resume(after, KITCHEN)).toBe('ok');
    expect(get(after, 1)).toBe(0xa1);
  });

  it('go when a capture is begun again on that project', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    disk.endWorkers();

    const after = await at(disk);
    expect(await begin(after, KITCHEN)).toBe('ok');
    expect(get(after, 1)).toBeNull();
    expect(put(after, 2, 0xb2)).toBe(true);
    // And again in the tab that has it open.
    expect(await begin(after, KITCHEN)).toBe('ok');
    expect(get(after, 2)).toBeNull();
    expect(put(after, 3, 0xc3)).toBe(true);
    disk.endWorkers();
    const last = await at(disk);
    await resume(last, KITCHEN);
    expect([1, 2, 3].map((frame) => get(last, frame))).toEqual([null, null, 0xc3]);
  });

  it('are known for every project, open or not', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    const known = () => [KITCHEN, GARDEN].map((project) => files.sink.hasPhotosOf(project));
    expect(known()).toEqual([false, false]);
    await begin(files, KITCHEN);
    expect(known()).toEqual([false, false]);
    put(files, 1, 0xa1);
    expect(known()).toEqual([true, false]);
    await begin(files, GARDEN);
    expect(known()).toEqual([true, false]);
    disk.endWorkers();
    const after = await at(disk);
    expect([KITCHEN, GARDEN].map((project) => after.sink.hasPhotosOf(project))).toEqual([true, false]);
    await remove(files, KITCHEN);
    expect(known()).toEqual([false, false]);
  });

  it('are not said to be gone where a file does not answer', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    await begin(before, GARDEN);
    put(before, 2, 0xb2);
    disk.endWorkers();

    const real = disk.directory();
    let silent = true;
    const directory: CaptureDirectory = {
      ...real,
      async getFileHandle(name, options) {
        if (silent && name === filesOf(KITCHEN)[0]) throw new Error('the disk is busy');
        return real.getFileHandle(name, options);
      },
    };
    const files = await at(disk, { directory });
    const known = () => [KITCHEN, GARDEN].map((project) => files.sink.hasPhotosOf(project));
    expect(known()).toEqual([null, true]);
    expect(await resume(files, KITCHEN)).toBe('failed');
    expect(known()).toEqual([null, true]);

    silent = false;
    expect(await resume(files, KITCHEN)).toBe('ok');
    expect(known()).toEqual([true, true]);
    expect(get(files, 1)).toBe(0xa1);
  });

  it('are gone where only their index is left', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    disk.endWorkers();
    await disk.directory().removeEntry(filesOf(KITCHEN)[0]);
    expect((await at(disk)).sink.hasPhotosOf(KITCHEN)).toBe(false);
  });

  it('are not opened, nor written over, where their index cannot be read', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    disk.endWorkers();
    const real = disk.directory();
    const directory: CaptureDirectory = {
      ...real,
      async getFileHandle(name, options) {
        const file = await real.getFileHandle(name, options);
        if (!name.includes('.index-')) return file;
        return {
          ...file,
          async createSyncAccessHandle() {
            return {
              ...(await file.createSyncAccessHandle!()),
              read() {
                throw new Error('no answer');
              },
            };
          },
        };
      },
    };
    const files = await at(disk, { directory });
    expect(await resume(files, KITCHEN)).toBe('failed');
    expect(files.sink.hasPhotosOf(KITCHEN)).toBe(true);
    expect(disk.held()).toEqual([]);
    const after = await at(disk);
    expect(await resume(after, KITCHEN)).toBe('ok');
    expect(get(after, 1)).toBe(0xa1);
    // They can still be deleted.
    disk.endWorkers();
    expect(await remove(await at(disk, { directory }), KITCHEN)).toBe('ok');
    expect(disk.names()).toEqual(['sphanorama-probe']);
  });

  it('are at hand at once when the capture is open already', async () => {
    const disk = fakeDisk();
    const sleep = vi.fn(async () => {});
    const files = await at(disk, { sleep });
    await begin(files, KITCHEN);
    put(files, 1, 0xa1);
    expect(await resume(files, KITCHEN)).toBe('ok');
    expect(get(files, 1)).toBe(0xa1);
    expect(sleep).not.toHaveBeenCalled();
  });

  it('are not opened by a version of the app that cannot read their index', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    disk.endWorkers();
    fromALaterVersion(disk, filesOf(KITCHEN)[2]);
    const after = await at(disk);
    expect(after.sink.hasPhotosOf(KITCHEN)).toBe(true);
    expect(await resume(after, KITCHEN)).toBe('failed');
    expect(disk.bytes(filesOf(KITCHEN)[0])).toEqual(photo(0xa1));
  });

  it('are looked for again when the capture is opened, since another tab may have deleted them', async () => {
    const disk = fakeDisk();
    const mine = await at(disk);
    await begin(mine, KITCHEN);
    put(mine, 1, 0xa1);
    await begin(mine, GARDEN);
    const theirs = await at(disk);
    expect(await remove(theirs, KITCHEN)).toBe('ok');

    // What the core asks before it opens one.
    const there = await mine.around(KITCHEN, true, async () => mine.sink.hasPhotosOf(KITCHEN));
    expect(there).toBe(false);
  });

  it('that another tab has stored since are found by looking again', async () => {
    const disk = fakeDisk();
    let silent = false;
    const real = disk.directory();
    const mine = await at(disk, {
      directory: {
        ...real,
        keys: () => {
          if (silent) throw new Error('the disk is busy');
          return real.keys();
        },
      },
    });
    const theirs = await at(disk);
    await begin(theirs, KITCHEN);
    put(theirs, 1, 0xa1);
    expect(mine.sink.hasPhotosOf(KITCHEN)).toBe(false);
    await mine.look();
    expect([KITCHEN, GARDEN].map((project) => mine.sink.hasPhotosOf(project))).toEqual([true, false]);

    // Not found is not gone where nobody could look.
    silent = true;
    await mine.look();
    expect([KITCHEN, GARDEN].map((project) => mine.sink.hasPhotosOf(project))).toEqual([true, null]);
    silent = false;
    await remove(theirs, KITCHEN);
    await mine.look();
    expect([KITCHEN, GARDEN].map((project) => mine.sink.hasPhotosOf(project))).toEqual([false, false]);
  });

  it('of a capture that is left while another look goes on are not lost sight of', async () => {
    const disk = fakeDisk();
    const real = disk.directory();
    let answer = () => {};
    let slow = false;
    const files = await at(disk, {
      directory: {
        ...real,
        async getFileHandle(name, options) {
          const handle = await real.getFileHandle(name, options);
          if (!slow || name !== filesOf(KITCHEN)[0]) return handle;
          slow = false;
          const file = await handle.getFile();
          return {
            ...handle,
            getFile: () =>
              new Promise((done) => {
                answer = () => done(file);
              }),
          };
        },
      },
    });
    await begin(files, KITCHEN);
    slow = true;
    const looked = files.look();
    await settled();
    put(files, 1, 0xa1);
    const left = begin(files, GARDEN);
    await settled();
    answer();
    await Promise.all([looked, left]);
    expect(files.sink.hasPhotosOf(KITCHEN)).toBe(true);
  });

  it('go nowhere before a capture is open', async () => {
    const files = await at(fakeDisk());
    expect(put(files, 1, 0xa1)).toBeNull();
    expect(files.sink.has(1, 16)).toBe(false);
    expect(files.sink.drop(1)).toBe(true);
    expect(files.sink.open(KITCHEN)).toBe('failed');
    expect(files.sink.remove(KITCHEN)).toBe('failed');
  });
});

describe('the documents of a capture', () => {
  it('are read again once its files are held, before the core is asked to open it', async () => {
    const disk = fakeDisk();
    const known = documents();
    const files = await at(disk, {}, known);
    const order: string[] = [];
    known.refresh = async (project) => {
      order.push(`read ${project} holding ${disk.held().length}`);
    };
    const open = (project: number) =>
      files.around(project, true, async () => {
        order.push('open');
        return files.sink.open(project);
      });
    expect(await open(KITCHEN)).toBe('ok');
    // Nobody else can have written them since.
    expect(await open(KITCHEN)).toBe('ok');
    expect(order).toEqual([`read ${KITCHEN} holding 3`, 'open', 'open']);
    // What goes away is not read.
    put(files, 1, 0xa1);
    await open(GARDEN);
    await settled();
    expect(await remove(files, KITCHEN)).toBe('ok');
    expect(order.slice(3)).toEqual([`read ${GARDEN} holding 6`, 'open']);
  });

  it('that cannot be read again leave it closed, and are not taken for another tab', async () => {
    const disk = fakeDisk();
    const known = documents();
    const files = await at(disk, {}, known);
    known.refresh = async () => {
      throw Object.assign(new Error('closed'), { name: 'InvalidStateError' });
    };
    expect(await resume(files, KITCHEN)).toBe('failed');
    await settled();
    expect(disk.held()).toEqual([]);
    // Nor are the empty files left that were made for it.
    expect(disk.names()).toEqual(['sphanorama-probe']);
    expect(warned.join()).toContain('closed');
  });

  /** The documents of a tab whose saves wait for `save`. */
  const slow = () => {
    let waiting: Array<() => void> = [];
    return {
      ...documents(),
      saved: (_project: number) =>
        new Promise<void>((done) => {
          waiting.push(done);
        }),
      save: async () => {
        waiting.forEach((done) => done());
        waiting = [];
        await settled();
      },
    };
  };

  it('are on the disk before another tab can have it', async () => {
    const disk = fakeDisk();
    const saves = slow();
    const mine = await at(disk, {}, saves);
    await begin(mine, KITCHEN);
    put(mine, 1, 0xa1);
    await begin(mine, GARDEN);
    await settled();
    const theirs = await at(disk);
    expect(await resume(theirs, KITCHEN)).toBe('busy');
    await saves.save();
    expect(await resume(theirs, KITCHEN)).toBe('ok');
    expect(get(theirs, 1)).toBe(0xa1);
    expect(put(mine, 2, 0xb2)).toBe(true);
  });

  it('may still be waiting when this tab opens it again', async () => {
    const disk = fakeDisk();
    const saves = slow();
    const sleep = vi.fn(async () => {});
    const files = await at(disk, { sleep }, saves);
    const read = vi.spyOn(saves, 'refresh');
    await begin(files, KITCHEN);
    put(files, 1, 0xa1);
    await begin(files, GARDEN);
    read.mockClear();
    expect(await resume(files, KITCHEN)).toBe('ok');
    expect(sleep).not.toHaveBeenCalled();
    expect(read).not.toHaveBeenCalled();
    // The save it was waiting for does not take the files from it now.
    await saves.save();
    expect(get(files, 1)).toBe(0xa1);
    expect(put(files, 2, 0xb2)).toBe(true);
    expect(disk.held()).toEqual(filesOf(KITCHEN));
  });

  it('are gone from the disk before the files of a deleted one can be had', async () => {
    const disk = fakeDisk();
    const saves = slow();
    const mine = await at(disk, {}, saves);
    await begin(mine, KITCHEN);
    put(mine, 1, 0xa1);
    expect(await remove(mine, KITCHEN)).toBe('ok');
    // The room is there at once.
    expect(disk.bytes(filesOf(KITCHEN)[0])).toHaveLength(0);
    const theirs = await at(disk);
    expect(await resume(theirs, KITCHEN)).toBe('busy');
    await saves.save();
    expect(disk.names()).toEqual(['sphanorama-probe']);
  });
});

describe('deleting a project', () => {
  it('takes its files away, open or not', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    const empty = disk.names();
    await begin(files, KITCHEN);
    put(files, 1, 0xa1);
    await begin(files, GARDEN);
    put(files, 2, 0xb2);
    expect(await remove(files, KITCHEN)).toBe('ok');
    expect(disk.names()).toEqual([...empty, ...filesOf(GARDEN)].sort());
    expect(await remove(files, GARDEN)).toBe('ok');
    expect(disk.names()).toEqual(empty);
    expect(disk.held()).toEqual([]);
    expect(put(files, 3, 0xc3)).toBeNull();
  });

  it('needs no room, though one photo is all there is', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    await begin(files, KITCHEN);
    put(files, 1, 0xa1);
    await begin(files, GARDEN);
    fill(disk);
    expect(await remove(files, KITCHEN)).toBe('ok');
    expect(disk.names()).not.toEqual(expect.arrayContaining([filesOf(KITCHEN)[0]]));
  });

  it('is done at once where there is nothing, and makes no files for it', async () => {
    const disk = fakeDisk();
    const sleep = vi.fn(async () => {});
    const files = await at(disk, { sleep });
    const before = disk.changes();
    expect(await remove(files, KITCHEN)).toBe('ok');
    expect(disk.changes()).toBe(before);
    expect(sleep).not.toHaveBeenCalled();
  });

  it('takes away what a tab that died in the middle of it left', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    await begin(files, KITCHEN);
    put(files, 1, 0xa1);
    disk.endWorkers();
    await disk.directory().removeEntry(filesOf(KITCHEN)[1]);
    const after = await at(disk);
    expect(await remove(after, KITCHEN)).toBe('ok');
    expect(disk.names()).toEqual(['sphanorama-probe']);
  });

  it.each(HELD_AS)(
    'is refused while another tab has the capture open, and takes nothing (%s)',
    async (heldAs) => {
      const disk = fakeDisk(heldAs);
      const mine = await at(disk);
      const theirs = await at(disk);
      await begin(mine, KITCHEN);
      put(mine, 1, 0xa1);
      expect(await remove(theirs, KITCHEN)).toBe('busy');
      expect(get(mine, 1)).toBe(0xa1);
      expect(disk.names()).toEqual(expect.arrayContaining(filesOf(KITCHEN)));
    },
  );

  it('that fails halfway leaves the open capture open', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    await begin(files, KITCHEN);
    put(files, 1, 0xa1);
    disk.setRoom(0);
    expect(await remove(files, KITCHEN)).toBe('failed');
    disk.setRoom(Infinity);
    expect(get(files, 1)).toBe(0xa1);
    expect(put(files, 2, 0xb2)).toBe(true);
  });
});

describe.each(HELD_AS)('two tabs (%s)', (heldAs) => {
  it('capture side by side', async () => {
    const disk = fakeDisk(heldAs);
    const mine = await at(disk);
    const theirs = await at(disk);
    expect(await begin(mine, KITCHEN)).toBe('ok');
    expect(await begin(theirs, GARDEN)).toBe('ok');
    expect(put(mine, 1, 0xa1)).toBe(true);
    expect(put(theirs, 1, 0xb2)).toBe(true);
    expect([get(mine, 1), get(theirs, 1)]).toEqual([0xa1, 0xb2]);
  });

  it('cannot both have one capture: the second hears so within about three seconds', async () => {
    const disk = fakeDisk(heldAs);
    const mine = await at(disk);
    await begin(mine, KITCHEN);
    const slept: number[] = [];
    const theirs = await at(disk, {
      sleep: async (ms) => {
        slept.push(ms);
      },
    });
    expect(await resume(theirs, KITCHEN)).toBe('busy');
    const waited = slept.reduce((sum, ms) => sum + ms, 0);
    expect(waited).toBeGreaterThan(2500);
    expect(waited).toBeLessThan(3500);
    // It holds none of the files that it could have.
    expect(disk.held()).toEqual(filesOf(KITCHEN));
    expect(await begin(theirs, GARDEN)).toBe('ok');
  });

  it('get it as soon as the other lets go, one file after another', async () => {
    const disk = fakeDisk(heldAs);
    const mine = await at(disk);
    await begin(mine, KITCHEN);
    put(mine, 1, 0xa1);
    disk.endWorkers();
    const held = filesOf(KITCHEN).map((name) => disk.open(name));
    let naps = 0;
    const theirs = await at(disk, {
      sleep: async () => {
        naps += 1;
        if (naps % 5 === 0) held.shift()?.close();
      },
    });
    expect(await resume(theirs, KITCHEN)).toBe('ok');
    expect(naps).toBe(15);
    expect(get(theirs, 1)).toBe(0xa1);
  });
});

describe('a call that the core refuses', () => {
  it('leaves no files behind and no file open', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    const before = disk.names();
    expect(await files.around(KITCHEN, true, async () => 'refused')).toBe('refused');
    await settled();
    expect(disk.names()).toEqual(before);
    expect(disk.held()).toEqual([]);
  });

  it('leaves the photos that were there, and the capture that is open', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    await begin(files, KITCHEN);
    put(files, 1, 0xa1);
    await begin(files, GARDEN);
    await files.around(KITCHEN, true, async () => 'refused');
    await settled();
    expect(disk.held()).toEqual(filesOf(GARDEN));
    expect(put(files, 2, 0xb2)).toBe(true);
    await resume(files, KITCHEN);
    expect(get(files, 1)).toBe(0xa1);
  });

  it('or that throws, does not stop the next one', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    await expect(
      files.around(KITCHEN, true, async () => {
        throw new Error('stopped');
      }),
    ).rejects.toThrow('stopped');
    expect(await begin(files, KITCHEN)).toBe('ok');
  });
});

it('one such call waits for the one before', async () => {
  const files = await at(fakeDisk());
  const order: string[] = [];
  let finish = () => {};
  const first = files.around(
    KITCHEN,
    true,
    () =>
      new Promise<void>((done) => {
        order.push('first');
        finish = () => {
          order.push('first done');
          done();
        };
      }),
  );
  const second = files.around(GARDEN, true, async () => {
    order.push('second');
  });
  await settled();
  expect(order).toEqual(['first']);
  finish();
  await Promise.all([first, second]);
  expect(order).toEqual(['first', 'first done', 'second']);
});

describe('at the start of the app', () => {
  it('photos of a project that no document names are deleted', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    await begin(before, GARDEN);
    put(before, 2, 0xb2);
    disk.endWorkers();

    const files = await openCaptureFiles({ directory: disk.directory() });
    const known = documents({ [GARDEN]: '' });
    const asked = vi.spyOn(known, 'refresh');
    files.recognise(known);
    await settled();
    expect(disk.names().filter((name) => name.includes('capture'))).toEqual(filesOf(GARDEN));
    expect(asked.mock.calls).toEqual([[KITCHEN]]);
  });

  it('they are left where the documents did not load, or another tab has them open', async () => {
    const disk = fakeDisk();
    const theirs = await at(disk);
    await begin(theirs, KITCHEN);
    put(theirs, 1, 0xa1);
    const open = await openCaptureFiles({ directory: disk.directory() });
    open.recognise(documents({}));
    await settled();
    expect(disk.names()).toEqual(expect.arrayContaining(filesOf(KITCHEN)));

    disk.endWorkers();
    const unread = await openCaptureFiles({ directory: disk.directory() });
    unread.recognise(documents({}, 'the database would not open'));
    await settled();
    expect(disk.names()).toEqual(expect.arrayContaining(filesOf(KITCHEN)));
  });

  it('a capture without a title, which no list shows, goes with its photos and its documents', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    await begin(before, GARDEN);
    put(before, 2, 0xb2);
    disk.endWorkers();

    // The hall has no photos left, only its session.
    const HALL = 1003;
    const known = documents({ [KITCHEN]: 'a session', [GARDEN]: '', [HALL]: 'a session' });
    const { read } = known;
    known.read = (project, key) => (key === 'title' && project !== GARDEN ? undefined : read(project, key));
    await at(disk, {}, known);
    expect(known.projectIds()).toEqual([GARDEN]);
    expect(disk.names().filter((name) => name.includes('capture'))).toEqual(filesOf(GARDEN));
    expect(disk.held()).toEqual([]);
  });

  it('one that another tab is making stays, and that tab gets its files, whenever this one starts', async () => {
    let steps = 1;
    for (let step = 0; step < steps; step += 1) {
      const disk = fakeDisk();
      const real = disk.directory();
      let taken = 0;
      // All of another tab's start, between two steps of this one. Its title is not on the disk yet.
      const meanwhile = async () => {
        if (taken++ === step) await at(disk, {}, documents({}));
      };
      const mine = await at(disk);
      const making = await at(disk, {
        directory: {
          ...real,
          async getFileHandle(name, options) {
            if (name.includes(`${KITCHEN}`)) await meanwhile();
            const handle = await real.getFileHandle(name, options);
            return {
              ...handle,
              async createSyncAccessHandle() {
                if (name.includes(`${KITCHEN}`)) await meanwhile();
                return handle.createSyncAccessHandle!();
              },
            };
          },
        },
      });
      expect(await begin(making, KITCHEN), `step ${step}`).toBe('ok');
      expect(put(making, 1, 0xa1)).toBe(true);
      expect(disk.held()).toEqual(filesOf(KITCHEN));
      steps = taken;
      disk.endWorkers();
      expect(await resume(mine, KITCHEN)).toBe('ok');
      expect(get(mine, 1)).toBe(0xa1);
    }
    expect(steps).toBeGreaterThan(5);
  });

  it('and so does one that the other tab has open, though it saves the title and lets go meanwhile', async () => {
    const disk = fakeDisk();
    const saved = documents();
    let save = () => {};
    saved.saved = () =>
      new Promise((done) => {
        save = done;
      });
    const theirs = await at(disk, {}, saved);
    await begin(theirs, KITCHEN);
    put(theirs, 1, 0xa1);
    await begin(theirs, GARDEN);
    const known = documents({});
    known.refresh = async () => {
      save();
      await settled();
    };
    await at(disk, {}, known);
    save();
    await settled();
    expect(disk.names()).toEqual(expect.arrayContaining(filesOf(KITCHEN)));
  });

  it('and so does one whose title came while this one was looking, or could not be looked for', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    disk.endWorkers();
    const sessions: Record<number, string> = {};
    const known = documents(sessions);
    known.refresh = async () => {
      sessions[KITCHEN] = '';
    };
    await at(disk, {}, known);
    expect(disk.names()).toEqual([...filesOf(KITCHEN), 'sphanorama-probe']);

    const closed = documents({});
    closed.refresh = async () => {
      throw new Error('closed');
    };
    await at(disk, {}, closed);
    expect(disk.names()).toEqual([...filesOf(KITCHEN), 'sphanorama-probe']);
    expect(disk.held()).toEqual([]);
  });

  it('pairs that no page can read any more are deleted', async () => {
    const disk = fakeDisk();
    for (const name of ['f00', 'f00.index', 'beef']) disk.put(`sphanorama-spill-${name}`, photo(1));
    const inUse = disk.open('sphanorama-spill-beef');
    disk.put('something else', photo(2));
    await at(disk);
    expect(disk.names()).toEqual(['something else', 'sphanorama-probe', 'sphanorama-spill-beef']);
    inUse.close();
  });
});

describe('a capture from the version before', () => {
  const TOKEN = 4711;
  const PAIR = ['sphanorama-spill-resident', 'sphanorama-spill-resident.index'];

  /** Frames 1, 3 and 5 of 16 bytes, with a hole before the last, as that version left them. */
  const withPair = (heldAs?: string) => {
    const disk = fakeDisk(heldAs);
    disk.put(PAIR[0], new Uint8Array([...photo(0xa1), ...photo(0xc3), ...photo(0), ...photo(0xe5)]));
    const index = JSON.stringify({
      v: 2,
      g: TOKEN,
      end: 64,
      slots: [
        [1, 0, 16],
        [3, 16, 16],
        [5, 48, 16],
      ],
      free: [[16, [32]]],
    });
    const bytes = new Uint8Array(1024);
    bytes.set(new TextEncoder().encode(index));
    disk.put(PAIR[1], bytes);
    return disk;
  };
  const oldDocuments = documents({ [KITCHEN]: `version 3\ntier ${TOKEN}\ncell 1`, [GARDEN]: 'tier 0' });
  const after = async (disk: FakeDisk, options: CaptureFilesOptions = {}) => {
    const files = await openCaptureFiles({
      directory: disk.directory(),
      sleep: async () => {},
      answerMs: 50,
      ...options,
    });
    files.recognise(oldDocuments);
    await settled();
    return files;
  };

  it('is the capture whose document has the number of the pair, and can be continued', async () => {
    const disk = withPair();
    const files = await after(disk);
    expect([KITCHEN, GARDEN].map((project) => files.sink.hasPhotosOf(project))).toEqual([true, false]);
    await files.look();
    expect(files.sink.hasPhotosOf(KITCHEN)).toBe(true);
    // Another capture does not touch it.
    await begin(files, GARDEN);
    put(files, 9, 0x99);
    expect(disk.names()).toEqual(expect.arrayContaining(PAIR));

    expect(await resume(files, KITCHEN)).toBe('ok');
    expect([1, 2, 3, 5].map((frame) => get(files, frame))).toEqual([0xa1, null, 0xc3, 0xe5]);
    // Nobody took a hash of them.
    expect(files.sink.read(1, photo(0))).toBe(0);
    expect(disk.names()).not.toEqual(expect.arrayContaining([PAIR[0]]));
    expect(disk.names()).not.toEqual(expect.arrayContaining([PAIR[1]]));
    // The hole is used, and the capture goes on in files of its own.
    expect(put(files, 4, 0xd4)).toBe(true);
    expect(disk.bytes(filesOf(KITCHEN)[0])).toHaveLength(64);
    await begin(files, GARDEN);
    await files.look();
    expect(files.sink.hasPhotosOf(KITCHEN)).toBe(true);
    expect(await resume(files, KITCHEN)).toBe('ok');
    disk.endWorkers();
    const later = await after(disk);
    await resume(later, KITCHEN);
    expect([1, 3, 4, 5].map((frame) => get(later, frame))).toEqual([0xa1, 0xc3, 0xd4, 0xe5]);
  });

  it('is still there whenever the tab dies while it is taken over', async () => {
    const whole = withPair();
    const files = await after(whole);
    const start = whole.changes();
    await resume(files, KITCHEN);
    const changes = whole.changes() - start;
    expect(changes).toBeGreaterThan(4);

    for (let at = 0; at < changes; ++at) {
      const disk = withPair();
      const dying = await after(disk);
      disk.dieAfter(at);
      await resume(dying, KITCHEN);
      for (const found of disk.afterwards()) {
        const next = await after(found);
        expect(next.sink.hasPhotosOf(KITCHEN), `change ${at}`).toBe(true);
        expect(await resume(next, KITCHEN), `change ${at}`).toBe('ok');
        expect(
          [1, 3].map((frame) => get(next, frame)),
          `change ${at}`,
        ).toEqual([0xa1, 0xc3]);
      }
    }
  });

  it('is not said to be gone where its index does not answer, nor deleted, and is found once it does', async () => {
    const disk = withPair();
    const real = disk.directory();
    let silent = true;
    const directory: CaptureDirectory = {
      ...real,
      async getFileHandle(name, options) {
        if (silent && name === PAIR[1]) throw new Error('the disk is busy');
        return real.getFileHandle(name, options);
      },
    };
    const files = await after(disk, { directory });
    const known = () => [KITCHEN, GARDEN].map((project) => files.sink.hasPhotosOf(project));
    // The other one's document names no pair, so it is not kept in doubt.
    expect(known()).toEqual([null, false]);
    expect(await resume(files, KITCHEN)).toBe('failed');
    expect(await remove(files, KITCHEN)).toBe('failed');
    expect(known()).toEqual([null, false]);
    expect(disk.names()).toEqual(expect.arrayContaining(PAIR));

    silent = false;
    expect(await resume(files, KITCHEN)).toBe('ok');
    expect(known()).toEqual([true, false]);
    expect(get(files, 1)).toBe(0xa1);
  });

  it.each([
    ['whose index is damaged', (disk: FakeDisk) => disk.put(PAIR[1], photo(1))],
    [
      'whose index names no photo',
      (disk: FakeDisk) =>
        disk.put(
          PAIR[1],
          new TextEncoder().encode(JSON.stringify({ v: 2, g: TOKEN, end: 0, slots: [], free: [] })),
        ),
    ],
    ['that has no index', (disk: FakeDisk) => disk.directory().removeEntry(PAIR[1])],
  ])('is deleted as one that nobody can open, %s', async (_, damage) => {
    const disk = withPair();
    await damage(disk);
    // Not before it is known what there is, nor under a tab on that version.
    const unread = await openCaptureFiles({ directory: disk.directory() });
    unread.recognise(documents({}, 'the database would not open'));
    await settled();
    expect(disk.names()).toContain(PAIR[0]);
    const theirs = disk.open(PAIR[0]);
    await after(disk);
    expect(disk.names()).toContain(PAIR[0]);
    theirs.close();

    await after(disk);
    expect(disk.names()).toEqual(['sphanorama-probe']);
  });

  it("is known to be another's once an index that did not answer does", async () => {
    const disk = withPair();
    const real = disk.directory();
    let silent = true;
    const directory: CaptureDirectory = {
      ...real,
      async getFileHandle(name, options) {
        if (silent && name === PAIR[1]) throw new Error('the disk is busy');
        return real.getFileHandle(name, options);
      },
    };
    const files = await openCaptureFiles({ directory, sleep: async () => {}, answerMs: 50 });
    files.recognise(documents({ [KITCHEN]: `tier ${TOKEN}`, [GARDEN]: `tier ${TOKEN - 1}` }));
    const known = () => [KITCHEN, GARDEN].map((project) => files.sink.hasPhotosOf(project));
    expect(known()).toEqual([null, null]);
    silent = false;
    expect(await remove(files, GARDEN)).toBe('ok');
    expect(known()).toEqual([true, false]);
    expect(await resume(files, KITCHEN)).toBe('ok');
    expect(get(files, 1)).toBe(0xa1);
  });

  it('is deleted with its project', async () => {
    const disk = withPair();
    const files = await after(disk);
    expect(await remove(files, GARDEN)).toBe('ok');
    expect(disk.names()).toEqual(expect.arrayContaining(PAIR));
    expect(await remove(files, KITCHEN)).toBe('ok');
    expect(disk.names()).toEqual(['sphanorama-probe']);
  });

  it('is deleted on a disk with no room at all, opened before or not', async () => {
    for (const opened of [false, true]) {
      const disk = withPair();
      const files = await after(disk);
      if (opened) await resume(files, KITCHEN);
      fill(disk);
      expect(await remove(files, KITCHEN), `opened: ${opened}`).toBe('ok');
      expect(disk.names()).toEqual(['sphanorama-probe']);
      expect(disk.held()).toEqual([]);
      await files.look();
      expect(files.sink.hasPhotosOf(KITCHEN)).toBe(false);
    }
  });

  it('stays, with no file of it left open, where the core does not delete it after all', async () => {
    const disk = withPair();
    const files = await after(disk);
    await files.around(KITCHEN, false, async () => {});
    await settled();
    expect(disk.held()).toEqual([]);
    expect(await resume(files, KITCHEN)).toBe('ok');
    expect(get(files, 1)).toBe(0xa1);
  });

  it('is gone for good once the core deleted it, though the tab dies before its files go', async () => {
    const disk = withPair();
    const files = await after(disk);
    await files.around(KITCHEN, false, async () => {
      files.sink.remove(KITCHEN);
      disk.dieAfter(0);
    });
    await settled();
    for (const found of disk.afterwards()) {
      const next = await after(found);
      expect(next.sink.hasPhotosOf(KITCHEN)).toBe(false);
      expect(found.names()).toEqual(['sphanorama-probe']);
    }
  });

  it('is kept where there is no room to take it over, and says so', async () => {
    for (const forNames of [false, true]) {
      const disk = withPair();
      const files = await after(disk);
      disk.setRoom(64 + 1024 + (forNames ? 1 : 0));
      expect(await resume(files, KITCHEN), `for names: ${forNames}`).toBe('full');
      disk.setRoom(Infinity);
      expect(await resume(files, KITCHEN), `for names: ${forNames}`).toBe('ok');
      expect(get(files, 1)).toBe(0xa1);
    }
  });

  it.each(HELD_AS)('is refused while a tab on that version has it open, and stays (%s)', async (heldAs) => {
    const disk = withPair(heldAs);
    const theirs = disk.open(PAIR[0]);
    const files = await after(disk);
    expect(await resume(files, KITCHEN)).toBe('busy');
    theirs.close();
    expect(await resume(files, KITCHEN)).toBe('ok');
    expect(get(files, 1)).toBe(0xa1);
  });

  it.each([false, true])(
    'is open to nobody else once another tab has taken it over (index silent at the start: %s)',
    async (atFirst) => {
      const disk = withPair();
      const mine = await after(disk);
      const real = disk.directory();
      let silent = atFirst;
      const theirs = await after(disk, {
        directory: {
          ...real,
          async getFileHandle(name, options) {
            if (silent && name === PAIR[1]) throw new Error('the disk is busy');
            return real.getFileHandle(name, options);
          },
        },
      });
      silent = false;
      expect(await resume(mine, KITCHEN)).toBe('ok');
      expect(await remove(theirs, KITCHEN)).toBe('busy');
      expect(await resume(theirs, KITCHEN)).toBe('busy');
      expect(get(mine, 1)).toBe(0xa1);

      disk.endWorkers();
      expect(await resume(theirs, KITCHEN)).toBe('ok');
      expect(get(theirs, 1)).toBe(0xa1);
      expect(await remove(theirs, KITCHEN)).toBe('ok');
      expect(disk.names()).toEqual(['sphanorama-probe']);
    },
  );

  it('is not mixed up with one that such a tab has begun since', async () => {
    const disk = withPair();
    const files = await after(disk);
    disk.put(
      PAIR[1],
      new TextEncoder().encode(
        JSON.stringify({
          v: 2,
          g: TOKEN + 1,
          end: 16,
          slots: [[1, 0, 16]],
          free: [],
        }),
      ),
    );
    await files.around(KITCHEN, true, async () => {
      expect(files.sink.hasPhotosOf(KITCHEN)).toBe(false);
      expect(disk.held()).toEqual(filesOf(KITCHEN));
    });
    expect(disk.names()).toEqual(expect.arrayContaining(PAIR));
  });

  it('stays where this browser cannot rename a file', async () => {
    const disk = withPair();
    const real = disk.directory();
    const directory: CaptureDirectory = {
      ...real,
      getFileHandle: async (name, options) => ({
        ...(await real.getFileHandle(name, options)),
        move: undefined,
      }),
    };
    const files = await after(disk, { directory });
    expect(await resume(files, KITCHEN)).toBe('failed');
    expect(disk.names()).toEqual(expect.arrayContaining(PAIR));
    expect(warned.join()).toContain('cannot rename');
  });
});

describe('a page whose browser does not answer about files', () => {
  it('opens and deletes only what was made on it, and has no place for a photo', () => {
    const sink = sinkWithoutAnswers((project) => project === KITCHEN);
    expect([sink.open(KITCHEN), sink.hasPhotosOf(KITCHEN), sink.remove(KITCHEN)]).toEqual([
      'ok',
      false,
      'ok',
    ]);
    expect([sink.open(GARDEN), sink.hasPhotosOf(GARDEN), sink.remove(GARDEN)]).toEqual([
      'failed',
      null,
      'failed',
    ]);
    expect(sink.write(1, photo(1), hashOf(photo(1)))).toBe('nowhere');
    expect([sink.has(1, 1), sink.read(1, new Uint8Array(1)), sink.drop(1)]).toEqual([false, null, true]);
  });
});

describe('a phone with no room left at all', () => {
  it('still opens and deletes what is there, at the first start of the app too', async () => {
    const disk = fakeDisk();
    const before = await at(disk);
    await begin(before, KITCHEN);
    put(before, 1, 0xa1);
    await begin(before, GARDEN);
    put(before, 2, 0xb2);
    disk.endWorkers();
    await disk.directory().removeEntry('sphanorama-probe');
    fill(disk);

    const files = await at(disk);
    expect(files.sink.hasPhotosOf(KITCHEN)).toBe(true);
    expect(await resume(files, KITCHEN)).toBe('ok');
    expect(get(files, 1)).toBe(0xa1);
    expect(await remove(files, GARDEN)).toBe('ok');
    expect(disk.names()).toEqual(filesOf(KITCHEN));
  });

  it('is what a new capture hears, and not that the browser keeps its files back', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    disk.setRoom(0);
    expect(await begin(files, KITCHEN)).toBe('full');
    disk.setRoom(Infinity);
    expect(await begin(files, KITCHEN)).toBe('ok');
  });
});

describe('a browser', () => {
  const refusal = async (storage: object, directory?: CaptureDirectory) => {
    vi.stubGlobal('navigator', { storage });
    try {
      return await openCaptureFiles({ directory, answerMs: 1 }).then(
        () => null,
        (cause: unknown) => cause,
      );
    } finally {
      vi.unstubAllGlobals();
    }
  };

  it('that gives a page no files is told from one that does not answer', async () => {
    const refuse = (name: string) => ({
      getDirectory: async () => {
        throw Object.assign(new Error(name), { name });
      },
    });
    expect(await refusal({})).toBeInstanceOf(NoCaptureFiles);
    expect(await refusal(refuse('SecurityError'))).toBeInstanceOf(NoCaptureFiles);
    for (const silent of [refuse('UnknownError'), { getDirectory: () => new Promise(() => {}) }]) {
      const cause = await refusal(silent);
      expect(cause).toBeInstanceOf(Error);
      expect(cause).not.toBeInstanceOf(NoCaptureFiles);
    }
  });

  it('that has no such files is found out before a capture starts', async () => {
    const real = fakeDisk().directory();
    const directory: CaptureDirectory = {
      ...real,
      getFileHandle: async (name, options) => ({
        ...(await real.getFileHandle(name, options)),
        createSyncAccessHandle: undefined,
      }),
    };
    const cause = await refusal({}, directory);
    expect(cause).toBeInstanceOf(NoCaptureFiles);
    expect(String(cause)).toContain('no synchronous access handles');
  });

  it.each(HELD_AS)('that has them has them while another tab is finding that out (%s)', async (heldAs) => {
    const disk = fakeDisk(heldAs);
    const theirs = disk.open('sphanorama-probe');
    await expect(openCaptureFiles({ directory: disk.directory() })).resolves.toBeDefined();
    theirs.close();
  });

  it('that never answers is not waited for, and what it opens late is closed', async () => {
    const disk = fakeDisk();
    const real = disk.directory();
    let answer = () => {};
    const stuck = { on: false };
    const directory: CaptureDirectory = {
      ...real,
      getFileHandle: async (name, options) => {
        const handle = await real.getFileHandle(name, options);
        return {
          ...handle,
          createSyncAccessHandle: async () => {
            if (stuck.on)
              await new Promise<void>((done) => {
                answer = done;
              });
            return handle.createSyncAccessHandle!();
          },
        };
      },
    };
    const files = await at(disk, { directory });
    stuck.on = true;
    expect(await begin(files, KITCHEN)).toBe('failed');
    answer();
    await settled();
    expect(disk.held()).toEqual([]);
    stuck.on = false;
    expect(await begin(files, KITCHEN)).toBe('ok');
  });

  it('that will not open the files says so, and can be asked again', async () => {
    const disk = fakeDisk();
    const files = await at(disk);
    disk.dieAfter(0);
    expect(await begin(files, KITCHEN)).toBe('failed');
    expect(warned.join()).toContain(`project ${KITCHEN}`);
    disk.dieAfter(Infinity);
    expect(await begin(files, KITCHEN)).toBe('ok');
  });
});
