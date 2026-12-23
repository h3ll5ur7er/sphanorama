import { describe, expect, it, vi } from 'vitest';

import { createSpillHost, handoffFor, openSpillTier, type SpillFile } from './spill-host';

/** A spill file in memory. The allocator is what is under test; the syscalls are the browser's. */
function fakeFile(options: { shortWrites?: boolean } = {}):
    SpillFile & { bytes(): Uint8Array; failWrites(fail: boolean): void;
                  throwWrites(fail: boolean): void; throwTruncates(fail: boolean): void;
                  throwWritesAfter(n: number): void; failWritesFor(n: number): void } {
  let buffer = new Uint8Array(0);
  let short = options.shortWrites === true;
  let shortWritesLeft = 0;
  let throws = false;
  let throwsTruncate = false;
  let writesBeforeThrowing = Infinity;
  const grow = (size: number) => {
    if (size <= buffer.length) return;
    const next = new Uint8Array(size);
    next.set(buffer);
    buffer = next;
  };
  return {
    write(bytes, at) {
      // The other way a sync handle refuses: `write` is allowed to throw, and does when the
      // handle has gone away under it.
      if (throws || writesBeforeThrowing <= 0) throw new Error('the handle is gone');
      writesBeforeThrowing -= 1;
      const falls = short || shortWritesLeft > 0;
      if (shortWritesLeft > 0) shortWritesLeft -= 1;
      if (falls) {
        // Partially, the way a quota running out mid-write does: the bytes that fit are on disk.
        grow(at + bytes.length - 1);
        buffer.set(bytes.subarray(0, bytes.length - 1), at);
        return bytes.length - 1;
      }
      grow(at + bytes.length);
      buffer.set(bytes, at);
      return bytes.length;
    },
    read(into, at) {
      const available = Math.max(0, Math.min(into.length, buffer.length - at));
      into.set(buffer.subarray(at, at + available));
      return available;
    },
    truncate(size) {
      // The other way a sync handle refuses. `truncate` throws when the handle has gone away, and
      // a clear that cannot truncate has not emptied anything.
      if (throwsTruncate) throw new Error('the handle is gone');
      grow(size);
      buffer = buffer.subarray(0, size);
    },
    size: () => buffer.length,
    close() {},
    bytes: () => buffer,
    failWrites: (fail: boolean) => { short = fail; },
    // Bounded, so a path that writes the index twice can have the first attempt fall short and
    // the second succeed — which is the difference between testing a restore and testing what
    // happens when the restore fails too.
    failWritesFor: (n: number) => { shortWritesLeft = n; },
    throwWrites: (fail: boolean) => { throws = fail; },
    throwTruncates: (fail: boolean) => { throwsTruncate = fail; },
    // For the paths that write the index twice: the first write lands and the second does not.
    throwWritesAfter: (n: number) => { writesBeforeThrowing = n; },
  };
}

const frame = (fill: number, length = 16) => new Uint8Array(length).fill(fill);

