/** The browser's private file system in memory: locks, a disk that fills up, and a tab that dies. */
import type { CaptureDirectory } from './capture-files';
import type { SpillFile } from './spill-host';

/** One file. `kept` is what a phone that loses its power still has of it. */
interface Bytes {
  now: Uint8Array;
  kept: Uint8Array;
  /** Where the two may differ. */
  from: number;
  to: number;
}

const fileOf = (bytes: Uint8Array = new Uint8Array(0)): Bytes => ({
  now: bytes.slice(),
  kept: bytes.slice(),
  from: Infinity,
  to: 0,
});

const touched = (file: Bytes, from: number, to: number) => {
  file.from = Math.min(file.from, from);
  file.to = Math.max(file.to, to);
};

/** In place where there is room, and with room to spare where there is not: a sphere is large, and grows. */
const resized = (bytes: Uint8Array, size: number): Uint8Array => {
  if (size > bytes.buffer.byteLength) {
    const larger = new Uint8Array(2 * size);
    larger.set(bytes);
    return larger.subarray(0, size);
  }
  // Zeros, over what a longer file had there before it was cut.
  return new Uint8Array(bytes.buffer, 0, size).fill(0, bytes.length);
};

const resize = (file: Bytes, size: number) => {
  touched(file, file.now.length, size);
  file.now = resized(file.now, size);
};

export interface FakeDisk {
  /** What one worker sees. */
  directory(): CaptureDirectory;
  /** Ends every worker: their files are free, whatever they were in the middle of. */
  endWorkers(): void;
  names(): string[];
  bytes(name: string): Uint8Array;
  put(name: string, bytes: Uint8Array): void;
  /** Bytes in all files together that a write may not go past. Where they are used up, no name can grow. */
  setRoom(bytes: number): void;
  /** Lets this many more changes through, does part of the next, and nothing after it. */
  dieAfter(changes: number): void;
  /** Lets this many more changes through, does the next and says it failed, and goes on as before. */
  refuseAfter(changes: number): void;
  /** How many changes there have been. */
  changes(): number;
  /** The disk as it may be found after the death: for each file, as it was or as it was last flushed. */
  afterwards(): FakeDisk[];
  /** An open file, for the tests that need no directory. */
  open(name: string): SpillFile;
  /** Every open file by name. */
  held(): string[];
}

const domError = (name: string) => Object.assign(new Error(name), { name });

/** What a browser calls the refusal of a file that somebody has open: Chromium, and then WebKit. */
export const HELD_AS = ['NoModificationAllowedError', 'InvalidStateError'];

