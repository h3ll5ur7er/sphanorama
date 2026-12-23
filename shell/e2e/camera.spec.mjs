import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { GRAB_MAX_EDGE } from '../src/access/preview-frame.ts';
import {
  aimAtACell, countCandidates, dist, openPage, startCapturing, test, viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('the camera is opened at the resolution the frames are stored at', async ({ page, server }) => {
  await openPage(page, server);
  await startCapturing(page);
  await viewfinderIsLive(page);
  const [width, height] = (await page.locator('#camera-state').textContent())
    .split('×').map((part) => Number(part.trim()));
  // Unasked, a browser answers with its own default, a quarter of the pixels.
  expect(Math.max(width, height)).toBeGreaterThanOrEqual(GRAB_MAX_EDGE);
  // The sensor's own shape, because 16:9 is a crop of it that needs a third more cells.
  expect(Math.max(width, height) / Math.min(width, height)).toBeCloseTo(4 / 3, 2);
});

test('a declined camera explains itself, and can be asked for again', async ({ page, server }) => {
  await page.addInitScript(() => {
    const real = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
    let declined = false;
    navigator.mediaDevices.getUserMedia = async (...args) => {
      if (declined) return real(...args);
      declined = true;
      throw Object.assign(new Error('Permission denied'), { name: 'NotAllowedError' });
    };
  });
  await openPage(page, server);
  await page.locator('#enable').click();
  await expect(page.locator('#stage')).toContainText(/permission/i, { timeout: 15000 });
  await startCapturing(page);
});

test('a camera taken away in the middle of a capture captures nothing more', async ({ page, server }) => {
  // A `<video>` keeps its last picture after its track ends, so a burst would file copies of it.
  await openPage(page, server);
  await startCapturing(page);
  await aimAtACell(page);
  await viewfinderIsLive(page);
  await page.evaluate(() => {
    for (const track of document.querySelector('video').srcObject.getTracks()) {
      track.dispatchEvent(new Event('ended'));
    }
  });
  await expect(page.locator('#stage')).toContainText(/taken away/i, { timeout: 15000 });
  expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(false);
  // Longer than a burst, which keeps its frames only at its end.
  await page.waitForTimeout(1000);
  expect(await countCandidates(page)).toBe(0);
});