describe('a spill tier that outlives the tab', () => {
  it('finds the frames the last session spilled', () => {
    // The reload. The core hands back the identities its session document named (ADR 0029) and
    // asks this for their bytes — but the map from identity to offset lived only in the closed
    // tab's memory, so every one of those frames was a file full of pixels nobody could find.
    const file = fakeFile();
    const index = fakeFile();

    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.write(2, frame(0xb2));
    before.close();

    const after = createSpillHost(file, index);
    const into = new Uint8Array(16);
    expect(after.read(2, into)).toBe(true);
    expect(into.every((b) => b === 0xb2)).toBe(true);
  });

  it('does not give a new frame space an old one is still in', () => {
    // The half that is easy to miss. Recovering the offsets and not the high-water mark leaves
    // the allocator handing out offset 0 again, so the resumed session's first spill lands on top
    // of a cell it just restored — and reads still succeed, with the wrong pixels.
    const file = fakeFile();
    const index = fakeFile();

    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.write(2, frame(0xb2));
    before.close();

    const after = createSpillHost(file, index);
    expect(after.write(3, frame(0xc3))).toBe(true);

    const first = new Uint8Array(16);
    const second = new Uint8Array(16);
    expect(after.read(1, first)).toBe(true);
    expect(after.read(2, second)).toBe(true);
    expect(first.every((b) => b === 0xa1)).toBe(true);
    expect(second.every((b) => b === 0xb2)).toBe(true);
  });

  it('remembers a frame that was dropped, and the hole it left', () => {
    // A drop is as much of the allocator's state as a write. Coming back believing a dropped
    // frame is still there would answer a read with whatever has since been written over it.
    const file = fakeFile();
    const index = fakeFile();

    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.write(2, frame(0xb2));
    before.drop(1);
    before.close();

    const after = createSpillHost(file, index);
    expect(after.read(1, new Uint8Array(16))).toBe(false);
    // And the hole is still on the free list, rather than the file growing past it.
    expect(after.write(3, frame(0xc3))).toBe(true);
    expect(file.bytes().length).toBe(32);
  });

  it('does not write over a frame the index named, even if it understates the file', () => {
    // The high-water mark and the slots are two statements about the same file, and only one of
    // them can be trusted: a slot says a frame is at an offset, which the next read will act on.
    // An `end` below the highest slot hands the next spill space a restored frame is sitting in,
    // and that read still succeeds — with the wrong pixels, which is the one failure here that
    // nothing downstream could trace back to this file.
    const file = fakeFile();
    const index = fakeFile();
    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.write(2, frame(0xb2));
    before.close();

    // The same index, with a high-water mark that has fallen behind what it describes.
    const stored = JSON.parse(new TextDecoder().decode(index.bytes()));
    const understated = new TextEncoder().encode(JSON.stringify({ ...stored, end: 0 }));
    index.truncate(understated.length);
    index.write(understated, 0);

    const after = createSpillHost(file, index);
    expect(after.write(3, frame(0xc3))).toBe(true);

    const first = new Uint8Array(16);
    expect(after.read(1, first)).toBe(true);
    expect(first.every((b) => b === 0xa1)).toBe(true);
  });

  /** So many that the index outgrows its first 16 kB, which a file only does with a `truncate`. */
  const FRAMES = 1500;

  it('names every frame it named before, whenever the tab is killed', () => {
    // A reload ends the worker between any two calls, so what each call leaves on the disk has to be
    // an index the next page can read. Enough frames for the file to grow and to get shorter again.
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);
    host.write(1, frame(0xa1));

    const left: Uint8Array[] = [];
    const watch = <K extends 'write' | 'truncate'>(name: K) => {
      const real = index[name].bind(index) as (...args: unknown[]) => unknown;
      vi.spyOn(index, name).mockImplementation(((...args: unknown[]) => {
        const said = real(...args);
        left.push(index.bytes().slice());
        return said;
      }) as never);
    };
    watch('write');
    watch('truncate');
    for (let next = 2; next < FRAMES; ++next) host.write(next, frame(0xb2));
    for (let next = 2; next < FRAMES; ++next) host.drop(next);
    expect(left.length).toBeGreaterThan(2 * FRAMES - 100);

    for (const bytes of left) {
      const survived = fakeFile();
      survived.write(bytes, 0);
      expect(createSpillHost(file, survived).has(1, 16)).toBe(true);
    }
  });

  it('keeps the index it had when the disk has no room for a longer one', () => {
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);
    host.write(1, frame(0xa1));
    index.throwTruncates(true);
    for (let next = 2; next < FRAMES; ++next) host.write(next, frame(0xb2));

    const after = createSpillHost(file, index);
    expect(after.has(1, 16)).toBe(true);
    expect(after.generation()).toBe(host.generation());
  });

  it('leaves no index at all rather than half of one', () => {
    // What is there after a short write is the start of one index over the rest of another.
    const file = fakeFile();
    const index = fakeFile({ shortWrites: true });

    const host = createSpillHost(file, index);
    expect(host.write(1, frame(0xa1))).toBe(true);
    expect(index.bytes().length).toBe(0);
  });

  it('does not allocate whatever the index file claims to be', () => {
    // The size comes off a file on disk, and this runs while the worker is booting. A corrupt
    // length there is a buffer the phone cannot allocate — the tier is a few kilobytes for a full
    // sphere, so anything on that scale is a broken file rather than a large one.
    let asked = 0;
    const enormous: SpillFile = {
      write: () => 0,
      read: (into) => { asked = Math.max(asked, into.length); return 0; },
      truncate: () => {},
      size: () => 8 * 1024 * 1024 * 1024,
      close: () => {},
    };

    const host = createSpillHost(fakeFile(), enormous);

    expect(asked).toBeLessThan(64 * 1024 * 1024);
    // And it is a working tier, just an empty one.
    expect(host.write(1, frame(0xa1))).toBe(true);
  });

  it('does not leave a reload pointing at a frame a failed rewrite half-destroyed', () => {
    // A rewrite of the same size lands in the same place — that is the free list working. So a
    // write that fails partway has already overwritten the frame that was there, and the code
    // handles it by forgetting the frame entirely. That was sound while the map lived only in
    // this process: nothing could ask for it again, because the store keeps a frame it could not
    // spill in the heap. A durable index is exactly something that asks again, so a failure has
    // to reach the index too — or the next session reads that slot and gets half of each frame,
    // and reports success.
    const file = fakeFile();
    const index = fakeFile();

    const before = createSpillHost(file, index);
    expect(before.write(1, frame(0xa1))).toBe(true);
    file.failWrites(true);
    expect(before.write(1, frame(0xb2))).toBe(false);
    before.close();

    const after = createSpillHost(file, index);
    expect(after.read(1, new Uint8Array(16))).toBe(false);
  });

  it('does the same when the rewrite threw rather than fell short', () => {
    // The same hole by the other door. A sync handle may throw instead of returning a short
    // count — the file went away under the worker — and a frame forgotten in memory but still
    // named on disk is the same corrupt read next session either way.
    const file = fakeFile();
    const index = fakeFile();

    const before = createSpillHost(file, index);
    expect(before.write(1, frame(0xa1))).toBe(true);
    file.throwWrites(true);
    expect(before.write(1, frame(0xb2))).toBe(false);
    before.close();

    const after = createSpillHost(file, index);
    expect(after.read(1, new Uint8Array(16))).toBe(false);
  });

  it('refuses an index whose numbers are not whole', () => {
    // A byte offset is not a quantity that can be 12.5. Nothing here would say so, though:
    // `Uint8Array` and the sync handle both truncate silently, so a fractional offset from a
    // corrupt-but-parseable index would address a real byte range — just not the one the frame is
    // in. That is a wrong-pixels read that reports success, which is the one failure mode this
    // file cannot afford.
    const file = fakeFile();
    const index = fakeFile();
    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.close();

    const stored = JSON.parse(new TextDecoder().decode(index.bytes()));
    stored.slots[0][1] += 0.5;
    const bent = new TextEncoder().encode(JSON.stringify(stored));
    index.truncate(bent.length);
    index.write(bent, 0);

    const after = createSpillHost(file, index);

    // The whole index is refused, not merely that one slot: asserting the read fails would pass
    // on the fake's own arithmetic, since a fractional offset happens to make it return a short
    // count. A real sync handle truncates and returns the full length — success, wrong bytes.
    // So the assertion is that the allocator came up empty, which only the guard produces.
    expect(after.read(1, new Uint8Array(16))).toBe(false);
    expect(after.write(2, frame(0xc3))).toBe(true);
    expect(file.bytes().length).toBe(16);
  });

  it('refuses one whose high-water mark is not whole either', () => {
    // The mark is arithmetic that every later offset is built from, so a fractional one spreads:
    // it is not a slot that goes wrong, it is every slot allocated after it.
    const file = fakeFile();
    const index = fakeFile();
    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.close();

    const stored = JSON.parse(new TextDecoder().decode(index.bytes()));
    stored.end += 0.5;
    const bent = new TextEncoder().encode(JSON.stringify(stored));
    index.truncate(bent.length);
    index.write(bent, 0);

    const after = createSpillHost(file, index);
    expect(after.write(2, frame(0xc3))).toBe(true);
    expect(file.bytes().length).toBe(16);
  });

  it('refuses one whose holes are not whole', () => {
    // The free list is where an offset goes to wait for the next frame of its size, so a
    // fractional one there is handed out later rather than used now — the corruption arrives a
    // frame after the file that caused it.
    const file = fakeFile();
    const index = fakeFile();
    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.write(2, frame(0xb2));
    before.drop(1);
    before.close();

    const stored = JSON.parse(new TextDecoder().decode(index.bytes()));
    expect(stored.free[0][1]).toHaveLength(1);
    stored.free[0][1][0] += 0.5;
    const bent = new TextEncoder().encode(JSON.stringify(stored));
    index.truncate(bent.length);
    index.write(bent, 0);

    const after = createSpillHost(file, index);
    expect(after.read(2, new Uint8Array(16))).toBe(false);
    expect(after.write(3, frame(0xc3))).toBe(true);
    expect(file.bytes().length).toBe(32);
  });

  it('starts empty rather than throwing when the index makes no sense', () => {
    // It is a file on a phone: a tab killed mid-write, a quota that ran out between the frame and
    // the index. Losing the tier's memory costs a resume; throwing here costs the whole session,
    // because this runs while the worker is booting.
    const file = fakeFile();
    const index = fakeFile();
    index.write(new TextEncoder().encode('{ this is not an index'), 0);

    const host = createSpillHost(file, index);
    expect(host.read(1, new Uint8Array(16))).toBe(false);
    expect(host.write(1, frame(0xa1))).toBe(true);
  });

  it('works with no index at all, which is what a browser without one gets', () => {
    const host = createSpillHost(fakeFile());
    expect(host.write(1, frame(0xa1))).toBe(true);
    expect(host.read(1, new Uint8Array(16))).toBe(true);
  });
});

