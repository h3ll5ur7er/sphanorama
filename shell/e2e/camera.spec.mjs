import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { GRAB_MAX_EDGE } from '../src/access/preview-frame.ts';
import {
  aimAtACell, countCandidates, dist, openPage, shoot, shootACell, startCapturing, test,
  viewfinderIsLive,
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

test('a camera taken away captures nothing more, and the same capture goes on when it is back',
  async ({ page, server }) => {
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

  await page.getByRole('button', { name: 'Go on' }).click();
  await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
  await shootACell(page);
  expect(await countCandidates(page)).toBe(5);
});

test('a camera that sends no picture is not captured from, and the capture goes on when it does',
  async ({ page, server }) => {
  // As during a phone call: the track is still live, and the viewfinder keeps its last picture.
  await page.addInitScript(() => {
    window.__muted = false;
    Object.defineProperty(MediaStreamTrack.prototype, 'muted', { get: () => window.__muted });
  });
  const mute = (muted) => page.evaluate((now) => { window.__muted = now; }, muted);
  const line = page.locator('#guidance');
  await openPage(page, server);
  await startCapturing(page);
  const aimed = await aimAtACell(page);
  await viewfinderIsLive(page);

  await mute(true);
  expect(await shoot(page, aimed)).toBe(false);
  await expect(line).toContainText('no picture is coming from the camera');

  // In the middle of a burst, which then keeps none of its frames.
  await mute(false);
  await expect.poll(() => shoot(page, aimed)).toBe(true);
  await mute(true);
  await expect(line).toContainText('No picture came from the camera');
  expect(await countCandidates(page)).toBe(0);

  await mute(false);
  await shootACell(page);
  expect(await countCandidates(page)).toBe(5);
});

test('the camera is off while the page is out of sight, and the capture goes on after',
  async ({ page, server }) => {
  // The screen is kept on for as long as the camera is: a phone nobody touches would lock itself.
  await page.addInitScript(() => {
    window.__screenLocks = 0;
    WakeLock.prototype.request = async () => {
      window.__screenLocks += 1;
      return { release: async () => { window.__screenLocks -= 1; } };
    };
  });
  const screenLocks = () => page.evaluate(() => window.__screenLocks);
  await openPage(page, server);
  expect(await screenLocks()).toBe(0);
  await startCapturing(page);
  await expect.poll(screenLocks).toBe(1);
  await shootACell(page);
  // A test's page never goes out of sight, so it is told that it did.
  const show = (state) => page.evaluate((now) => {
    window.__tracks ??= document.querySelector('video').srcObject.getTracks();
    Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => now });
    document.dispatchEvent(new Event('visibilitychange'));
    return window.__tracks.map((track) => track.readyState);
  }, state);
  expect(await show('hidden')).toEqual(['ended']);
  await expect(page.locator('#camera-state')).toHaveText('off');
  await expect.poll(screenLocks).toBe(0);
  await show('visible');
  await expect.poll(screenLocks).toBe(1);
  await shootACell(page);
  expect(await countCandidates(page)).toBe(10);
});
