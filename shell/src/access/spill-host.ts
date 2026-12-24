/**
 * The photos of one project in a file on the device, and the index that finds them again. The core's frame
 * store says when a frame goes there and comes back, and this only where its bytes are (ADR 0020). It runs
 * in the worker, because only a worker can read a file inside a synchronous call (ADR 0019).
 */

/** The synchronous file underneath: `FileSystemSyncAccessHandle`, with its options object flattened. */
export interface SpillFile {
  write(bytes: Uint8Array, at: number): number;
  read(into: Uint8Array, at: number): number;
  truncate(size: number): void;
  /** Can be short of what an index says. */
  size(): number;
  /** Returns once what was written is on the disk. */
  flush(): void;
  close(): void;
}

export interface SpillHost {
  /** False leaves the disk as it was: an earlier copy of the frame is still there. */
  write(frame: number, bytes: Uint8Array, hash: number): boolean;
  /** The hash the frame was written with, 0 where nobody took one, or null where it cannot be read. */
  read(frame: number, into: Uint8Array): number | null;
  /**
   * Whether a whole copy of `size` bytes is here, asked without reading it. `null` is "cannot tell":
   * the file will not answer, and a "no" would have a resume capture the cell again over it.
   */
  has(frame: number, size: number): boolean | null;
  drop(frame: number): boolean;
  /**
   * Forgets every frame, and gives their room back if the disk lets it. After a false they are all still
   * here.
   */
  clear(): boolean;
  /** Whether any photo is here. */
  holds(): boolean;
  /** Whether nothing at all is here, so that its files can go. */
  empty(): boolean;
  /** False for an index that a newer version of the app wrote: it is not to be written over. */
  readable(): boolean;
  close(): void;
}

interface Slot {
  offset: number;
  length: number;
}

interface Contents {
  /** Where the next frame goes if no hole fits it. */
  end: number;
  slots: Map<number, Slot & { hash: number }>;
  /** The first that is large enough is used, and what is left of it stays here. */
  free: Slot[];
}

/** One copy of the index, as JSON behind the checksum of that JSON. */
export interface StoredIndex {
  v: number;
  /** Counts up over both copies, so the higher one is the newer. */
  n: number;
  end: number;
  slots: [frame: number, offset: number, length: number, hash: number][];
  free: [offset: number, length: number][];
}

const INDEX_VERSION = 3;

// A whole sphere's index is some kilobytes. A copy that claims more is broken, and its size is a
// buffer the phone may not be able to allocate.
const INDEX_CEILING = 8 * 1024 * 1024;

// A copy grows by this much and never shrinks. A whole sphere's index fits in one or two blocks, so a disk
// that fills up halfway through a capture seldom has to find room for a longer one.
const INDEX_BLOCK = 16 * 1024;

const CHECKSUM_DIGITS = 8;

/** FNV-1a. It tells a whole index from one cut short, and is not a defence against anybody. */
function checksum(bytes: Uint8Array): string {
  let hash = 0x811c9dc5;
  for (const byte of bytes) hash = Math.imul(hash ^ byte, 0x01000193);
  return (hash >>> 0).toString(16).padStart(CHECKSUM_DIGITS, '0');
}

/** What a copy says, or null for one that is empty, cut short or damaged. */
export function parseIndex(copy: string): StoredIndex | null {
  const text = copy.trimEnd();
  const body = text.slice(CHECKSUM_DIGITS);
  if (checksum(new TextEncoder().encode(body)) !== text.slice(0, CHECKSUM_DIGITS)) return null;
  try {
    return JSON.parse(body) as StoredIndex;
  } catch {
    return null;
  }
}

function readCopy(copy: SpillFile): StoredIndex | null {
  const size = copy.size();
  if (size > INDEX_CEILING) return null;
  const bytes = new Uint8Array(size);
  return copy.read(bytes, 0) === size ? parseIndex(new TextDecoder().decode(bytes)) : null;
}

/** Puts a new index over all of a copy, or answers false. */
function writeCopy(copy: SpillFile, stored: StoredIndex): boolean {
  try {
    const body = new TextEncoder().encode(JSON.stringify(stored));
    const length = CHECKSUM_DIGITS + body.length;
    const size = Math.max(
      copy.size() > INDEX_CEILING ? 0 : copy.size(),
      Math.ceil(length / INDEX_BLOCK) * INDEX_BLOCK,
    );
    const bytes = new Uint8Array(size).fill(0x20);
    bytes.set(new TextEncoder().encode(checksum(body)));
    bytes.set(body, CHECKSUM_DIGITS);
    if (copy.size() > size) copy.truncate(size);
    if (copy.write(bytes, 0) === size) {
      copy.flush();
      return true;
    }
  } catch {
    // As a short write.
  }
  try {
    // It may be there all the same, and nobody will act as if it were.
    copy.write(new Uint8Array(CHECKSUM_DIGITS), 0);
  } catch {
    // Nor could the next one be written, then.
  }
  return false;
}

/** The first index of a file somebody else filled, for a capture that is given files of its own. */
export function writeFirstIndex(
  copy: SpillFile,
  end: number,
  slots: StoredIndex['slots'],
  free: StoredIndex['free'],
): boolean {
  return writeCopy(copy, { v: INDEX_VERSION, n: 1, end, slots, free });
}