describe('the tier saying which capture it holds', () => {
  // The frames in this file belong to one capture, and the identities on them start again at 1 in
  // every session — so a session document from another project names frames that are down here
  // under those names and are not its. The core cannot see that document to invalidate it. What
  // it can do is compare what the document says the tier was against what the tier says now, and
  // this is the half that has to be true across a reload (ADR 0035).

  it('says the same thing while the tier is used, and something else once it is emptied', () => {
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);

    const before = host.generation();
    expect(Number.isSafeInteger(before)).toBe(true);
    expect(before).toBeGreaterThan(0);

    // Spilling, reading and dropping are what a capture does all day. None of them is a new
    // capture, so a document written after any of them still describes this tier.
    host.write(1, frame(0xa1));
    host.read(1, new Uint8Array(16));
    host.drop(1);
    expect(host.generation()).toBe(before);

    // A clear is the one thing that changes whose pixels these are.
    expect(host.clear()).toBe(true);
    expect(host.generation()).not.toBe(before);
    expect(Number.isSafeInteger(host.generation())).toBe(true);
  });

  it('comes back with the same answer after a reload', () => {
    // The property the whole check rests on: the token lives in the index, not in the process. A
    // host that minted one at startup would answer differently on every reload, and the session
    // document written a moment before the tab died would never match again.
    const file = fakeFile();
    const index = fakeFile();

    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    const said = before.generation();
    before.close();

    expect(createSpillHost(file, index).generation()).toBe(said);
  });

  it('carries the new one across a reload too, once a capture has started over', () => {
    // The half that catches the bug. After a clear the tier is a different capture's, and the
    // reload that finds it has to be told so — otherwise the document from before the clear
    // matches, and every frame it names resolves to the new capture's pixels.
    const file = fakeFile();
    const index = fakeFile();

    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    const stale = before.generation();
    expect(before.clear()).toBe(true);
    before.write(1, frame(0xb2));
    const fresh = before.generation();
    before.close();

    const after = createSpillHost(file, index);
    expect(after.generation()).toBe(fresh);
    expect(after.generation()).not.toBe(stale);
  });

  it('mints one nothing has seen before when there is no index to read', () => {
    // Minted rather than counted, and this is why. An unreadable index starts the tier empty
    // rather than throwing (ADR 0030) — a tab killed mid-write, a quota gone between the frame
    // and the index — and a counter would have to restart from where it cannot know. Restarting
    // at one would reissue an epoch some surviving document still names, which is the same shape
    // of failure one level up.
    const first = createSpillHost(fakeFile(), fakeFile()).generation();
    const second = createSpillHost(fakeFile(), fakeFile()).generation();
    expect(second).not.toBe(first);

    const file = fakeFile();
    const index = fakeFile();
    const wrote = createSpillHost(file, index);
    wrote.write(1, frame(0xa1));
    const said = wrote.generation();
    index.truncate(0);
    index.write(new TextEncoder().encode('{ not an index at all'), 0);
    expect(createSpillHost(file, index).generation()).not.toBe(said);
  });

  it('has nowhere to keep one when the browser gave it no index file', () => {
    // A tier with no index cannot be resumed anyway — the map from identity to offset went with
    // the tab. Saying so with a token of its own is what makes a document from a previous session
    // refuse to match, rather than matching a tier that has forgotten where everything is.
    const file = fakeFile();
    const first = createSpillHost(file).generation();
    expect(first).toBeGreaterThan(0);
    expect(createSpillHost(file).generation()).not.toBe(first);
  });

  it('keeps saying what it said when a clear is refused', () => {
    // A refused clear is a clear that did not happen, in this process and on the disk: the frames
    // are still down here under the names their document gives them. A token that had moved on
    // would refuse the resume of a capture that is sitting there intact.
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);
    host.write(1, frame(0xa1));
    const before = host.generation();

    file.throwTruncates(true);
    expect(host.clear()).toBe(false);
    expect(host.generation()).toBe(before);

    // And on the disk, which is where the next session will read it.
    file.throwTruncates(false);
    expect(createSpillHost(file, index).generation()).toBe(before);
  });
});

