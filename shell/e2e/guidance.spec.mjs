import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { quaternionFromDeviceOrientation } from '../src/access/orientation.ts';
import {
  aimAtACell,
  deviceOrientationLookingAt,
  dist,
  expectReadable,
  hold,
  openPage,
  rotate,
  shoot,
  shootACell,
  startCapturing,
  test,
  untilAtRest,
  untilCameraOff,
  untilGuided,
  untilSensing,
  viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

const LEVEL = { alpha: 0, beta: 90, gamma: 0 };

const planned = (page) =>
  page.evaluate(async () => (await window.sphanoramaCore.captureSession.getPlan()).value);

/** The attitude of a phone held level, `round` degrees to the left of straight ahead and `up`. */
function lookingAt(round, up) {
  const half = (degrees) => (degrees * Math.PI) / 360;
  const [cy, sy, cx, sx] = [
    Math.cos(half(round)),
    Math.sin(half(round)),
    Math.cos(half(up)),
    Math.sin(half(up)),
  ];
  return { w: cy * cx, x: cy * sx, y: sy * cx, z: -sy * sx };
}

test('the tests can point the phone anywhere on the sphere', () => {
  // The horizon is where the angles are degenerate, and most of a plan's cells are near it.
  for (let up = -90; up <= 90; up += 15) {
    for (let round = 0; round < 360; round += 15) {
      const target = lookingAt(round, up);
      const { alpha, beta, gamma } = deviceOrientationLookingAt(target);
      const got = quaternionFromDeviceOrientation(alpha, beta, gamma, 0);
      const dot = got.w * target.w + got.x * target.x + got.y * target.y + got.z * target.z;
      expect(Math.abs(dot), `${up} up, ${round} round`).toBeGreaterThan(0.9999);
    }
  }
});

test('starting plans a sphere for the camera, and maps all of it before anything is captured', async ({
  page,
  server,
}) => {
  await openPage(page, server);
  await startCapturing(page);
  await untilGuided(page, /./);
  const plan = await planned(page);
  expect(plan.nodes.length).toBeGreaterThan(8);
  expect(plan.spec.horizontalFovDeg).toBeGreaterThan(0);
  expect(new Set(plan.nodes.map((n) => n.ringIndex)).size).toBeGreaterThan(2);

  await page.locator('#panel-toggle').click();
  await expect(page.locator('#coverage-map .cell[data-state="hole"]')).toHaveCount(plan.nodes.length, {
    timeout: 15000,
  });
  await expect(page.locator('#coverage-map .cell')).toHaveCount(plan.nodes.length);

  // The map's centre line is painted over the cell straight ahead, and must not take its press.
  const ahead = page.locator('#coverage-map .cell[style*="left: 50%"]').first();
  await ahead.click({ timeout: 5000 });
  await expect(ahead).toHaveAttribute('aria-pressed', 'true');
  // Looked at as well, because the line is so thin that the press above may miss it.
  expect(
    await page.evaluate(
      () => getComputedStyle(document.querySelector('#coverage-map'), '::after').pointerEvents,
    ),
  ).toBe('none');
});

test('the cells you can see are marked where the picture shows them', async ({ page, server }) => {
  await page.setViewportSize({ width: 400, height: 900 });
  await openPage(page, server);
  await startCapturing(page);
  await untilSensing(page);
  await viewfinderIsLive(page);

  // Off the cell straight ahead, because the crop cannot move the middle of the picture.
  const aside = { ...LEVEL, alpha: 12 };
  // Both axes, because a window crops only one of them.
  const spots = () =>
    page.evaluate(() =>
      [...document.querySelectorAll('#cell-layer .cell-ring:not([hidden])')].map(
        (ring) => `${ring.style.left},${ring.style.top}`,
      ),
    );
  await hold(page, aside);
  await expect.poll(async () => (await spots()).length, { timeout: 15000 }).toBeGreaterThan(0);
  const tall = await spots();
  expect(tall[0]).toMatch(/^-?[\d.]+%,-?[\d.]+%$/);

  // The markers are placed in fractions of the picture, so their layer is the picture's size.
  const boxes = await page.evaluate(() =>
    ['#cell-layer', '#viewfinder'].map((id) => {
      const { left, top, width, height } = document.querySelector(id).getBoundingClientRect();
      return [left, top, width, height].map(Math.round);
    }),
  );
  expect(boxes[0]).toEqual(boxes[1]);

  // Another window crops the picture elsewhere. They are redrawn when a reading arrives.
  await page.setViewportSize({ width: 900, height: 400 });
  await expect
    .poll(
      async () => {
        await hold(page, aside);
        return (await spots()).join(' ');
      },
      { timeout: 15000 },
    )
    .not.toBe(tall.join(' '));
});

/** A camera whose picture turns with the phone, as a phone's does. `__turn(width, height)` turns it. */
const turningCamera = ([width, height]) => {
  const canvas = document.createElement('canvas');
  window.__turn = (w, h) => {
    canvas.width = w;
    canvas.height = h;
  };
  window.__turn(width, height);
  setInterval(() => canvas.getContext('2d').fillRect(0, 0, 1, 1), 50);
  navigator.mediaDevices.getUserMedia = async () => {
    const stream = canvas.captureStream(20);
    const [track] = stream.getVideoTracks();
    const settings = track.getSettings.bind(track);
    track.getSettings = () => ({ ...settings(), width: canvas.width, height: canvas.height, frameRate: 30 });
    return stream;
  };
};

/** How far each ring in the picture is from its cell, in pixels, by a projection of the test's own. */
async function strayOfTheRings(page, { nodes }, attitude) {
  const { width, height, video, rings } = await page.evaluate(() => {
    const box = document.querySelector('#viewfinder').getBoundingClientRect();
    const { videoWidth, videoHeight } = document.querySelector('#viewfinder');
    return {
      width: box.width,
      height: box.height,
      video: [videoWidth, videoHeight],
      rings: [...document.querySelectorAll('#cell-layer .cell-ring:not([hidden])')].map((ring) => {
        const at = ring.getBoundingClientRect();
        return { node: Number(ring.dataset.node), x: at.x + at.width / 2, y: at.y + at.height / 2 };
      }),
    };
  });
  // The app takes every camera to see 66 degrees along the longer edge of its picture.
  const focal =
    (Math.max(...video) / 2 / Math.tan((33 * Math.PI) / 180)) * Math.max(width / video[0], height / video[1]);
  const back = { w: attitude.w, x: -attitude.x, y: -attitude.y, z: -attitude.z };
  return rings.map((ring) => {
    const { targetOrientation } = nodes.find(({ id }) => id === ring.node);
    const seen = rotate(back, rotate(targetOrientation, { x: 0, y: 0, z: -1 }));
    return {
      fromCentre: Math.hypot(ring.x - width / 2, ring.y - height / 2),
      off: Math.hypot(
        ring.x - (width / 2 + focal * (seen.x / -seen.z)),
        ring.y - (height / 2 - focal * (seen.y / -seen.z)),
      ),
    };
  });
}

const PORTRAIT = { window: { width: 412, height: 915 }, picture: [960, 1280] };
const LANDSCAPE = { window: { width: 915, height: 412 }, picture: [1280, 960] };

for (const [begun, first, then] of [
  ['portrait', PORTRAIT, LANDSCAPE],
  ['landscape', LANDSCAPE, PORTRAIT],
]) {
  test(`the markers stay on their cells when a phone held in ${begun} is turned`, async ({
    page,
    server,
  }) => {
    await page.setViewportSize(first.window);
    await page.addInitScript(turningCamera, first.picture);
    await openPage(page, server);
    await startCapturing(page);
    await untilSensing(page);
    await viewfinderIsLive(page);
    const plan = await planned(page);

    // Turning the phone turns the picture under the cells, and the attitude the page draws from is
    // the picture's, so it is the same before and after.
    const attitude = lookingAt(7, 6);
    for (const { window: size, picture } of [first, then]) {
      await page.setViewportSize(size);
      await page.evaluate(([w, h]) => window.__turn(w, h), picture);
      await expect
        .poll(() => page.evaluate(() => document.querySelector('#viewfinder').videoWidth))
        .toBe(picture[0]);
      await expect
        .poll(
          async () => {
            await hold(page, deviceOrientationLookingAt(attitude));
            const rings = await strayOfTheRings(page, plan, attitude);
            // One near the middle would be right through any lens.
            return rings.some(({ fromCentre }) => fromCentre > 60)
              ? Math.round(Math.max(...rings.map(({ off }) => off)))
              : null;
          },
          { timeout: 15000, message: `the picture is ${picture.join(' by ')}` },
        )
        .toBe(0);
    }
  });
}

test('the off-screen arrow stays away while the target is in view, and a captured cell looks it', async ({
  page,
  server,
}) => {
  // Both are for the stylesheet to get wrong: the arrow's `display` beats the browser's own rule
  // for `[hidden]`, and a captured ring's colour has to beat the plain ring's.
  await openPage(page, server);
  await expect(page.locator('#target-arrow')).toBeHidden();
  await startCapturing(page);
  await untilSensing(page);
  for (let alpha = 0; alpha < 360; alpha += 45) {
    await hold(page, { ...LEVEL, alpha });
    await page.evaluate(
      () =>
        new Promise((done) => {
          requestAnimationFrame(() => done());
        }),
    );
    await expect(page.locator('#target-arrow'), `alpha ${alpha}`).toBeHidden();
  }

  await shootACell(page);
  const captured = page.locator('#cell-layer .cell-ring[data-captured="true"]:not([hidden])');
  await expect(captured).toHaveCount(1, { timeout: 15000 });
  for (const part of ['.ring-fill', '.ring-track']) {
    await expect(captured.locator(part)).toHaveCSS('stroke', 'rgb(142, 224, 106)');
  }
});

test('once a cell has its photos an arrow leads to the next one, on whichever side it is', async ({
  page,
  server,
}) => {
  await openPage(page, server);
  await startCapturing(page);
  const { id, orientation } = await shootACell(page, { offAxis: true });
  const { nodes } = await planned(page);
  const ahead = (q) => rotate(q, { x: 0, y: 0, z: -1 });
  const from = ahead(orientation);
  const away = nodes
    .filter((cell) => cell.id !== id)
    .map((cell) => {
      const to = ahead(cell.targetOrientation);
      return Math.round((Math.acos(from.x * to.x + from.y * to.y + from.z * to.z) * 180) / Math.PI);
    });
  const arrow = page.locator('#target-arrow');
  const pointsAt = () => arrow.locator('svg').evaluate((glyph) => parseFloat(glyph.style.transform.slice(7)));

  // Turned about the axis it looks along, the phone stays on its cell and the arrow goes round it. A
  // wide window shows as much to its sides as the arrow has to point past.
  const everyWay = [0, 90, 180, 270];
  let level = null;
  for (const [width, height, rolls] of [
    [412, 915, everyWay],
    [320, 568, everyWay],
    [915, 412, [0, 180]],
    [568, 320, [0, 180]],
  ]) {
    await page.setViewportSize({ width, height });
    for (const roll of rolls) {
      const [c, s] = [Math.cos((roll * Math.PI) / 360), Math.sin((roll * Math.PI) / 360)];
      const { w, x, y, z } = orientation;
      await hold(
        page,
        deviceOrientationLookingAt({
          w: w * c - z * s,
          x: x * c + y * s,
          y: y * c - x * s,
          z: z * c + w * s,
        }),
      );
      await expect(arrow.locator('.arrow-away')).toHaveText(`${Math.min(...away)}°`);
      level ??= await pointsAt();
      const turnedBy = async () => Math.round((await pointsAt()) - level + 720) % 360;
      await expect.poll(turnedBy, { message: `rolled ${roll}` }).toBe(roll);
      await expect(arrow).toBeVisible();
      await expectReadable(arrow);
    }
  }
});

test('a phone held still leaves the page as it is', async ({ page, server }) => {
  await openPage(page, server);
  await startCapturing(page);
  await untilSensing(page);
  const written = await page.evaluate(async () => {
    // Between two cells, so that nothing counts down.
    const reading = { alpha: 17, beta: 112, gamma: 0 };
    const sending = setInterval(() => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', reading));
    }, 16);
    const wait = (ms) =>
      new Promise((done) => {
        setTimeout(done, ms);
      });
    await wait(500);
    const seen = new Set();
    const watch = new MutationObserver((changes) => {
      for (const { target, attributeName } of changes) {
        const on = target.id || target.parentElement?.id || target.getAttribute('class');
        seen.add(`${on} ${attributeName ?? 'text'}`);
      }
    });
    watch.observe(document.body, { attributes: true, childList: true, characterData: true, subtree: true });
    await wait(1000);
    clearInterval(sending);
    return [...seen];
  });
  expect(written).toEqual([]);
});

