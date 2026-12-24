// @vitest-environment node
import { cp, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { licences } from './notices.mjs';

const repo = resolve(import.meta.dirname, '..');
let root;

beforeEach(async () => {
  root = await mkdtemp(join(tmpdir(), 'notices-'));
  for (const path of ['LICENSE', 'third_party', 'cmake', 'tools/setup_emsdk.sh']) {
    await cp(join(repo, path), join(root, path), { recursive: true });
  }
});
afterEach(() => rm(root, { recursive: true }));

async function edit(path, from, to) {
  const text = await readFile(join(root, path), 'utf8');
  expect(text).toContain(from);
  await writeFile(join(root, path), text.replace(from, to));
}

describe('the notices of what ships', () => {
  it('carry our licence and that of each thing the core is linked with', async () => {
    const text = await licences(root);
    for (const holder of [
      'Sphanorama contributors',
      'Apache License',
      'Willow Garage, Inc.',
      'Edward Rosten',
      'Mark Adler',
      'Sean Barrett',
      'Emscripten authors',
      'Rich Felker',
    ]) {
      expect(text).toContain(holder);
    }
  });

  it('are refused for a version nobody has read the notices of', async () => {
    await edit('cmake/opencv.cmake', '71d3237a093b', '0123456789ab');
    await expect(licences(root)).rejects.toThrow('opencv-0123456789ab.txt');
  });

  it('are refused when a pin is no longer where it is looked for', async () => {
    await edit('cmake/stb.cmake', 'SPHANORAMA_STB_COMMIT "', 'SPHANORAMA_STB_REVISION "');
    await expect(licences(root)).rejects.toThrow('cmake/stb.cmake');
  });
});
