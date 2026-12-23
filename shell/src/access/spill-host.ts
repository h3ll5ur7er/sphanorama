/**
 * Where a spilled frame's bytes go in the browser.
 *
 * The core's frame store decides *when* a frame leaves the heap and *whether* there is room to
 * bring it back; this decides only where the bytes sit in the meantime (ADR 0020). It is the page
 * — worker — half of `ISpillSink`, and it exists in a worker because `createSyncAccessHandle` is
 * worker-only and a fault-in on `Pin` has to be synchronous (ADR 0019).
 *
 * One handle, opened once and held for the session, which means one file and therefore an
 * allocator: frames get offsets inside it, and a dropped frame's slot goes on a free list for the
 * next frame of the same size. A capture's frames are all one size, so that free list is close to
 * a perfect fit in practice — and without it the file would grow by every frame the session ever
 * spilled rather than by the most it ever held at once.
 */

/**
 * The synchronous file underneath, kept separate so the allocator can be tested without OPFS.
 * The three methods are `FileSystemSyncAccessHandle`'s, with its options object flattened.
 */
export interface SpillFile {
  write(bytes: Uint8Array, at: number): number;
  read(into: Uint8Array, at: number): number;
  truncate(size: number): void;
  /** What `FileSystemSyncAccessHandle.getSize` reports, which can be short of what an index says. */
  size(): number;
  close(): void;
}

export interface SpillHost {
  write(frame: number, bytes: Uint8Array): boolean;
  read(frame: number, into: Uint8Array): boolean;
  /**
   * Whether a whole copy of `size` bytes is here, asked without reading it. `null` is "cannot tell":
   * the file will not answer, and a "no" would have a resume capture the cell again over it.
   */
  has(frame: number, size: number): boolean | null;
  drop(frame: number): boolean;
  /**
   * Empties the file, for a capture that is starting over rather than resuming.
   *
   * Not expressible as a sequence of `drop`s: the frames that make it necessary belong to a
   * process that is gone, and the store asking for it has never heard of them.
   *
   * `false` means the tier was not emptied. The store's own `Clear` reports that upward and the
   * session declines to begin, which is the only answer that cannot end with a new capture
   * written over an old one — and that much is unconditional.
   *
   * What `false` does **not** promise is that nothing was written. This doc used to say the file
   * is untouched, and three rounds of getting the implementation wrong started from believing it.
   * The emptied index is written before the frames file is truncated, so a failure at the second
   * step has already changed the first; the same is true at the first step, because a short write
   * leaves an unparseable prefix and the writer truncates rather than leave one. Both failures
   * put the old index back, and that restore is itself a write that can fail.
   *
   * So the guarantee is the one that matters and not the one that reads best: whatever `false`
   * leaves behind, no identity resolves to somebody else's pixels. The worst case is a tier
   * naming nothing over a file that still holds bytes — the capture is lost, which is bad, and
   * nothing is mislabelled, which is the part that must hold. Callers get "did not empty", never
   * "did not write".
   */
  clear(): boolean;
  /**
   * Which capture the frames in here belong to, as an opaque token.
   *
   * The store above restarts its frame identities at 1 in every session and this file does not
   * restart at all, so "frame 1" names a different frame in each capture the tier has held. A
   * session document records what this said when its frames were written, and a resume that reads
   * a different answer knows those pixels are gone — which is the only way to catch it, because a
   * fault-in of somebody else's frame 1 succeeds, at the right length, with no error anywhere
   * (ADR 0035).
   *
   * Minted fresh on every clear and whenever there is no index to read one out of, rather than
   * counted up. The index is a file that can be lost, and a counter restarting from 1 after
   * losing it would hand back an epoch some surviving document still names.
   */
  generation(): number;
  close(): void;
}

interface Slot {
  offset: number;
  length: number;
}

