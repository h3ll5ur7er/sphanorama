/**
 * The two stores the worker opens before the module, and which calls need a capture's files.
 *
 * Apart from `worker.ts` because that file is a composition root with side effects on import, and a
 * test has to be able to reach these.
 */
import { openCaptureFiles, type CaptureFiles } from '../access/capture-files';
import { createDocumentHost, type DocumentHost } from '../access/document-host';
import { createIndexedDbStore } from '../access/indexeddb-store';
import { Reader } from './wire';

export interface Stores {
  /** Null where the browser gives this page no files: photos then stay in memory (ADR 0020). */
  files: CaptureFiles | null;
  documents: DocumentHost;
}

export interface StoreOpeners {
  files(): Promise<CaptureFiles>;
  documents(): Promise<DocumentHost>;
}

const BROWSER: StoreOpeners = {
  files: () => openCaptureFiles(),
  documents: () => createDocumentHost(createIndexedDbStore()),
};

export async function openStores(open: StoreOpeners = BROWSER): Promise<Stores> {
  let files: CaptureFiles | null = null;
  try {
    files = await open.files();
  } catch (cause) {
    console.warn('sphanorama worker: no files for photos —', String(cause));
  }
  // The files first: a file found there whose project no document names is one nobody can reach, and
  // another tab writes a project down before it makes its files.
  const documents = await open.documents();
  files?.recognise(documents);
  return { files, documents };
}

/** The calls that open or delete a capture, and whether each makes files where there are none. */
const NEEDS_FILES: Record<string, { create: boolean }> = {
  'CaptureSessionManager.begin': { create: true },
  'CaptureSessionManager.resume': { create: true },
  'ProjectManager.delete': { create: false },
};

/** Makes a call to the core, with the files of its capture ready where it needs them. */
export function callWithFiles<T>(files: CaptureFiles | null, method: string, args: Uint8Array,
                                 call: () => Promise<T>): Promise<T> {
  const needs = files && NEEDS_FILES[method];
  if (!needs) return call();
  // Every one of them names the project first.
  return files.around(new Reader(args).f64(), needs.create, call);
}
