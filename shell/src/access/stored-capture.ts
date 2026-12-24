/**
 * A capture as it lies in the browser's storage. Each photo is a slice of the file it is in, so that
 * the whole of a sphere is never in memory.
 */
import type { ProjectId } from '../../../contracts/ts/contracts';
import { filesOf } from './capture-files';
import { createIndexedDbStore } from './indexeddb-store';
import { parseIndex } from './spill-host';

export interface StoredCapture {
  /** By what the project calls each: its title, its session, and a pick for some cells. */
  documents: Map<string, string>;
  /** By the number that the session has for the photo. */
  photos: Map<number, Blob>;
}

/** The parts of `FileSystemDirectoryHandle` this uses. */
export interface PhotoDirectory {
  getFileHandle(name: string): Promise<{ getFile(): Promise<Blob> }>;
}

export interface Stores {
  documents(): Promise<Record<string, string>>;
  directory(): Promise<PhotoDirectory>;
}

const BROWSER: Stores = {
  documents: () => createIndexedDbStore().loadAll(),
  directory: async () => (await navigator.storage.getDirectory()) as unknown as PhotoDirectory,
};

export async function readStoredCapture(
  project: ProjectId,
  stores: Stores = BROWSER,
): Promise<StoredCapture> {
  const documents = new Map<string, string>();
  for (const [key, text] of Object.entries(await stores.documents())) {
    if (key.startsWith(`${project}/`)) documents.set(key.slice(`${project}/`.length), text);
  }
  const directory = await stores.directory();
  const photos = new Map<number, Blob>();
  const [bytes, ...copies] = await Promise.all(
    filesOf(project).map(async (name) => {
      try {
        return await (await directory.getFileHandle(name)).getFile();
      } catch {
        return new Blob(); // A capture without photos has no files.
      }
    }),
  );
  // Two copies, of which one can be cut short: the whole one with the higher count is in force (ADR 0097).
  const read = await Promise.all(copies.map(async (copy) => parseIndex(await copy.text())));
  const [index] = read.filter((copy) => copy !== null).sort((a, b) => b.n - a.n);
  for (const [frame, offset, length] of index?.slots ?? []) {
    photos.set(frame, bytes.slice(offset, offset + length));
  }
  return { documents, photos };
}
