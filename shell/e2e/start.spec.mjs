// The first screen, and what pressing its buttons costs.
import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import {
  aimAtACell, captureOneCell, countCandidates, dist, expectReadable, loseTheCamera, openPage, reload,
  shootACell, startCapturing, test,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

const cellsDone = (page) => page.evaluate(async () => {
  const state = await window.sphanoramaCore.captureSession.coverage();
  return state.ok ? state.value.nodesSatisfied : -1;
});

test('the first screen shows how to start without scrolling, however the phone is held',
  async ({ page, server }) => {
  await openPage(page, server);
  for (const [width, height] of [[915, 412], [667, 375], [412, 838], [320, 568]]) {
    await page.setViewportSize({ width, height });
    await expectReadable(page.locator('#enable'));
    await expectReadable(page.locator('#intro'));
  }
  // What a person cannot use is one press away rather than in front of the buttons.
  await expect(page.locator('#core-caps')).toBeHidden();
  await page.locator('#diagnostics summary').click();
  await expect(page.locator('#core-caps')).toBeVisible();
});

test('a capture is offered back after a reload, and a new one starts beside it',
  async ({ page, server }) => {
  await page.setViewportSize({ width: 915, height: 412 });
  await openPage(page, server);
  await captureOneCell(page);

  await reload(page);
  await expectReadable(page.locator('#resume'));
  await expectReadable(page.locator('#enable'));
  const gap = await page.evaluate(() => {
    const [a, b] = ['resume', 'enable'].map((id) => document.getElementById(id).getBoundingClientRect());
    return Math.max(b.left - a.right, b.top - a.bottom);
  });
  expect(gap).toBeGreaterThanOrEqual(16);

  // Offered without the camera (ADR 0036).
  expect(await page.evaluate(() => document.querySelector('video').srcObject)).toBeNull();
  await page.locator('#resume').click();
  await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  // The photos came back with the count: a sphere without them would build into nothing (ADR 0029).
  expect(await cellsDone(page)).toBe(1);
  expect(await countCandidates(page)).toBe(5);

  await reload(page);
  await startCapturing(page);
  expect(await cellsDone(page)).toBe(0);
  await page.locator('#panel-toggle').click();
  await expect(page.locator('#library-list li')).toHaveCount(2);
});

test('a capture this version cannot read is listed with the reason, and a new one can start',
  async ({ page, server }) => {
  await openPage(page, server);
  // Written underneath the core, which has no way to write a document of this shape, and before the
  // reload, because the worker reads its store once.
  await page.evaluate(async () => {
    const created = await window.sphanoramaCore.project.create('from a later version');
    await window.sphanoramaHost.flush();
    const db = await new Promise((resolve, reject) => {
      const request = indexedDB.open('sphanorama', 1);
      request.onsuccess = () => resolve(request.result);
      request.onerror = () => reject(request.error);
    });
    await new Promise((resolve, reject) => {
      const transaction = db.transaction('documents', 'readwrite');
      transaction.objectStore('documents')
        .put('sphanorama-session 99\n', `${created.value}/session`);
      transaction.oncomplete = resolve;
      transaction.onerror = () => reject(transaction.error);
    });
  });
  await reload(page);

  const row = page.locator('#library-list li');
  await expect(row).toContainText('made by another version of this app');
  await expect(row.getByRole('button', { name: 'Open' })).toBeHidden();
  await expect(row.getByRole('button', { name: 'Delete' })).toBeVisible();
  await expect(page.locator('#resume')).toBeHidden();

  await startCapturing(page);
  await aimAtACell(page);
});

test('a browser that keeps no photos asks before the open capture is given up',
  async ({ page, server }) => {
  await page.route('**/assets/worker-*.js', async (route) => {
    const answer = await route.fetch();
    await route.fulfill({
      response: answer,
      body: `navigator.storage.getDirectory = () => Promise.reject(new Error('none here'));\n${
        await answer.text()}`,
    });
  });
  await openPage(page, server);
  await page.locator('#enable').click();
  await expect(page.locator('#ask-text')).toContainText('no place to keep photos');
  await page.locator('#ask-go').click();
  await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
  await shootACell(page);
  await loseTheCamera(page);
  await expect(page.locator('#stage')).toContainText('cannot keep your photos');
  await page.locator('#enable').click();
  await expect(page.locator('#ask-text')).toContainText('those of the open capture are lost');
  await page.locator('#ask-stay').click();
  expect(await countCandidates(page)).toBe(5);
});

test('a new capture says how much room is missing first, and starts all the same if told to',
  async ({ page, server }) => {
  await page.addInitScript(() => {
    navigator.storage.estimate = async () => ({ quota: 200e6, usage: 100e6 });
  });
  await openPage(page, server);
  await page.locator('#enable').click();
  await expect(page.locator('#ask-text')).toContainText(/room for 100 MB: \d+ MB are missing/, {
    timeout: 15000,
  });
  await expectReadable(page.locator('#ask-text'));
  // Nothing waits with it: no light on the camera, no session and no project.
  expect(await page.evaluate(async () => ({
    camera: document.querySelector('video').srcObject,
    plan: (await window.sphanoramaCore.captureSession.getPlan()).ok,
    projects: (await window.sphanoramaCore.project.list()).value,
  }))).toEqual({ camera: null, plan: false, projects: [] });
  await page.locator('#ask-go').click();
  await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
});

test('a new capture that finds no room leaves the open one as it was', async ({ page, server }) => {
  await page.addInitScript(() => {
    window.__free = 1e12;
    navigator.storage.estimate = async () => ({ quota: window.__free, usage: 0 });
  });
  await openPage(page, server);
  await captureOneCell(page);
  await reload(page);
  await page.locator('#resume').click();
  await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  await loseTheCamera(page);
  await page.locator('#build-button').click();
  await expect(page.locator('#build-canvas')).toBeVisible({ timeout: 60000 });
  await page.evaluate(() => { window.__free = 100e6; });
  await page.locator('#enable').click();
  // Worked out from the camera of that capture, which is off by now.
  await expect(page.locator('#ask-text')).toContainText(/\d+ MB are missing/, { timeout: 15000 });
  await page.locator('#ask-stay').click();
  await expect(page.locator('#build-canvas')).toBeVisible();
  await expect(page.locator('#coverage-map .cell[data-state="covered"]')).toHaveCount(1);
  await expect(page.locator('#resume')).toHaveText('Go on');
  expect(await countCandidates(page)).toBe(5);
});

test('a layer that lets presses through still counts as painted over', async ({ page, server }) => {
  // The rings, the horizon and the arrow are such layers, and `expectReadable` is what says that
  // none of them covers the text.
  await openPage(page, server);
  await expectReadable(page.locator('#enable'));
  await page.evaluate(() => { document.getElementById('cell-layer').style.zIndex = '1'; });
  await expect(expectReadable(page.locator('#enable'))).rejects.toThrow(/"covered": true/);
});
