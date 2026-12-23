// The first screen, and what pressing its buttons costs.
import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import {
  aimAtACell, captureOneCell, countCandidates, dist, expectReadable, openPage, reload, test,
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

test('a capture is offered back after a reload, and a new one asks before it erases it',
  async ({ page, server }) => {
  await page.setViewportSize({ width: 915, height: 412 });
  await openPage(page, server);
  // With nothing stored there is nothing to ask, so this goes straight to a capture.
  await captureOneCell(page);

  await reload(page);
  await expectReadable(page.locator('#resume'));
  await expectReadable(page.locator('#enable'));
  const gap = await page.evaluate(() => {
    const [a, b] = ['resume', 'enable'].map((id) => document.getElementById(id).getBoundingClientRect());
    return Math.max(b.left - a.right, b.top - a.bottom);
  });
  expect(gap).toBeGreaterThanOrEqual(16);

  // The second tap of a double one, which lands where the button that erases has just appeared.
  await page.evaluate(() => {
    document.getElementById('enable').click();
    document.getElementById('ask-go').click();
  });
  await expectReadable(page.locator('#ask-text'));
  await expect(page.locator('#ask-text')).toContainText(/erases/);
  await expect(page.locator('#ask-stay')).toBeFocused();
  await expect(page.locator('#resume')).toBeHidden();
  await expect(page.locator('#enable')).toBeHidden();
  // Offered and asked without the camera (ADR 0036).
  expect(await page.evaluate(() => document.querySelector('video').srcObject)).toBeNull();

  await page.locator('#ask-stay').click();
  await page.locator('#resume').click();
  await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  // The photos came back with the count: a sphere without them would build into nothing (ADR 0029).
  expect(await cellsDone(page)).toBe(1);
  expect(await countCandidates(page)).toBe(5);

  await reload(page);
  await page.locator('#enable').click();
  await page.locator('#ask-go').click();
  await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
  expect(await cellsDone(page)).toBe(0);
});

test('a capture this version cannot read says so, is kept, and leaves a new one to start',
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

  await page.locator('#resume').click();
  await expect(page.locator('#stage')).toContainText('Could not resume', { timeout: 15000 });
  await expect(page.locator('#stage')).toContainText('another version of this app');
  await expect(page.locator('#resume')).toBeHidden();

  await page.locator('#enable').click();
  await expect(page.locator('#ask-text')).toContainText(/erases/);
  await page.locator('#ask-go').click();
  await expect(page.locator('#stage')).toContainText(/capturing.*cells planned/, { timeout: 15000 });
  await aimAtACell(page);
});

test('a new capture says how much room is missing first, and starts all the same if told to',
  async ({ page, server }) => {
  await page.addInitScript(() => {
    navigator.storage.estimate = async () => ({ quota: 500e6, usage: 100e6 });
  });
  await openPage(page, server);
  await page.locator('#enable').click();
  await expect(page.locator('#ask-text')).toContainText(/room for 400 MB: \d+ MB are missing/, {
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

test('a layer that lets presses through still counts as painted over', async ({ page, server }) => {
  // The rings, the horizon and the arrow are such layers, and `expectReadable` is what says that
  // none of them covers the text.
  await openPage(page, server);
  await expectReadable(page.locator('#enable'));
  await page.evaluate(() => { document.getElementById('cell-layer').style.zIndex = '1'; });
  await expect(expectReadable(page.locator('#enable'))).rejects.toThrow(/"covered": true/);
});
