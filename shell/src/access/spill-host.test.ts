import { describe, expect, it } from 'vitest';

import { fakeDisk, fromALaterVersion, hashOf, photo, type FakeDisk } from './fake-files';
import { createSpillHost, type SpillFile } from './spill-host';

const PHOTOS = 'photos';
const COPIES = ['index-a', 'index-b'];
// Photos enough that their index takes more than the one block a copy starts with.
const PAST_ONE_BLOCK = 550;

const hostOn = (disk: FakeDisk) =>
  createSpillHost(disk.open(PHOTOS), [disk.open(COPIES[0]), disk.open(COPIES[1])]);

/** The next page of the same browser, on the same files. */
const reloaded = (disk: FakeDisk) => {
  disk.endWorkers();
  return hostOn(disk);
};

const put = (host: ReturnType<typeof hostOn>, frame: number, bytes: Uint8Array) =>
  host.write(frame, bytes, hashOf(bytes));

/** The bytes of a frame, or null where it cannot be read or is not what was written. */
const get = (host: ReturnType<typeof hostOn>, frame: number, length = 16) => {
  const into = new Uint8Array(length);
  const hash = host.read(frame, into);
  if (hash === null) return null;
  expect(hash).toBe(hashOf(into));
  return into[0];
};

const spoil = (disk: FakeDisk, name: string) => {
  disk.bytes(name)[20] ^= 0xff;
};

/** The copy written last, going by the counter in it. */
const newest = (disk: FakeDisk) => {
  const count = (name: string) =>
    Number(/"n":(\d+)/.exec(new TextDecoder().decode(disk.bytes(name)))?.[1] ?? 0);
  return count(COPIES[0]) > count(COPIES[1]) ? COPIES[0] : COPIES[1];
};

describe('the photos of a project, on the disk', () => {
  it('reads back what was written, with its hash', () => {
    const host = hostOn(fakeDisk());
    expect(put(host, 1, photo(0xa1))).toBe(true);
    expect(put(host, 2, photo(0xb2, 24))).toBe(true);
    expect(get(host, 1)).toBe(0xa1);
    expect(get(host, 2, 24)).toBe(0xb2);
  });

  it('finds them after a reload, and writes the next beside them', () => {
    const disk = fakeDisk();
    const before = hostOn(disk);
    put(before, 1, photo(0xa1));
    put(before, 2, photo(0xb2));

    const after = reloaded(disk);
    expect(put(after, 3, photo(0xc3))).toBe(true);
    expect([1, 2, 3].map((frame) => get(after, frame))).toEqual([0xa1, 0xb2, 0xc3]);
  });

  it('uses the room of a dropped one again, after a reload too', () => {
    const disk = fakeDisk();
    const before = hostOn(disk);
    put(before, 1, photo(0xa1));
    put(before, 2, photo(0xb2));
    expect(before.drop(1)).toBe(true);
    expect(before.drop(1)).toBe(true);

    const after = reloaded(disk);
    expect(get(after, 1)).toBeNull();
    expect(put(after, 3, photo(0xc3))).toBe(true);
    expect(disk.bytes(PHOTOS)).toHaveLength(32);
    expect(get(after, 2)).toBe(0xb2);
  });

  it('uses the room of a large one for as many small ones as fit in it', () => {
    // A capture from before photos were packed (ADR 0103), with a cell taken again.
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1, 40));
    put(host, 2, photo(0xb2, 40));
    host.drop(1);
    for (const frame of [3, 4]) expect(put(host, frame, photo(frame))).toBe(true);
    expect(disk.bytes(PHOTOS)).toHaveLength(80);
    expect(put(host, 5, photo(5))).toBe(true);
    expect(disk.bytes(PHOTOS)).toHaveLength(96);
    const after = reloaded(disk);
    expect([3, 4, 5].map((frame) => get(after, frame))).toEqual([3, 4, 5]);
    expect(get(after, 2, 40)).toBe(0xb2);
  });

  it('keeps the two apart when a frame changes its size', () => {
    const host = hostOn(fakeDisk());
    put(host, 1, photo(0xa1));
    put(host, 2, photo(0xb2));
    expect(put(host, 1, photo(0xc3, 40))).toBe(true);
    expect(get(host, 1, 40)).toBe(0xc3);
    expect(get(host, 2)).toBe(0xb2);
  });

  it('does not grow with every time a photo is written again', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    for (let fill = 1; fill < 10; ++fill) expect(put(host, 1, photo(fill))).toBe(true);
    expect(get(host, 1)).toBe(9);
    // Two at most: the one there is stays until the next is whole.
    expect(disk.bytes(PHOTOS)).toHaveLength(32);
  });

  it('answers nothing for a length it does not have', () => {
    const host = hostOn(fakeDisk());
    put(host, 1, photo(0xa1));
    const into = photo(0xee, 8);
    expect(host.read(1, into)).toBeNull();
    expect(into).toEqual(photo(0xee, 8));
    expect(host.has(1, 8)).toBe(false);
    expect(host.has(1, 16)).toBe(true);
    expect(host.has(2, 16)).toBe(false);
  });

  it('does not have a photo that the file ends before', () => {
    const disk = fakeDisk();
    put(hostOn(disk), 1, photo(0xa1));
    disk.put(PHOTOS, disk.bytes(PHOTOS).slice(0, 15));
    expect(reloaded(disk).has(1, 16)).toBe(false);
  });

  it('cannot tell where the file does not answer', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    disk.endWorkers();
    expect(host.has(1, 16)).toBeNull();
    expect(host.read(1, photo(0))).toBeNull();
  });

  it('keeps more photos than one block of index holds', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    const frames = Array.from({ length: PAST_ONE_BLOCK }, (_, at) => 2 ** 51 + at);
    for (const frame of frames) expect(put(host, frame, photo(frame % 251))).toBe(true);
    expect(disk.bytes(COPIES[0]).length, 'the premise').toBeGreaterThan(16 * 1024);
    const after = reloaded(disk);
    expect(frames.every((frame) => get(after, frame) === frame % 251)).toBe(true);
  });

  it('can write down as many photos as it once held, on a disk that filled up since', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    const frames = Array.from({ length: PAST_ONE_BLOCK }, (_, at) => 2 ** 51 + at);
    for (const frame of frames) put(host, frame, photo(1));
    expect(disk.bytes(COPIES[0]).length, 'the premise').toBeGreaterThan(16 * 1024);
    // The last one stays, or the file of photos would be cut short too.
    const dropped = frames.slice(0, -1);
    for (const frame of dropped) host.drop(frame);
    disk.setRoom(disk.names().reduce((sum, name) => sum + disk.bytes(name).length, 0));
    expect(dropped.every((frame) => put(host, frame + PAST_ONE_BLOCK, photo(1)))).toBe(true);
  });
});

