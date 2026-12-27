import { expect, it } from 'vitest';
import { chosenPhotos, pixelsOf, smallCopy } from './small-copy';

/** A photo's line of a session, as `core/src/utilities/session_document.cpp` writes one. */
const candidate = (id: number, cell: number, frame: number, { confidence = 1, width = 4, height = 2 } = {}) =>
  `candidate ${id} ${cell} ${frame} ${frame} 1 ${width} ${height} ${width * 4} 9 0 9 1 0 0 0 0 0 0 ${confidence} 0 7 8 1 0 0 0`;

const session = (...lines: string[]) =>
  new Map([
    ['title', 'today'],
    ['session', ['sphanorama-session 6', ...lines, ''].join('\n')],
  ]);

const all = { has: () => true };

it('takes the photo of each cell that a build takes: the first that was measured', () => {
  const documents = session(
    candidate(1, 5, 11, { confidence: 0 }),
    candidate(2, 5, 12),
    candidate(3, 5, 13),
    candidate(4, 6, 14, { confidence: 0 }),
  );
  expect([...chosenPhotos(documents, all).keys()]).toEqual([12, 14]);
});

it('takes the one that was picked for a cell, while the cell still has it', () => {
  const documents = session(candidate(1, 5, 11), candidate(2, 5, 12), candidate(3, 6, 13));
  documents.set('selection/5', '2');
  documents.set('selection/6', '99');
  expect([...chosenPhotos(documents, all).keys()]).toEqual([12, 13]);
});

it('takes the next best where the disk lost the best, as a capture that is opened again does', () => {
  const documents = session(candidate(1, 5, 11), candidate(2, 5, 12), candidate(3, 6, 13));
  documents.set('selection/5', '1');
  expect([...chosenPhotos(documents, new Set([12])).keys()]).toEqual([12]);
});

it('reads the colours of a photo as it is stored, and as an earlier version stored it', () => {
  // Two by two pixels of red beside two by two of white: brightness, then a blue and a red difference for
  // each four.
  const stored = new Uint8Array([76, 76, 255, 255, 76, 76, 255, 255, 85, 255, 128, 128]);
  const pixels = pixelsOf(stored, { width: 4, height: 2 });
  const near = (at: number) => Array.from(pixels.slice(at * 4, at * 4 + 4));
  expect(near(0).map((level) => Math.round(level / 5) * 5)).toEqual([255, 0, 0, 255]);
  expect(near(3)).toEqual([255, 255, 255, 255]);

  // Three pixels wide, its rows of colour are as long as those of four.
  const odd = new Uint8Array([76, 76, 255, 76, 76, 255, 76, 76, 255, 85, 255, 128, 128, 85, 255, 128, 128]);
  const uneven = pixelsOf(odd, { width: 3, height: 3 });
  for (const row of [0, 1, 2]) {
    expect(
      Array.from(uneven.slice(row * 12, row * 12 + 3)).map((level) => Math.round(level / 5) * 5),
    ).toEqual([255, 0, 0]);
    expect(Array.from(uneven.slice(row * 12 + 8, row * 12 + 11))).toEqual([255, 255, 255]);
  }

  const plain = new Uint8Array(4 * 2 * 4).fill(9);
  expect(Array.from(pixelsOf(plain, { width: 4, height: 2 }))).toEqual(Array.from(plain));
});

it('keeps the documents as they are, and one small picture a cell', async () => {
  const documents = session(candidate(1, 5, 11), candidate(2, 5, 12), candidate(3, 6, 13));
  const photo = new Blob([new Uint8Array(12)]);
  const copy = await smallCopy(
    // Of the last cell the disk had no room for the photo.
    {
      documents,
      photos: new Map([
        [11, photo],
        [12, photo],
      ]),
    },
    async (pixels, { width, height }) => new Blob([`${width}x${height} of ${pixels.length}`]),
  );
  expect(copy.documents).toBe(documents);
  expect([...copy.photos.keys()]).toEqual(['11.jpg']);
  expect(await copy.photos.get('11.jpg')?.text()).toBe('4x2 of 32');
});