export function fakeDisk(heldAs = HELD_AS[0], from: Map<string, Bytes> = new Map()): FakeDisk {
  const files = from;
  let open = new Set<string>();
  let room = Infinity;
  let changes = 0;
  let last = Infinity;
  let refused = Infinity;
  // Handles of ended workers do nothing any more.
  let generation = 0;

  /** True for a change to do whole, false for the one to do in part. */
  const change = (): boolean => {
    changes += 1;
    if (changes > last + 1) throw new Error('the worker is gone');
    return changes <= last;
  };
  const used = () => [...files.values()].reduce((sum, file) => sum + file.now.length, 0);
  /** Chromium counts names as room too: a new file, and a longer name for one. */
  const makeRoomForName = () => {
    if (used() >= room) throw domError('QuotaExceededError');
  };

  const handle = (name: string) => {
    if (open.has(name)) throw domError(heldAs);
    const file = files.get(name);
    if (file === undefined) throw domError('NotFoundError');
    open.add(name);
    const mine = generation;
    let closed = false;
    const alive = () => {
      if (closed || mine !== generation) throw domError('InvalidStateError');
    };
    return {
      write(bytes: Uint8Array, { at }: { at: number }) {
        alive();
        const whole = change();
        const free = room - used() + file.now.length - at;
        // Short enough to cut an index off in the middle, which is padded to a block.
        const fits = Math.max(0, Math.min(whole ? bytes.length : Math.min(bytes.length >> 1, 40), free));
        if (at + fits > file.now.length) resize(file, at + fits);
        file.now.set(bytes.subarray(0, fits), at);
        touched(file, at, at + fits);
        if (!whole) throw new Error('the worker is gone');
        if (changes === refused) throw new Error('refused');
        return fits;
      },
      read(into: Uint8Array, { at }: { at: number }) {
        alive();
        const got = file.now.subarray(at, at + into.length);
        into.set(got);
        return got.length;
      },
      truncate(size: number) {
        alive();
        if (!change()) throw new Error('the worker is gone');
        resize(file, size);
        if (changes === refused) throw new Error('refused');
      },
      flush() {
        alive();
        if (!change()) throw new Error('the worker is gone');
        if (changes === refused) throw new Error('refused');
        file.kept = resized(file.kept, file.now.length);
        const from = Math.min(file.from, file.now.length);
        file.kept.set(file.now.subarray(from, file.to), from);
        Object.assign(file, { from: Infinity, to: 0 });
      },
      getSize() {
        alive();
        return file.now.length;
      },
      close() {
        if (!closed && mine === generation) open.delete(name);
        closed = true;
      },
    };
  };

  const disk: FakeDisk = {
    directory(): CaptureDirectory {
      const directory: CaptureDirectory = {
        async getFileHandle(name, options) {
          if (!files.has(name)) {
            if (!options?.create) throw domError('NotFoundError');
            makeRoomForName();
            if (!change()) throw new Error('the worker is gone');
            files.set(name, fileOf());
          }
          return {
            createSyncAccessHandle: async () => handle(name),
            async getFile() {
              const { now } = files.get(name)!;
              return { size: now.length, text: async () => new TextDecoder().decode(now) };
            },
            async move(_: CaptureDirectory, to: string) {
              if (open.has(name) || open.has(to)) throw domError(heldAs);
              if (to.length > name.length) makeRoomForName();
              if (!change()) throw new Error('the worker is gone');
              files.set(to, files.get(name)!);
              files.delete(name);
            },
          };
        },
        async removeEntry(name) {
          if (open.has(name)) throw domError(heldAs);
          if (!files.has(name)) throw domError('NotFoundError');
          if (!change()) throw new Error('the worker is gone');
          files.delete(name);
        },
        async *keys() {
          yield* [...files.keys()];
        },
      };
      return directory;
    },
    endWorkers() {
      open = new Set();
      generation += 1;
    },
    names: () => [...files.keys()].sort(),
    bytes(name) {
      const file = files.get(name)!;
      // The test may change them.
      touched(file, 0, file.now.length);
      return file.now;
    },
    put: (name, bytes) => {
      files.set(name, fileOf(bytes));
    },
    setRoom: (bytes) => {
      room = bytes;
    },
    dieAfter: (more) => {
      last = changes + more;
    },
    refuseAfter: (more) => {
      refused = changes + more + 1;
    },
    changes: () => changes,
    afterwards() {
      const names = [...files.keys()];
      return Array.from({ length: 2 ** names.length }, (_, choice) =>
        fakeDisk(
          heldAs,
          new Map(
            names.map((name, bit) => {
              const file = files.get(name)!;
              return [name, fileOf(((choice >> bit) & 1) === 0 ? file.now : file.kept)];
            }),
          ),
        ),
      );
    },
    open(name) {
      if (!files.has(name)) files.set(name, fileOf());
      const raw = handle(name);
      return {
        write: (bytes, at) => raw.write(bytes, { at }),
        read: (into, at) => raw.read(into, { at }),
        truncate: raw.truncate,
        size: raw.getSize,
        flush: raw.flush,
        close: raw.close,
      };
    },
    held: () => [...open].sort(),
  };
  return disk;
}

/** Makes the index in a file one that a later version of the app wrote. */
export function fromALaterVersion(disk: FakeDisk, name: string): void {
  const text = new TextDecoder().decode(disk.bytes(name)).trimEnd().slice(8).replace('"v":3', '"v":4');
  let sum = 0x811c9dc5;
  for (const byte of new TextEncoder().encode(text)) sum = Math.imul(sum ^ byte, 0x01000193);
  disk.put(name, new TextEncoder().encode((sum >>> 0).toString(16).padStart(8, '0') + text));
}

/** A photo of `length` bytes that are all `fill`, and the number that stands in for its hash. */
export const photo = (fill: number, length = 16) => new Uint8Array(length).fill(fill);
export const hashOf = (bytes: Uint8Array) => bytes.reduce((sum, byte) => ((sum * 31) % 1_000_003) + byte, 7);