test('the guidance line can be read while capturing, and says when the sphere is done', async ({
  page,
  server,
}) => {
  await page.setViewportSize({ width: 412, height: 838 });
  await openPage(page, server);
  await startCapturing(page);
  await aimAtACell(page);

  const line = page.locator('#guidance');
  await expect(line).toContainText(`0/${(await planned(page)).nodes.length} done`);
  for (const [width, height] of [
    [412, 838],
    [838, 412],
    [320, 568],
  ]) {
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

test('a cell to be retaken comes before the other open ones, and the line names it', async ({
  page,
  server,
}) => {
  await page.setViewportSize({ width: 320, height: 568 });
  await openPage(page, server);
  await startCapturing(page);
  const retaken = await shootACell(page);
  const finished = await shootACell(page);
  const line = page.locator('#guidance');
  // In no cell, and near others that are open.
  const between = { alpha: 17, beta: 112, gamma: 0 };
  await hold(page, between);
  await expect(line).toHaveText(/^cell \d+ · 2\/\d+ done$/, { timeout: 15000 });
  await expect(line).not.toContainText(`cell ${retaken.id} `);

  await page.locator('#panel-toggle').click();
  await page.locator('#coverage-map .cell[data-state="covered"]').first().click();
  await expect(page.locator('#strip-heading')).toContainText(`Cell ${retaken.id}:`);
  await page.getByRole('button', { name: 'Retake this cell' }).click();
  await expect(page.locator('#panel')).toHaveAttribute('data-open', 'false');
  await hold(page, between);
  await expect(line).toHaveText(new RegExp(`^retake cell ${retaken.id} · 1/\\d+ done$`), { timeout: 15000 });
  await expect(page.locator('#target-arrow')).toBeVisible();

  // In a cell that is done the core names that one, and the page leads on.
  await hold(page, finished);
  await expect(line).toContainText(`cell ${finished.id} · already captured · retake cell ${retaken.id} ·`, {
    timeout: 15000,
  });
  await expectReadable(line);
  await shoot(page, retaken);
  await expect(line).toContainText(`cell ${retaken.id} · captured · 2/`, { timeout: 15000 });
  await hold(page, between);
  await expect(line).toHaveText(/^cell \d+ · 2\/\d+ done$/, { timeout: 15000 });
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
  await untilAtRest(page);
  await expect(page.locator('#stage')).toContainText(/complete.*preview/);
  await untilCameraOff(page);
  await expect(page.locator('#build-button')).toBeVisible();
});
