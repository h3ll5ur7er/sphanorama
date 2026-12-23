// What the browser tests share: serving the built bundle, starting a capture, aiming the phone at a
// cell, and waiting for the viewfinder.
//
// The tests run against dist/, not the dev server: what ships is what is tested. Chromium's fake
// media device stands in for a camera, so the enable path runs for real.
import { expect } from '@playwright/test';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';
import { startServer } from '../../tools/static_server.mjs';
import { quaternionFromDeviceOrientation } from '../src/access/orientation.ts';
import { test as phone } from './phone.mjs';

export const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../..');

export const dist = resolve(repoRoot, 'dist');

// The base the bundle was built with: Pages serves a project site from /<repo>/, and a bundle built
// for that prefix finds none of its files when it is served at /.
export const basePath = process.env.SPHANORAMA_BASE ?? '/';

export async function serve() {
  return startServer({ roots: [dist], basePath });
}

/** A test on a phone held still, with a server of its own. */
export const test = phone.extend({
  server: async ({}, use) => {
    const server = await serve();
    await use(server);
    await server.close();
  },
});

const SOON = { timeout: 15000 };

/** Waits until the page has something to press. The button is there from the start, disabled. */
export async function untilReady(page) {
  await expect(page.locator('#enable')).toBeEnabled(SOON);
}

export async function openPage(page, server) {
  await page.goto(server.appUrl);
  await untilReady(page);
}

export async function reload(page) {
  await page.reload();
  await untilReady(page);
}

/*
 * The waits below read the state that the page keeps in attributes, beside the sentences that say the
 * same to a person. A test awaits a sentence only where it is about the words.
 */

/** Waits until a capture that was started, or that goes on, is under way. */
export const untilCapturing = (page) =>
  expect(page.locator('#stage')).toHaveAttribute('data-session', 'capturing', SOON);

/** Waits until a stored capture is under way. */
export const untilResumed = (page) =>
  expect(page.locator('#stage')).toHaveAttribute('data-session', 'resumed', SOON);

/** Waits until the capture that is open has stopped. */
export const untilAtRest = (page) =>
  expect(page.locator('#stage')).toHaveAttribute('data-session', 'resting', SOON);

/** Waits until the page has given up on its core: it `failed`, or was `refused` as another update's. */
export const untilNoCore = (page, why) =>
  expect(page.locator('#stage')).toHaveAttribute('data-core', why, SOON);

/** Waits until everything on the page reaches the disk, or until not everything does. */
export const untilSaving = (page, saving) =>
  expect(page.locator('#panel-toggle')).toHaveAttribute('data-saving', String(saving), SOON);

/** Waits until the line beside the circle is what the core said last with this action. */
export const untilGuided = (page, action) =>
  expect(page.locator('#guidance')).toHaveAttribute('data-action', action, SOON);

/** Waits until the phone is held on this cell, which is open. */
export async function untilHeldOn(page, cell) {
  await expect(page.locator(`#guidance[data-cell="${cell}"]`))
    .toHaveAttribute('data-action', 'HoldStill', SOON);
}

/** Waits until the cell that the phone is held on has its photos. */
export const untilCaptured = (page) => untilGuided(page, /^(CellDone|AlreadyCaptured)$/);

/** Waits until a build that was pressed has its picture up. */
export const untilBuilt = (page) =>
  expect(page.locator('#build-status')).toHaveAttribute('data-build', 'built', { timeout: 60000 });

/** Waits until the page listens to the sensor. A reading before that is lost, and `#stage` is ahead of it. */
export const untilSensing = (page) =>
  expect(page.locator('#motion-state')).toContainText('DeviceOrientation', SOON);

export const untilCameraOff = (page) =>
  expect.poll(() => page.evaluate(() => document.querySelector('video').srcObject), SOON).toBeNull();

/** What a tab hears when somebody comes back to it. A headless one is never out of sight. */
export async function lookAt(page) {
  await page.bringToFront();
  await page.evaluate(() => document.dispatchEvent(new Event('visibilitychange')));
}

