import { test, expect } from './phone.mjs';
import { existsSync, readFileSync } from 'node:fs';

import {
  aimAtACell, dist, hold, openPage, rotate, serve, shoot, shootACell, startCapturing, untilSaved,
  viewfinderIsLive,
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
  // The whole of ADR 0071 in one place: the real engines in the browser's core, a build paced by
  // the page's polls, and the panorama's pixels back across the worker onto a canvas. Every piece
  // is tested against a fake somewhere else; this is the only place a captured frame becomes a
  // panorama on screen, and the only check that would notice the runtime going back to the null
  // engines, whose build fails at its first step.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    const aimed = await aimAtACell(page, { offAxis: true });
    await viewfinderIsLive(page);
    expect(await shoot(page, aimed)).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, {
      timeout: 15000,
    });
    // The build reads the capture from disk.
    await untilSaved(page);

    await page.locator('#panel-toggle').click();
    // Nothing is shown before there is something to show. Asserted on the page rather than on the
    // attribute, because an author `display` beats `hidden` and the client's tests see only the
    // attribute.
    await expect(page.locator('#build-canvas')).toBeHidden();
    await page.locator('#build-button').click();
    await expect(page.locator('#build-status')).toContainText(/built/i, { timeout: 60000 });
    const canvas = page.locator('#build-canvas[data-preview="ready"]');
    await expect(canvas).toBeVisible();
    // One cell of a sphere leaves most of it open, judged by the browser's own planner where the
    // solve placed the frame (ADR 0085) — the one place that judgement crosses the worker.
    const open = /About [\d.]+% of the sphere is still open\. Capture the cells that are left/;
    await expect(page.locator('#build-status')).toContainText(open, { timeout: 15000 });
    // And one frame has no neighbour to be matched with, so the sensor is all that placed it.
    await expect(page.locator('#build-status'))
      .toContainText('1 of 1 frames could not be matched and was placed by the sensor.');

    // Where the cell's centre lands, and the point opposite it, by `utilities/equirect`'s
    // convention: the camera looks down -Z, longitude 0 is -Z and grows toward +X, +Y is up.
    const centre = equirectPixelOf(rotate(aimed.orientation, { x: 0, y: 0, z: -1 }), 2048, 1024);
    const opposite = equirectPixelOf(rotate(aimed.orientation, { x: 0, y: 0, z: 1 }), 2048, 1024);
    const beside = { column: (centre.column + 512) % 2048, row: centre.row };
    const mirrored = { column: centre.column, row: 1023 - centre.row };
    const drawn = await page.evaluate(({ centre: c, opposite: o, beside: b, mirrored: m }) => {
      const target = document.getElementById('build-canvas');
      const pixels = target.getContext('2d').getImageData(0, 0, target.width, target.height).data;
      const isLit = (at) => pixels[at] !== 0 || pixels[at + 1] !== 0 || pixels[at + 2] !== 0;
      let lit = 0;
      for (let at = 0; at < pixels.length; at += 4) if (isLit(at)) lit += 1;
      const litAt = ({ column, row }) => isLit((row * target.width + column) * 4);
      return {
        width: target.width, height: target.height, lit,
        centreLit: litAt(c), oppositeLit: litAt(o), besideLit: litAt(b), mirroredLit: litAt(m),
      };
    }, { centre, opposite, beside, mirrored });
    // The width the page asked for, and the equirectangular shape.
    expect(drawn.width).toBe(2048);
    expect(drawn.height).toBe(1024);
    // One cell's frame: some of the sphere and not all of it. A canvas painted from a preview the
    // core never drew would be dark throughout, and a frame smeared over the sphere lit throughout.
    expect(drawn.lit).toBeGreaterThan(0);
    expect(drawn.lit).toBeLessThan(drawn.width * drawn.height / 2);
    // And placed: lit where the cell looks, dark behind it, a quarter turn beside it and in its
    // reflection in the horizon. The count alone cannot see a frame flipped, turned, or blitted
    // into a corner unprojected; this can. The build places the frame at the pose measured when
    // the burst fired, which is inside the cell's acceptance cone and far inside the frame's
    // half-width, so the centre is lit with room to spare. A quarter turn is past any lens's
    // half-width and the sixty degrees to the reflection past its half-height, so both are dark.
    expect(drawn.centreLit, `the cell's centre, ${JSON.stringify(centre)}`).toBe(true);
    expect(drawn.oppositeLit, `opposite the cell, ${JSON.stringify(opposite)}`).toBe(false);
    expect(drawn.besideLit, `a quarter turn beside it, ${JSON.stringify(beside)}`).toBe(false);
    expect(drawn.mirroredLit, `its reflection in the horizon, ${JSON.stringify(mirrored)}`)
      .toBe(false);

    // And it can be kept: the same picture as a file, called what it is.
    await expect(page.locator('#build-save-note')).toContainText(/small preview/i);
    const saving = page.waitForEvent('download');
    await page.locator('#build-save').click();
    const saved = await saving;
    expect(saved.suggestedFilename()).toBe('sphanorama-preview.jpg');
    const file = readFileSync(await saved.path());
    const shown = await page.evaluate(async (bytes) => {
      const image = await createImageBitmap(new Blob([Uint8Array.from(bytes)], { type: 'image/jpeg' }));
      const read = (source) => {
        // On black, which is what a JPEG makes of the parts nothing was captured for.
        const context = new OffscreenCanvas(2048, 1024).getContext('2d');
        context.fillRect(0, 0, 2048, 1024);
        context.drawImage(source, 0, 0);
        return context.getImageData(0, 0, 2048, 1024).data;
      };
      const [got, want] = [read(image), read(document.getElementById('build-canvas'))];
      let off = 0;
      for (let at = 0; at < got.length; at += 1) off += Math.abs(got[at] - want[at]);
      return { width: image.width, height: image.height, off: off / got.length };
    }, [...file]);
    expect(file.subarray(0, 3).toString('hex')).toBe('ffd8ff');
    expect(shown.width).toBe(2048);
    expect(shown.height).toBe(1024);
    expect(shown.off).toBeLessThan(3);

    // And a fill is not offered: one cell of a sphere leaves the rest of the plan to shoot, which
    // the guide already leads to (ADR 0086). Asked of the core across the worker too, whose refusal
    // is about the capture rather than the gaps or the capture they were judged against, so any
    // will do; the plan is left as it was.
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