describe('the spill host', () => {
  it('reads back exactly what was written, for several frames at once', () => {
    // The whole job. A sink that returned the wrong frame's bytes would produce a panorama with
    // one cell from somewhere else in it, and nothing upstream could tell.
    const host = createSpillHost(fakeFile());
    expect(host.write(1, frame(0xa1))).toBe(true);
    expect(host.write(2, frame(0xb2))).toBe(true);

    const first = new Uint8Array(16);
    const second = new Uint8Array(16);
    expect(host.read(1, first)).toBe(true);
    expect(host.read(2, second)).toBe(true);
    expect(first.every((b) => b === 0xa1)).toBe(true);
    expect(second.every((b) => b === 0xb2)).toBe(true);
  });

  it('reuses the space a dropped frame gave back', () => {
    // One handle means one file, and a session that only ever appended would grow it by every
    // frame it ever spilled — hundreds of megabytes of holes on a device that is already short.
    const file = fakeFile();
    const host = createSpillHost(file);
    host.write(1, frame(0x01));
    host.write(2, frame(0x02));
    const grown = file.bytes().length;

    host.drop(1);
    expect(host.write(3, frame(0x03))).toBe(true);
    expect(file.bytes().length).toBe(grown);

    // And the reused slot holds the new frame, not a mix of the two.
    const out = new Uint8Array(16);
    expect(host.read(3, out)).toBe(true);
    expect(out.every((b) => b === 0x03)).toBe(true);
  });

  it('rewrites a frame in place rather than leaking its old slot', () => {
    // The store demotes, faults in and demotes the same frame again as memory pressure moves.
    // A fresh slot each time is the same unbounded growth, arriving more slowly.
    const file = fakeFile();
    const host = createSpillHost(file);
    host.write(1, frame(0x11));
    const grown = file.bytes().length;

    expect(host.write(1, frame(0x22))).toBe(true);
    expect(file.bytes().length).toBe(grown);
    const out = new Uint8Array(16);
    host.read(1, out);
    expect(out.every((b) => b === 0x22)).toBe(true);
  });

  it('moves a frame that changed size instead of writing past its slot', () => {
    // Nothing captures two sizes today, and a slot silently overrun is the kind of corruption
    // that shows up three components away.
    const host = createSpillHost(fakeFile());
    host.write(1, frame(0x33, 16));
    host.write(2, frame(0x44, 16));
    expect(host.write(1, frame(0x55, 32))).toBe(true);

    const moved = new Uint8Array(32);
    const untouched = new Uint8Array(16);
    expect(host.read(1, moved)).toBe(true);
    expect(host.read(2, untouched)).toBe(true);
    expect(moved.every((b) => b === 0x55)).toBe(true);
    expect(untouched.every((b) => b === 0x44)).toBe(true);
  });

  it('reports a short write rather than claiming the frame is safe', () => {
    // A quota that ran out mid-write is how this fails on a real device. The store keeps the
    // frame in the heap when the sink says no, and can do nothing at all if the sink says yes.
    const host = createSpillHost(fakeFile({ shortWrites: true }));
    expect(host.write(1, frame(0x66))).toBe(false);
    expect(host.read(1, new Uint8Array(16))).toBe(false);
  });

  it('gives back the room a refused photo took, so that the documents still fit', () => {
    // A browser fills the disk to the last byte before it refuses, and the session document has to be
    // written after that.
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);
    host.write(1, frame(0xa1));
    file.failWrites(true);
    expect(host.write(2, frame(0xb2))).toBe(false);
    expect(file.size()).toBe(16);

    file.failWrites(false);
    file.throwWrites(true);
    expect(host.write(2, frame(0xb2)), 'refused by throwing').toBe(false);
    file.throwWrites(false);
    expect(host.write(3, frame(0xc3, 24)), 'a photo of another size starts where the refused one did')
      .toBe(true);
    expect(file.size()).toBe(16 + 24);
    for (const read of [host, createSpillHost(file, index)]) {
      const into = new Uint8Array(16);
      expect(read.read(1, into)).toBe(true);
      expect(into.every((b) => b === 0xa1)).toBe(true);
      expect(read.has(3, 24)).toBe(true);
    }
  });

  it('refuses to read a frame it never wrote, and one it has dropped', () => {
    const host = createSpillHost(fakeFile());
    expect(host.read(9, new Uint8Array(16))).toBe(false);
    host.write(9, frame(0x77));
    host.drop(9);
    expect(host.read(9, new Uint8Array(16))).toBe(false);
  });

  it('refuses a read of the wrong length rather than filling part of the buffer', () => {
    // The store always asks for the size it allocated, so this is a mismatch between the store
    // and the file — the one situation where handing back a plausible frame is worst.
    const host = createSpillHost(fakeFile());
    host.write(1, frame(0x88, 16));
    expect(host.read(1, new Uint8Array(8))).toBe(false);
    expect(host.read(1, new Uint8Array(32))).toBe(false);
  });

  it('has a frame only while a whole copy of it can be read back', () => {
    const host = createSpillHost(fakeFile());
    expect(host.has(1, 16)).toBe(false);
    host.write(1, frame(0x99));
    expect(host.has(1, 16)).toBe(true);
    expect(host.has(1, 8), 'the store asks about another frame than this file has').toBe(false);
    host.drop(1);
    expect(host.has(1, 16)).toBe(false);
  });

  it('answers without reading a pixel', () => {
    // A resume asks about every frame of a sphere, and reading them would be nearly a gigabyte.
    const file = fakeFile();
    const host = createSpillHost(file);
    host.write(1, frame(0x99));
    const read = vi.spyOn(file, 'read');
    expect(host.has(1, 16)).toBe(true);
    expect(read).not.toHaveBeenCalled();
  });

  it('does not have a frame whose bytes end before it does', () => {
    // The index and the frames are two files that nothing flushes together, so after a power cut the
    // index can name a frame whose bytes never reached the disk.
    const file = fakeFile();
    const index = fakeFile();
    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.write(2, frame(0xb2));
    file.truncate(31);

    const after = createSpillHost(file, index);
    expect(after.has(1, 16)).toBe(true);
    expect(after.has(2, 16)).toBe(false);
  });

  it('does not have a frame whose write was refused, now or after a reload', () => {
    const file = fakeFile();
    const index = fakeFile();
    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.write(2, frame(0xb2));
    file.failWrites(true);
    expect(before.write(3, frame(0xc3)), 'a frame that was never here').toBe(false);
    expect(before.write(1, frame(0xd4)), 'and one half written over').toBe(false);

    for (const host of [before, createSpillHost(file, index)]) {
      expect(host.has(3, 16)).toBe(false);
      expect(host.has(1, 16)).toBe(false);
      expect(host.has(2, 16)).toBe(true);
    }
  });

  it('says it cannot tell, rather than no, when the file will not answer', () => {
    // "No" makes a resume give the cell up and capture it again, over pixels the next load could read.
    const file = fakeFile();
    const host = createSpillHost(file);
    host.write(1, frame(0x99));
    vi.spyOn(file, 'size').mockImplementation(() => { throw new Error('the handle is gone'); });
    expect(host.has(1, 16)).toBeNull();
    expect(host.has(2, 16), 'one the index never named needs no file').toBe(false);
  });

  it('empties the whole file when a new capture starts over', () => {
    // A new session's frames get the identities the last one used, because the counter restarts
    // in every process while this file does not. Emptying it is how those identities come back
    // unclaimed — and it has to work on frames this host never wrote, which is the ordinary case:
    // the tab that spilled them is gone.
    const file = fakeFile();
    const index = fakeFile();
    const before = createSpillHost(file, index);
    before.write(1, frame(0xa1));
    before.write(2, frame(0xb2));
    before.close();

    const host = createSpillHost(file, index);
    expect(host.clear()).toBe(true);

    expect(file.bytes().length).toBe(0);

    // The discriminator, and it needs the new capture to have written something: a truncated file
    // makes a stale slot fail its read for the wrong reason — nothing is there yet. Once the new
    // frame takes offset zero, a host that emptied the file but kept its map answers for the old
    // identity out of the new frame's bytes, and reports success doing it.
    host.write(9, frame(0xc3));
    expect(host.read(1, new Uint8Array(16))).toBe(false);
    expect(host.read(2, new Uint8Array(16))).toBe(false);
  });

  it('gives a cleared tier back its holes as well as its frames', () => {
    // The free list is the third piece of the allocator's state and the quietest one. Holes left
    // by the old capture are offsets into a file that no longer exists; handing one to the new
    // capture's first frame puts it past the space that was just reclaimed, for as long as the
    // session lasts.
    const file = fakeFile();
    const host = createSpillHost(file);
    host.write(1, frame(0xa1));
    host.write(2, frame(0xb2));
    expect(host.drop(1)).toBe(true);
    expect(host.drop(2)).toBe(true);

    expect(host.clear()).toBe(true);
    host.write(5, frame(0xc3));

    expect(file.bytes().length).toBe(16);
  });

  it('hands a cleared tier back its space rather than growing past it', () => {
    // The high-water mark is the half a `slots.clear()` alone would miss. A host that forgot the
    // frames but kept `end` where it was would start the new capture writing past a file full of
    // pixels nobody can name — the disk cost of every abandoned sphere, kept for ever.
    const file = fakeFile();
    const host = createSpillHost(file);
    host.write(1, frame(0xa1));
    host.write(2, frame(0xb2));
    expect(file.bytes().length).toBe(32);

    expect(host.clear()).toBe(true);
    host.write(1, frame(0xc3));

    expect(file.bytes().length).toBe(16);
    const into = new Uint8Array(16);
    expect(host.read(1, into)).toBe(true);
    expect(into.every((b) => b === 0xc3)).toBe(true);
  });

  it('leaves nothing behind for the next reload to find', () => {
    // The index outlives this process too. One that still named the cleared frames would have the
    // *next* session recover slots pointing into a file that has been truncated out from under
    // them — a read of the right length from the wrong place, which succeeds.
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);
    host.write(1, frame(0xa1));
    expect(host.clear()).toBe(true);
    host.close();

    // The next session has to write something before this can discriminate. Against a truncated
    // file a stale slot fails its read anyway — there are no bytes at that offset yet — so a host
    // that cleared its map without writing the map down would pass. Once the new capture has put
    // a frame in the file, the stale slot reads the right number of bytes from the wrong place.
    const after = createSpillHost(file, index);
    after.write(9, frame(0xc3));
    expect(after.read(1, new Uint8Array(16))).toBe(false);
  });

  it('refuses without touching anything when the index cannot be written', () => {
    // `persist` swallows its failures, and for an ordinary write that is right: the frame is on
    // disk and readable either way, so what a failed index costs is the *next* session's resume.
    // A clear cannot swallow it. Reporting success with the old index still on disk leaves that
    // next session recovering slots that name a file this one is about to refill from offset zero
    // — the right length of the wrong bytes, which is the failure this whole change exists for.
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);
    host.write(1, frame(0xa1));
    const before = file.bytes().slice();
    index.throwWrites(true);

    expect(host.clear()).toBe(false);

    expect(file.bytes()).toEqual(before);
    const into = new Uint8Array(16);
    expect(host.read(1, into)).toBe(true);
    expect(into.every((b) => b === 0xa1)).toBe(true);
  });

  it('puts the index back when the index write itself falls short', () => {
    // The same loss one step earlier, and the reason "refused before anything is touched" was
    // never quite true. `writeIndex` empties the index on a short write *on purpose* — what
    // survives a partial write is a prefix of a JSON document and no prefix of one parses, so it
    // truncates rather than leave something that fails to load later. That is right for an
    // ordinary spill, whose frame is on disk either way. For a clear it destroys the only thing
    // naming the capture being refused.
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);
    host.write(1, frame(0xa1));
    index.failWritesFor(1);   // the empty index falls short; the restore after it does not

    expect(host.clear()).toBe(false);

    const after = createSpillHost(file, index);
    const into = new Uint8Array(16);
    expect(after.read(1, into)).toBe(true);
    expect(into.every((b) => b === 0xa1)).toBe(true);
  });

  it('puts the index back when the frames will not go, so a refusal costs nothing', () => {
    // A refused clear has to be refused across a reload too, not only in this process. The
    // truncate that throws is a handle that has gone away, so the frames file is untouched — the
    // only thing standing between the old capture and a resume is the empty index this call wrote
    // a moment ago, and putting it back costs one write. Leaving it empty would turn a Begin that
    // declines cleanly into a capture nobody can ever get back: the pixels are still on the disk
    // and nothing names them.
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);
    host.write(1, frame(0xa1));
    file.throwTruncates(true);

    expect(host.clear()).toBe(false);

    // This session is unharmed — its map is in memory and the file was never touched.
    expect(host.read(1, new Uint8Array(16))).toBe(true);

    // And so is the next one, which is the half a restore buys.
    file.throwTruncates(false);
    const after = createSpillHost(file, index);
    const into = new Uint8Array(16);
    expect(after.read(1, into)).toBe(true);
    expect(into.every((b) => b === 0xa1)).toBe(true);
  });

  it('leaves the index naming nothing rather than the wrong thing, if the restore fails too', () => {
    // The degraded end of it. If the index cannot be put back either, what is left is an index
    // that names nothing over a file that still holds the bytes: the capture is lost, which is
    // bad, and no identity resolves to somebody else's pixels, which is the thing that must not
    // happen. That ordering is why the empty index is written before the frames are touched and
    // not after.
    const file = fakeFile();
    const index = fakeFile();
    const host = createSpillHost(file, index);
    host.write(1, frame(0xa1));
    file.throwTruncates(true);
    index.throwWritesAfter(1);   // the empty index goes down; the restore does not

    expect(host.clear()).toBe(false);

    file.throwTruncates(false);
    const after = createSpillHost(file, index);
    after.write(9, frame(0xc3));
    expect(after.read(1, new Uint8Array(16))).toBe(false);
  });

  it('clears fine on a browser that gave it no index file at all', () => {
    // There is nothing to keep in step, so there is nothing to refuse over. A clear that reported
    // failure here would stop every session on such a browser from beginning.
    const host = createSpillHost(fakeFile());
    host.write(1, frame(0xa1));
    expect(host.clear()).toBe(true);
    expect(host.read(1, new Uint8Array(16))).toBe(false);
  });

  it('says so when the file will not let go, rather than forgetting anyway', () => {
    // The store's Clear refuses when this does, and keeps its entries — so a session declines to
    // begin instead of capturing over a sphere that is still down here. A host that reported
    // success would turn that loud refusal back into the silent overwrite it exists to prevent.
    const file = fakeFile();
    file.throwTruncates(true);
    const host = createSpillHost(file);
    host.write(1, frame(0xa1));

    expect(host.clear()).toBe(false);

    file.throwTruncates(false);
    const into = new Uint8Array(16);
    expect(host.read(1, into)).toBe(true) ;
    expect(into.every((b) => b === 0xa1)).toBe(true);
  });

  it('forgets a dropped frame so its identity can be reused', () => {
    // Frame ids are unique within a session, but a resumed one starts counting again, and a
    // stale slot answering for a new frame is the same wrong-cell failure as above.
    const host = createSpillHost(fakeFile());
    host.write(4, frame(0x99));
    expect(host.drop(4)).toBe(true);
    expect(host.drop(4)).toBe(true); // idempotent: the caller wanted it gone and it is
    expect(host.read(4, new Uint8Array(16))).toBe(false);
  });
});

