import { afterEach, expect, it, vi } from 'vitest';
import type { ProjectId } from '../../../../contracts/ts/contracts';
import { saveRecording, tar } from './recording';

afterEach(() => {
  vi.restoreAllMocks();
});

/** What is in an archive, read as `tar` reads it. The browser tests give one to the program itself. */
async function unpack(archive: Blob): Promise<[name: string, text: string][]> {
  const text = await archive.text();
  const found: [string, string][] = [];
  let at = 0;
  for (; text[at] !== '\0'; at += 512) {
    const size = parseInt(text.slice(at + 124, at + 135), 8);
    expect(text.slice(at + 257, at + 265).split('\0')).toEqual(['ustar', '00']);
    found.push([text.slice(at, text.indexOf('\0', at)), text.slice(at + 512, at + 512 + size)]);
    at += Math.ceil(size / 512) * 512;
  }
  expect(text.slice(at)).toBe('\0'.repeat(1024));
  return found;
}

it('is an archive in blocks, whatever the length of what is in it', async () => {
  const texts = ['', 'a', 'b'.repeat(511), 'c'.repeat(512), 'd'.repeat(513)];
  expect(await unpack(tar(texts.map((text) => [`f/${text.length}`, new Blob([text])] as const)))).toEqual(
    texts.map((text) => [`f/${text.length}`, text]),
  );
});

it('downloads the documents and the photos under one name for each capture', async () => {
  const made: Blob[] = [];
  vi.spyOn(URL, 'createObjectURL').mockImplementation((file) => {
    made.push(file as Blob);
    return 'blob:made';
  });
  const pressed: string[] = [];
  vi.spyOn(HTMLAnchorElement.prototype, 'click').mockImplementation(function press(this: HTMLAnchorElement) {
    pressed.push(`${this.href} ${this.download}`);
  });
  const said = saveRecording(7 as ProjectId, {
    documents: new Map([
      ['title', 'today'],
      ['selection/3', '11'],
    ]),
    photos: new Map([[12, new Blob(['pixels'])]]),
  });
  expect(pressed).toEqual(['blob:made sphanorama-7.tar']);
  expect(said).toContain('1 photo');
  expect(await unpack(made[0])).toEqual([
    ['documents/title', 'today'],
    ['documents/selection/3', '11'],
    ['photos/12', 'pixels'],
  ]);
});

it('says that there is nothing to save, and saves nothing', () => {
  const press = vi.spyOn(HTMLAnchorElement.prototype, 'click').mockImplementation(() => {});
  expect(saveRecording(7 as ProjectId, { documents: new Map(), photos: new Map() })).toMatch(/no photos/);
  expect(press).not.toHaveBeenCalled();
});
