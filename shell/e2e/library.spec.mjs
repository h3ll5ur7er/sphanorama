// The list of captures: opening one, deleting one, and what a deleted one leaves behind.
import { expect } from '@playwright/test';
import { execFileSync } from 'node:child_process';
import { existsSync } from 'node:fs';

import {
  aimAtACell,
  captureOneCell,
  countCandidates,
  dist,
  expectReadable,
  openPage,
  reload,
  shootACell,
  startCapturing,
  test,
  untilBuilt,
  untilResumed,
  untilSaved,
  untilSaving,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

const rows = (page) => page.locator('#library-list li');

/** Every document in the browser's store, by its key. */
const storedKeys = (page) =>
  page.evaluate(async () => {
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
async function deleteRow(row) {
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

  await deleteRow(rows(page));
  await expect(page.locator('#library')).toBeHidden();
  await expect(page.locator('#enable')).toBeFocused();
  // There is nothing to go back to, and so nothing that a new one would cost.
  await expect(page.locator('#resume')).toBeHidden();
  await expect(page.locator('#stage')).toContainText('Start a new capture');
  expect(await storedKeys(page)).toEqual([]);
  await startCapturing(page);
});

test('deleting a capture takes back the question that it answers', async ({ page, server }) => {
  await page.addInitScript(() => {
    navigator.storage.estimate = async () => ({ quota: 200e6, usage: 100e6 });
  });
  await openPage(page, server);
  await page.evaluate(() => window.sphanoramaCore.project.create('in the way'));
  await reload(page);
  await page.locator('#enable').click();
  await expect(page.locator('#ask-text')).toContainText('Delete a capture below', { timeout: 15000 });
  await deleteRow(rows(page));
  await expect(page.locator('#ask')).toBeHidden();
  await expect(page.locator('#enable')).toBeEnabled();
});

test('deleting the capture that is running ends it, and nothing writes it back', async ({ page, server }) => {
  await openPage(page, server);
  await startCapturing(page);
  await shootACell(page);
  const tracks = await page.evaluateHandle(() => document.querySelector('video').srcObject.getTracks());
  await page.locator('#panel-toggle').click();
  await expect(rows(page)).toContainText('open now');

  await deleteRow(rows(page));
  await expect(page.locator('#library')).toBeHidden();
  expect(await tracks.evaluate((all) => all.map((track) => track.readyState))).toEqual(['ended']);
  await expect(page.locator('#review')).toBeHidden();
  // Longer than the core needs for the photos of a burst and the document after them.
  await page.waitForTimeout(1000);
  expect(await storedKeys(page)).toEqual([]);
  await startCapturing(page);
  await shootACell(page);
});

test('the line beside the circle goes with the capture it is about', async ({ page, context, server }) => {
  const line = page.locator('#guidance');
  const other = await context.newPage();
  await openPage(other, server);
  await captureOneCell(other);

  await openPage(page, server);
  await startCapturing(page);
  await aimAtACell(page);
  await page.locator('#panel-toggle').click();
  // The older one, which the other tab has. The camera stays on for another try.
  await rows(page).nth(1).getByRole('button', { name: 'Open' }).click();
  await expect(page.locator('#stage')).toContainText('open in another tab', { timeout: 15000 });
  expect(await page.locator('video').evaluate((video) => video.srcObject?.active)).toBe(true);
  await expect(line).toHaveText('');

  await startCapturing(page);
  await aimAtACell(page);
  await page.evaluate(() => {
    const capture = window.sphanoramaCore.captureSession;
    const arm = capture.armBurst;
    const late = new Promise((answer) => {
      window.__answer = answer;
    });
    capture.armBurst = (...asked) => arm.call(capture, ...asked).finally(() => late);
    window.__armed = window.sphanoramaCapture();
  });
  await page.locator('#panel-toggle').click();
  const running = rows(page).filter({ hasText: 'open now' });
  await deleteRow(running);
  await expect(running).toHaveCount(0);
  await expect(line).toHaveText('');
  // What became of a burst that was still being asked for then is nobody's business any more.
  expect(
    await page.evaluate(() => {
      window.__answer();
      return window.__armed;
    }),
  ).toBe(false);
  await expect(line).toHaveText('');
});

test('a capture that another tab has open is neither opened nor deleted, and the page says why', async ({
  page,
  context,
  server,
}) => {
  await openPage(page, server);
  await captureOneCell(page);
  const second = await context.newPage();
  await openPage(second, server);

  const open = rows(second).getByRole('button', { name: 'Open' });
  await open.click();
  await expect(second.locator('#stage')).toContainText('open in another tab', { timeout: 15000 });
  await expect(open).toBeFocused();
  await deleteRow(rows(second));
  await expect(second.locator('#stage')).toContainText(/not deleted.*open in another tab/, {
    timeout: 15000,
  });
  await expect(rows(second)).toContainText('1 of');
});

test('another capture is opened from the list in place of the one that is running', async ({
  page,
  server,
}) => {
  await openPage(page, server);
  await captureOneCell(page);
  await reload(page);
  await captureOneCell(page);
  await reload(page);
  await expect(rows(page)).toHaveCount(2);

  // The older one, which the button above the list does not reach.
  const older = rows(page).nth(1).getByRole('button', { name: 'Open' });
  await page.evaluate(() => {
    const devices = navigator.mediaDevices;
    const real = devices.getUserMedia.bind(devices);
    const agreed = new Promise((agree) => {
      window.__openCamera = agree;
    });
    devices.getUserMedia = async (...asked) => {
      await agreed;
      return real(...asked);
    };
  });
  await older.click();
  // As long as the browser asks for the camera, no other one can be opened.
  for (const row of [0, 1]) {
    await expect(rows(page).nth(row).getByRole('button', { name: 'Open' })).toBeDisabled();
  }
  await page.evaluate(() => window.__openCamera());
  await untilResumed(page);
  await expect(page.locator('#panel-toggle')).toBeFocused();
  await shootACell(page);
  expect(await countCandidates(page)).toBe(10);
  await untilSaved(page);
  await page.locator('#panel-toggle').click();
  await expect(rows(page).nth(1)).toContainText(/open now, 2 of/);
  await page.locator('.cell[data-state="covered"]').first().click();
  await expect(page.locator('#strip button')).toHaveCount(5, { timeout: 15000 });
  const unbuilt = await page.locator('#build-status').textContent();
  await page.locator('#build-button').click();
  await expect(page.locator('#build-status')).toHaveAttribute('data-build', 'building');

  await rows(page).nth(0).getByRole('button', { name: 'Open' }).click();
  await expect(page.locator('#panel')).toHaveAttribute('data-open', 'false', { timeout: 15000 });
  await untilResumed(page);
  // Each keeps its own photos, and nothing of the last one is left on the page.
  expect(await countCandidates(page)).toBe(5);
  await page.locator('#panel-toggle').click();
  await expect(page.locator('#strip-heading')).toContainText('Pick a cell');
  await expect(page.locator('#strip button')).toHaveCount(0);
  await expect(page.locator('.cell[data-state="covered"]')).toHaveCount(1);
  await expect(page.locator('#build-status')).toHaveText(unbuilt);
  await page.locator('#build-button').click();
  await untilBuilt(page);
  await expect(rows(page).nth(0)).toContainText(/open now, 1 of/);
  await expect(rows(page).nth(1)).toContainText(/^(?!open now).*2 of/);
});

test('staying with photos that are not saved goes back to the button that was pressed', async ({
  page,
  server,
}) => {
  await openPage(page, server);
  await captureOneCell(page);
  await reload(page);
  await startCapturing(page);
  const cdp = await page.context().newCDPSession(page);
  await cdp.send('Storage.overrideQuotaForOrigin', { origin: new URL(server.appUrl).origin, quotaSize: 1 });
  await shootACell(page);
  await untilSaving(page, false);
  await page.locator('#panel-toggle').click();
  const open = rows(page).nth(1).getByRole('button', { name: 'Open' });
  await open.click();
  await expect(page.locator('#ask-text')).toContainText('Not all photos of the open capture are saved');
  await page.locator('#ask-stay').click();
  await expect(open).toBeFocused();
});

test('a phone that can start nothing keeps the keyboard on the page when its last capture is deleted', async ({
  page,
  server,
}) => {
  await openPage(page, server);
  await captureOneCell(page);
  await page.addInitScript(() => {
    DeviceOrientationEvent.requestPermission = async () => 'denied';
  });
  await reload(page);
  await page.locator('#enable').click();
  await expect(page.locator('#enable')).toBeHidden({ timeout: 15000 });
  const why = await page.locator('#stage').textContent();
  await deleteRow(rows(page));
  await expect(page.locator('#library')).toBeHidden();
  await expect(page.locator('#stage')).toHaveText(why);
  await expect(page.locator('#panel-toggle')).toBeFocused();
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
    // Three eighths of what it takes in memory (docs/05 §5.6).
    .map(([, frame, , height, stride]) => ({ name: `photos/${frame}`, size: (height * stride * 3) / 8 }));
  expect(taken).toHaveLength(5);
  expect(unpack('-t').toString().trim().split('\n').sort()).toEqual(
    ['documents/session', 'documents/title', ...taken.map((photo) => photo.name)].sort(),
  );
  for (const { name, size } of taken) expect(unpack('-xO', name)).toHaveLength(size);
});

test('a small copy of a capture has one picture of each cell', async ({ page, server }, info) => {
  await openPage(page, server);
  await captureOneCell(page);
  await page.goto(new URL('?record=small', server.appUrl).href);
  const saving = page.waitForEvent('download');
  await rows(page).getByRole('button', { name: 'Save this session' }).click();
  const path = info.outputPath('capture.tar');
  await (await saving).saveAs(path);

  const unpack = (...how) => execFileSync('tar', ['-f', path, ...how], { maxBuffer: 1e8 });
  const session = unpack('-xO', 'documents/session').toString();
  const best = /^candidate \d+ \d+ (\d+) /m.exec(session)[1];
  expect(unpack('-t').toString().trim().split('\n').sort()).toEqual([
    'documents/session',
    'documents/title',
    `photos/${best}.jpg`,
  ]);
  const picture = unpack('-xO', `photos/${best}.jpg`);
  expect(picture.subarray(0, 3)).toEqual(Buffer.from([0xff, 0xd8, 0xff]));
});
