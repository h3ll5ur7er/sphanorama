/**
 * IndexedDB behind the document host. Thin, and tested in a real browser: a unit test that
 * IndexedDB stores values would be testing the browser. The exception is an open that is blocked,
 * which no browser test can arrange at this version.
 */
import type { DocumentStore } from './document-host';

const DATABASE = 'sphanorama';
const STORE = 'documents';
const VERSION = 1;

function open(): Promise<IDBDatabase> {
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(DATABASE, VERSION);
    request.onupgradeneeded = () => {
      if (!request.result.objectStoreNames.contains(STORE)) request.result.createObjectStore(STORE);
    };
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error ?? new Error('indexedDB open failed'));
    request.onblocked = () => {
      // The request stays queued and opens once the other tab goes, by when nobody is waiting: left
      // open, that connection would block the next upgrade in turn.
      request.onsuccess = () => request.result.close();
      reject(new Error('indexedDB open blocked by another tab'));
    };
  });
}

function promisify<T>(request: IDBRequest<T>): Promise<T> {
  return new Promise((resolve, reject) => {
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error ?? new Error('indexedDB request failed'));
  });
}

/**
 * Waits for the transaction to commit. A request that succeeded is not saved yet: its transaction
 * can still abort, on a quota check for one.
 */
function committed(transaction: IDBTransaction): Promise<void> {
  return new Promise((resolve, reject) => {
    transaction.oncomplete = () => resolve();
    transaction.onabort = () =>
      reject(transaction.error ?? new Error('indexedDB transaction aborted'));
    transaction.onerror = () =>
      reject(transaction.error ?? new Error('indexedDB transaction failed'));
  });
}

export function createIndexedDbStore(): DocumentStore {
  let database: Promise<IDBDatabase> | null = null;
  let lost: (reason: string) => void = () => {};
  // Opened once, and kept closed once closed: a reconnect after a clear would save the writes since
  // and say "saving" of a disk that has lost the rest (ADR 0079).
  const connection = () => (database ??= open().then((db) => {
    db.onclose = () => lost('the database was closed under the page, as a clear of site data does');
    // An upgrade waits until every open connection is gone, and this page may stay open for days.
    // `onclose` is not fired for a close the page makes itself.
    db.onversionchange = () => {
      db.close();
      lost('another tab opened a newer version of this app, or deleted the database');
    };
    return db;
  }));

  return {
    onLost(listener: (reason: string) => void): void {
      lost = listener;
    },

    async loadAll(): Promise<Record<string, string>> {
      const db = await connection();
      const transaction = db.transaction(STORE, 'readonly');
      const store = transaction.objectStore(STORE);
      const [keys, values] = await Promise.all([
        promisify(store.getAllKeys()),
        promisify(store.getAll()),
      ]);
      const out: Record<string, string> = {};
      keys.forEach((key, index) => {
        out[String(key)] = String(values[index]);
      });
      return out;
    },

    async put(key: string, value: string): Promise<void> {
      const db = await connection();
      const transaction = db.transaction(STORE, 'readwrite');
      const done = committed(transaction);
      transaction.objectStore(STORE).put(value, key);
      await done;
    },

    async remove(prefix: string): Promise<void> {
      const db = await connection();
      const transaction = db.transaction(STORE, 'readwrite');
      const done = committed(transaction);
      const store = transaction.objectStore(STORE);
      // In one transaction, so a project is never left half removed.
      for (const key of await promisify(store.getAllKeys())) {
        if (String(key).startsWith(prefix)) store.delete(key);
      }
      await done;
    },
  };
}