describe('a tab that dies while it writes', () => {
  // Every kind of change: a first photo, one beside it, one written again, one in a hole, and the last.
  const steps: Array<{ frame: number; fill: number | null }> = [
    { frame: 1, fill: 11 },
    { frame: 2, fill: 22 },
    { frame: 3, fill: 33 },
    { frame: 1, fill: 44 },
    { frame: 2, fill: null },
    { frame: 4, fill: 55 },
    { frame: 5, fill: 66 },
    { frame: 3, fill: null },
    { frame: 4, fill: null },
    { frame: 6, fill: 77 },
    { frame: 1, fill: null },
    { frame: 7, fill: 88 },
    { frame: 5, fill: null },
    { frame: 7, fill: null },
    { frame: 6, fill: null },
    { frame: 8, fill: 99 },
  ];

  /** Runs the steps until one is refused. Answers what was kept before that one, and what it was. */
  const run = (host: ReturnType<typeof hostOn>) => {
    const kept = new Map<number, number>();
    for (const step of steps) {
      const done = step.fill === null ? host.drop(step.frame) : put(host, step.frame, photo(step.fill));
      if (!done) return { kept, cut: step };
      if (step.fill === null) kept.delete(step.frame);
      else kept.set(step.frame, step.fill);
    }
    return { kept, cut: null };
  };

  it('still has every photo that was kept before, whether or not the phone lost its power', () => {
    const whole = fakeDisk();
    const host = hostOn(whole);
    expect(run(host).cut).toBeNull();
    expect(whole.changes()).toBeGreaterThan(30);

    for (let at = 0; at < whole.changes(); ++at) {
      const disk = fakeDisk();
      const dying = hostOn(disk);
      disk.dieAfter(at);
      const { kept, cut } = run(dying);
      expect(cut, `change ${at}`).not.toBeNull();

      for (const found of disk.afterwards()) {
        const after = hostOn(found);
        for (const [frame, fill] of kept) {
          if (frame === cut!.frame) continue;
          expect(get(after, frame), `photo ${frame} after change ${at}`).toBe(fill);
        }
        // The one it was at is as it was or as it was to be, and never anything else.
        expect([kept.get(cut!.frame) ?? null, cut!.fill], `after change ${at}`).toContain(
          get(after, cut!.frame),
        );
        // And the capture goes on without damage to it.
        expect(put(after, 99, photo(99))).toBe(true);
        for (const [frame, fill] of kept) if (frame !== cut!.frame) expect(get(after, frame)).toBe(fill);
      }
    }
  });

  it('still has them when the disk refused something shortly before', () => {
    // A refused index may have reached the disk, and names a photo in room that is used again.
    for (let refused = 0; refused < 40; ++refused) {
      for (let more = 1; more < 8; ++more) {
        const disk = fakeDisk();
        const host = hostOn(disk);
        disk.refuseAfter(refused);
        disk.dieAfter(refused + more);
        const start = disk.changes();
        const kept = new Map<number, number>();
        for (const { frame, fill } of steps) {
          const done = fill === null ? host.drop(frame) : put(host, frame, photo(fill));
          if (done && fill === null) kept.delete(frame);
          if (done && fill !== null) kept.set(frame, fill);
          // The step that the death cut short may have gone either way.
          if (disk.changes() - start > refused + more) {
            kept.delete(frame);
            break;
          }
        }
        const after = hostOn(disk.afterwards()[0]);
        for (const [frame, fill] of kept) {
          expect(get(after, frame), `photo ${frame}, refused at ${refused}, dead ${more} later`).toBe(fill);
        }
      }
    }
  });

  it('falls back to the copy before when the newer one is damaged', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    put(host, 2, photo(0xb2));
    spoil(disk, newest(disk));
    const after = reloaded(disk);
    expect(get(after, 1)).toBe(0xa1);
    expect(after.has(2, 16)).toBe(false);
  });

  it('starts empty where both are, and works', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    put(host, 2, photo(0xb2));
    COPIES.forEach((name) => spoil(disk, name));
    const after = reloaded(disk);
    expect(after.holds()).toBe(false);
    // Its files still have bytes in them, so nobody may take them for unused.
    expect(after.empty()).toBe(false);
    expect(put(after, 3, photo(0xc3))).toBe(true);
    expect(get(after, 3)).toBe(0xc3);
  });

  it('makes a damaged copy good again, however large it is', () => {
    const disk = fakeDisk();
    for (const name of COPIES) disk.put(name, new Uint8Array(9 * 2 ** 20));
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    expect(get(reloaded(disk), 1)).toBe(0xa1);
  });

  it('does not allocate whatever size a damaged copy claims', () => {
    let asked = 0;
    const enormous: SpillFile = {
      write: (bytes) => bytes.length,
      read: (into) => {
        asked = Math.max(asked, into.length);
        return 0;
      },
      truncate: () => {},
      size: () => 8 * 2 ** 30,
      flush: () => {},
      close: () => {},
    };
    createSpillHost(fakeDisk().open(PHOTOS), [enormous, enormous]);
    expect(asked).toBeLessThan(64 * 2 ** 20);
  });
});

