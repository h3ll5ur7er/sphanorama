/**
 * A capture as it lies in the browser's storage. Each photo is a slice of the file it is in, so that
 * the whole of a sphere is never in memory.
 */
import type { ProjectId } from '../../../contracts/ts/contracts';
import { createIndexedDbStore } from './indexeddb-store';

export interface StoredCapture {
  /** By what the project calls each: its title, its session, and a pick for some cells. */
  documents: Map<string, string>;
  /** By the number that the session has for the photo. */
  photos: Map<number, Blob>;
}

/** The parts of `FileSystemDirectoryHandle` this uses. */
export interface PhotoDirectory {
  keys(): AsyncIterable<string>;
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

/** What `spill-host.ts` writes beside a file of photos: whose they are, and where each one is. */
const INDEX = '.index';
interface PhotoIndex { g: number; slots: [frame: number, offset: number, length: number][] }

export async function readStoredCapture(
  project: ProjectId, stores: Stores = BROWSER): Promise<StoredCapture> {
  const documents = new Map<string, string>();
  for (const [key, text] of Object.entries(await stores.documents())) {
    if (key.startsWith(`${project}/`)) documents.set(key.slice(`${project}/`.length), text);
  }
  const photos = new Map<number, Blob>();
  const files = Number(/^tier (\d+)$/m.exec(documents.get('session') ?? '')?.[1] ?? 0);
  if (files === 0) return { documents, photos };

  const directory = await stores.directory();
  const file = async (name: string) => (await directory.getFileHandle(name)).getFile();
  for await (const name of directory.keys()) {
    if (!name.endsWith(INDEX)) continue;
    let index: PhotoIndex;
    try {
      index = JSON.parse(await (await file(name)).text()) as PhotoIndex;
    } catch {
      continue;  // Cut short, as a full disk leaves one. It names no photo.
    }
    if (index.g !== files) continue;
    const bytes = await file(name.slice(0, -INDEX.length));
    for (const [frame, offset, length] of index.slots) {
      photos.set(frame, bytes.slice(offset, offset + length));
    }
  }
  return { documents, photos };
}
