// What a visit downloads, and what a deploy changes for somebody who has the app already.
import { expect } from '@playwright/test';
import { execFile } from 'node:child_process';
import { appendFile, cp, mkdtemp, readFile, readdir, rename, rm, writeFile } from 'node:fs/promises';
import { existsSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { promisify } from 'node:util';

import { startServer } from '../../tools/static_server.mjs';
import {
  basePath, dist, openPage, photosReadBack, reload, repoRoot, shootACell, startCapturing,
  test as onAPhone, untilSaved,
} from './support.mjs';

onAPhone.skip(!existsSync(dist), 'run: npm run build');

/** The built app on a site of its own, which the test deploys to. */
const test = onAPhone.extend({
  site: async ({}, use) => {
    const root = await mkdtemp(join(tmpdir(), 'site-'));
    const server = await startServer({ roots: [root], basePath });
    let deploys = 0;

    /**
     * Puts the app there again, as another commit would: with a page of its own, and if asked with a core
     * of its own. Pages takes everything away that the last deploy had. Answers where the core is.
     */
    const deploy = async ({ newCore = false } = {}) => {
      deploys += 1;
      await rm(root, { recursive: true });
      await cp(dist, root, { recursive: true });
      const page = join(root, 'index.html');
      let html = (await readFile(page, 'utf8')).replace('<html', `<html data-deploy="${deploys}"`);
      let [core] = await readdir(join(root, 'core'));
      if (newCore) {
        const renamed = `${deploys}`.padStart(core.length, '0');
        await rename(join(root, 'core', core), join(root, 'core', renamed));
        await appendFile(join(root, 'core', renamed, 'sphanorama-core.js'), `// ${deploys}\n`);
        html = html.replaceAll(core, renamed);
        core = renamed;
      }
      await writeFile(page, html);
      await cp(resolve(repoRoot, 'shell/public/sw.js'), join(root, 'sw.js'));
      await promisify(execFile)(process.execPath, [resolve(repoRoot, 'tools/build_sw.mjs'), root]);
      return core;
    };

    await deploy();
    await use({ ...server, root, deploy });
    await server.close();
    await rm(root, { recursive: true });
  },
});

const caches = (page) => page.evaluate(() => window.caches.keys());

/** Waits until the newest deploy's service worker is in charge of the page. The next launch opens its app. */
async function untilUpdated(page, before = []) {
  await page.evaluate(async () => {
    await (await navigator.serviceWorker.ready).update();
  });
  await expect.poll(async () => !before.includes((await caches(page)).at(-1))
    && page.evaluate(async () => {
      const { installing, waiting, active } = await navigator.serviceWorker.ready;
      return installing === null && waiting === null && active.state === 'activated'
        && navigator.serviceWorker.controller === active;
    }), { timeout: 15000 }).toBe(true);
}

/** What the browser does by itself after ten minutes, and the service worker's cache does not. */
async function forgetDownloads(page) {
  await (await page.context().newCDPSession(page)).send('Network.clearBrowserCache');
}

/** How often each part of the core was downloaded since the last time this was asked. */
function coreDownloads(site) {
  const parts = site.sent.filter((path) => path.startsWith('core/'));
  site.sent.length = 0;
  return {
    glue: parts.filter((path) => path.endsWith('.js')).length,
    module: parts.filter((path) => path.endsWith('.wasm')).length,
  };
}

const NOTHING = { glue: 0, module: 0 };
const ONCE = { glue: 1, module: 1 };

test('the core is downloaded once, and again only when it has changed', async ({ page, site }) => {
  await openPage(page, site);
  await untilUpdated(page);
  // The glue and the worker are preloaded, and a preload that nothing used would show as a second one.
  await expect(page.locator('link[rel="modulepreload"]')).toHaveCount(2);
  const scripts = site.sent.filter((path) => path.startsWith('assets/'));
  expect(scripts, 'a script or a style came twice').toEqual([...new Set(scripts)]);
  expect(coreDownloads(site), 'on the first visit').toEqual(ONCE);

  await forgetDownloads(page);
  await openPage(page, site);
  expect(coreDownloads(site), 'on the second visit').toEqual(NOTHING);

  let before = await caches(page);
  await forgetDownloads(page);
  await site.deploy();
  await openPage(page, site);
  await untilUpdated(page, before);
  await openPage(page, site);
  await expect(page.locator('html')).toHaveAttribute('data-deploy', '2');
  expect(coreDownloads(site), 'after a deploy with the same core').toEqual(NOTHING);

  before = await caches(page);
  const core = await site.deploy({ newCore: true });
  await openPage(page, site);
  await expect(page.locator('html'), 'a launch does not wait for a new version')
    .toHaveAttribute('data-deploy', '2');
  await untilUpdated(page, before);
  await openPage(page, site);
  await expect(page.locator('html')).toHaveAttribute('data-deploy', '3');
  expect(coreDownloads(site), 'after a deploy with another core').toEqual(ONCE);
  expect(await caches(page), 'more than this deploy and the one before').toHaveLength(2);
  const kept = await page.evaluate(async () => {
    const name = (await window.caches.keys()).at(-1);
    return (await (await window.caches.open(name)).keys()).map((request) => request.url);
  });
  const cores = kept.filter((url) => url.includes('/core/'));
  expect(cores).toHaveLength(2);
  for (const url of cores) expect(url).toContain(`/core/${core}/`);
});

test('a capture goes on through a deploy, and the next load has the new core', async ({ page, site }) => {
  await openPage(page, site);
  await untilUpdated(page);
  await startCapturing(page);

  const before = await caches(page);
  const core = await site.deploy({ newCore: true });
  await untilUpdated(page, before);
  await shootACell(page);
  await untilSaved(page);
  await expect(page.locator('html')).toHaveAttribute('data-deploy', '1');

  await reload(page);
  await expect(page.locator('html')).toHaveAttribute('data-deploy', '2');
  await expect(page.locator('#core-module')).toHaveAttribute('href', new RegExp(`/core/${core}/`));
  await page.locator('#resume').click();
  await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  const photos = await photosReadBack(page);
  expect(photos.length).toBeGreaterThan(0);
  expect(new Set(photos)).toEqual(new Set(['ok']));
});

test('a deploy that did not arrive whole leaves the last one working', async ({ page, site }) => {
  await openPage(page, site);
  await untilUpdated(page);

  const core = await site.deploy({ newCore: true });
  await rm(join(site.root, 'core', core), { recursive: true });
  for (let launch = 0; launch < 2; launch += 1) {
    await openPage(page, site);
    await expect(page.locator('html')).toHaveAttribute('data-deploy', '1');
    // Once the browser has tried the new version, and given it up.
    await page.evaluate(async () => {
      await (await navigator.serviceWorker.ready).update().catch(() => {});
    });
  }

  await site.close();
  await openPage(page, site);
  await expect(page.locator('html')).toHaveAttribute('data-deploy', '1');
});

test('a page that misses its worker says so', async ({ page, site }) => {
  // What a page meets that was still starting when a deploy took its files away.
  const scripts = await readdir(join(site.root, 'assets'));
  await rm(join(site.root, 'assets', scripts.find((name) => name.startsWith('worker-'))));
  await page.goto(site.appUrl);
  await expect(page.locator('#stage')).toHaveText('The core failed to load.', { timeout: 15000 });
});
