import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import {
  aimAtACell,
  countCandidates,
  dist,
  expectReadable,
  hold,
  openPage,
  shoot,
  startCapturing,
  test,
  untilCaptured,
  untilGuided,
  untilHeldOn,
  viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

const candidatesIn = (page, id) =>
  page.evaluate(async (node) => {
    const got = await window.sphanoramaCore.captureSession.candidates(node);
    return got.ok ? got.value : null;
  }, id);

test('holding a cell shoots it once, with nobody pressing anything', async ({ page, server }) => {
  await openPage(page, server);
  await startCapturing(page);
  const aim = await aimAtACell(page);
  await viewfinderIsLive(page);
  // Absent rather than hidden: the dwell is the only way a burst starts (ADR 0044).
  expect(await page.evaluate(() => document.getElementById('capture'))).toBeNull();

  // Held through the burst and past its end, because the dwell counts only ticks that a reading
  // arrived on, and a second burst could start for as long as it counts.
  const dwells = [];
  const lines = new Set();
  let captured = false;
  for (let i = 0; i < 200 && !captured; i += 1) {
    await hold(page, aim);
    await page.waitForTimeout(50);
    const seen = await page.evaluate(() => {
      const fill = document.querySelector(
        '#cell-layer .cell-ring[data-target="true"]:not([hidden]) .ring-fill',
      );
      return {
        dwell: fill === null ? -1 : Number.parseFloat(fill.style.strokeDashoffset),
        line: document.getElementById('guidance').textContent,
        action: document.getElementById('guidance').dataset.action,
      };
    });
    dwells.push(seen.dwell);
    lines.add(seen.line);
    captured = seen.action === 'AlreadyCaptured';
  }
  expect(captured).toBe(true);
  // The ring told whoever holds the phone that it was coming: neither empty nor full.
  expect(
    dwells.filter((dwell) => dwell > 0.5 && dwell < 56).length,
    `dwells seen: ${dwells.join(', ')}`,
  ).toBeGreaterThan(0);

  // The line that says the cell is captured counts it.
  expect(
    [...lines].filter((line) => / captured/.test(line)).map((line) => line.replace(/\/\d+/, '')),
  ).toEqual([`cell ${aim.id} · captured · 1 done`, `cell ${aim.id} · already captured · 1 done`]);

  // One burst of five, all of it in the cell that was held.
  const candidates = await candidatesIn(page, aim.id);
  expect(candidates).toHaveLength(5);
  expect(await countCandidates(page)).toBe(5);
  // Real pictures: the viewfinder's shape, and a buffer of its own each.
  expect(candidates[0].frame.width).toBeGreaterThan(0);
  expect(candidates[0].frame.height).toBeGreaterThan(0);
  expect(new Set(candidates.map((c) => c.frame.id)).size).toBe(5);
  // And not one picture five times: this camera draws a pattern that moves. Two in a row may show the
  // same one when the machine is busy.
  const drawn = await page.evaluate(
    async ([node, ids]) => {
      const previews = [];
      for (const id of ids) {
        const got = await window.sphanoramaCore.captureSession.candidatePreview(node, id, 160);
        previews.push(got.ok ? got.value.pixels.join() : got.status.detail);
      }
      return new Set(previews).size;
    },
    [aim.id, candidates.map((c) => c.id)],
  );
  expect(drawn, 'pictures that differ').toBeGreaterThan(1);
});

test('a burst runs on a locked camera, paced by what the locks left it, and gives them back', async ({
  page,
  server,
}) => {
  // A pinned exposure halves this camera's frame rate, as it does on real ones. The core has to hear
  // of that before the burst, or it fills the burst with copies of one exposure (ADR 0045).
  await page.addInitScript(() => {
    const modes = ['continuous', 'manual'];
    let settled = {};
    const settings = MediaStreamTrack.prototype.getSettings;
    MediaStreamTrack.prototype.getCapabilities = () => ({
      exposureMode: modes,
      whiteBalanceMode: modes,
      focusMode: modes,
    });
    MediaStreamTrack.prototype.getSettings = function () {
      // Said outright, because Chromium's fake camera starts in `manual`, where nothing is asked.
      const now = {
        ...settings.call(this),
        exposureMode: 'continuous',
        whiteBalanceMode: 'continuous',
        focusMode: 'continuous',
        ...settled,
      };
      return { ...now, frameRate: now.exposureMode === 'manual' ? 15 : 30 };
    };
    MediaStreamTrack.prototype.applyConstraints = async (constraints) => {
      for (const asked of constraints?.advanced ?? []) settled = { ...settled, ...asked };
    };
    window.__modes = () => settled;
  });
  await openPage(page, server);
  await startCapturing(page);
  await viewfinderIsLive(page);
  const rateInCore = () =>
    page.evaluate(async () => {
      const got = await window.sphanoramaCore.captureSession.cameraInUse();
      return got.ok ? got.value.maxBurstFps : null;
    });
  expect(await rateInCore()).toBe(30);

  const aimed = await aimAtACell(page);
  expect(await shoot(page, aimed)).toBe(true);
  expect(await rateInCore()).toBe(15);
  await untilCaptured(page);
  expect(await countCandidates(page)).toBe(5);

  await page.locator('#panel-toggle').click();
  await expect(page.locator('#locks')).toHaveText('exposure · white balance · focus · released', {
    timeout: 15000,
  });
  expect(await page.evaluate(() => window.__modes())).toMatchObject({
    exposureMode: 'continuous',
    whiteBalanceMode: 'continuous',
    focusMode: 'continuous',
  });
});

test('a burst the phone turns away from keeps nothing, and the cell is still wanted', async ({
  page,
  server,
}) => {
  await openPage(page, server);
  await startCapturing(page);
  // Off the poles, where a turn of heading is a turn of aim rather than of roll.
  const aimed = await aimAtACell(page, { offAxis: true });
  await viewfinderIsLive(page);
  expect(await shoot(page, aimed)).toBe(true);
  // Past the settle, so that there is a frame to throw away, and short of the burst's end: five
  // frames take 470 ms at the least, and a slow machine only makes the first one later.
  await page.waitForTimeout(300);
  // Seventeen degrees of aim at thirty degrees up, well outside the cell's cone.
  await hold(page, { ...aimed, alpha: aimed.alpha + 20 });
  await untilGuided(page, 'TooFast');
  await expectReadable(page.locator('#guidance'));
  expect(await candidatesIn(page, aimed.id)).toEqual([]);

  await hold(page, aimed);
  await untilHeldOn(page, aimed.id);
});
