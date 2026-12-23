import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, openPage, serve, untilReady } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('the shell really works offline, not just registers a worker', async ({ browser }) => {
  // That a service worker is registered says nothing: one that keeps no files is registered too. So the app
  // is opened with no server there.
  const context = await browser.newContext();
  const page = await context.newPage();
  const server = await serve();
  let closed = false;
  try {
    await openPage(page, server);

    // The app does not wait for its service worker, so this does. The condition is not `async`: a promise
    // is truthy, and the wait would end at once.
    await page.waitForFunction(() => navigator.serviceWorker.controller !== null, null,
                               { timeout: 15000 });

    // The server is closed, and the browser not put offline: under network emulation a service worker is
    // not always asked for the page.
    await server.close();
    closed = true;
    await page.reload();

    // The page, its bundle and the WebAssembly core, which is put in after the bundle is built and would be
    // the first to be missing.
    await untilReady(page);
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
