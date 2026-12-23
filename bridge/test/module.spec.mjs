// Runs the shipped WASM module in a real browser, served the way GitHub Pages serves it.
//
// This is the only honest test of a `-sENVIRONMENT=web,worker` artifact: node cannot load it, and
// building a node-flavoured variant would mean testing something other than what ships.
import { test, expect } from '@playwright/test';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

import { startServer } from '../../tools/static_server.mjs';

const here = dirname(fileURLToPath(import.meta.url));
const build = resolve(here, '../../build/wasm-release/bridge');

async function load(page) {
  const server = await startServer({ roots: [build, here] });
  try {
    await page.goto(`${server.origin}/harness.html`);
    await page.waitForFunction(() => window.sphanorama !== undefined, null, { timeout: 15000 });
    return await page.evaluate(() => ({
      ready: window.sphanorama.ready,
      error: window.sphanorama.error ?? null,
      probe: window.sphanorama.ready ? window.sphanorama.probe(8, false) : null,
    }));
  } finally {
    await server.close();
  }
}

test('the module loads without the headers GitHub Pages cannot send', async ({ page }) => {
  const { ready, error } = await load(page);
  expect(error).toBeNull();
  expect(ready).toBe(true);
});

test('the module never claims threads it does not have', async ({ page }) => {
  const { probe } = await load(page);
  expect(probe.threads).toBe(false);
  expect(probe.sharedMemory).toBe(false);
  expect(probe.hardwareConcurrency).toBe(0);
});

test('the module has SIMD compiled in', async ({ page }) => {
  // Losing `-msimd128` would halve the throughput with nothing failing to announce it.
  const { probe } = await load(page);
  expect(probe.simd).toBe(true);
});
