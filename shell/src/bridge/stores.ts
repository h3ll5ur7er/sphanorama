/**
 * The two stores the worker opens before the module, and what each call to it needs of them.
 *
 * Apart from `worker.ts` because that file is a composition root with side effects on import, and a
 * test has to be able to reach these.
 */
import {
  NoCaptureFiles, openCaptureFiles, sinkWithoutAnswers, type CaptureFiles, type SpillSink,
} from '../access/capture-files';
import { createDocumentHost, type DocumentHost } from '../access/document-host';
import { createIndexedDbStore } from '../access/indexeddb-store';
import { Reader } from './wire';

export interface Stores {
  /** Null where the browser gives this page no files: photos then stay in memory (ADR 0020). */
  files: CaptureFiles | null;
  /** What the core asks about photos on the device. Null where there can be none. */
  sink: SpillSink | null;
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
  let canHaveFiles = true;
  try {
    files = await open.files();
  } catch (cause) {
    canHaveFiles = !(cause instanceof NoCaptureFiles);
    console.warn('sphanorama worker: no files for photos —', String(cause));
  }
  // The files first: another tab gives a project its title before it makes the files, so one whose files are
  // found here and whose title is not is left over, or its title is still to be saved there.
  const documents = await open.documents();
  files?.recognise(documents);
  const sink = files?.sink ?? (canHaveFiles ? sinkWithoutAnswers(documents.madeHere) : null);
  return { files, sink, documents };
}

/** The calls that open or delete a capture, and whether each makes files where there are none. */
const NEEDS_FILES: Record<string, { create: boolean }> = {
  'CaptureSessionManager.begin': { create: true },
  'CaptureSessionManager.resume': { create: true },
  'ProjectManager.delete': { create: false },
};

/** Reads again what other tabs may have written, for a list that is looked at now. */
async function lookAgain({ documents, files }: Stores): Promise<void> {
  try {
    await documents.refresh();
  } catch (cause) {
    console.warn('sphanorama worker: the list is as old as the last look —', String(cause));
  }
  // After the documents, since a photo is stored before a document names it.
  await files?.look();
}

/** Makes a call to the core, with what it needs from the stores ready. */
export async function callWithStores<T>(stores: Stores, method: string, args: Uint8Array,
                                        call: () => Promise<T>): Promise<T> {
  if (method === 'ProjectManager.list') await lookAgain(stores);
  const needs = stores.files && NEEDS_FILES[method];
  if (!needs) return call();
  // Every one of them names the project first.
  return stores.files!.around(new Reader(args).f64(), needs.create, call);
}
