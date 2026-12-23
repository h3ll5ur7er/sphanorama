import { test, expect } from './phone.mjs';
import { existsSync } from 'node:fs';

import {
  aimAtACell,
  dist,
  hold,
  openPage,
  rotate,
  serve,
  shoot,
  shootACell,
  startCapturing,
  untilBuilt,
  untilSaved,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

function equirectPixelOf(direction, width, height) {
  const longitude = Math.atan2(direction.x, -direction.z);
  const latitude = Math.asin(Math.max(-1, Math.min(1, direction.y)));
  const column = Math.floor((longitude / (2 * Math.PI) + 0.5) * width);
  const row = Math.floor((0.5 - latitude / Math.PI) * height);
  return { column: ((column % width) + width) % width, row: Math.min(height - 1, Math.max(0, row)) };
}

test('a capture builds into a preview the page draws', async ({ page }) => {
  // A photo that was captured becomes a panorama on the screen (ADR 0071), by the core's own engines: a
  // runtime that was left with null ones fails at the build's first step.
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    const aimed = await shootACell(page, { offAxis: true });
    // The build reads the capture from disk.
    await untilSaved(page);

    await page.locator('#panel-toggle').click();
    // Looked for on the page, and not by the attribute: a `display` in the stylesheet beats `hidden`.
    await expect(page.locator('#build-canvas')).toBeHidden();
    await page.locator('#build-button').click();
    await untilBuilt(page);
    const canvas = page.locator('#build-canvas[data-preview="ready"]');
    await expect(canvas).toBeVisible();
    // One cell leaves most of the sphere open, judged where the build placed its photo (ADR 0085).
    const open = /About [\d.]+% of the sphere is still open\. Capture the cells that are left/;
    await expect(page.locator('#build-status')).toContainText(open, { timeout: 15000 });
    // One frame has no neighbour to be matched with, so only the sensor placed it.
    await expect(page.locator('#build-status')).toContainText(
      '1 of 1 frames could not be matched and was placed by the sensor.',
    );

    // Where the cell's centre lands, and the point opposite it, by `utilities/equirect`'s
    // convention: the camera looks down -Z, longitude 0 is -Z and grows toward +X, +Y is up.
    const centre = equirectPixelOf(rotate(aimed.orientation, { x: 0, y: 0, z: -1 }), 2048, 1024);
    const opposite = equirectPixelOf(rotate(aimed.orientation, { x: 0, y: 0, z: 1 }), 2048, 1024);
    const beside = { column: (centre.column + 512) % 2048, row: centre.row };
    const mirrored = { column: centre.column, row: 1023 - centre.row };
    const drawn = await page.evaluate(
      ({ centre: c, opposite: o, beside: b, mirrored: m }) => {
        const target = document.getElementById('build-canvas');
        const pixels = target.getContext('2d').getImageData(0, 0, target.width, target.height).data;
        const isLit = (at) => pixels[at] !== 0 || pixels[at + 1] !== 0 || pixels[at + 2] !== 0;
        let lit = 0;
        for (let at = 0; at < pixels.length; at += 4) if (isLit(at)) lit += 1;
        const litAt = ({ column, row }) => isLit((row * target.width + column) * 4);
        return {
          width: target.width,
          height: target.height,
          lit,
          centreLit: litAt(c),
          oppositeLit: litAt(o),
          besideLit: litAt(b),
          mirroredLit: litAt(m),
        };
      },
      { centre, opposite, beside, mirrored },
    );
    // The width the page asked for, and the equirectangular shape.
    expect(drawn.width).toBe(2048);
    expect(drawn.height).toBe(1024);
    // One cell's frame covers some of the sphere. A preview that was never drawn is dark, and one smeared
    // over the sphere is lit all over.
    expect(drawn.lit).toBeGreaterThan(0);
    expect(drawn.lit).toBeLessThan((drawn.width * drawn.height) / 2);
    // And in its place: lit where the cell looks, and dark behind it, a quarter turn beside it and at its
    // reflection in the horizon, all of them further off than the edge of any lens. A frame that is
    // flipped, turned or not projected is lit somewhere else.
    expect(drawn.centreLit, `the cell's centre, ${JSON.stringify(centre)}`).toBe(true);
    expect(drawn.oppositeLit, `opposite the cell, ${JSON.stringify(opposite)}`).toBe(false);
    expect(drawn.besideLit, `a quarter turn beside it, ${JSON.stringify(beside)}`).toBe(false);
    expect(drawn.mirroredLit, `its reflection in the horizon, ${JSON.stringify(mirrored)}`).toBe(false);

    // A fill is not offered, because the guide leads to the rest of the cells already (ADR 0086). The core
    // refuses one for the same reason, whatever gaps it is given.
    await expect(page.locator('#build-fill')).toBeHidden();
    const refused = await page.evaluate(async () => {
      const core = window.sphanoramaCore.captureSession;
      const before = (await core.getPlan()).value.nodes.length;
      const answer = await core.fillGaps({
        gaps: [{ target: { w: 1, x: 0, y: 0, z: 0 }, solidAngleFraction: 0.01 }],
        judged: { project: 1, session: 1, nextCandidate: 1n },
      });
      const after = (await core.getPlan()).value.nodes.length;
      return { ok: answer.ok, detail: answer.ok ? '' : answer.status.detail, before, after };
    });
    expect(refused.ok).toBe(false);
    expect(refused.detail).toMatch(/cells of the plan are still to shoot/);
    expect(refused.after).toBe(refused.before);
  } finally {
    await server.close();
  }
});

