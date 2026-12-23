/**
 * The files each project's photos are in: which there are, which are open, and who may have them
 * (ADR 0097).
 *
 * The core opens and deletes a capture inside a synchronous call, and a browser hands a file out only to
 * somebody who can wait. So the worker makes such a call through `around`, which gets the files ready
 * before it and tidies up after it.
 *
 * An open file is locked: another tab that asks for it is refused, and it cannot be deleted. That lock
 * stands for the capture's documents too, which have none. So they are read again once it is won, and it
 * is kept until they are saved.
 */
import { TITLE, type DocumentHost } from './document-host';
import { createSpillHost, writeFirstIndex, type SpillFile, type SpillHost } from './spill-host';
import { within } from './within';

/** `full` is a phone with no room for even an empty file. */
export type FilesAnswer = 'ok' | 'busy' | 'full' | 'failed';

/** What the core calls: the open project's photos, and which project that is. */
export interface SpillSink extends Pick<SpillHost, 'read' | 'has' | 'drop'> {
  /** As the host's, or null where no project is open, or `'nowhere'` on a page that has no files at all. */
  write(frame: number, bytes: Uint8Array, hash: number): boolean | null | 'nowhere';
  open(project: number): FilesAnswer;
  remove(project: number): FilesAnswer;
  /** `null` is "cannot tell": its file does not answer. */
  hasPhotosOf(project: number): boolean | null;
}

export type Documents = Pick<
  DocumentHost,
  'projectIds' | 'read' | 'loadError' | 'refresh' | 'saved' | 'remove'
>;

export interface CaptureFiles {
  sink: SpillSink;
  /** Reads what the documents say about the files found here. Once, before the core is asked anything. */
  recognise(documents: Documents): void;
  /** Looks again which projects have photos, since other tabs store some and delete some. */
  look(): Promise<void>;
  /**
   * Makes a call that opens or deletes `project`, with its files ready. `create` is whether to make them
   * where there are none. One such call at a time.
   */
  around<T>(project: number, create: boolean, call: () => Promise<T>): Promise<T>;
}

/** Typed here, because not every TypeScript release has the parts that only a worker gets. */
interface SyncAccessHandle {
  write(bytes: Uint8Array, options: { at: number }): number;
  read(into: Uint8Array, options: { at: number }): number;
  truncate(size: number): void;
  getSize(): number;
  flush(): void;
  close(): void;
}

export interface CaptureFileHandle {
  createSyncAccessHandle?(): Promise<SyncAccessHandle>;
  getFile(): Promise<{ size: number; text(): Promise<string> }>;
  move?(directory: CaptureDirectory, name: string): Promise<void>;
}

export interface CaptureDirectory {
  getFileHandle(name: string, options?: { create?: boolean }): Promise<CaptureFileHandle>;
  removeEntry(name: string): Promise<void>;
  keys(): AsyncIterable<string>;
}

export interface CaptureFilesOptions {
  directory?: CaptureDirectory;
  sleep?: (ms: number) => Promise<void>;
  /** How long one answer of the browser's may take. */
  answerMs?: number;
}

/** The photos, then the two copies of their index. Not under the prefix of the pair below. */
export const filesOf = (project: number): [string, string, string] => {
  const photos = `sphanorama-capture-${project}`;
  return [photos, `${photos}.index-a`, `${photos}.index-b`];
};
const OF_A_CAPTURE = /^sphanorama-capture-(\d+)(?:\.index-[ab])?$/;

/** Stays, empty: a probe that was deleted again would make another tab's fail between its two steps. */
const PROBE = 'sphanorama-probe';

/**
 * What an earlier version of the app may have left: one pair of files for whichever capture was the last,
 * and pairs that no page can read any more. The session document of the capture it holds has the pair's
 * number on a `tier` line, and nothing else says whose photos these are.
 */
const OLD_PREFIX = 'sphanorama-spill-';
const OLD_PHOTOS = `${OLD_PREFIX}resident`;
const OLD_INDEX = `${OLD_PHOTOS}.index`;

interface OldIndex {
  v: number;
  g: number;
  end: number;
  slots: [frame: number, offset: number, length: number][];
  free: [length: number, offsets: number[]][];
}

/**
 * How long a call waits for files that somebody has open. A reload starts its worker before the last one
 * has let go: Chromium ends a busy one about two seconds after its page, however long it would have been
 * busy. This is that and one second.
 */
