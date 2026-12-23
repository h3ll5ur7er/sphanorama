import { execFile } from 'node:child_process';
import { cp, mkdir, mkdtemp, readFile, rm, stat, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { promisify } from 'node:util';

import { afterEach, beforeEach, describe, expect, it } from 'vitest';

const run = promisify(execFile);
const script = resolve(import.meta.dirname, 'fetch_core.mjs');

// A site to download from and a checkout to download into, both throwaway.
let root;
let server;
let site;
let served;

beforeEach(async () => {
  root = await mkdtemp(join(tmpdir(), 'fetch-core-'));
  await mkdir(join(root, 'tools'));
  await cp(script, join(root, 'tools/fetch_core.mjs'));
  served = {
    '/app/': '<link rel="modulepreload" id="core-module" href="/app/core/0123abcd/sphanorama-core.js">',
    '/app/core/0123abcd/sphanorama-core.js': 'glue',
    '/app/core/0123abcd/sphanorama-core.wasm': 'module',
  };
  server = createServer((request, response) => {
    const body = served[request.url];
    response.writeHead(body === undefined ? 404 : 200).end(body);
  });
  await new Promise((listening) => { server.listen(0, '127.0.0.1', listening); });
  site = `http://127.0.0.1:${server.address().port}/app/`;
});

afterEach(async () => {
  await new Promise((closed) => { server.close(closed); });
  await rm(root, { recursive: true });
});

const fetchCore = () => run(process.execPath, [join(root, 'tools/fetch_core.mjs')],
                            { env: { ...process.env, SPHANORAMA_SITE: site } });
const bridge = (name) => join(root, 'build/wasm-release/bridge', name);

describe('fetching the deployed core', () => {
  it('puts both halves where stage_core.mjs looks for a build', async () => {
    await fetchCore();

    expect(await readFile(bridge('sphanorama-core.js'), 'utf8')).toBe('glue');
    expect(await readFile(bridge('sphanorama-core.wasm'), 'utf8')).toBe('module');
  });

  it('writes neither half when one is missing from the site', async () => {
    delete served['/app/core/0123abcd/sphanorama-core.wasm'];

    await expect(fetchCore()).rejects.toThrow(/sphanorama-core\.wasm.*404/s);
    await expect(stat(bridge('sphanorama-core.js'))).rejects.toThrow(/ENOENT/);
  });

  it('says so when the page names no core', async () => {
    served['/app/'] = '<title>Something else</title>';

    await expect(fetchCore()).rejects.toThrow(/names no core/);
  });

  // Ninja would take the newer file for its own output and never link the local sources again.
  it('leaves a core built here alone', async () => {
    await mkdir(join(root, 'build/wasm-release/bridge'), { recursive: true });
    await writeFile(join(root, 'build/wasm-release/CMakeCache.txt'), '');
    await writeFile(bridge('sphanorama-core.js'), 'built here');

    await expect(fetchCore()).rejects.toThrow(/built here/);
    expect(await readFile(bridge('sphanorama-core.js'), 'utf8')).toBe('built here');
  });
});
