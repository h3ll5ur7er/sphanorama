import { describe, expect, it, vi } from 'vitest';
import { NoCaptureFiles, type CaptureFiles } from '../access/capture-files';
import type { DocumentHost } from '../access/document-host';
import type { CapturePlanSpec, NodeId, ProjectId } from '../../../contracts/ts/contracts';
import { coreFrom, type CoreRuntime } from './core';
import { callWithStores, openStores, type Stores } from './stores';

const documents = { madeHere: () => false } as unknown as DocumentHost;

describe('the stores a worker opens before the core', () => {
  it('are the files and then the documents, which say whose the files are', async () => {
    const order: string[] = [];
    const files = {
      sink: {},
      recognise: (said: unknown) => {
        expect(said).toBe(documents);
        order.push('recognise');
      },
    } as unknown as CaptureFiles;
    const stores = await openStores({
      files: async () => {
        order.push('files');
        return files;
      },
      documents: async () => {
        order.push('documents');
        return documents;
      },
    });
    expect(stores).toEqual({ files, sink: files.sink, documents });
    expect(order).toEqual(['files', 'documents', 'recognise']);
  });

  const withoutFiles = async (cause: Error) => {
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
    try {
      const stores = await openStores({
        files: async () => {
          throw cause;
        },
        documents: async () => documents,
      });
      expect(warn).toHaveBeenCalledWith(
        'sphanorama worker: no files for photos —',
        expect.stringContaining(cause.message),
      );
      return stores;
    } finally {
      warn.mockRestore();
    }
  };

  it('are the documents alone where the browser has no files', async () => {
    expect(await withoutFiles(new NoCaptureFiles('no origin private file system'))).toEqual({
      files: null,
      sink: null,
      documents,
    });
  });

  it('do not say that photos are gone where the browser did not answer', async () => {
    const stores = await withoutFiles(new Error('did not answer in 5 seconds'));
    expect(stores.files).toBeNull();
    expect(stores.sink?.hasPhotosOf(7)).toBeNull();
  });
});

describe('a call to the core', () => {
  const PROJECT = 1_876_543_210_987_654 as ProjectId;

  /** Makes a call through the generated proxies, and says what was asked of the stores, and when. */
  const askedFor = async (
    make: (core: ReturnType<typeof coreFrom>) => Promise<unknown>,
    refresh = async () => {},
  ) => {
    const asked: unknown[] = [];
    const stores = {
      files: {
        around: (project: number, create: boolean, call: () => Promise<unknown>) => {
          asked.push({ project, create });
          return call();
        },
        look: async () => {
          asked.push('look');
        },
      },
      documents: {
        refresh: () => {
          asked.push('refresh');
          return refresh();
        },
      },
    } as unknown as Stores;
    const runtime = {
      call: (method: string, args: Uint8Array) =>
        callWithStores(stores, method, args, async () => {
          asked.push('call');
          return new Uint8Array(0);
        }),
    } as unknown as CoreRuntime;
    // The empty answer does not decode, which is of no interest here.
    await make(coreFrom(runtime)).catch(() => {});
    return asked;
  };

  it('that opens or deletes a capture gets the files of that project', async () => {
    const spec = { hfovRadians: 1, vfovRadians: 1, overlap: 0.3 } as unknown as CapturePlanSpec;
    expect(await askedFor((core) => core.captureSession.begin(PROJECT, spec))).toEqual([
      { project: PROJECT, create: true },
      'call',
    ]);
    expect(await askedFor((core) => core.captureSession.resume(PROJECT))).toEqual([
      { project: PROJECT, create: true },
      'call',
    ]);
    expect(await askedFor((core) => core.project.delete(PROJECT))).toEqual([
      { project: PROJECT, create: false },
      'call',
    ]);
  });

  it('that does neither is made at once', async () => {
    expect(await askedFor((core) => core.captureSession.end())).toEqual(['call']);
    expect(await askedFor((core) => core.project.getSelection(PROJECT, 3 as NodeId))).toEqual(['call']);
  });

  it('for the list looks again at what other tabs have done: a photo is there before its document', async () => {
    expect(await askedFor((core) => core.project.list())).toEqual(['refresh', 'look', 'call']);
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
    try {
      expect(
        await askedFor(
          (core) => core.project.list(),
          async () => {
            throw new Error('closed');
          },
        ),
      ).toEqual(['refresh', 'look', 'call']);
      expect(warn).toHaveBeenCalledWith(expect.any(String), expect.stringContaining('closed'));
    } finally {
      warn.mockRestore();
    }
  });

  it('that needs files is made all the same where there are none', async () => {
    const stores = { files: null, documents: { refresh: async () => {} } } as unknown as Stores;
    for (const method of ['CaptureSessionManager.begin', 'ProjectManager.list']) {
      const call = vi.fn(async () => 'answer');
      expect(await callWithStores(stores, method, new Uint8Array(8), call)).toBe('answer');
      expect(call).toHaveBeenCalledOnce();
    }
  });
});