describe('a disk that is full', () => {
  it('refuses the photo, keeps the copy there was and gives the room back', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    put(host, 2, photo(0xb2));
    const used = disk.names().reduce((sum, name) => sum + disk.bytes(name).length, 0);
    disk.setRoom(used + 10);

    expect(put(host, 3, photo(0xc3))).toBe(false);
    expect(put(host, 1, photo(0xd4))).toBe(false);
    expect(disk.bytes(PHOTOS)).toHaveLength(32);
    expect(get(host, 1)).toBe(0xa1);
    expect(host.has(3, 16)).toBe(false);

    disk.setRoom(Infinity);
    expect(put(host, 3, photo(0xc3))).toBe(true);
    const after = reloaded(disk);
    expect([1, 2, 3].map((frame) => get(after, frame))).toEqual([0xa1, 0xb2, 0xc3]);
  });

  it('refuses the photo too when there is no room to write down where it is', () => {
    // Kept in memory and not in the index, it would be gone after a reload that was told it is there.
    const disk = fakeDisk();
    const host = hostOn(disk);
    disk.setRoom(100);
    expect(put(host, 1, photo(0xa1))).toBe(false);
    expect(host.has(1, 16)).toBe(false);
    expect(disk.bytes(PHOTOS)).toHaveLength(0);
  });

  it('can be emptied, though one photo is all there is', () => {
    for (const empty of ['drop', 'clear'] as const) {
      const disk = fakeDisk();
      const host = hostOn(disk);
      put(host, 1, photo(0xa1));
      disk.setRoom(disk.names().reduce((sum, name) => sum + disk.bytes(name).length, 0));
      expect(empty === 'drop' ? host.drop(1) : host.clear(), empty).toBe(true);
      expect(host.has(1, 16)).toBe(false);
    }
  });

  it('that refused the first photo once takes it when there is room', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    for (const room of [100, 16_384, 20_000, 32_768]) {
      disk.setRoom(room);
      expect(put(host, 1, photo(0xa1)), `room for ${room}`).toBe(false);
    }
    disk.setRoom(32_784);
    expect(put(host, 1, photo(0xa1))).toBe(true);
    expect(host.drop(1)).toBe(true);
  });

  it('does not say a photo is dropped before that is written down', () => {
    // Its room would be used again, and an index that still names it would find the next photo there.
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    disk.setRoom(0);
    expect(host.drop(1)).toBe(false);
    expect(host.has(1, 16)).toBe(true);
    disk.setRoom(Infinity);
    expect(host.drop(1)).toBe(true);
  });
});

