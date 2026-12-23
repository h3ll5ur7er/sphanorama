import { test, expect } from './phone.mjs';
import { existsSync } from 'node:fs';

import { PREVIEW_MAX_EDGE } from '../src/clients/review/panel.ts';
import {
  aimAtACell, captureOneCell, countCandidates, dist, openPage, serve, shoot, untilSaved,
  viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a pick survives the tab that made it', async ({ page }) => {
  // Files that will not open are what refuses the resume below, so a failure carries the worker's own
  // account of them (ADR 0097). Listened for on the page, which is where Playwright delivers a
  // dedicated worker's console.
  const fileNotes = [];
  page.on('console', (message) => {
    if (message.text().startsWith('sphanorama files:')) fileNotes.push(message.text());
  });
  // The only place a real document, a real reload and a real strip meet: a pick kept in the page
  // alone would be lost on a reload, and the strip would then disagree with the build.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    const aimed = await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await shoot(page, aimed)).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, { timeout: 15000 });
    // A pick is checked against the capture on disk.
    await untilSaved(page);

    const openTheStrip = async () => {
      await page.locator('#panel-toggle').click();
      const captured = page.locator('#coverage-map .cell[data-state="covered"]').first();
      await expect(captured).toBeVisible({ timeout: 15000 });
      await captured.click({ timeout: 5000 });
      await expect(page.locator('#strip-heading')).toHaveText(/^Cell \d+: \d+ photos/,
                                                           { timeout: 15000 });
    };
    const pressedIndex = async () => page.evaluate(() =>
      [...document.querySelectorAll('#strip button')]
        .findIndex((button) => button.getAttribute('aria-pressed') === 'true'));

    await openTheStrip();
    // The ranking's own pick is first, so choosing the last cannot be confused with the default.
    expect(await pressedIndex()).toBe(0);
    const buttons = page.locator('#strip button');
    const last = (await buttons.count()) - 1;
    expect(last).toBeGreaterThan(0);
    await buttons.nth(last).click();
    await expect.poll(pressedIndex, { timeout: 15000 }).toBe(last);

    await page.reload();
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await page.locator('#resume').click();
    await expect(page.locator('#stage'), `file notes: ${fileNotes.join(' | ') || 'none'}`)
      .toContainText('resumed', { timeout: 15000 });

    await openTheStrip();
    expect(await pressedIndex()).toBe(last);
  } finally {
    await server.close();
  }
});

test('the review strip shows the photos themselves', async ({ page }) => {
  // The pixel path outward, end to end (ADR 0038): the store's bytes reduced by the preview engine,
  // encoded, carried back across the worker, and drawn onto a canvas by the review client.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    const aimed = await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await shoot(page, aimed)).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, {
      timeout: 15000,
    });

    // The panel folds away when a capture starts, so reviewing means asking for it back.
    await page.locator('#panel-toggle').click();
    const captured = page.locator('#coverage-map .cell[data-state="covered"]').first();
    await expect(captured).toBeVisible({ timeout: 15000 });
    await captured.click({ timeout: 5000 });

    await expect(page.locator('#strip-heading')).toHaveText(/^Cell \d+: 5 photos/, {
      timeout: 15000,
    });
    const thumbnails = page.locator('#strip canvas.thumb[data-preview="ready"]');
    await expect(thumbnails).toHaveCount(5, { timeout: 15000 });

    const drawn = await page.evaluate(() => Array.from(
      document.querySelectorAll('#strip canvas.thumb'),
      (canvas) => {
        const pixels = canvas.getContext('2d')
          .getImageData(0, 0, canvas.width, canvas.height).data;
        let lit = 0;
        let darkest = 255;
        let brightest = 0;
        for (let at = 0; at < pixels.length; at += 4) {
          if (pixels[at] !== 0 || pixels[at + 1] !== 0 || pixels[at + 2] !== 0) lit += 1;
          darkest = Math.min(darkest, pixels[at]);
          brightest = Math.max(brightest, pixels[at]);
        }
        return {
          width: canvas.width, height: canvas.height, lit, darkest, brightest,
          opaque: pixels[3] === 255,
        };
      }));

    expect(drawn).toHaveLength(5);
    for (const thumbnail of drawn) {
      // Reduced to the size the strip asked for, not the frame's own.
      expect(Math.max(thumbnail.width, thumbnail.height)).toBeLessThanOrEqual(PREVIEW_MAX_EDGE);
      expect(thumbnail.width).toBeGreaterThan(0);
      expect(thumbnail.lit).toBe(thumbnail.width * thumbnail.height);
      expect(thumbnail.opaque).toBe(true);
      // A photograph rather than a fill: Chromium's fake camera draws a moving pattern, so its
      // preview has range in it.
      expect(thumbnail.brightest - thumbnail.darkest).toBeGreaterThan(8);
    }
  } finally {
    await server.close();
  }
});