/**
 * The allocator's own state, written beside the frames so a reload can find them.
 *
 * Which frame is at which offset lives only in this process, and the file it describes outlives
 * the process by design (ADR 0029): a resumed session hands the store back the identities its
 * session document named, and the store asks this sink for their bytes. Without the map that
 * request reaches a file full of pixels nobody can locate.
 *
 * A second file rather than a header inside the first, because the first is addressed by offset
 * and a header would move every frame in it. Rewritten whole on each change: at one entry per
 * spilled frame it is a few kilobytes against megabyte frames, and a journal would need its own
 * recovery — for state that is already recoverable by being written again.
 */
interface StoredIndex {
  v: number;
  // Which capture the slots below belong to. Written here because this is the tier's own state
  // and the only part of it that outlives the process (ADR 0035).
  g: number;
  end: number;
  slots: [number, number, number][];   // frame, offset, length
  free: [number, number[]][];          // length, offsets
}

// Bumped to 2 when the generation arrived. An index without one cannot say which capture it is
// holding, and there is nothing to infer that from — so a version-1 index is refused like any
// other unreadable one, and the tier starts empty under a token of its own.
const INDEX_VERSION = 2;

// What a plausible index cannot exceed. A full sphere is twenty-eight cells of five frames, and
// each entry is a few dozen bytes of JSON — kilobytes, not megabytes. The length comes off a file
// on disk and is read while the worker is booting, so a corrupt one is a buffer the phone cannot
// allocate; past this, the file is broken rather than large.
const INDEX_CEILING = 8 * 1024 * 1024;

// The index file grows by this much and never shrinks. A whole sphere's index fits in one block, so a
// disk that fills up halfway through a capture seldom has to find room for a longer one.
const INDEX_BLOCK = 16 * 1024;

/**
 * A token for the capture the tier is holding, unrelated to the last one.
 *
 * 52 bits out of `crypto.getRandomValues`, plus one: it has to be a whole number a JSON document
 * can carry and a double can hold exactly, because it crosses to the core as one — and it has to
 * be non-zero, since zero is what a store with no spill tier at all reports.
 */
function mintGeneration(): number {
  const bits = new Uint32Array(2);
  crypto.getRandomValues(bits);
  return (bits[0] % 2 ** 20) * 2 ** 32 + bits[1] + 1;
}

/** A byte position or length as the file can actually hold one: whole, and not negative. */
function whole(value: unknown): value is number {
  return typeof value === 'number' && Number.isSafeInteger(value) && value >= 0;
}

/** What the tier turns out to hold: where the file ends, and whose frames are in it. */
interface Recovered {
  end: number;
  generation: number;
}

// A tier nothing could be read out of. Empty, and under a token of its own — which is what stops
// a document from before the loss matching the capture that is about to be written here.
function fresh(): Recovered {
  return { end: 0, generation: mintGeneration() };
}

