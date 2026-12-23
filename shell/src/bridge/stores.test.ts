import { describe, expect, it, vi } from 'vitest';
import type { CaptureFiles } from '../access/capture-files';
import type { DocumentHost } from '../access/document-host';
import type { CapturePlanSpec, NodeId, ProjectId } from '../../../contracts/ts/contracts';
import { coreFrom, type CoreRuntime } from './core';
import { callWithFiles, openStores } from './stores';

const documents = { kind: 'documents' } as unknown as DocumentHost;

describe('the stores a worker opens before the core', () => {
  it('are the files and then the documents, which say whose the files are', async () => {
    const order: string[] = [];
    const files = {
      recognise: (said: unknown) => { expect(said).toBe(documents); order.push('recognise'); },
    } as unknown as CaptureFiles;
    const stores = await openStores({
      files: async () => { order.push('files'); return files; },
      documents: async () => { order.push('documents'); return documents; },
    });
    expect(stores).toEqual({ files, documents });
    expect(order).toEqual(['files', 'documents', 'recognise']);
  });

  it('are the documents alone where the browser gives no files', async () => {
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
    try {
      const stores = await openStores({
        files: async () => { throw new Error('no origin private file system'); },
        documents: async () => documents,
      });
      expect(stores).toEqual({ files: null, documents });
      expect(warn).toHaveBeenCalledWith('sphanorama worker: no files for photos —',
                                        expect.stringContaining('no origin private'));
    } finally {
      warn.mockRestore();
    }
  });
});

describe('a call to the core', () => {
  const PROJECT = 1_876_543_210_987_654 as ProjectId;

  /** Makes a call through the generated proxies, and says which files were made ready around it. */
  const filesFor = async (make: (core: ReturnType<typeof coreFrom>) => Promise<unknown>) => {
    const asked: unknown[] = [];
    const files = {
      around: (project: number, create: boolean, call: () => Promise<unknown>) => {
        asked.push({ project, create });
        return call();
      },
    } as unknown as CaptureFiles;
    let called = 0;
    const runtime = {
      call: (method: string, args: Uint8Array) => callWithFiles(files, method, args, async () => {
        called += 1;
        return new Uint8Array(0);
      }),
    } as unknown as CoreRuntime;
    // The empty answer does not decode, which is of no interest here.
    await make(coreFrom(runtime)).catch(() => {});
    expect(called).toBe(1);
    return asked;
  };

  it('that opens or deletes a capture gets the files of that project', async () => {
    const spec = { hfovRadians: 1, vfovRadians: 1, overlap: 0.3 } as unknown as CapturePlanSpec;
    expect(await filesFor((core) => core.captureSession.begin(PROJECT, spec)))
      .toEqual([{ project: PROJECT, create: true }]);
    expect(await filesFor((core) => core.captureSession.resume(PROJECT)))
      .toEqual([{ project: PROJECT, create: true }]);
    expect(await filesFor((core) => core.project.delete(PROJECT)))
      .toEqual([{ project: PROJECT, create: false }]);
  });

  it('that does neither is made at once', async () => {
    expect(await filesFor((core) => core.project.list())).toEqual([]);
    expect(await filesFor((core) => core.captureSession.end())).toEqual([]);
    expect(await filesFor((core) => core.project.getSelection(PROJECT, 3 as NodeId))).toEqual([]);
  });

  it('that needs files is made all the same where there are none', async () => {
    const call = vi.fn(async () => 'answer');
    expect(await callWithFiles(null, 'CaptureSessionManager.begin', new Uint8Array(8), call)).toBe('answer');
  });
});
