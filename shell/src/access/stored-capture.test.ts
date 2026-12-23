import { expect, it } from 'vitest';
import type { ProjectId } from '../../../contracts/ts/contracts';
import { readStoredCapture, type PhotoDirectory } from './stored-capture';

const MINE = 7 as ProjectId;
const SESSION = 'sphanorama-session 3\nsession 1 9\ntier 42\n';

function directoryOf(files: Record<string, string>): PhotoDirectory {
  return {
    async* keys() { yield* Object.keys(files); },
    getFileHandle: async (name) => ({ getFile: async () => new Blob([files[name]]) }),
  };
}

const read = (documents: Record<string, string>, files: Record<string, string>) =>
  readStoredCapture(MINE, { documents: async () => documents, directory: async () => directoryOf(files) });

it('finds the documents of the project and the photos its session names', async () => {
  const { documents, photos } = await read(
    { '7/title': 'today', '7/session': SESSION, '7/selection/3': '11', '70/title': 'another' },
    {
      other: 'zzzz', 'other.index': JSON.stringify({ g: 41, slots: [[2, 0, 4]] }),
      broken: '', 'broken.index': '{"g":42,"sl',
      // Written over a longer one, with spaces to its end.
      mine: 'aaabbbccc', 'mine.index': `${JSON.stringify({ g: 42, slots: [[1, 6, 3], [5, 0, 3]] })}   `,
    });
  expect(Object.fromEntries(documents))
    .toEqual({ title: 'today', session: SESSION, 'selection/3': '11' });
  const found = await Promise.all([...photos].map(async ([frame, photo]) => [frame, await photo.text()]));
  expect(found).toEqual([[1, 'ccc'], [5, 'aaa']]);
});

it('finds no photos where the session names no file of them', async () => {
  const files = { mine: 'aaa', 'mine.index': JSON.stringify({ g: 0, slots: [[1, 0, 3]] }) };
  for (const session of [{}, { '7/session': SESSION.replace('42', '0') }]) {
    expect((await read({ '7/title': 'today', ...session } as Record<string, string>, files)).photos.size)
      .toBe(0);
  }
});