/** Starts a new capture on a page that is ready. */
export async function startCapturing(page) {
  await page.locator('#enable').click();
  await untilCapturing(page);
}

/** Goes on with the capture that is offered back. */
export async function resume(page) {
  await page.locator('#resume').click();
  await untilResumed(page);
}

/** One reading of the sensor, in place of whatever `shoot` was still sending. */
export async function hold(page, { alpha, beta, gamma }) {
  await page.evaluate((angles) => {
    clearInterval(window.__steady);
    window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', angles));
  }, { alpha, beta, gamma });
}

/**
 * Arms a burst at the cell the phone is aimed at, and goes on sending that aim until the next `hold`:
 * the core drops a burst when the sensor goes quiet (ADR 0093). Answers whether it armed.
 */
export async function shoot(page, { alpha, beta, gamma }) {
  await page.evaluate((angles) => {
    clearInterval(window.__steady);
    window.__steady = setInterval(() => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', angles));
    }, 50);
  }, { alpha, beta, gamma });
  // The core arms nothing on a reading older than 250 ms, and the dwell fires by itself after two
  // seconds: time for the first few readings to arrive, and well short of that.
  await page.waitForTimeout(200);
  return page.evaluate(() => window.sphanoramaCapture());
}

/** Waits until what was shot is on disk: one photo a tick, and then the document (ADR 0093). */
export async function untilSaved(page) {
  await expect.poll(() => page.evaluate(async () => {
    const said = await window.sphanoramaCore.captureSession.onMotion();
    return said.ok ? said.value.saveState : said.status.code;
  }), { timeout: 15000 }).toBe('Saved');
  await page.evaluate(() => window.sphanoramaHost.flush());
}

/** Takes the camera away from a capture, as another app does, and waits until the page has seen it. */
export async function loseTheCamera(page) {
  await page.evaluate(() => {
    for (const track of document.querySelector('video').srcObject.getTracks()) {
      track.dispatchEvent(new Event('ended'));
    }
  });
  await untilAtRest(page);
}

/** Every candidate the session holds, over all cells: whether a capture kept anything at all. */
export async function countCandidates(page) {
  return page.evaluate(async () => {
    const plan = await window.sphanoramaCore.captureSession.getPlan();
    let total = 0;
    for (const node of plan.value.nodes) {
      const got = await window.sphanoramaCore.captureSession.candidates(node.id);
      if (got.ok) total += got.value.length;
    }
    return total;
  });
}

/**
 * Runs `script` in the core's worker before anything of the app does, at every load until another one is
 * given. The page starts that worker from a blob, so this puts the script in front of what goes into it.
 */
export const beforeTheWorker = (page, script) => page.addInitScript((first) => {
  if (window.firstInTheWorker === undefined) {
    const Real = Blob;
    window.Blob = class extends Real {
      constructor(parts, options) {
        const isScript = options?.type?.startsWith('text/javascript');
        super(isScript ? [window.firstInTheWorker, ';\n', ...parts] : parts, options);
      }
    };
  }
  window.firstInTheWorker = first;
}, script);

/** Every file the app keeps on the device, with its size. */
export async function storedFiles(page) {
  return page.evaluate(async () => {
    const found = [];
    for await (const [name, handle] of (await navigator.storage.getDirectory()).entries()) {
      // One that is deleted meanwhile is not kept.
      const file = await handle.getFile().catch(() => null);
      if (file !== null) found.push({ name, size: file.size });
    }
    return found;
  });
}

/** What reading each photo of the capture answers: 'ok', or why it cannot be read. */
export const photosReadBack = (page) => page.evaluate(async () => {
  const { captureSession } = window.sphanoramaCore;
  const said = [];
  for (const node of (await captureSession.getPlan()).value.nodes) {
    for (const candidate of (await captureSession.candidates(node.id)).value) {
      const drawn = await captureSession.candidatePreview(node.id, candidate.id, 64);
      said.push(drawn.ok ? 'ok' : drawn.status.detail);
    }
  }
  return said;
});

export const RAD_TO_DEG = 180 / Math.PI;

