import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { PREVIEW_MAX_EDGE } from '../src/clients/review/panel.ts';
import { aimAtACell, dist, serve, viewfinderIsLive } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a pick survives the tab that made it', async ({ page }) => {
  // The worker says when it falls back from the resident spill tier, and a fallback is what
  // refuses the resume below, so a failure carries the worker's own account of the tier it got
  // rather than only the refusal (ADR 0063).
  // On the page rather than the worker: Playwright's `Worker` emits nothing but `close`, and a
  // dedicated worker's console arrives as the page's.
  const spillNotes = [];
  page.on('console', (message) => {
    if (message.text().includes('spill')) spillNotes.push(message.text());
  });
  // The claim, end to end. A selection used to live in the review panel's own memory, so what the
  // strip showed as "in force" was whatever this tab had clicked — and a reload started again
  // from the ranking, silently disagreeing with the build, which reads the document. Everything
  // under this is covered against fakes; this is the only place a real document, a real reload
  // and a real strip meet.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, { timeout: 15000 });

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
    // The ranking's own pick is first, so choosing the last one is a choice that cannot be
    // confused with the default.
    expect(await pressedIndex()).toBe(0);
    const buttons = page.locator('#strip button');
    const last = (await buttons.count()) - 1;
    expect(last).toBeGreaterThan(0);
    await buttons.nth(last).click();
    await expect.poll(pressedIndex, { timeout: 15000 }).toBe(last);

    // Durability is eventual by design (ADR 0014) — the host coalesces writes behind a 250 ms
    // timer — and a reload does not wait for that timer. This is the same call `main.ts` makes
    // from its `pagehide` and `visibilitychange` handlers, which is how a real tab gets here;
    // driving it directly keeps the barrier deterministic instead of racing the timer, at the
    // cost of not covering that wiring. On a runner fast enough for the timer to have fired
    // already the assertion below survives without it, which is exactly why it stays: what it
    // rules out is a flake on a slower one, not a wrong answer on this one.
    await page.evaluate(() => window.sphanoramaHost.flush());
    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#resume').click();
    await expect(page.locator('#stage'), `spill notes: ${spillNotes.join(' | ') || 'none'}`)
      .toContainText('resumed', { timeout: 15000 });

    await openTheStrip();
    expect(await pressedIndex()).toBe(last);
  } finally {
    await server.close();
  }
});

test('the review strip shows the frames, not just their scores', async ({ page }) => {
  // The pixel path outward, end to end (ADR 0038). Everything inward is covered above; this is
  // the return leg — the store's bytes reduced by the preview engine, encoded by the generated
  // codec, back across the worker as a transferred buffer, and drawn onto a canvas by the review
  // client. Every piece has a test against a fake; this is the only place they meet, and the only
  // check that would notice a strip that went back to being a line of numbers.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, {
      timeout: 15000,
    });

    // The panel folds away while a capture runs, so reviewing means asking for it back — which is
    // what a user does when the burst is in and they want to look at it.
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
      // Reduced, and to the size the strip asked for rather than to the frame's own.
      expect(Math.max(thumbnail.width, thumbnail.height)).toBeLessThanOrEqual(PREVIEW_MAX_EDGE);
      expect(thumbnail.width).toBeGreaterThan(0);
      expect(thumbnail.lit).toBe(thumbnail.width * thumbnail.height);
      expect(thumbnail.opaque).toBe(true);
      // A photograph rather than a fill. Chromium's fake camera draws a moving pattern, so a
      // preview of it has range in it — which a canvas painted from zeros, or from one averaged
      // colour, would not.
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
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    const shootACell = async (total) => {
      await aimAtACell(page);
      await viewfinderIsLive(page);
      expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
      await expect(page.locator('#coverage-map .cell[data-state="covered"]'))
        .toHaveCount(total, { timeout: 15000 });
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
