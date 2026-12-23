// The list of captures: opening one, deleting one, and what a deleted one leaves behind.
import { expect } from '@playwright/test';
import { execFileSync } from 'node:child_process';
import { existsSync } from 'node:fs';

import {
  captureOneCell, countCandidates, dist, expectReadable, openPage, reload, shootACell, startCapturing,
  test, untilSaved,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

const rows = (page) => page.locator('#library-list li');

/** Every document in the browser's store, by its key. */
const storedKeys = (page) => page.evaluate(async () => {
  await window.sphanoramaHost.flush();
  const db = await new Promise((resolve, reject) => {
    const request = indexedDB.open('sphanorama', 1);
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
  });
  const keys = await new Promise((resolve, reject) => {
    const request = db.transaction('documents').objectStore('documents').getAllKeys();
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
  });
  db.close();
  return keys;
});

/** Presses Delete and then Delete again, once the question takes an answer. */
async function deleteRow(page, row) {
  await row.getByRole('button', { name: 'Delete' }).click();
  await row.locator('.capture-ask').getByRole('button', { name: 'Delete' }).click();
}

test('somebody with no capture sees one button and no list', async ({ page, server }) => {
  await openPage(page, server);
  await expect(page.locator('#library')).toBeHidden();
  await expect(page.locator('#panel-details button:visible')).toHaveCount(1);
});

test('a capture is listed with how far it is, and deleted only after a yes', async ({ page, server }) => {
  await openPage(page, server);
  await captureOneCell(page);
  await reload(page);
  await expect(rows(page)).toHaveCount(1);
  await expect(rows(page)).toContainText(/1 of \d+ cells done/);

  await rows(page).getByRole('button', { name: 'Delete' }).click();
  await expectReadable(rows(page).locator('.capture-ask p'));
  await rows(page).getByRole('button', { name: 'Keep it' }).click();
  await expect(rows(page).getByRole('button', { name: 'Open' })).toBeVisible();

  await deleteRow(page, rows(page));
  await expect(page.locator('#library')).toBeHidden();
  // There is nothing to go back to, and so nothing that a new one would cost.
  await expect(page.locator('#resume')).toBeHidden();
  await expect(page.locator('#stage')).toContainText('Start a new capture');
  expect(await storedKeys(page)).toEqual([]);
  await startCapturing(page);
});

test('deleting a capture takes back the question that it answers', async ({ page, server }) => {
  await page.addInitScript(() => {
    navigator.storage.estimate = async () => ({ quota: 500e6, usage: 100e6 });
  });
  await openPage(page, server);
  await page.evaluate(() => window.sphanoramaCore.project.create('in the way'));
  await reload(page);
  await page.locator('#enable').click();
  await expect(page.locator('#ask-text')).toContainText('Delete a capture below', { timeout: 15000 });
  await deleteRow(page, rows(page));
  await expect(page.locator('#ask')).toBeHidden();
  await expect(page.locator('#enable')).toBeEnabled();
});

test('deleting the capture that is running ends it, and nothing writes it back',
  async ({ page, server }) => {
  await openPage(page, server);
  await startCapturing(page);
  await shootACell(page);
  const tracks = await page.evaluateHandle(
    () => document.querySelector('video').srcObject.getTracks());
  await page.locator('#panel-toggle').click();
  await expect(rows(page)).toContainText('open now');

  await deleteRow(page, rows(page));
  await expect(page.locator('#library')).toBeHidden();
  expect(await tracks.evaluate((all) => all.map((track) => track.readyState))).toEqual(['ended']);
  await expect(page.locator('#review')).toBeHidden();
  // Longer than the core needs for the photos of a burst and the document after them.
  await page.waitForTimeout(1000);
  expect(await storedKeys(page)).toEqual([]);
  await startCapturing(page);
  await shootACell(page);
});

test('another capture is opened from the list in place of the one that is running',
  async ({ page, server }) => {
  await openPage(page, server);
  await captureOneCell(page);
  // A second project with the same capture in it: its photos are the ones in the file.
  await page.evaluate(async () => {
    const [first] = (await window.sphanoramaCore.project.list()).value;
    const made = await window.sphanoramaCore.project.create('the other one');
    await window.sphanoramaHost.flush();
    const db = await new Promise((resolve, reject) => {
      const request = indexedDB.open('sphanorama', 1);
      request.onsuccess = () => resolve(request.result);
      request.onerror = () => reject(request.error);
    });
    await new Promise((resolve, reject) => {
      const documents = db.transaction('documents', 'readwrite').objectStore('documents');
      const read = documents.get(`${first.id}/session`);
      read.onsuccess = () => documents.put(read.result, `${made.value}/session`);
      documents.transaction.oncomplete = resolve;
      documents.transaction.onerror = () => reject(documents.transaction.error);
    });
    db.close();
  });
  await reload(page);
  await expect(rows(page)).toHaveCount(2);

  // The older one, which the button above the list does not reach.
  await rows(page).nth(1).getByRole('button', { name: 'Open' }).click();
  await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
  await shootACell(page);
  expect(await countCandidates(page)).toBe(10);
  await untilSaved(page);
  await page.locator('#panel-toggle').click();
  await expect(rows(page).nth(1)).toContainText(/open now, 2 of/);
  await page.locator('.cell[data-state="covered"]').first().click();
  await expect(page.locator('#strip button')).toHaveCount(5, { timeout: 15000 });
  const unbuilt = await page.locator('#build-status').textContent();
  await page.locator('#build-button').click();
  await expect(page.locator('#build-status')).toContainText('Building');

  await rows(page).nth(0).getByRole('button', { name: 'Open' }).click();
  await expect(page.locator('#panel-toggle')).toHaveText('details', { timeout: 15000 });
  await expect(page.locator('#stage')).toContainText('resumed');
  // Each keeps its own photos, and nothing of the last one is left on the page.
  expect(await countCandidates(page)).toBe(5);
  await page.locator('#panel-toggle').click();
  await expect(page.locator('#strip-heading')).toContainText('Pick a cell');
  await expect(page.locator('#strip button')).toHaveCount(0);
  await expect(page.locator('.cell[data-state="covered"]')).toHaveCount(1);
  await expect(page.locator('#build-status')).toHaveText(unbuilt);
  await page.locator('#build-button').click();
  await expect(page.locator('#build-status')).toContainText('Built', { timeout: 30000 });
  await expect(rows(page).nth(0)).toContainText(/open now, 1 of/);
  await expect(rows(page).nth(1)).toContainText(/^(?!open now).*2 of/);
});

test('a page asked to can save a capture as one file that tar reads', async ({ page, server }, info) => {
  await openPage(page, server);
  await captureOneCell(page);
  await page.goto(new URL('?record', server.appUrl).href);
  const saving = page.waitForEvent('download');
  await rows(page).getByRole('button', { name: 'Save this session' }).click();
  const path = info.outputPath('capture.tar');
  await (await saving).saveAs(path);

  const unpack = (...how) => execFileSync('tar', ['-f', path, ...how], { maxBuffer: 1e8 });
  const session = unpack('-xO', 'documents/session').toString();
  const taken = [...session.matchAll(/^candidate \d+ \d+ (\d+) \d+ 1 (\d+) (\d+) (\d+) /gm)]
    .map(([, frame, , height, stride]) => ({ name: `photos/${frame}`, size: height * stride }));
  expect(taken).toHaveLength(5);
  expect(unpack('-t').toString().trim().split('\n').sort())
    .toEqual(['documents/session', 'documents/title', ...taken.map((photo) => photo.name)].sort());
  for (const { name, size } of taken) expect(unpack('-xO', name)).toHaveLength(size);
});
