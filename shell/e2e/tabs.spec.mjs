import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import {
  captureOneCell, countCandidates, dist, openPage, reload, shootACell, storedFiles, test, untilSaved,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

const lastProject = (page) => page.evaluate(async () =>
  Math.max(...(await window.sphanoramaCore.project.list()).value.map((project) => project.id)));

/** Has a worker of another page hold a capture's photos, as a tab that is slow to end does. */
async function holdPhotosOf(context, server, project) {
  const holder = await context.newPage();
  await holder.goto(new URL('/not-the-app', server.appUrl).href);
  await holder.evaluate((name) => new Promise((resolve, reject) => {
    const source = `onmessage = async ({ data }) => {
      const directory = await navigator.storage.getDirectory();
      const handle = await (await directory.getFileHandle(data)).createSyncAccessHandle();
      postMessage(handle.getSize());
    };`;
    window.__holder = new Worker(URL.createObjectURL(new Blob([source])));
    window.__holder.onmessage = resolve;
    window.__holder.onerror = (event) => reject(new Error(event.message));
    window.__holder.postMessage(name);
  }), `sphanorama-capture-${project}`);
  return { letGo: () => holder.evaluate(() => window.__holder.terminate()) };
}

test('two tabs capture side by side, and each capture has its own photos', async ({ page, context, server }) => {
  await openPage(page, server);
  await captureOneCell(page);
  const first = await lastProject(page);

  const second = await context.newPage();
  await openPage(second, server);
  await second.locator('#enable').click();
  await second.locator('#ask-go').click();
  await expect(second.locator('#stage')).toContainText('capturing', { timeout: 15000 });
  await shootACell(second);
  await shootACell(second);
  await untilSaved(second);
  // The first goes on while the second is open.
  await page.bringToFront();
  await shootACell(page);
  await shootACell(page);
  await untilSaved(page);
  expect(await countCandidates(page)).toBe(15);
  expect(await countCandidates(second)).toBe(10);

  // The second is the newer, so it is the one offered; with that gone, the first is.
  await second.close();
  await reload(page);
  await page.locator('#resume').click();
  await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  expect(await countCandidates(page)).toBe(10);
  await page.evaluate(async () => {
    const newest = Math.max(...(await window.sphanoramaCore.project.list()).value.map((one) => one.id));
    await window.sphanoramaCore.captureSession.end();
    await window.sphanoramaCore.project.delete(newest);
    await window.sphanoramaHost.flush();
  });
  await reload(page);
  expect(await lastProject(page)).toBe(first);
  await page.locator('#resume').click();
  await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  expect(await countCandidates(page)).toBe(15);
});

test('a capture that another tab has open is neither resumed nor deleted, and says why',
  async ({ page, context, server }) => {
  await openPage(page, server);
  await captureOneCell(page);
  const project = await lastProject(page);
  const second = await context.newPage();
  await openPage(second, server);

  await second.locator('#resume').click();
  await expect(second.locator('#stage')).toContainText('open in another tab', { timeout: 15000 });
  const deleted = await second.evaluate((id) => window.sphanoramaCore.project.delete(id), project);
  expect(deleted.status.code).toBe('Busy');

  // The first has lost nothing by it, and once it is gone the second can have the capture.
  await page.bringToFront();
  await shootACell(page);
  await untilSaved(page);
  expect(await countCandidates(page)).toBe(10);
  await page.close();
  await reload(second);
  await second.locator('#resume').click();
  await expect(second.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  expect(await countCandidates(second)).toBe(10);
});

test('a reload waits for a worker that is slow to let go of the photos', async ({ page, context, server }) => {
  await openPage(page, server);
  await captureOneCell(page);
  const project = await lastProject(page);
  // Any page but the app's: this one goes on being open while the app is loaded again.
  await page.goto(new URL('/not-the-app', server.appUrl).href);
  const holder = await holdPhotosOf(context, server, project);
  await openPage(page, server);
  await page.locator('#resume').click();
  await page.waitForTimeout(1000);
  await expect(page.locator('#stage')).not.toContainText('Could not resume');
  await holder.letGo();
  await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  expect(await countCandidates(page)).toBe(5);
});

test('deleting a capture takes its photos off the disk', async ({ page, server }) => {
  await openPage(page, server);
  await captureOneCell(page);
  const project = await lastProject(page);
  const mine = (files) => files.filter(({ name }) => name.startsWith(`sphanorama-capture-${project}`));
  const kept = mine(await storedFiles(page));
  expect(kept).toHaveLength(3);
  expect(Math.max(...kept.map(({ size }) => size))).toBeGreaterThan(5 * 640 * 480 * 4 - 1);

  // The capture that is running too: whoever deletes it has ended it, or finds it gone.
  const deleted = await page.evaluate(async (id) => {
    await window.sphanoramaCore.captureSession.end();
    return window.sphanoramaCore.project.delete(id);
  }, project);
  expect(deleted.ok).toBe(true);
  await expect.poll(async () => mine(await storedFiles(page))).toEqual([]);
});