function readIndex(index: SpillFile | undefined, slots: Map<number, Slot>,
                   free: Map<number, number[]>): Recovered {
  if (!index) return fresh();
  let text: string;
  try {
    const size = index.size();
    if (size <= 0 || size > INDEX_CEILING) return fresh();
    const bytes = new Uint8Array(size);
    if (index.read(bytes, 0) !== size) return fresh();
    // Grown and not yet written: see `writeIndex`.
    text = new TextDecoder().decode(bytes).replace(/\0+$/, '');
  } catch {
    return fresh();
  }

  // Anything unreadable starts the tier empty rather than throwing. This runs while the worker is
  // booting, and a file on a phone can be a tab killed mid-write or a quota that ran out between
  // the frame and the index — losing the map costs a resume, and throwing costs the session.
  try {
    const parsed = JSON.parse(text) as StoredIndex;
    if (parsed?.v !== INDEX_VERSION || !Array.isArray(parsed.slots)) return fresh();
    // Whole numbers throughout, not merely finite ones. A byte offset is not a quantity that can
    // be 12.5, and nothing downstream would say so: `Uint8Array` and the sync handle both
    // truncate silently, so a fractional offset out of a corrupt-but-parseable index addresses a
    // real byte range — just not the one the frame is in, and the read reports success.
    if (!whole(parsed.end)) return fresh();
    // The token is held to the same standard, and to one more: zero is the answer of a store with
    // no tier at all, so an index carrying it is corrupt rather than modest.
    if (!whole(parsed.g) || parsed.g === 0) return fresh();
    const giveUp = (): Recovered => { slots.clear(); free.clear(); return fresh(); };
    for (const entry of parsed.slots) {
      if (!Array.isArray(entry) || entry.length !== 3) return giveUp();
      const [frame, offset, length] = entry;
      if (!whole(frame) || !whole(offset) || !whole(length) || length <= 0) return giveUp();
      slots.set(frame, { offset, length });
    }

    // The holes come back too. They are recoverable from the slots in principle — a gap below the
    // high-water mark is free — but only for frames of one size: two dropped frames side by side
    // read as one gap of twice the length, which this allocator's exact-fit list would then offer
    // to nothing. Writing them down is shorter than the arithmetic and cannot disagree with it.
    if (Array.isArray(parsed.free)) {
      for (const entry of parsed.free) {
        if (!Array.isArray(entry) || entry.length !== 2 || !Array.isArray(entry[1])) {
          return giveUp();
        }
        const [length, offsets] = entry;
        if (!whole(length) || length <= 0 || !offsets.every(whole)) return giveUp();
        free.set(length, [...offsets]);
      }
    }
    // The slots win where the two disagree. They are statements about the same file, but only a
    // slot is acted on — a read goes to the offset it names — so a high-water mark that has
    // fallen behind one would hand the next spill space a restored frame is sitting in, and that
    // read still succeeds, with the wrong pixels. Raising it costs the gap in the file and
    // nothing else.
    let end = parsed.end;
    for (const slot of slots.values()) end = Math.max(end, slot.offset + slot.length);
    return { end, generation: parsed.g };
  } catch {
    slots.clear();
    free.clear();
    return fresh();
  }
}

