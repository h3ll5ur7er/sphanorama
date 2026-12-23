import { execFile } from 'node:child_process';
import { cp, mkdir, mkdtemp, readFile, readdir, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { promisify } from 'node:util';

import { afterEach, beforeEach, describe, expect, it } from 'vitest';

// A checkout with a core built in it, throwaway.
let root;

beforeEach(async () => {
  root = await mkdtemp(join(tmpdir(), 'stage-core-'));
  await mkdir(join(root, 'tools'));
  await cp(resolve(import.meta.dirname, 'stage_core.mjs'), join(root, 'tools/stage_core.mjs'));
  await mkdir(join(root, 'build/wasm-release/bridge'), { recursive: true });
});

afterEach(async () => { await rm(root, { recursive: true }); });

const staged = 'shell/public/core';

/** Stages a core made of these two files, and answers the names of all that is staged then. */
async function stage(glue, module) {
  const build = join(root, 'build/wasm-release/bridge');
  await writeFile(join(build, 'sphanorama-core.js'), glue);
  await writeFile(join(build, 'sphanorama-core.wasm'), module);
  await promisify(execFile)(process.execPath, [join(root, 'tools/stage_core.mjs')]);
  return readdir(join(root, staged));
}

describe('staging the core', () => {
  it('names it by its content, both files under one name', async () => {
    const [first] = await stage('glue', 'module');
    expect(first).toMatch(/^[0-9a-f]{16}$/);
    expect(await readFile(join(root, staged, first, 'sphanorama-core.js'), 'utf8')).toBe('glue');
    expect(await readFile(join(root, staged, first, 'sphanorama-core.wasm'), 'utf8')).toBe('module');

    expect(await stage('glue', 'another module')).not.toContain(first);
    expect(await stage('other glue', 'module')).not.toContain(first);
    expect(await stage('glue', 'module')).toEqual([first]);
  });

  it('refuses one that says when or on which kernel it was built, since each build would have a new name',
    async () => {
      await expect(stage('glue', '    Timestamp:                   2026-12-23T05:38:36Z\n'))
        .rejects.toThrow(/Timestamp: +2026/);
      await expect(stage('glue', '    Host:                        Linux 7.0.0-1020-azure x86_64\n'))
        .rejects.toThrow(/Host: +Linux 7/);
      expect(await stage('glue', '    Host:                        Linux x86_64\n')).toHaveLength(1);
    });

  it('leaves no earlier core beside the new one, which would ship with it', async () => {
    await stage('glue', 'module');
    expect(await stage('glue', 'another module')).toHaveLength(1);
  });
});
