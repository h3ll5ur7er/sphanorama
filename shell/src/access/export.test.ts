// The page's half of the export port: which way a file goes, and what is made of a browser that will not
// share it.
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';

import { canShareFiles, createHandOver } from './export';
import { createExportHost, type ExportedFile } from './export-host';

const saved: { name: string; file: Blob }[] = [];

beforeEach(() => {
  saved.length = 0;
  let last: Blob;
  vi.spyOn(URL, 'createObjectURL').mockImplementation((file) => {
    last = file as Blob;
    return 'blob:it';
  });
  vi.spyOn(HTMLAnchorElement.prototype, 'click').mockImplementation(function (this: HTMLAnchorElement) {
    expect(this.href).toBe('blob:it');
    saved.push({ name: this.download, file: last });
  });
});
afterEach(() => {
  vi.restoreAllMocks();
});

const written = (share: boolean): ExportedFile => ({
  name: 'sphere-2026-12-23-1435.jpg',
  type: 'image/jpeg',
  share,
  bytes: new Uint8Array([1, 2, 3]),
});

const refusal = (name: string) => Object.assign(new Error(name), { name });

describe('handing a file over', () => {
  it('saves one that the core did not mean to share, whatever the browser could do', async () => {
    const share = vi.fn();
    expect(await createHandOver(written(false), { share })()).toBe('saved');
    expect(share).not.toHaveBeenCalled();
    expect(saved.map(({ name }) => name)).toEqual(['sphere-2026-12-23-1435.jpg']);
    expect([...new Uint8Array(await saved[0].file.arrayBuffer())]).toEqual([1, 2, 3]);
    expect(saved[0].file.type).toBe('image/jpeg');
  });

  it('shares one as a file, inside the press that asked', async () => {
    const share = vi.fn(async (_data?: ShareData) => {});
    const became = createHandOver(written(true), { share })();
    // Not a moment later: the browser counts from the press.
    expect(share).toHaveBeenCalledTimes(1);
    expect(await became).toBe('shared');
    const [{ files, ...rest }] = share.mock.calls[0] as [ShareData];
    expect(files!.map(({ name, type, size }) => [name, type, size])).toEqual([
      ['sphere-2026-12-23-1435.jpg', 'image/jpeg', 3],
    ]);
    expect(rest).toEqual({});
    expect(saved).toEqual([]);
  });

  it('leaves a share that was cancelled at that', async () => {
    const share = vi.fn(async () => {
      throw refusal('AbortError');
    });
    expect(await createHandOver(written(true), { share })()).toBe('cancelled');
    expect(saved).toEqual([]);
  });

  it('asks for another press once, and then saves', async () => {
    // A press that is too old and a browser that never allows it say the same thing.
    vi.spyOn(console, 'error').mockImplementation(() => {});
    const share = vi.fn(async () => {
      throw refusal('NotAllowedError');
    });
    const handOver = createHandOver(written(true), { share });
    expect(await handOver()).toBe('late');
    expect(saved).toEqual([]);
    expect(await handOver()).toBe('saved');
    expect(saved).toHaveLength(1);
  });

  it('saves where a share fails in any other way', async () => {
    // One that is still open refuses the next, and some browsers never close it.
    const said = vi.spyOn(console, 'error').mockImplementation(() => {});
    const share = vi.fn(async () => {
      throw refusal('InvalidStateError');
    });
    expect(await createHandOver(written(true), { share })()).toBe('saved');
    expect(saved).toHaveLength(1);
    expect(said).toHaveBeenCalled();
  });
});

describe('whether a browser shares files', () => {
  it('is what it says about a picture', () => {
    const share = async () => {};
    const asked: ShareData[] = [];
    const yes = {
      share,
      canShare: (data?: ShareData) => {
        asked.push(data!);
        return true;
      },
    };
    expect(canShareFiles(yes)).toBe(true);
    expect(asked[0].files![0].type).toBe('image/jpeg');
    expect(canShareFiles({ share, canShare: () => false })).toBe(false);
    expect(
      canShareFiles({
        share,
        canShare: () => {
          throw new TypeError('no files');
        },
      }),
    ).toBe(false);
    expect(canShareFiles({ share }), 'one that shares links only').toBe(false);
    expect(canShareFiles({})).toBe(false);
  });
});

describe("the worker's half", () => {
  it('shares nothing until the page has said that it can', () => {
    const host = createExportHost(() => {});
    expect(host.canShare()).toBe(false);
    host.setCanShare(true);
    expect(host.canShare()).toBe(true);
  });
});
