import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, serve } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('the shell really works offline, not just registers a worker', async ({ browser }) => {
  // The previous version of this test asserted only that a registration existed, which it did —
  // against a worker whose install handler opened an empty cache. It passed for a build that
  // could not serve a single byte offline. What has to be proved is a navigation with the
  // network cut.
  const context = await browser.newContext();
  const page = await context.newPage();
  const server = await serve();
  let closed = false;
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });

    // Registration is deliberately not awaited by the app — offline support must never delay
    // first paint — so wait for the worker to take control.
    //
    // The predicate is synchronous on purpose. An async one returns a Promise, and a Promise is
    // truthy, so waitForFunction succeeds on the first poll without waiting for anything: the
    // test this replaces used that pattern, which is half of why it passed against a worker that
    // cached nothing.
    await page.waitForFunction(() => navigator.serviceWorker.controller !== null, null,
                               { timeout: 15000 });

    // The server is shut down rather than the context put in offline mode: what a user loses is
    // the origin, and a dead origin is the case the cache has to cover. It also keeps the
    // service worker in the navigation path, which network emulation does not reliably do.
    await server.close();
    closed = true;
    await page.reload();

    // The whole app, from a cold navigation with nothing to reach: the shell, the bundle, and
    // the WASM core — the entry most likely to be missing, since it is staged in after the
    // build and would not appear on a hand-written precache list.
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await expect(page.locator('#core-caps')).toContainText('SIMD');
  } finally {
    if (!closed) await server.close();
    await context.close();
  }
});

test('the service worker names every file that a start without a network needs', async ({ request }) => {
  const server = await serve();
  try {
    const source = await (await request.get(new URL('sw.js', server.appUrl).href)).text();
    // The cache is named by the built bytes, so a build that changed nothing keeps a warm one.
    expect(source).toMatch(/const CACHE = 'sphanorama-shell-[0-9a-f]{16}'/);
    const listed = (name) => JSON.parse(source.match(new RegExp(`const ${name} = (\\[[^\\]]*\\]);`))[1]);
    const names = listed('NAMED_BY_CONTENT').join('\n');
    for (const part of [/\/core\/\w+\/sphanorama-core\.js$/m, /\/core\/\w+\/sphanorama-core\.wasm$/m,
      /\/assets\/index-.*\.css$/m]) {
      expect(names).toMatch(part);
    }
    // Firefox asks the site, and not the service worker, for a script that the core's worker starts from.
    // So the page's own script has to bring that one along.
    expect(names.match(/\/assets\/.*\.js$/gm)).toEqual([expect.stringMatching(/\/index-[^/]*\.js$/)]);
    expect(listed('SAME_NAME')).toContain(new URL('index.html', server.appUrl).pathname);
  } finally {
    await server.close();
  }
});