const ATTEMPTS = 30;
const DELAY_MS = 100;
const ANSWER_MS = 5000;

const nameOf = (cause: unknown) => (cause as { name?: unknown } | null)?.name;
const isMissing = (cause: unknown) => nameOf(cause) === 'NotFoundError';

/** Somebody has the file open. */
class Held extends Error {}

/** What a browser calls that where a file is opened or renamed. WebKit has the second name, seen in 26.0. */
const HELD_NAMES: unknown[] = ['NoModificationAllowedError', 'InvalidStateError'];
const orHeld = (cause: unknown): never => {
  throw HELD_NAMES.includes(nameOf(cause)) ? new Held(String(cause)) : cause;
};

/** No room, which freeing some mends and a reload does not. */
class Full extends Error {}
const isFull = (cause: unknown) => cause instanceof Full || nameOf(cause) === 'QuotaExceededError';

function letGo(handle: SyncAccessHandle): void {
  try {
    handle.close();
  } catch {
    // There is nothing to do about it, and whoever called is already on the way out.
  }
}

function fileOver(handle: SyncAccessHandle): SpillFile {
  return {
    write: (bytes, at) => handle.write(bytes, { at }),
    read: (into, at) => handle.read(into, { at }),
    truncate: (size) => handle.truncate(size),
    size: () => handle.getSize(),
    flush: () => handle.flush(),
    close: () => handle.close(),
  };
}

function parseOldIndex(text: string): OldIndex | null {
  try {
    const parsed = JSON.parse(text.replace(/[\0 ]+$/, '')) as OldIndex;
    return parsed.v === 2 && Array.isArray(parsed.slots) && Array.isArray(parsed.free) ? parsed : null;
  } catch {
    return null;
  }
}

/** This browser has no files for a page, so that no capture can have any. */
export class NoCaptureFiles extends Error {}

async function originPrivateDirectory(): Promise<CaptureDirectory> {
  const storage = (navigator as unknown as { storage?: StorageManager }).storage;
  if (!storage?.getDirectory) throw new NoCaptureFiles('this browser has no origin private file system');
  try {
    return (await storage.getDirectory()) as unknown as CaptureDirectory;
  } catch (cause) {
    // What the standard has a browser say that keeps its files from this page, as a private window does.
    throw nameOf(cause) === 'SecurityError' ? new NoCaptureFiles(String(cause)) : cause;
  }
}

/**
 * For a page that got no answer about files. Any capture that was there before may have photos that
 * nobody here can see, so only one that was made on this page is opened, in memory, or deleted.
 */
export const sinkWithoutAnswers = (madeHere: (project: number) => boolean): SpillSink => ({
  write: () => 'nowhere',
  read: () => null,
  has: () => false,
  drop: () => true,
  open: (project) => (madeHere(project) ? 'ok' : 'failed'),
  remove: (project) => (madeHere(project) ? 'ok' : 'failed'),
  hasPhotosOf: (project) => (madeHere(project) ? false : null),
});

/** What `around` got for the call it is about to make. */
interface Ready {
  project: number;
  said: FilesAnswer;
  /** Null where there are no files. */
  host: SpillHost | null;
  /** The earlier version's photos and their index, where those are what is to be deleted. */
  oldPair: SyncAccessHandle[];
  unlink: boolean;
}

