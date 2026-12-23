// The back/forward cache, which the rest of the suite cannot see: Playwright launches Chromium with
// `--disable-back-forward-cache`, and its headless shell never restores a page at all. So this file
// runs the full Chromium build with the cache switched back on.
import { existsSync } from 'node:fs';

import { expect } from './phone.mjs';
import { captureOneCell, dist, openPage, photosReadBack, shootACell, test, untilSaved } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');
test.use({
  channel: 'chromium',
  launchOptions: {
    ignoreDefaultArgs: ['--disable-back-forward-cache', '--disable-field-trial-config'],
    args: ['--use-fake-device-for-media-stream', '--use-fake-ui-for-media-stream'],
  },
});

const openAndCapture = async (page, server) => {
  await openPage(page, server);
  await captureOneCell(page);
};

/** Opens the app, with a capture by default, goes to another page, and comes back to the cached one. */
async function leaveAndComeBack(page, server, meanwhile = async () => {}, open = openAndCapture) {
  await page.addInitScript(() => {
    window.__shows = [];
    addEventListener('pageshow', (event) => window.__shows.push(event.persisted));
  });
  await open(page, server);
  // The service worker has to have claimed the page before it leaves: one that activates and claims
  // while the page is in the cache evicts it.
  await page.waitForFunction(() => navigator.serviceWorker.controller !== null, null, { timeout: 15000 });
  await page.goto(new URL('sw.js', server.appUrl).href);
  await meanwhile();
  await page.goBack({ waitUntil: 'commit' });
}

test('a page restored from the back/forward cache still has its photos and keeps the next', async ({ page, server }) => {
  // It comes back with its worker, whose files stayed open.
  await leaveAndComeBack(page, server);
  await expect.poll(() => page.evaluate(() => window.__shows)).toEqual([false, true]);
  expect(await photosReadBack(page)).toEqual(Array(5).fill('ok'));
  await shootACell(page);
  await untilSaved(page);
  expect(await photosReadBack(page)).toEqual(Array(10).fill('ok'));
});

test('a page restored from the cache lists and opens a capture as another tab has left it',
  async ({ page, context, server }) => {
  await openPage(page, server);
  await captureOneCell(page);
  await leaveAndComeBack(page, server, async () => {
    const other = await context.newPage();
    await openPage(other, server);
    await other.locator('#resume').click();
    await expect(other.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    await shootACell(other);
    await untilSaved(other);
    await other.close();
  }, openPage);
  await expect.poll(() => page.evaluate(() => window.__shows)).toEqual([false, true]);
  await expect(page.locator('#library-list li')).toContainText('2 of');
  await page.locator('#resume').click();
  await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  expect(await photosReadBack(page)).toEqual(Array(10).fill('ok'));
});

test('a page in the cache gives its capture to a tab that asks for it', async ({ page, context, server }) => {
  // Nobody could close a page they cannot see. The browser ends it, and going back loads it again.
  await leaveAndComeBack(page, server, async () => {
    const other = await context.newPage();
    await openPage(other, server);
    await other.locator('#resume').click();
    await expect(other.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await photosReadBack(other)).toEqual(Array(5).fill('ok'));
  });
  await expect.poll(() => page.evaluate(() => window.__shows)).toEqual([false]);
});