/**
 * An origin private file system with the one property that matters here: a sync access handle is
 * exclusive, so a second attempt to lock a file someone else holds throws.
 */
// What a browser throws for a file whose exclusive handle somebody else holds. The spec names it;
// the retry keys on it, so a fake throwing a plain error would test nothing.
function held(name: string): Error {
  return Object.assign(new Error(`${name} is in use`), { name: 'NoModificationAllowedError' });
}

// `refuseLock` answers true for "somebody holds this", or an error name for any other failure.
function fakeOpfs(initial: string[] = [],
                 refuseLock: (name: string) => boolean | string = () => false,
                 failClose: (name: string) => boolean = () => false,
                 noSyncHandles = false) {
  const files = new Map(initial.map((name) => [name, { locked: false }]));
  return {
    names: () => [...files.keys()].sort(),
    directory: {
      async getFileHandle(name: string, options?: { create?: boolean }) {
        const existing = files.get(name);
        if (!existing && !options?.create) throw new Error(`no such file: ${name}`);
        const file = existing ?? { locked: false };
        files.set(name, file);
        // A browser with no synchronous access handles at all, which is a different thing from a
        // handle somebody else is holding: no amount of trying another name will help.
        if (noSyncHandles) return {};
        return {
          async createSyncAccessHandle() {
            const refused = refuseLock(name);
            if (typeof refused === 'string') {
              throw Object.assign(new Error(`${name}: ${refused}`), { name: refused });
            }
            if (file.locked || refused) throw held(name);
            file.locked = true;
            return {
              write: () => 0,
              read: () => 0,
              truncate: () => {},
              getSize: () => 0,
              close: () => {
                file.locked = false;
                // A handle that throws on the way out. The spec says closing twice is a no-op,
                // but this is a browser API on a phone and the code around it already treats
                // every other call to it as fallible.
                if (failClose(name)) throw new Error(`${name} would not close`);
              },
            };
          },
        };
      },
      async removeEntry(name: string) {
        if (files.get(name)?.locked) throw new Error(`${name} is in use`);
        files.delete(name);
      },
      async *keys() {
        yield* [...files.keys()];
      },
    },
  };
}