/**
 * The device-orientation triple that would make the viewfinder look along `target`, the inverse of
 * the adapter's own conversion, so that a test can point the phone at a cell the plan has.
 *
 * `toCoreFrame` composes `EARTH_TO_CORE ⊗ device ⊗ screen`, and the screen's angle is 0 here. So the
 * device's attitude is `EARTH_TO_CORE⁻¹ ⊗ target`, read out as the Z-X'-Y'' angles that
 * `DeviceOrientationEvent` is defined by.
 */
export function deviceOrientationLookingAt(target) {
  // EARTH_TO_CORE⁻¹ ⊗ target.
  const h = Math.SQRT1_2;
  const q = {
    w: h * (target.w - target.x),
    x: h * (target.w + target.x),
    y: h * (target.y - target.z),
    z: h * (target.y + target.z),
  };

  // The rotation matrix entries the decomposition needs, from R = Rz(alpha) Rx(beta) Ry(gamma).
  const m01 = 2 * (q.x * q.y - q.w * q.z);
  const m11 = 1 - 2 * (q.x * q.x + q.z * q.z);
  const m20 = 2 * (q.x * q.z - q.w * q.y);
  const m21 = 2 * (q.y * q.z + q.w * q.x);
  const m22 = 1 - 2 * (q.x * q.x + q.y * q.y);

  const beta = Math.asin(Math.max(-1, Math.min(1, m21)));

  // Gimbal lock, which here is the horizon. At `beta = 90°` the Z and Y rotations turn about the same
  // axis, and `atan2(-m01, m11)` reads `atan2(0, 0)`, so the heading is folded into `alpha`. A plan's
  // elevations stop at 90 degrees, so the other pole of this is never reached.
  if (m21 > 1 - 1e-7) {
    const m00 = 1 - 2 * (q.y * q.y + q.z * q.z);
    const m02 = 2 * (q.x * q.z + q.w * q.y);
    return { alpha: Math.atan2(m02, m00) * RAD_TO_DEG, beta: beta * RAD_TO_DEG, gamma: 0 };
  }

  return {
    alpha: Math.atan2(-m01, m11) * RAD_TO_DEG,
    beta: beta * RAD_TO_DEG,
    gamma: Math.atan2(-m20, m22) * RAD_TO_DEG,
  };
}

/**
 * Points the phone at the first cell that nothing was captured in, and waits for the core to agree.
 *
 * One reading, not a stream: the dwell only counts ticks that a reading arrived on (ADR 0043), so a
 * test that wants to arm a burst itself still can.
 *
 * With `offAxis`, at the cell nearest thirty degrees off the horizon and a quarter turn round, where
 * a frame that is turned, flipped either way or drawn at the image's middle lands somewhere else.
 * The first cell is a pole's, and any cell on the horizon is its own reflection top to bottom.
 */
export async function aimAtACell(page, { offAxis = false } = {}) {
  await untilSensing(page);

  const empty = await page.evaluate(async (all) => {
    const plan = await window.sphanoramaCore.captureSession.getPlan();
    if (!plan.ok) return [];
    const found = [];
    for (const node of plan.value.nodes) {
      const got = await window.sphanoramaCore.captureSession.candidates(node.id);
      if (got.ok && got.value.length === 0) {
        found.push({ id: node.id, orientation: node.targetOrientation });
        if (!all) break;
      }
    }
    return found;
  }, offAxis);
  expect(empty, 'the plan has no cell left to aim at').not.toHaveLength(0);
  const straying = (cell) => {
    const looking = rotate(cell.orientation, { x: 0, y: 0, z: -1 });
    const across = Math.hypot(looking.x, looking.z);
    return Math.abs(Math.abs(looking.y) - 0.5) + (across > 0 ? 1 - Math.abs(looking.x) / across : 1);
  };
  const target = offAxis
    ? empty.reduce((best, cell) => (straying(cell) < straying(best) ? cell : best))
    : empty[0];

  const { alpha, beta, gamma } = deviceOrientationLookingAt(target.orientation);
  // Against the adapter's own conversion: a wrong sign here would show as a timeout somewhere else.
  const round = quaternionFromDeviceOrientation(alpha, beta, gamma, 0);
  const dot = round.w * target.orientation.w + round.x * target.orientation.x
    + round.y * target.orientation.y + round.z * target.orientation.z;
  expect(Math.abs(dot), `aimed at ${JSON.stringify(target.orientation)}`).toBeGreaterThan(0.9999);

  await hold(page, { alpha, beta, gamma });
  await untilHeldOn(page, target.id);
  // The angles come back with the cell so that a caller can keep holding it.
  return { id: target.id, alpha, beta, gamma, orientation: target.orientation };
}