describe('starting over', () => {
  it('is what dropping the last photo does, so that the file is as empty as the capture', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    put(host, 2, photo(0xb2));
    host.drop(1);
    expect(disk.bytes(PHOTOS)).toHaveLength(32);
    expect(host.drop(2)).toBe(true);
    expect(disk.bytes(PHOTOS)).toHaveLength(0);
    expect(host.empty()).toBe(true);
  });

  it('leaves nothing, now or after a reload, and gives the room back', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    put(host, 2, photo(0xb2));
    host.drop(1);
    expect(host.empty()).toBe(false);
    expect(host.clear()).toBe(true);
    expect(host.holds()).toBe(false);
    expect(host.empty()).toBe(true);
    expect(disk.bytes(PHOTOS)).toHaveLength(0);
    expect(put(host, 3, photo(0xc3))).toBe(true);
    expect(disk.bytes(PHOTOS)).toHaveLength(16);

    const after = reloaded(disk);
    expect([1, 2, 3].map((frame) => get(after, frame))).toEqual([null, null, 0xc3]);
  });

  it('needs no room where there is nothing', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    disk.setRoom(0);
    expect(host.clear()).toBe(true);
  });

  it('says so when it cannot, and never finds a new photo under an old name', () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    disk.setRoom(0);
    expect(host.clear()).toBe(false);
    expect(get(host, 1)).toBe(0xa1);

    disk.setRoom(Infinity);
    // The index is written and the photos stay: they are named by nothing.
    disk.dieAfter(2);
    expect(host.clear()).toBe(true);
    const after = hostOn(disk.afterwards()[0]);
    expect(after.holds()).toBe(false);
    expect(put(after, 2, photo(0xb2))).toBe(true);
    expect(get(after, 1)).toBeNull();
  });
});

describe('an index that a newer version of the app wrote', () => {
  const withOne = () => {
    const disk = fakeDisk();
    const host = hostOn(disk);
    put(host, 1, photo(0xa1));
    fromALaterVersion(disk, newest(disk));
    return disk;
  };

  it('is not written over', () => {
    const disk = withOne();
    const before = disk.names().map((name) => [...disk.bytes(name)]);
    const host = reloaded(disk);
    expect(host.readable()).toBe(false);
    // It has photos, only not for this version.
    expect(host.holds()).toBe(true);
    expect(host.empty()).toBe(false);
    expect(put(host, 2, photo(0xb2))).toBe(false);
    expect(disk.names().map((name) => [...disk.bytes(name)])).toEqual(before);
  });

  it('can be deleted, and used from then on', () => {
    const disk = withOne();
    const host = reloaded(disk);
    expect(host.clear()).toBe(true);
    expect(host.readable()).toBe(true);
    expect(put(host, 2, photo(0xb2))).toBe(true);
    expect(get(reloaded(disk), 2)).toBe(0xb2);
  });
});

describe('closing', () => {
  it('lets go of all three files, though one of them objects', () => {
    const disk = fakeDisk();
    const photos = disk.open(PHOTOS);
    const host = createSpillHost(
      {
        ...photos,
        close() {
          photos.close();
          throw new Error('the handle is gone');
        },
      },
      [disk.open(COPIES[0]), disk.open(COPIES[1])],
    );
    expect(disk.held()).toHaveLength(3);
    host.close();
    expect(disk.held()).toEqual([]);
  });
});