export function createSpillHost(file: SpillFile, index?: SpillFile): SpillHost {
  const slots = new Map<number, Slot>();
  // Keyed by exact length. Splitting a larger hole would need coalescing to stay useful, and
  // every frame in a capture is the same size — so exact-fit reuse is nearly total and the
  // general allocator would be complexity bought for a case that does not arise.
  const free = new Map<number, number[]>();
  // The high-water mark comes back with the slots, and losing it is the subtler half: an
  // allocator that recovered the offsets and started `end` at zero would hand the resumed
  // session's first spill the space a restored frame is sitting in, and the read would still
  // succeed — with the wrong pixels.
  const recovered = readIndex(index, slots, free);
  let end = recovered.end;
  // Whose frames these are. It comes off the disk with the slots, because a token minted at
  // startup would be a different one every reload — and the session document written a moment
  // before the tab went away would then match nothing.
  let generation = recovered.generation;

  // Whether the index on disk now says what it was handed. Separated from `persist` because the
  // two callers want opposite things from a failure: an ordinary write can carry on without its
  // index, and a clear cannot.
  //
  // A reload ends the worker between any two of these calls, and an index cut short would lose the
  // whole capture. So the file is made longer first, which leaves the old index readable, and the new
  // one goes over all of it in a single write, with spaces to the end. A full disk refuses the first
  // step and the old index stands.
  const writeIndex = (stored: StoredIndex): boolean => {
    if (!index) return true;   // no index file: nothing that can fall out of step
    const text = new TextEncoder().encode(JSON.stringify(stored));
    let bytes: Uint8Array;
    try {
      const had = index.size();
      const size = Math.max(had > INDEX_CEILING ? 0 : had,
                            Math.ceil(text.length / INDEX_BLOCK) * INDEX_BLOCK);
      if (size !== had) index.truncate(size);
      bytes = new Uint8Array(size).fill(0x20);
      bytes.set(text);
    } catch {
      return false;
    }
    try {
      if (index.write(bytes, 0) === bytes.length) return true;
    } catch {
      // As a short write: some of it may be there.
    }
    try {
      // The start of one index over the rest of another might name a photo where none is. Empty is safe.
      index.truncate(0);
    } catch {
      // The handle is gone, and with it every way to say so.
    }
    return false;
  };

  const held = (): StoredIndex => ({
    v: INDEX_VERSION,
    g: generation,
    end,
    slots: [...slots].map(([frame, slot]) => [frame, slot.offset, slot.length]),
    free: [...free].map(([length, offsets]) => [length, [...offsets]]),
  });

  const persist = (): void => {
    // Deliberately ignored. The frames are written and readable in this session either way. What
    // a failure here costs is the next one's resume, and there is nobody on this path to tell:
    // the store has already been told its frame is safe, which it is.
    void writeIndex(held());
  };

  const release = (slot: Slot): void => {
    const holes = free.get(slot.length);
    if (holes) holes.push(slot.offset);
    else free.set(slot.length, [slot.offset]);
  };

  // Gives back the slot of a write that was refused. At the end of the file its bytes go too: a browser
  // fills the disk up before it refuses, and the session document still has to find room.
  const giveBack = (slot: Slot): void => {
    if (slot.offset + slot.length !== end) {
      release(slot);
      return;
    }
    end = slot.offset;
    try {
      file.truncate(end);
    } catch {
      // They stay until the next photo is written over them.
    }
  };

  const take = (length: number): number => {
    const holes = free.get(length);
    const reused = holes?.pop();
    if (reused !== undefined) return reused;
    const offset = end;
    end += length;
    return offset;
  };

  return {
    write(frame, bytes) {
      // The old slot goes back before the new one is taken, which is what makes a rewrite of the
      // same size land in the same place: the free list is exact-fit and LIFO, so the hole just
      // made is the one handed straight back. Special-casing it would be a branch that cannot be
      // told from this one from the outside. A frame put back unchanged never reaches here — the
      // store skips the write — but one changed while resident, or retried after a refused write
      // or clear, does, and growing the file per rewrite would be paid on every one.
      const existing = slots.get(frame);
      if (existing) {
        slots.delete(frame);
        release(existing);
      }
      const slot = { offset: take(bytes.length), length: bytes.length };
      try {
        if (file.write(bytes, slot.offset) !== bytes.length) {
          // A quota exhausted mid-write is how this fails on a real device. The slot is given back
          // and the frame stays unknown — including its previous copy, which a
          // same-size rewrite has already partly overwritten, since the free list is exact-fit
          // and hands the same offset straight back.
          //
          // Written down as well, which is the part a durable index changes. Nothing in *this*
          // session would ask for that frame again — the store keeps one it could not spill in
          // the heap — but a reload asks, and an index still naming the old slot would answer it
          // out of bytes that are now half of each frame, and report success.
          giveBack(slot);
          persist();
          return false;
        }
      } catch {
        giveBack(slot);
        persist();
        return false;
      }
      slots.set(frame, slot);
      persist();
      return true;
    },

    read(frame, into) {
      const slot = slots.get(frame);
      if (slot === undefined) return false;
      // A length mismatch means the store and this file disagree about the frame, which is the
      // one case where handing back a plausible buffer is worse than refusing: a short read would
      // reach an engine as a frame that is partly the previous one.
      if (slot.length !== into.length) return false;
      try {
        return file.read(into, slot.offset) === into.length;
      } catch {
        return false;
      }
    },

    has(frame, size) {
      const slot = slots.get(frame);
      if (slot === undefined || slot.length !== size) return false;
      try {
        // The index and the frames are written apart, so a slot can outlive bytes that never landed.
        return slot.offset + slot.length <= file.size();
      } catch {
        return null;
      }
    },

    drop(frame) {
      const slot = slots.get(frame);
      // Idempotent by contract: a sink that has already lost the frame has the outcome the caller
      // wanted. Nothing is written over the bytes — the next frame in this slot overwrites them,
      // and zeroing on drop would cost a file write per discarded candidate.
      if (slot === undefined) return true;
      slots.delete(frame);
      release(slot);
      persist();
      return true;
    },

    clear() {
      // The index first, and this is the one place it goes first. `persist` swallows its failures
      // and should: an ordinary write has put the frame on disk whatever the index says. A clear
      // cannot swallow it — reporting success over an index still naming the old frames leaves
      // the next session recovering slots into a file this one is about to refill from offset
      // zero, which is the right length of the wrong bytes and the whole failure being fixed here.
      //
      // A token for the capture that is about to be written here, minted before anything is
      // touched and adopted only once everything has been. The frames that follow are a different
      // capture's, and the emptied index has to say so on the disk before the file it describes
      // stops matching it — same ordering, same reason, as the empty index going first.
      const next = mintGeneration();
      if (!writeIndex({ v: INDEX_VERSION, g: next, end: 0, slots: [], free: [] })) {
        // Refusing here is not the same as having touched nothing, which is what this said
        // before and it was wrong. `writeIndex` empties the index on a short write *on purpose*:
        // what survives a partial write is a prefix of a JSON document, no prefix of one parses,
        // and truncating is the difference between the next session starting empty by
        // construction and starting empty by luck. Right for an ordinary spill, whose frame is on
        // disk either way — and for a clear it has just destroyed the only thing naming the
        // capture this call is in the middle of refusing.
        void writeIndex(held());
        return false;
      }

      try {
        file.truncate(0);
      } catch {
        // A truncate throws when the handle has gone away, which means the frames file is exactly
        // as it was — so the only thing standing between the old capture and a resume is the
        // empty index written a line ago. Putting it back costs one write and makes the refusal
        // real on disk too.
        //
        // Best effort, and the failure below it is the reason the empty index goes first rather
        // than last: if the restore cannot be written either, what is left is an index naming
        // nothing over a file that still holds the bytes. That loses the capture, which is bad.
        // Writing the index last would instead leave one naming the old frames over a file the
        // next capture refills from offset zero, which hands somebody else's pixels back under
        // the old names — and that is the failure this whole change exists to remove.
        // `held()` and not a snapshot taken earlier: the in-memory map is only cleared once the
        // truncate below has succeeded, so what it describes here — and in the branch above — is
        // still exactly the state this call was asked to discard.
        void writeIndex(held());
        return false;
      }
      slots.clear();
      free.clear();
      // The high-water mark goes back with them. Keeping it would leave the new capture writing
      // past the space it just reclaimed, which is the disk cost of every sphere ever abandoned.
      end = 0;
      // And this is where the tier becomes the new capture's. Only here, because every path above
      // returns false with the old frames still named by the old token — `held()` is what puts
      // that index back, and it has to describe the capture this call failed to discard.
      generation = next;
      return true;
    },

    generation: () => generation,

    close() {
      try {
        index?.close();
      } catch {
        // Same as below: the session is over and the handle is going away with the worker.
      }
      try {
        file.close();
      } catch {
        // Nothing left to tell. The session is over and the handle is going away with the worker.
      }
    },
  };
}