test('gaps added to the plan are cells the guide leads to', async ({ page }) => {
  const server = await serve();
  try {
    await openPage(page, server);
    // A real one needs every cell of a sphere. So the page is told of a plan of one cell, which it then
    // finishes, and the core's own plan stands in for the one that a fill answers.
    await page.evaluate(() => {
      const capture = window.sphanoramaCore.captureSession;
      const ask = capture.getPlan;
      capture.getPlan = async () => {
        const got = await ask.call(capture);
        return { ...got, value: { ...got.value, nodes: got.value.nodes.slice(0, 1) } };
      };
      capture.fillGaps = () => ask.call(capture);
      // One photo has no neighbour to match, and no gap is offered beside photos nobody could place.
      const builds = window.sphanoramaCore.panoramaBuild;
      const poll = builds.poll;
      builds.poll = async (build) => {
        const got = await poll.call(builds, build);
        return got.ok ? { ...got, value: { ...got.value, framesPlacedBySensor: 0 } } : got;
      };
    });
    await startCapturing(page);
    const { alpha, beta, gamma } = await shootACell(page);
    await untilSaved(page);
    await page.locator('#panel-toggle').click();
    await page.locator('#build-button').click();
    await expect(page.locator('#build-fill')).toBeVisible({ timeout: 60000 });
    const rings = page.locator('#cell-layer .cell-ring:not([hidden])');
    await hold(page, { alpha, beta, gamma });
    await expect(rings).toHaveCount(1);

    await page.locator('#build-fill').click();
    await expect(page.locator('#build-status')).toContainText('follow the guide to them');
    await hold(page, { alpha, beta, gamma });
    await expect.poll(() => rings.count()).toBeGreaterThan(1);
  } finally {
    await server.close();
  }
});

test('a build pressed while a burst fills has the cell of that burst in it', async ({ page }) => {
  // It waits for the burst, and then for its photos: a build reads what is written down.
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await shootACell(page);
    await untilSaved(page);
    const aimed = await aimAtACell(page);
    expect(await shoot(page, aimed)).toBe(true);
    await page.evaluate(() => document.getElementById('build-button').click());
    await untilBuilt(page);
    await expect(page.locator('#build-status')).toContainText('of 2 frames');
  } finally {
    await server.close();
  }
});
