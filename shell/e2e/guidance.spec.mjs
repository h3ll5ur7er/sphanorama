import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { quaternionFromDeviceOrientation } from '../src/access/orientation.ts';
import {
  aimAtACell, deviceOrientationLookingAt, dist, expectReadable, hold, openPage, shootACell,
  startCapturing, test,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

const LEVEL = { alpha: 0, beta: 90, gamma: 0 };

const planned = (page) => page.evaluate(async () =>
  (await window.sphanoramaCore.captureSession.getPlan()).value);

const listening = (page) => expect(page.locator('#motion-state'))
  .toContainText('DeviceOrientation', { timeout: 15000 });

test('the tests can point the phone anywhere on the sphere', () => {
  // The horizon is where the angles are degenerate, and most of a plan's cells are near it.
  const half = (degrees) => (degrees * Math.PI) / 360;
  for (let up = -90; up <= 90; up += 15) {
    for (let round = 0; round < 360; round += 15) {
      const [cy, sy, cx, sx] = [Math.cos(half(round)), Math.sin(half(round)),
        Math.cos(half(up)), Math.sin(half(up))];
      const target = { w: cy * cx, x: cy * sx, y: sy * cx, z: -sy * sx };
      const { alpha, beta, gamma } = deviceOrientationLookingAt(target);
      const got = quaternionFromDeviceOrientation(alpha, beta, gamma, 0);
      const dot = got.w * target.w + got.x * target.x + got.y * target.y + got.z * target.z;
      expect(Math.abs(dot), `${up} up, ${round} round`).toBeGreaterThan(0.9999);
    }
  }
});

test('starting plans a sphere for the camera, and maps all of it before anything is captured',
  async ({ page, server }) => {
  await openPage(page, server);
  await startCapturing(page);
  await expect(page.locator('#guidance')).toContainText(/cell \d+/, { timeout: 15000 });
  const plan = await planned(page);
  expect(plan.nodes.length).toBeGreaterThan(8);
  expect(plan.spec.horizontalFovDeg).toBeGreaterThan(0);
  expect(new Set(plan.nodes.map((n) => n.ringIndex)).size).toBeGreaterThan(2);

  await page.locator('#panel-toggle').click();
  await expect(page.locator('#coverage-map .cell[data-state="hole"]'))
    .toHaveCount(plan.nodes.length, { timeout: 15000 });
  await expect(page.locator('#coverage-map .cell')).toHaveCount(plan.nodes.length);

  // The map's centre line is painted over the cell straight ahead, and must not take its press.
  await page.locator('#coverage-map .cell[style*="left: 50%"]').first().click({ timeout: 5000 });
  await expect(page.locator('#strip-heading')).toContainText(/nothing captured/i);
  // Said outright, since today the line is also too thin for the press to land on.
  expect(await page.evaluate(() => getComputedStyle(
    document.querySelector('#coverage-map'), '::after').pointerEvents)).toBe('none');
});

test('the cells you can see are marked where the picture shows them', async ({ page, server }) => {
  await page.setViewportSize({ width: 400, height: 900 });
  await openPage(page, server);
  await startCapturing(page);
  await listening(page);
  await expect(page.locator('#camera-state')).toContainText(/\d+×\d+/, { timeout: 15000 });

  // Off the cell straight ahead, because the crop cannot move the middle of the picture.
  const aside = { ...LEVEL, alpha: 12 };
  // Both axes, because a window crops only one of them.
  const spots = () => page.evaluate(() => [...document.querySelectorAll(
    '#cell-layer .cell-ring:not([hidden])')].map((ring) => `${ring.style.left},${ring.style.top}`));
  await hold(page, aside);
  await expect.poll(async () => (await spots()).length, { timeout: 15000 }).toBeGreaterThan(0);
  const tall = await spots();
  expect(tall[0]).toMatch(/^-?[\d.]+%,-?[\d.]+%$/);

  // The markers are placed in fractions of the picture, so their layer is the picture's size.
  const boxes = await page.evaluate(() => ['#cell-layer', '#viewfinder'].map((id) => {
    const { left, top, width, height } = document.querySelector(id).getBoundingClientRect();
    return [left, top, width, height].map(Math.round);
  }));
  expect(boxes[0]).toEqual(boxes[1]);

  // Another window crops the picture elsewhere. They are redrawn when a reading arrives.
  await page.setViewportSize({ width: 900, height: 400 });
  await expect.poll(async () => {
    await hold(page, aside);
    return (await spots()).join(' ');
  }, { timeout: 15000 }).not.toBe(tall.join(' '));
});

test('the off-screen arrow stays away while the target is in view, and a captured cell looks it',
  async ({ page, server }) => {
  // Both are for the stylesheet to get wrong: the arrow's `display` beats the browser's own rule
  // for `[hidden]`, and a captured ring's colour has to beat the plain ring's.
  await openPage(page, server);
  await expect(page.locator('#target-arrow')).toBeHidden();
  await startCapturing(page);
  await listening(page);
  for (let alpha = 0; alpha < 360; alpha += 45) {
    await hold(page, { ...LEVEL, alpha });
    await page.evaluate(() => new Promise((done) => { requestAnimationFrame(() => done()); }));
    await expect(page.locator('#target-arrow'), `alpha ${alpha}`).toBeHidden();
  }

  await shootACell(page);
  const captured = page.locator('#cell-layer .cell-ring[data-captured="true"]:not([hidden])');
  await expect(captured).toHaveCount(1, { timeout: 15000 });
  for (const part of ['.ring-fill', '.ring-track']) {
    await expect(captured.locator(part)).toHaveCSS('stroke', 'rgb(142, 224, 106)');
  }
  await expect(page.locator('#target-arrow')).toBeHidden();
});

test('the guidance line can be read while capturing, and says when the sphere is done',
  async ({ page, server }) => {
  await page.setViewportSize({ width: 412, height: 838 });
  await openPage(page, server);
  await startCapturing(page);
  await aimAtACell(page);

  const line = page.locator('#guidance');
  await expect(line).toContainText(`0/${(await planned(page)).nodes.length} done`);
  for (const [width, height] of [[412, 838], [838, 412], [320, 568]]) {
    await page.setViewportSize({ width, height });
    await expectReadable(line);
    // Beside the circle to aim with, not over it.
    const apart = await page.evaluate(() => {
      const circle = document.querySelector('#horizon-group circle').getBoundingClientRect();
      const text = document.getElementById('guidance').getBoundingClientRect();
      return Math.max(circle.top - text.bottom, text.top - circle.bottom);
    });
    expect(apart).toBeGreaterThan(0);
    expect(apart).toBeLessThan(60);
  }

  // The last cell is minutes of aiming away, so the core's answer is given for it.
  await page.evaluate(() => {
    const session = window.sphanoramaCore.captureSession;
    const real = session.onMotion;
    session.onMotion = async (samples) => {
      const answer = await real(samples);
      return answer.ok ? { ok: true, value: { ...answer.value, action: 'SphereDone' } } : answer;
    };
  });
  await expect(line).toContainText('sphere complete', { timeout: 15000 });
  await expectReadable(line);
});

test('a complete sphere switches the camera off and leads to the preview', async ({ page, server }) => {
  await openPage(page, server);
  // The last cell is minutes of aiming away, so the core's answers are given for it.
  await page.evaluate(() => {
    const session = window.sphanoramaCore.captureSession;
    const { onMotion, coverage } = session;
    session.onMotion = async (samples) => {
      const answer = await onMotion(samples);
      return answer.ok ? { ok: true, value: { ...answer.value, action: 'SphereDone' } } : answer;
    };
    session.coverage = async () => {
      const answer = await coverage();
      const { nodesTotal } = answer.value;
      return { ok: true, value: { ...answer.value, nodesSatisfied: nodesTotal, holes: [] } };
    };
  });
  await page.locator('#enable').click();
  await expect(page.locator('#stage')).toContainText(/complete.*preview/, { timeout: 15000 });
  await expect(page.locator('#camera-state')).toHaveText('off');
  await expect(page.locator('#build-button')).toBeVisible();
});