test('a sphere from before the last capture cannot come back as this one', async ({ page }) => {
  // The whole tier generation, end to end, in the one place every piece of it meets: the token in
  // the OPFS index, the token in the session document, a reload between them, and the C ABI in
  // the middle. Unit tests cover each half against a fake; nothing else runs the real chain.
  //
  // The failure it is about does not look like one. Frame identities restart at 1 in every
  // session and the tier does not, so a second capture writes its own frames under the names the
  // first capture's document still carries — right identities, right size, really on disk. A
  // resume of the first project adopts them, pins them and builds a sphere out of somebody else's
  // pixels, with nothing failing anywhere (ADR 0035).
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });

    // A cell, so the session has frames in the tier and a document that names them. Cooling
    // spills a committed cell (ADR 0023), which is what puts them in the OPFS file at all.
    const aimed = await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await shoot(page, aimed)).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, { timeout: 15000 });

    // Durability is eventual by design (ADR 0014): ask for it rather than racing the timer.
    await untilSaved(page);
    const first = await page.evaluate(async () => {
      const listed = await window.sphanoramaCore.project.list();
      return listed.ok && listed.value.length === 1 ? listed.value[0].id : null;
    });
    expect(first).not.toBeNull();

    await page.reload();
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });

    // Nothing on this fresh page has enabled anything, so the core has been told no camera and no
    // motion capability. Since ADR 0044 the sensor is what a resume establishes first, and this
    // is the only thing it can say — worth asserting rather than skipping past, because it is
    // also the answer a real device with no sensors gets.
    const beforeEnabling = await page.evaluate(
      (id) => window.sphanoramaCore.captureSession.resume(id), first);
    expect(beforeEnabling.ok).toBe(false);
    expect(beforeEnabling.status.code).toBe('SensorUnavailable');

    // Then the same tier, through the offer the page makes, which starts motion and opens a
    // camera on the way. It succeeds — and a success is a stronger statement than the refusal
    // this used to assert, because every stage had to pass to reach it: the document was written
    // (so the tier answered when it was checkpointed), it parsed, its token matched the one the
    // index came back with, and the store took back every frame it names.
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });

    // And now a different sphere is started on this device, which empties the tier (ADR 0034) and
    // fills it again from identity 1. Through a second reload and the enable button rather than
    // through the core: `enable` hides itself once it has run, and a `begin` driven straight
    // through the facade would have to open a camera the resume above is already holding.
    await page.reload();
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await page.locator('#enable').click();
    await page.locator('#ask-go').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });

    const afterAnotherCapture = await page.evaluate(async (id) => {
      // Ended first, or the refusal below would be the one about a session already being in
      // progress — the same status code for an entirely different reason. Ending closes the
      // camera, which costs nothing here: the tier is checked long before one is opened.
      await window.sphanoramaCore.captureSession.end();
      return window.sphanoramaCore.captureSession.resume(id);
    }, first);
    expect(afterAnotherCapture.ok).toBe(false);
    expect(afterAnotherCapture.status.code).toBe('FailedPrecondition');
    expect(afterAnotherCapture.status.detail).toContain('spill tier');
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
    await expect(page.locator('#build-status')).toContainText(/built/i, { timeout: 60000 });
    await expect(page.locator('#build-status')).toContainText('of 2 frames');
  } finally {
    await server.close();
  }
});