/**
 * The pieces of `FileSystemSyncAccessHandle` this uses, typed here rather than relied on from
 * lib.dom: sync access handles are worker-only and the ambient definitions for them are not in
 * every TypeScript release we build against, which is exactly the kind of thing that turns into a
 * red build on someone else's machine.
 */
interface SyncAccessHandle {
  write(bytes: Uint8Array, options: { at: number }): number;
  read(into: Uint8Array, options: { at: number }): number;
  truncate(size: number): void;
  getSize(): number;
  close(): void;
}

/** The directory the spill files live in — the subset of `FileSystemDirectoryHandle` this uses. */
export interface SpillDirectory {
  getFileHandle(
    name: string,
    options?: { create?: boolean },
  ): Promise<{ createSyncAccessHandle?: () => Promise<SyncAccessHandle> }>;
  removeEntry(name: string): Promise<void>;
  keys(): AsyncIterable<string>;
}

const SPILL_PREFIX = 'sphanorama-spill-';
// The one tier a reload comes back to. Fixed rather than unique, which is a reversal: a name per
// session was what stopped the second tab losing its spill entirely (ADR 0020), and a fixed one
// is what lets a session find the frames it left behind (ADR 0029). Both hold here because the
// fixed name is only the *preferred* one — a session that cannot have it still gets a tier.
const RESIDENT = SPILL_PREFIX + 'resident';
const INDEX_SUFFIX = '.index';