export function rotate(q, v) {
  // v + 2w(u x v) + 2 u x (u x v), for the unit quaternion (w, u).
  const t = {
    x: 2 * (q.y * v.z - q.z * v.y), y: 2 * (q.z * v.x - q.x * v.z), z: 2 * (q.x * v.y - q.y * v.x),
  };
  return {
    x: v.x + q.w * t.x + (q.y * t.z - q.z * t.y),
    y: v.y + q.w * t.y + (q.z * t.x - q.x * t.z),
    z: v.z + q.w * t.z + (q.x * t.y - q.y * t.x),
  };
}

/**
 * Waits for the viewfinder to have a picture, by the same condition the frame grabber checks. A burst
 * armed before that waits out its settle and then fails for want of a frame.
 */
export async function viewfinderIsLive(page) {
  await page.waitForFunction(() => {
    const video = document.querySelector('video');
    return video !== null && video.readyState >= 2
      && video.videoWidth > 0 && video.videoHeight > 0;
  }, null, { timeout: 15000 });
}

/**
 * Leaves a database newer than the build asks for, so that the app's own open fails. From a page of
 * the same origin outside the app, because an init script would race the worker for it.
 */
export async function commitNewerDatabase(page, server) {
  await page.goto(new URL('/not-the-app', server.appUrl).href);
  await page.evaluate(() => new Promise((resolve, reject) => {
    const request = indexedDB.open('sphanorama', 999);
    request.onsuccess = () => { request.result.close(); resolve(undefined); };
    request.onerror = () => reject(request.error);
  }));
}

/** Shoots one cell of a running capture, and returns where it was aimed. */
export async function shootACell(page, options) {
  const aimed = await aimAtACell(page, options);
  await viewfinderIsLive(page);
  expect(await shoot(page, aimed)).toBe(true);
  await untilCaptured(page);
  return aimed;
}

/** Starts a capture on a freshly loaded page, shoots one cell and writes it to disk. */
export async function captureOneCell(page) {
  await startCapturing(page);
  const aimed = await shootACell(page);
  await untilSaved(page);
  return aimed;
}

/**
 * Fails unless a person could read the element: it has a size, it is wholly on the screen, and
 * nothing is painted over it. Playwright's `toBeVisible` checks only the first of the three.
 */
export async function expectReadable(locator) {
  const seen = await locator.evaluate((element) => {
    // The page's own layers let presses through, and `elementFromPoint` looks through those. A
    // constructed sheet, because the page's policy refuses a `<style>`.
    const solid = new CSSStyleSheet();
    solid.replaceSync('* { pointer-events: auto !important; }');
    document.adoptedStyleSheets.push(solid);
    const box = element.getBoundingClientRect();
    const covered = [[0.1, 0.5], [0.5, 0.2], [0.5, 0.5], [0.5, 0.8], [0.9, 0.5]].some(([x, y]) => {
      const top = document.elementFromPoint(box.left + x * box.width, box.top + y * box.height);
      return top === null || !element.contains(top);
    });
    document.adoptedStyleSheets.pop();
    return {
      hasSize: box.width > 0 && box.height > 0,
      onScreen: box.left >= 0 && box.top >= 0 && box.right <= innerWidth && box.bottom <= innerHeight,
      covered,
    };
  });
  expect(seen).toEqual({ hasSize: true, onScreen: true, covered: false });
}
