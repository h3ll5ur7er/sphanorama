import { expect, it } from 'vitest';
import type { ProjectId } from '../../../contracts/ts/contracts';
import { createSpillHost, type SpillFile } from './spill-host';
import { readStoredCapture } from './stored-capture';

const MINE = 7 as ProjectId;

/** A file in memory, and what is in it. */
function memoryFile(): SpillFile & { bytes(): Uint8Array<ArrayBuffer> } {
  let held = new Uint8Array(0);
  const resize = (size: number) => {
    const was = held;
    held = new Uint8Array(size);
    held.set(was.subarray(0, size));
  };
  return {
    write(bytes, at) {
      resize(Math.max(held.length, at + bytes.length));
      held.set(bytes, at);
      return bytes.length;
    },
    read(into, at) {
      const part = held.subarray(at, at + into.length);
      into.set(part);
      return part.length;
    },
    truncate: resize,
    size: () => held.length,
    flush() {},
    close() {},
    bytes: () => held,
  };
}

/** The files of one capture, as the worker writes them. */
function filesWith(name: string, photos: [frame: number, text: string][]) {
  const [bytes, a, b] = [memoryFile(), memoryFile(), memoryFile()];
  const host = createSpillHost(bytes, [a, b]);
  for (const [frame, text] of photos) host.write(frame, new TextEncoder().encode(text), 0);
  return { [name]: bytes.bytes(), [`${name}.index-a`]: a.bytes(), [`${name}.index-b`]: b.bytes() };
}

async function read(documents: Record<string, string>, files: Record<string, Uint8Array<ArrayBuffer>>) {
  const stored = await readStoredCapture(MINE, {
    documents: async () => documents,
    directory: async () => ({
      async getFileHandle(name) {
        if (!(name in files)) throw new DOMException('no such file', 'NotFoundError');
        return { getFile: async () => new Blob([files[name]]) };
      },
    }),
  });
  const photos = await Promise.all([...stored.photos].map(async ([frame, one]) => [frame, await one.text()]));
  return { documents: Object.fromEntries(stored.documents), photos: Object.fromEntries(photos) };
}

it('finds the documents and the photos of the project, and of no other', async () => {
  const { documents, photos } = await read(
    { '7/title': 'today', '7/session': 'text', '7/selection/3': '11', '70/title': 'another' },
    {
      ...filesWith('sphanorama-capture-7', [
        [1, 'ccc'],
        [5, 'aaa'],
        [6, 'bbb'],
      ]),
      ...filesWith('sphanorama-capture-70', [[2, 'zzz']]),
    },
  );
  expect(documents).toEqual({ title: 'today', session: 'text', 'selection/3': '11' });
  expect(photos).toEqual({ 1: 'ccc', 5: 'aaa', 6: 'bbb' });
});

it('reads the copy of the index that is whole where the newer one is cut short', async () => {
  const name = 'sphanorama-capture-7';
  const files = filesWith(name, [
    [1, 'ccc'],
    [5, 'aaa'],
    [6, 'bbb'],
  ]);
  // The third photo went into the copy that the first did.
  files[`${name}.index-b`] = files[`${name}.index-b`].slice(0, 40);
  expect((await read({}, files)).photos).toEqual({ 1: 'ccc', 5: 'aaa' });
});

it('finds no photos of a capture without files', async () => {
  expect((await read({ '7/title': 'today' }, {})).photos).toEqual({});
});