/** A session's spill tier: the frames, and the map that says where in them each frame is. */
export interface SpillTier {
  frames: SpillFile;
  index: SpillFile;
  /** Whether this is the resident pair, which is the one a later page in this tab may wait for. */
  resident: boolean;
}

/**
 * Takes back the spill files no session is holding, except the resident pair.
 *
 * A live session's files protect themselves: a sync access handle is an exclusive lock for as
 * long as it is open, and unlinking a locked entry fails. So this asks for every spill file that
 * is neither ours nor resident, and keeps the ones that refuse — which are exactly the ones still
 * in use.
 *
 * The resident pair is exempt because it is *meant* to be lying around unlocked: that is what a
 * session that ended looks like, and it is the capture a reload comes back for. Clearing it is a
 * new capture's job rather than a sweep's, because only the core knows the difference between
 * beginning and resuming.
 *
 * Nothing else would ever delete the fallback files, and with a name per second-tab run they
 * would otherwise pile up — a crashed tab, a killed one, a reload that outran the close below —
 * until the origin's quota ran out. Best-effort throughout: a file that will not enumerate or
 * unlink stays where it is, because the cost of leaving it is disk that stays used and the cost
 * of giving up is the whole tier.
 */
async function reclaimAbandoned(directory: SpillDirectory, keep: string[]): Promise<void> {
  const names: string[] = [];
  try {
    for await (const name of directory.keys()) names.push(name);
  } catch {
    // A directory that will not enumerate leaves nothing to reclaim. Ours is already open.
  }

  for (const name of names) {
    if (keep.includes(name) || !name.startsWith(SPILL_PREFIX)) continue;
    if (name === RESIDENT || name === RESIDENT + INDEX_SUFFIX) continue;
    // Per file, so one live sibling does not stop the sweep reaching the dead ones behind it.
    await directory.removeEntry(name).catch(() => {});
  }
}

async function originPrivateDirectory(): Promise<SpillDirectory> {
  const storage = (navigator as unknown as { storage?: StorageManager }).storage;
  if (!storage?.getDirectory) throw new Error('this browser has no origin private file system');
  return (await storage.getDirectory()) as unknown as SpillDirectory;
}

/** Lets a handle go without letting its failure become the caller's problem. */
function release(handle: SyncAccessHandle): void {
  try {
    handle.close();
  } catch {
    // There is nothing to do about it and nobody to tell: every caller is already unwinding.
  }
}

/**
 * The platform cannot do this at all, as opposed to this particular file being held.
 *
 * Worth its own type because the two failures want opposite answers: a file somebody else has is
 * a reason to try another name, and a browser with no synchronous handles is a reason to stop.
 * Trying another name there creates an empty file, fails again, and leaves it — once per boot,
 * collected by nothing, because the sweep only runs once a tier has been locked.
 */
class NoSyncAccessHandles extends Error {
  constructor() {
    super('this browser has no synchronous access handles');
  }
}

/** Opens one file and takes its exclusive handle, or throws whatever the browser said. */
async function lock(directory: SpillDirectory, name: string): Promise<SyncAccessHandle> {
  const handle = await directory.getFileHandle(name, { create: true });
  const sync = await handle.createSyncAccessHandle?.();
  if (!sync) throw new NoSyncAccessHandles();
  return sync;
}

/**
 * How long a reload waits for its previous worker to let the resident pair go.
 *
 * A reload starts the new worker before the old one is reliably gone, and the old one holds the
 * resident pair under exclusive handles until it is. Taking a tier of its own at the first
 * refusal gave the reloaded page a tier nobody can resume, so the capture it came back for was
 * refused as lost. Only the page handed the right to the pair by the page it replaced waits
 * (`handoffFor`, ADR 0063).
 *
 * **Sized from a measurement, not chosen.** Chromium lets go of an idle worker's handles before
 * the new worker first asks. A busy one it terminates about 2 s after the reload tears its page
 * down, however long that worker was going to be busy for (3, 8 and 20 s all measured the same),
 * and not before the reloaded page's main thread next yields: a long task spanning that moment
 * pushed the release to 4.5 s. Twenty attempts, 1.9 s, gave up about 70 ms short and refused the
 * resume. Thirty is 2.9 s: the measured release with a second to spare.
 *
 * The budget is per file, and the frames and the index are waited for separately. Chromium
 * releases the two together, so the index has never needed a second try; a browser that let them
 * go apart could make a reload wait up to twice this. Only the browser's held-file error is waited
 * out; anything else — a full disk, a broken handle — will not clear by waiting.
 */