// Retries without delay, so the tests that are about falling back stay fast and still go through
// the wait they would meet in life.
const noWait = { attempts: 3, delayMs: 0, sleep: async () => {} };

describe('the spill file', () => {
  it('comes back to the same file, so a reload can still find its frames', async () => {
    // The whole reason this file has a fixed name again. A session's frames are named by the
    // identities its document carries (ADR 0029), and a fresh file per run means those bytes are
    // in a file that was swept before anybody asked for them.
    const opfs = fakeOpfs();
    const first = await openSpillTier(opfs.directory, noWait);
    const names = opfs.names();
    first.frames.close();
    first.index.close();

    await openSpillTier(opfs.directory, noWait);
    expect(opfs.names().sort()).toEqual(names.sort());
  });

  it('opens for a second session while the first still holds its own', async () => {
    // The bug that made the name unique in the first place: one fixed name and an exclusive
    // handle, so the second tab open on the app got no spill tier at all and captured a smaller
    // sphere for no stated reason. It still gets one — just not the resumable one, which belongs
    // to whoever is holding it.
    const opfs = fakeOpfs();
    const first = await openSpillTier(opfs.directory, noWait);
    const second = await openSpillTier(opfs.directory, noWait);

    expect(first.frames).not.toBe(second.frames);
    expect(opfs.names().filter((name) => name.startsWith('sphanorama-spill-'))).toHaveLength(4);
  });

  it('opens anyway when a live session refuses to give its file up', async () => {
    // The sweep asks for every spill file that is neither this session's nor the resident one,
    // and a live sibling's says no. Letting that answer escape would cost the new session the
    // tier it just opened — the second tab's spill lost again, by the code meant to keep it.
    const opfs = fakeOpfs();
    await openSpillTier(opfs.directory, noWait);
    const held = opfs.names();

    await expect(openSpillTier(opfs.directory, noWait)).resolves.toBeDefined();
    expect(opfs.names()).toEqual(expect.arrayContaining(held));
  });

  it('reclaims the file of a session that is gone', async () => {
    // Nobody deletes a fallback file on a crash or a killed tab, and they would otherwise
    // accumulate one per second-tab run until the origin's quota went.
    const opfs = fakeOpfs(['sphanorama-spill-1a2b3c']);
    await openSpillTier(opfs.directory, noWait);

    expect(opfs.names()).not.toContain('sphanorama-spill-1a2b3c');
  });

  it('never reclaims the resident tier, even lying unlocked', async () => {
    // The narrow race, and the expensive one. A session that could not take the resident pair
    // falls back to a name of its own and then sweeps — and if the tab that was holding that pair
    // closed in between, the sweep meets it unlocked, which is what an abandoned file looks like.
    // It is not abandoned: it is somebody's finished capture, and the sweep is the one operation
    // here that can destroy one. Left alone whatever its lock says; clearing it is a new
    // capture's job, because only the core knows the difference between beginning and resuming.
    const opfs = fakeOpfs(
      ['sphanorama-spill-resident', 'sphanorama-spill-resident.index'],
      (name) => name.startsWith('sphanorama-spill-resident'),
    );

    const tier = await openSpillTier(opfs.directory, noWait);

    expect(opfs.names()).toContain('sphanorama-spill-resident');
    expect(opfs.names()).toContain('sphanorama-spill-resident.index');
    // And this session is on a tier of its own rather than sharing one.
    expect(opfs.names().filter((name) => name.startsWith('sphanorama-spill-'))).toHaveLength(4);
    tier.frames.close();
    tier.index.close();
  });

  it('still gets a tier when only the index of the resident pair is held', async () => {
    // Two files, two locks, and only one of them has to be unavailable. Giving up there would
    // cost the session its spill tier entirely — a sphere capped at RAM — for a file it does not
    // even keep pixels in. A tier of its own beats no tier at all, here as everywhere else.
    const opfs = fakeOpfs([], (name) => name === 'sphanorama-spill-resident.index');

    const tier = await openSpillTier(opfs.directory, noWait);

    expect(tier.frames).toBeDefined();
    expect(tier.index).toBeDefined();
    // Not the resident tier, though it held the resident frames for a moment: a claim recorded
    // from this would make the tab's next page wait for a pair it never had.
    expect(tier.resident).toBe(false);
    // On a name of its own, both halves of it, rather than half-sharing the resident pair.
    const fallbacks = opfs.names().filter((name) => !name.startsWith('sphanorama-spill-resident'));
    expect(fallbacks).toHaveLength(2);
    // And the resident frames it took on the way are let go: holding them for the life of the
    // worker would push the next reload onto a tier it cannot resume.
    const resident = await opfs.directory.getFileHandle('sphanorama-spill-resident');
    await expect(resident.createSyncAccessHandle!()).resolves.toBeDefined();
  });

  it('gives a fallback file back even when the handle will not close', async () => {
    // The close and the unlink are two steps, and only the second one frees the disk. A throw
    // between them leaves the file behind for a sweep that may never come — nobody opens this app
    // twice a day — so the cleanup has to survive the handle it is cleaning up after.
    const opfs = fakeOpfs([], () => false, (name) => !name.startsWith('sphanorama-spill-resident'));
    await openSpillTier(opfs.directory, noWait);
    const fallback = await openSpillTier(opfs.directory, noWait);

    expect(() => {
      fallback.frames.close();
      fallback.index.close();
    }).not.toThrow();
    await vi.waitFor(() => expect(opfs.names()).toHaveLength(2));
  });

  it('still falls back when the resident frame handle will not let go', async () => {
    // The recovery path's own cleanup. Releasing the resident frames is what makes the fallback
    // honest — leaving that handle open would keep the resident file locked for the life of the
    // worker — but a throw there used to abandon the recovery altogether and cost the session its
    // spill tier, which is the outcome the fallback exists to prevent.
    const opfs = fakeOpfs(
      [],
      (name) => name === 'sphanorama-spill-resident.index',
      (name) => name === 'sphanorama-spill-resident',
    );

    const tier = await openSpillTier(opfs.directory, noWait);

    expect(tier.frames).toBeDefined();
    const fallbacks = opfs.names().filter((name) => !name.startsWith('sphanorama-spill-resident'));
    expect(fallbacks).toHaveLength(2);
  });

  it('does not litter the disk on a browser that has no sync handles at all', async () => {
    // The fallback exists for a tier somebody else is holding — try another name and you get one.
    // "This browser cannot do synchronous handles" is not that: no name will work, and taking a
    // fresh uuid each boot creates an empty file, fails again, and leaves it there. Nothing ever
    // collects it either, because the sweep only runs once a tier has been locked.
    const opfs = fakeOpfs([], () => false, () => false, true);

    await expect(openSpillTier(opfs.directory, noWait)).rejects.toThrow(/synchronous access handles/);
    expect(opfs.names().filter((name) => name !== 'sphanorama-spill-resident')).toHaveLength(0);
  });

  it('leaves files that are not spill files alone', async () => {
    const opfs = fakeOpfs(['someone-elses-database']);
    await openSpillTier(opfs.directory, noWait);

    expect(opfs.names()).toContain('someone-elses-database');
  });

  it('removes a fallback session\'s own files when it closes', async () => {
    // A second tab's tier is nobody's to resume — its frames were never written into a session
    // document anyone will read — so it goes when the tab does rather than waiting for a sweep.
    const opfs = fakeOpfs();
    const resident = await openSpillTier(opfs.directory, noWait);
    const fallback = await openSpillTier(opfs.directory, noWait);
    expect(opfs.names()).toHaveLength(4);

    fallback.frames.close();
    fallback.index.close();
    await vi.waitFor(() => expect(opfs.names()).toHaveLength(2));
    expect(resident.frames).toBeDefined();
  });
});