/**
 * The browser may end the worker between any two calls on a file, and the phone may lose its power. Three
 * rules keep every photo that was kept before (ADR 0097):
 *
 * - a photo is on the disk before an index names it;
 * - an index goes over the older of the two copies, never the one that is in force;
 * - a slot is used again only once the index in force does not name it.
 *
 * Fails where a copy does not answer. Taken for empty, it would have the next photos written over those
 * that it names.
 */
export function createSpillHost(frames: SpillFile, copies: [SpillFile, SpillFile]): SpillHost {
  const found = copies.map(readCopy);
  let inForce = (found[1]?.n ?? 0) > (found[0]?.n ?? 0) ? 1 : 0;
  const latest = found[inForce];
  let count = latest?.n ?? 0;
  let readable = latest === null || latest.v === INDEX_VERSION;
  let contents: Contents =
    latest !== null && readable
      ? {
          end: latest.end,
          slots: new Map(
            latest.slots.map(([frame, offset, length, hash]) => [frame, { offset, length, hash }]),
          ),
          free: latest.free.map(([offset, length]) => ({ offset, length })),
        }
      : { end: 0, slots: new Map(), free: [] };

  const writeTo = (copy: SpillFile, what: Contents): boolean =>
    writeCopy(copy, {
      v: INDEX_VERSION,
      n: count,
      end: what.end,
      slots: [...what.slots].map(([frame, slot]) => [frame, slot.offset, slot.length, slot.hash]),
      free: what.free.map((slot) => [slot.offset, slot.length]),
    });

  /** Makes `next` what is here, or changes nothing. */
  const commit = (next: Contents): boolean => {
    const target = 1 - inForce;
    // Counted for a refused write too: it may have reached the disk all the same.
    count += 1;
    if (!writeTo(copies[target], next)) return false;
    inForce = target;
    contents = next;
    return true;
  };

  /**
   * Whether both copies have their room on the disk. The first photo takes it for both: to drop one, the
   * other copy has to be written, on a disk that may be full by then.
   */
  const haveRoom = (): boolean => {
    try {
      return copies[inForce].size() >= INDEX_BLOCK || writeTo(copies[inForce], contents);
    } catch {
      return false;
    }
  };

  const copyOfContents = (): Contents => ({
    end: contents.end,
    slots: new Map(contents.slots),
    free: [...contents.free],
  });

  const store = (bytes: Uint8Array, at: number): boolean => {
    try {
      if (frames.write(bytes, at) !== bytes.length) return false;
      frames.flush();
      return true;
    } catch {
      return false;
    }
  };

  const empty = (): boolean => {
    try {
      return readable && contents.slots.size === 0 && frames.size() === 0;
    } catch {
      return false;
    }
  };

  const clear = (): boolean => {
    if (empty()) return true;
    // First the index that names nothing. The other way round, a tab that ends in between leaves an index
    // that names photos which are gone.
    if (!commit({ end: 0, slots: new Map(), free: [] })) return false;
    readable = true;
    try {
      frames.truncate(0);
    } catch {
      // They stay until the next photos are written over them.
    }
    return true;
  };

  return {
    write(frame, bytes, hash) {
      if (!readable || !haveRoom()) return false;
      const next = copyOfContents();
      const hole = next.free.findIndex((slot) => slot.length >= bytes.length);
      const offset = hole < 0 ? next.end : next.free[hole].offset;
      if (hole < 0) {
        next.end += bytes.length;
      } else {
        const left = next.free[hole].length - bytes.length;
        next.free.splice(hole, 1, ...(left > 0 ? [{ offset: offset + bytes.length, length: left }] : []));
      }
      const before = next.slots.get(frame);
      if (before) next.free.push({ offset: before.offset, length: before.length });
      next.slots.set(frame, { offset, length: bytes.length, hash });

      if (store(bytes, offset) && commit(next)) return true;
      // A browser fills the disk up before it refuses, and the session document still has to find room.
      if (offset === contents.end) {
        try {
          frames.truncate(contents.end);
        } catch {
          // They stay until the next photo is written over them.
        }
      }
      return false;
    },

    read(frame, into) {
      const slot = contents.slots.get(frame);
      // Of another length, the store and this file disagree about what the frame is.
      if (slot === undefined || slot.length !== into.length) return null;
      try {
        return frames.read(into, slot.offset) === into.length ? slot.hash : null;
      } catch {
        return null;
      }
    },

    has(frame, size) {
      const slot = contents.slots.get(frame);
      if (slot === undefined || slot.length !== size) return false;
      try {
        return slot.offset + slot.length <= frames.size();
      } catch {
        return null;
      }
    },

    drop(frame) {
      const slot = contents.slots.get(frame);
      // Not here is what the caller wanted.
      if (slot === undefined) return true;
      // The next page looks at the size of the file to say whether there are any (capture-files.ts).
      if (contents.slots.size === 1) return clear();
      const next = copyOfContents();
      next.slots.delete(frame);
      next.free.push({ offset: slot.offset, length: slot.length });
      return commit(next);
    },

    clear,
    holds: () => contents.slots.size > 0 || !readable,
    empty,
    readable: () => readable,

    close() {
      for (const file of [frames, ...copies]) {
        try {
          file.close();
        } catch {
          // Nothing left to tell, and the others are still to close.
        }
      }
    },
  };
}