/** Fails with `NoCaptureFiles` where the browser has none that the core could use, or with anything else. */
export async function openCaptureFiles(options: CaptureFilesOptions = {}): Promise<CaptureFiles> {
  const sleep = options.sleep ?? ((ms: number) => new Promise<void>((done) => setTimeout(done, ms)));
  const answerMs = options.answerMs ?? ANSWER_MS;
  const answered = <T>(what: string, promise: Promise<T>, late?: (value: T) => void) =>
    within(answerMs, what, promise, late);

  const root = options.directory ?? (await answered('the file system', originPrivateDirectory()));

  const lock = async (name: string, create: boolean): Promise<SyncAccessHandle> => {
    const handle = await answered(name, root.getFileHandle(name, { create }));
    if (!handle.createSyncAccessHandle) {
      throw new NoCaptureFiles('this browser has no synchronous access handles');
    }
    return answered(name, handle.createSyncAccessHandle().catch(orHeld), letGo);
  };

  /**
   * All of `names` or none, waiting for whoever has them open. One that is to be made is made again
   * where it goes before it is locked: a tab that starts may take it for left over.
   */
  const lockAll = async (names: string[], create: boolean): Promise<SyncAccessHandle[]> => {
    const got: SyncAccessHandle[] = [];
    try {
      for (let attempt = 1; got.length < names.length; ) {
        try {
          got.push(await lock(names[got.length], create));
        } catch (cause) {
          if (!(cause instanceof Held || (create && isMissing(cause))) || attempt >= ATTEMPTS) throw cause;
          attempt += 1;
          await sleep(DELAY_MS);
        }
      }
      return got;
    } catch (cause) {
      got.forEach(letGo);
      throw cause;
    }
  };

  /** Best effort: what stays is found again at the next start of the app. */
  const unlink = async (names: string[]): Promise<void> => {
    for (const name of names) {
      try {
        await answered(name, root.removeEntry(name));
      } catch (cause) {
        // Open in another tab, which then still needs the rest of them.
        if (!isMissing(cause)) return;
      }
    }
  };

  try {
    letGo(await lock(PROBE, true));
  } catch (cause) {
    // Another tab's probe, a moment ago; or no room for one, and then deleting has to work all the more.
    if (!(cause instanceof Held || isFull(cause))) throw cause;
  }

  /** What `hasPhotosOf` answers, apart from the open project, whose files can say. */
  const hasPhotos = new Map<number, boolean | null>();
  /** Every name there is, and which projects they are of. */
  const lookAround = async () => {
    const names: string[] = [];
    await answered(
      'the directory',
      (async () => {
        for await (const name of root.keys()) names.push(name);
      })(),
    );
    const projects = new Set(
      names.flatMap((name) => {
        const project = OF_A_CAPTURE.exec(name)?.[1];
        return project === undefined ? [] : [Number(project)];
      }),
    );
    for (const project of hasPhotos.keys()) if (!projects.has(project)) hasPhotos.delete(project);
    await Promise.all(
      [...projects].map(async (project) => {
        try {
          const file = await answered('a file', root.getFileHandle(filesOf(project)[0]));
          hasPhotos.set(project, (await answered('a file', file.getFile())).size > 0);
        } catch (cause) {
          // Without its photos the rest is worth nothing.
          hasPhotos.set(project, isMissing(cause) ? false : null);
        }
      }),
    );
    return { names, projects };
  };
  const { names, projects } = await lookAround();
  /** What is said of a project that no file was found of. */
  let others: false | null = false;

  /** The number of the earlier version's pair, or null where no page could read its photos. */
  const readOld = async (): Promise<number | null> => {
    const file = await answered(OLD_INDEX, root.getFileHandle(OLD_INDEX));
    const index = parseOldIndex(
      await answered(
        OLD_INDEX,
        file.getFile().then((one) => one.text()),
      ),
    );
    return index !== null && index.slots.length > 0 ? index.g : null;
  };
  let old: number | null = null;
  // While it is, any capture that names a pair and has no photos of its own may be the one these are of.
  let oldIsSilent = false;
  if (names.includes(OLD_PHOTOS)) {
    try {
      old = await readOld();
    } catch (cause) {
      oldIsSilent = !isMissing(cause);
      if (oldIsSilent) {
        console.warn('sphanorama files: the photos of an earlier version could not be read —', String(cause));
      }
    }
  }
  /** The number of the pair each of those captures names. */
  const namesOld = new Map<number, number>();
  const sayWhoseOldIs = () => {
    for (const [project, token] of namesOld) hasPhotos.set(project, oldIsSilent ? null : token === old);
  };

  let documents: Documents;
  let current: { project: number; host: SpillHost } | null = null;
  let ready: Ready | null = null;
  /** Not in use any more, and open until the documents of their project are saved. */
  const leaving = new Map<number, SpillHost>();

  let queue: Promise<void> = Promise.resolve();
  const inTurn = <T>(task: () => Promise<T>): Promise<T> => {
    const done = queue.then(task);
    queue = done.then(
      () => {},
      () => {},
    );
    return done;
  };

  /**
   * Closes a project's files once its documents are saved. Nobody waits: a disk that takes none keeps the
   * capture locked until this page is gone, and what it had yet to save goes with it.
   */
  const letGoOf = (project: number, host: SpillHost, isGone: boolean): void => {
    leaving.set(project, host);
    void documents.saved(project).then(() =>
      inTurn(async () => {
        // Opened again since.
        if (leaving.get(project) !== host) return;
        leaving.delete(project);
        host.close();
        if (isGone) await unlink(filesOf(project));
      }),
    );
  };

  /** The old pair, locked, and what its index says. Null where it is not the one with this number any more. */
  const lockOld = async (token: number): Promise<{ pair: SyncAccessHandle[]; index: OldIndex } | null> => {
    const pair = await lockAll([OLD_PHOTOS, OLD_INDEX], false);
    let index: OldIndex | null = null;
    try {
      const bytes = new Uint8Array(pair[1].getSize());
      pair[1].read(bytes, { at: 0 });
      const found = parseOldIndex(new TextDecoder().decode(bytes));
      // A tab on the earlier version may have begun another capture in it since.
      if (found?.g === token) index = found;
    } finally {
      if (index === null) pair.forEach(letGo);
    }
    return index && { pair, index };
  };

  /**
   * Makes the old pair `project`'s own files. The photos move last and in one step, so until then a
   * tab that is killed leaves the pair as it was.
   */
  const adoptOld = async (token: number, project: number): Promise<void> => {
    const old = await lockOld(token);
    if (old === null) return;
    const [photosName, ...indexNames] = filesOf(project);
    try {
      const copies = await lockAll(indexNames, true);
      try {
        const slots = old.index.slots.map(
          ([frame, offset, length]) => [frame, offset, length, 0] as [number, number, number, number],
        );
        const free = old.index.free.flatMap(([length, offsets]) =>
          offsets.map((offset) => [offset, length] as [number, number]),
        );
        if (!copies.every((copy) => writeFirstIndex(fileOver(copy), old.index.end, slots, free))) {
          throw new Full('no room for the index of an earlier capture');
        }
      } finally {
        copies.forEach(letGo);
      }
    } finally {
      old.pair.forEach(letGo);
    }
    const photos = await answered(OLD_PHOTOS, root.getFileHandle(OLD_PHOTOS));
    if (!photos.move) throw new Error('this browser cannot rename a file');
    await answered(OLD_PHOTOS, photos.move(root, photosName).catch(orHeld));
    await unlink([OLD_INDEX]);
  };

  const prepare = async (project: number, create: boolean): Promise<Ready> => {
    const got: Ready = {
      project,
      said: 'ok',
      host: leaving.get(project) ?? null,
      oldPair: [],
      unlink: false,
    };
    if (leaving.delete(project)) return got;
    let handles: SyncAccessHandle[] = [];
    try {
      try {
        if (oldIsSilent && namesOld.has(project)) {
          old = await readOld();
          oldIsSilent = false;
          sayWhoseOldIs();
        }
        if (old !== null && namesOld.get(project) === old) {
          if (create) {
            await adoptOld(old, project);
            old = null;
          } else {
            // Deleted where it is, since its new name is longer, and a full disk has no room for that.
            got.oldPair = (await lockOld(old))?.pair ?? [];
          }
        }
      } catch (cause) {
        // Another tab has made them this capture's own, and may have those open.
        if (!isMissing(cause)) throw cause;
      }
      handles = await lockAll(filesOf(project), create);
      const [photos, a, b] = handles.map(fileOver);
      got.host = createSpillHost(photos, [a, b]);
      hasPhotos.set(project, got.host.holds());
      if (create) await documents.refresh(project);
    } catch (cause) {
      if (got.host === null) handles.forEach(letGo);
      // Deleting a capture takes no more than having its files to oneself, or finding none.
      if (!create && (handles.length > 0 || isMissing(cause))) return got;
      got.said = cause instanceof Held ? 'busy' : isFull(cause) ? 'full' : 'failed';
      console.warn(`sphanorama files: the photos of project ${project} are not available —`, String(cause));
    }
    return got;
  };

  /**
   * Deletes what is left of a project without a title, which nothing lists or opens. Another tab may be
   * making one, with the title still to be saved there. That one has the photos' file open.
   */
  const sweep = async (project: number): Promise<void> => {
    let photos: SyncAccessHandle | null = null;
    try {
      photos = await lock(filesOf(project)[0], false);
    } catch (cause) {
      if (!isMissing(cause)) return;
    }
    let isOne = true;
    try {
      await documents.refresh(project);
      isOne = documents.read(project, TITLE) !== undefined;
    } catch {
      // Not known, so it stays.
    }
    if (!isOne) documents.remove(project);
    if (photos) letGo(photos);
    if (!isOne) await unlink(filesOf(project));
  };

  /** Closes what the core did not take, and deletes what is deleted or was never used. */
  const tidy = ({ project, host, oldPair, unlink: isGone }: Ready): void => {
    oldPair.forEach(letGo);
    if (oldPair.length > 0 && isGone) old = null;
    if (host) letGoOf(project, host, isGone || host.empty());
    else if (isGone) {
      void inTurn(() =>
        unlink([...(oldPair.length > 0 ? [OLD_PHOTOS, OLD_INDEX] : []), ...filesOf(project)]),
      );
    }
  };

  const sink: SpillSink = {
    write: (frame, bytes, hash) => (current ? current.host.write(frame, bytes, hash) : null),
    read: (frame, into) => current?.host.read(frame, into) ?? null,
    has: (frame, size) => (current ? current.host.has(frame, size) : false),
    drop: (frame) => current?.host.drop(frame) ?? true,

    open(project) {
      if (current?.project === project) return 'ok';
      if (ready?.project !== project) return 'failed';
      if (ready.said !== 'ok') return ready.said;
      if (!ready.host?.readable()) return 'failed';
      if (current) {
        hasPhotos.set(current.project, current.host.holds());
        letGoOf(current.project, current.host, false);
      }
      current = { project, host: ready.host };
      ready = null;
      return 'ok';
    },

    remove(project) {
      const isOpen = current?.project === project;
      if (isOpen) ready = { project, said: 'ok', host: current!.host, oldPair: [], unlink: false };
      if (ready?.project !== project) return 'failed';
      if (ready.said !== 'ok') return ready.said;
      if (ready.host && !ready.host.clear()) {
        // Still the open one, with what is left of it.
        if (isOpen) ready = null;
        return 'failed';
      }
      try {
        // Without its index the pair is deleted at the next start, should this one end before it goes.
        ready.oldPair[1]?.truncate(0);
        ready.oldPair[1]?.flush();
      } catch {
        return 'failed';
      }
      if (isOpen) current = null;
      hasPhotos.delete(project);
      ready.unlink = true;
      return 'ok';
    },

    hasPhotosOf(project) {
      if (current?.project === project) return current.host.holds();
      const known = hasPhotos.get(project);
      return known === undefined ? others : known;
    },
  };

  return {
    sink,

    recognise(found) {
      documents = found;
      const isRead = documents.loadError() === null;
      const known = documents.projectIds();
      const pair = [OLD_PHOTOS, OLD_INDEX].filter((name) => names.includes(name));
      // Nobody can reach these. One that is open, in a tab on the version that made it, refuses.
      const gone = names
        .filter((name) => name.startsWith(OLD_PREFIX) && !pair.includes(name))
        .map((name) => [name]);
      if (isRead && old === null && !oldIsSilent) gone.push(pair);
      for (const files of gone) void unlink(files);
      // What the store did not load may still be there, and with it the project of any file here.
      if (!isRead) return;
      for (const project of new Set([...projects, ...known])) {
        if (documents.read(project, TITLE) === undefined) void sweep(project);
      }
      for (const project of known) {
        const token = Number(/^tier (\d+)$/m.exec(documents.read(project, 'session') ?? '')?.[1] ?? 0);
        const own = hasPhotos.get(project);
        if (token !== 0 && (own === undefined || own === false)) namesOld.set(project, token);
      }
      sayWhoseOldIs();
    },

    look: () =>
      inTurn(async () => {
        try {
          await lookAround();
          others = false;
          // The one it was of has made it its own.
          for (const project of namesOld.keys()) if (hasPhotos.get(project)) namesOld.delete(project);
          sayWhoseOldIs();
        } catch (cause) {
          others = null;
          console.warn('sphanorama files: which captures have photos could not be read —', String(cause));
        }
      }),

    around: (project, create, call) =>
      inTurn(async () => {
        try {
          ready = current?.project === project ? null : await prepare(project, create);
          return await call();
        } finally {
          const left = ready;
          ready = null;
          if (left) tidy(left);
        }
      }),
  };
}