describe('a reload that finds the last worker still holding the tier', () => {
  // A reload starts the new worker before the old one is always gone, and the old one holds the
  // resident pair under exclusive handles until it is. Falling back at the first refusal gave the
  // reloaded page a tier nobody can resume, so the capture it came back for was refused as lost —
  // which is what the resident pair exists to prevent.
  function recording(delayMs: number) {
    const slept: number[] = [];
    return { slept, wait: { attempts: 5, delayMs, sleep: async (ms: number) => { slept.push(ms); } } };
  }

  it('waits for it to let go of the frames rather than starting a tier nobody can resume', async () => {
    let refusals = 2;
    const opfs = fakeOpfs([], (name) => name === 'sphanorama-spill-resident' && refusals-- > 0);
    const { slept, wait } = recording(50);

    const tier = await openSpillTier(opfs.directory, wait);

    expect(opfs.names()).toEqual(['sphanorama-spill-resident', 'sphanorama-spill-resident.index']);
    expect(slept).toEqual([50, 50]);
    expect(tier.resident).toBe(true);
  });

  it('waits for the index too, which the last worker lets go of separately', async () => {
    let refusals = 2;
    const opfs = fakeOpfs([], (name) => name === 'sphanorama-spill-resident.index' && refusals-- > 0);
    const { slept, wait } = recording(50);

    await openSpillTier(opfs.directory, wait);

    expect(opfs.names()).toEqual(['sphanorama-spill-resident', 'sphanorama-spill-resident.index']);
    expect(slept).toEqual([50, 50]);
  });

  it('still takes a tier of its own once the wait runs out, as a second tab must', async () => {
    const opfs = fakeOpfs([], (name) => name === 'sphanorama-spill-resident');
    const { slept, wait } = recording(50);

    const tier = await openSpillTier(opfs.directory, wait);

    expect(tier.frames).toBeDefined();
    expect(tier.resident).toBe(false);
    expect(slept).toHaveLength(wait.attempts - 1);
    const fallbacks = opfs.names().filter((name) => !name.startsWith('sphanorama-spill-resident'));
    expect(fallbacks).toHaveLength(2);
  });

  it('waits only for the resident pair, never for a name of its own', async () => {
    // A fallback name is fresh, so nobody else can be holding it; a refusal there is a fault that
    // waiting cannot fix, and waiting would add a second pause before the same error.
    const opfs = fakeOpfs([], (name) => name === 'sphanorama-spill-resident'
      || (name.endsWith('.index') && name !== 'sphanorama-spill-resident.index'));
    const { slept, wait } = recording(50);

    await expect(openSpillTier(opfs.directory, wait)).rejects.toThrow(/in use/);
    expect(slept).toHaveLength(wait.attempts - 1);
  });

  it('waits, in a tab that held the pair, for as long as the shipped budget promises', async () => {
    // The shipped values are the ones that decide whether a reload resumes. The previous worker
    // lets go after 2.9 s here: Chromium was measured releasing a busy one about 2 s after the
    // reload, and the budget promises a second on top of that.
    vi.useFakeTimers();
    try {
      let heldUntil = 2900;
      const opfs = fakeOpfs([], (name) => name === 'sphanorama-spill-resident' && Date.now() < heldUntil);
      heldUntil += Date.now();
      const opening = openSpillTier(opfs.directory, handoffFor('wait'));
      await vi.advanceTimersByTimeAsync(3500);
      // The poll as well as the total: a coarser one notices the release late, and the reload
      // pays the difference in startup.
      expect(handoffFor('wait').delayMs).toBe(100);
      await opening;
      expect(opfs.names()).toEqual(['sphanorama-spill-resident', 'sphanorama-spill-resident.index']);
    } finally {
      vi.useRealTimers();
    }
  });

  it('gives up, in a tab that held the pair, within about three seconds', async () => {
    // The other half of the shipped budget. A reloaded tab whose pair is held by a live sibling
    // never gets it, and every millisecond of waiting is a millisecond its button stays disabled.
    vi.useFakeTimers();
    try {
      const opfs = fakeOpfs([], (name) => name === 'sphanorama-spill-resident');
      let settled = false;
      const opening = openSpillTier(opfs.directory, handoffFor('wait')).finally(() => { settled = true; });
      await vi.advanceTimersByTimeAsync(3000);
      expect(settled).toBe(true);
      await opening;
      const fallbacks = opfs.names().filter((name) => !name.startsWith('sphanorama-spill-resident'));
      expect(fallbacks).toHaveLength(2);
    } finally {
      vi.useRealTimers();
    }
  });

  it('leaves the resident pair alone when another page holds the right to it', async () => {
    // Even a free pair: a lock taken here, however briefly, is one the page with the right to it
    // could be refused (ADR 0063).
    const opfs = fakeOpfs();
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
    try {
      const tier = await openSpillTier(opfs.directory, handoffFor('skip'));

      expect(tier.resident).toBe(false);
      expect(opfs.names().filter((name) => name.startsWith('sphanorama-spill-resident'))).toEqual([]);
      expect(warn).toHaveBeenCalledWith(expect.stringContaining(
        'sphanorama-spill-resident refused (ResidentElsewhere: another page holds the right'));
    } finally {
      warn.mockRestore();
    }
  });

  it('does not wait at all in a tab that never held the pair', async () => {
    // A second tab that waited would be first in line when a reload of the tab holding the pair
    // let go, and would take the pair from that reload.
    vi.useFakeTimers();
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
    try {
      const opfs = fakeOpfs([], (name) => name === 'sphanorama-spill-resident');
      let settled = false;
      const opening = openSpillTier(opfs.directory, handoffFor('try')).finally(() => { settled = true; });
      await vi.advanceTimersByTimeAsync(0);
      expect(settled).toBe(true);
      await opening;
      const fallbacks = opfs.names().filter((name) => !name.startsWith('sphanorama-spill-resident'));
      expect(fallbacks).toHaveLength(2);
    } finally {
      warn.mockRestore();
      vi.useRealTimers();
    }
  });

  it('does not wait on a failure that is not somebody holding the file', async () => {
    // A full disk or a broken handle will not clear itself by waiting, and waiting only delays the
    // fallback that has to happen anyway.
    const opfs = fakeOpfs([], (name) => (name === 'sphanorama-spill-resident' ? 'QuotaExceededError' : false));
    const { slept, wait } = recording(50);
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});

    try {
      await openSpillTier(opfs.directory, wait);

      expect(slept).toEqual([]);
      // And says why it fell back, since a fallback that is not a held file is otherwise silent.
      expect(warn).toHaveBeenCalledWith(
        'sphanorama spill: sphanorama-spill-resident refused (QuotaExceededError: '
        + 'sphanorama-spill-resident: QuotaExceededError); taking a tier of its own');
    } finally {
      warn.mockRestore();
    }
  });

  it('says why when the resident index is refused for a reason other than being held', async () => {
    const opfs = fakeOpfs([], (name) => (name === 'sphanorama-spill-resident.index' ? 'InvalidStateError' : false));
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});

    try {
      await openSpillTier(opfs.directory, noWait);

      expect(warn).toHaveBeenCalledWith(
        expect.stringContaining('sphanorama-spill-resident.index refused (InvalidStateError: '
          + 'sphanorama-spill-resident.index: InvalidStateError)'));
    } finally {
      warn.mockRestore();
    }
  });

  it('says a held file only once, with how long it waited', async () => {
    const opfs = fakeOpfs([], (name) => name === 'sphanorama-spill-resident');
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});

    try {
      await openSpillTier(opfs.directory, noWait);

      expect(warn).toHaveBeenCalledOnce();
      expect(warn).toHaveBeenCalledWith(expect.stringContaining('still held after 3 attempts'));
    } finally {
      warn.mockRestore();
    }
  });

  it('does not wait at all on a browser that cannot lock a file', async () => {
    const opfs = fakeOpfs([], () => false, () => false, true);
    const { slept, wait } = recording(50);

    await expect(openSpillTier(opfs.directory, wait)).rejects.toThrow(/synchronous access handles/);
    expect(slept).toEqual([]);
  });
});