test('the keyboard keeps its place through a pick and a cell completing', async ({ page }) => {
  // Real key presses in a real browser, because focus falls back to the page the moment the
  // element holding it is replaced, and nothing on screen says so.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    const shootACell = async (total) => {
      const aimed = await aimAtACell(page);
      await viewfinderIsLive(page);
      expect(await shoot(page, aimed)).toBe(true);
      await expect(page.locator('#coverage-map .cell[data-state="covered"]'))
        .toHaveCount(total, { timeout: 15000 });
      await untilSaved(page);
    };
    await shootACell(1);
    await page.locator('#panel-toggle').click();

    const focused = () => page.evaluate(() => {
      const held = document.activeElement;
      return {
        cell: held.closest('#coverage-map') === null ? null : held.getAttribute('aria-label'),
        photo: [...document.querySelectorAll('#strip button')].indexOf(held),
        pressed: held.getAttribute('aria-pressed'),
        ring: getComputedStyle(held).outlineColor,
      };
    });
    const tabTo = async (there) => {
      for (let press = 0; press < 80; press += 1) {
        await page.keyboard.press('Tab');
        if (there(await focused())) return;
      }
      throw new Error('80 presses of Tab did not reach it');
    };

    await tabTo((at) => at.cell !== null && !at.cell.includes('not captured'));
    const { cell, ring } = await focused();
    await page.keyboard.press('Enter');
    await expect(page.locator('#strip-heading'))
      .toHaveText(`${cell.split(',')[0]}: 5 photos, best first.`, { timeout: 15000 });
    // The mark for the open cell does not hide where the keyboard is, and is not taken for it.
    expect(await focused()).toEqual({ cell, photo: -1, pressed: 'true', ring });

    await tabTo((at) => at.photo === 1);
    await expect(page.locator('#coverage-map .cell[aria-pressed="true"]'))
      .not.toHaveCSS('outline-color', ring);
    expect(await focused()).toMatchObject({ pressed: 'false' });
    await page.keyboard.press('Enter');
    await expect(page.locator('#strip button').nth(1))
      .toHaveAttribute('aria-pressed', 'true', { timeout: 15000 });
    expect(await focused()).toMatchObject({ photo: 1, pressed: 'true' });

    await page.locator('#coverage-map .cell[aria-pressed="true"]').focus();
    await shootACell(2);
    expect(await focused()).toMatchObject({ cell, pressed: 'true' });
  } finally {
    await server.close();
  }
});

test('a cell can be retaken, beside the photos it has', async ({ page }) => {
  const server = await serve();
  try {
    await openPage(page, server);
    // Still pointing there afterwards.
    await captureOneCell(page);
    await page.locator('#panel-toggle').click();
    await page.locator('#coverage-map .cell[data-state="covered"]').click();
    await page.getByRole('button', { name: 'Retake this cell' }).click();

    await expect(page.locator('#panel')).toHaveAttribute('data-open', 'false');
    await expect(page.locator('#panel-toggle')).toBeFocused();
    expect(await countCandidates(page)).toBe(5);
    // Guidance is back on the cell and fires by itself. A cell keeps the best eight.
    await expect.poll(() => countCandidates(page), { timeout: 20000 }).toBe(8);
    await expect(page.locator('#guidance')).toContainText('captured', { timeout: 15000 });
    await page.locator('#panel-toggle').click();
    await expect(page.locator('#strip-heading')).toHaveText(/^Cell \d+: 8 photos/, { timeout: 15000 });
  } finally {
    await server.close();
  }
});