export interface ResidentHandoff {
  attempts: number;
  delayMs: number;
  sleep?: (ms: number) => Promise<void>;
}

const RELOAD_HANDOFF: ResidentHandoff = { attempts: 30, delayMs: 100 };
const AT_ONCE: ResidentHandoff = { attempts: 1, delayMs: 0 };
const NOT_AT_ALL: ResidentHandoff = { attempts: 0, delayMs: 0 };

/**
 * What the page decided this worker may do with the resident pair, before the worker asked.
 *
 * The page holds the right to the pair as a Web Lock (`bridge/tier-claim.ts`, ADR 0063), because
 * polling a held file cannot say who should have it next — every rule for who may poll was
 * measured handing it to the wrong session.
 */
export type ResidentAccess =
  /** The page was handed the right by the page it replaced: poll until the old worker lets go. */
  | 'wait'
  /** The right was free: try the files once. */
  | 'try'
  /** Another page holds the right: leave the pair alone. */
  | 'skip';

export function handoffFor(access: ResidentAccess): ResidentHandoff {
  return access === 'wait' ? RELOAD_HANDOFF : access === 'try' ? AT_ONCE : NOT_AT_ALL;
}

class ResidentElsewhere extends Error {
  constructor() {
    super('another page holds the right to the resident pair');
    this.name = 'ResidentElsewhere';
  }
}

function isHeld(cause: unknown): boolean {
  return (cause as { name?: unknown } | null)?.name === 'NoModificationAllowedError';
}

async function lockWaiting(directory: SpillDirectory, name: string,
                           handoff: ResidentHandoff): Promise<SyncAccessHandle> {
  const sleep = handoff.sleep ?? ((ms: number) => new Promise<void>((done) => setTimeout(done, ms)));
  // Not even one look: a lock taken here, however briefly, is one the rightful page could be refused.
  if (handoff.attempts < 1) throw new ResidentElsewhere();
  for (let attempt = 1; ; ++attempt) {
    try {
      return await lock(directory, name);
    } catch (cause) {
      if (!isHeld(cause)) throw cause;
      if (attempt >= handoff.attempts) {
        // Said out loud, because a reload that ends up here cannot resume its capture and nothing
        // else on the way to the page records why.
        console.warn(`sphanorama spill: ${name} still held after ${attempt} attempts, `
          + `${handoff.delayMs} ms apart; taking a tier of its own`);
        throw cause;
      }
      await sleep(handoff.delayMs);
    }
  }
}

// Said out loud, because a session that falls back cannot resume its capture and nothing else on
// the way to the page records why. A held file has already said so, with how long it waited.
function fallingBack(file: string, cause: unknown): void {
  if (isHeld(cause)) return;
  // `String` of an `Error` or a `DOMException` is its name and its message, which is both halves.
  console.warn(`sphanorama spill: ${file} refused (${String(cause)}); taking a tier of its own`);
}

function fileOver(sync: SyncAccessHandle, directory: SpillDirectory, name: string,
                  removeOnClose: boolean): SpillFile {
  return {
    write: (bytes, at) => sync.write(bytes, { at }),
    read: (into, at) => sync.read(into, { at }),
    truncate: (size) => sync.truncate(size),
    size: () => sync.getSize(),
    close: () => {
      // The close and the unlink are two steps and only the second one frees the disk, so a
      // handle that throws on the way out must not take the cleanup with it. Every other call to
      // this handle is already treated as fallible.
      try {
        sync.close();
      } catch {
        // Nothing left to tell. The session is over and the worker is going away with it.
      }
      // Fire and forget: the store closes the sink synchronously, and a tab being torn down has
      // no time to await anything. Whatever this misses, the next session's sweep collects.
      if (removeOnClose) void directory.removeEntry(name).catch(() => {});
    },
  };
}

/**
 * Opens this session's spill tier, or reports why it could not.
 *
 * The resident pair is preferred, because that is the one a reload can come back to: the frames
 * a capture spilled are named by identities its session document carries, and the store hands
 * those identities back on resume (ADR 0029). A tier under a fresh name every run would put those
 * bytes in a file nobody would ever ask for.
 *
 * The handle underneath is exclusive, though, so the resident pair cannot always be had at once: a
 * reload whose previous worker has not been torn down yet gets `NoModificationAllowedError` for a
 * moment, and a second tab open on the app gets it for good. So the page decides first, by a Web
 * Lock, whether this worker may ask at all (`ResidentAccess`): the page handed the right by the page
 * it replaced waits for the files, a page that found the right free tries once, and a page that did
 * not leaves them alone. Any of them then falls back to a name of its own. That keeps a second tab
 * capturing — with a tier that is not resumable, which is correct, because the capture it would
 * resume belongs to whoever is holding the resident one — without handing a reload the same
 * unresumable tier.
 */
export async function openSpillTier(directory: SpillDirectory | undefined,
                                    handoff: ResidentHandoff): Promise<SpillTier> {
  const root = directory ?? (await originPrivateDirectory());

  let name = RESIDENT;
  let frames: SyncAccessHandle;
  try {
    frames = await lockWaiting(root, RESIDENT, handoff);
  } catch (cause) {
    // No name will help on a platform that cannot lock at all, so this is where it stops.
    if (cause instanceof NoSyncAccessHandles) throw cause;
    // Held by somebody, or refused some other way. A tier of its own beats no tier at all.
    fallingBack(RESIDENT, cause);
    name = SPILL_PREFIX + crypto.randomUUID();
    frames = await lock(root, name);
  }

  let index: SyncAccessHandle;
  try {
    // Having the frames is no promise the index is free: Chromium lets go of the two together,
    // and nothing says every browser does.
    index = name === RESIDENT ? await lockWaiting(root, name + INDEX_SUFFIX, handoff)
                              : await lock(root, name + INDEX_SUFFIX);
  } catch (cause) {
    // Half a tier is worse than none: the frame handle would stay locked for the life of the
    // worker, pushing the next session onto a fallback name over a file nobody is using. Best
    // effort, because this is already the recovery path — a throw here would abandon it and cost
    // the session the tier the fallback below exists to give it.
    release(frames);
    if (name !== RESIDENT) throw cause;
    fallingBack(RESIDENT + INDEX_SUFFIX, cause);

    // Two files and two locks, and only one of them has to be unavailable. Giving up here would
    // cost this session its spill tier entirely — a sphere capped at RAM — over a file that holds
    // no pixels. A tier of its own beats no tier at all, the same answer as for the frames.
    name = SPILL_PREFIX + crypto.randomUUID();
    frames = await lock(root, name);
    try {
      index = await lock(root, name + INDEX_SUFFIX);
    } catch (second) {
      release(frames);
      throw second;
    }
  }

  // Swept only once ours are locked, so the sweep cannot reach the files this call is about to
  // take. Another session inside its own window between create and lock can still lose its file
  // to this; it falls to the no-spill path the caller already handles, and closing that window
  // would need a lock protocol of its own for a race two tabs must boot milliseconds apart to
  // reach.
  await reclaimAbandoned(root, [name, name + INDEX_SUFFIX]);

  // The resident pair is left behind when it closes: it is the capture, and deleting it on the
  // way out is exactly what would make a reload find nothing. A fallback pair is nobody's to
  // resume, so it goes with the tab that made it.
  const disposable = name !== RESIDENT;
  return {
    frames: fileOver(frames, root, name, disposable),
    index: fileOver(index, root, name + INDEX_SUFFIX, disposable),
    resident: !disposable,
  };
}
