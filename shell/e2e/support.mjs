// What the browser tests share: serving the built bundle, aiming the phone at a cell, and waiting for
// the viewfinder.
//
// The tests run against dist/, not the dev server: what ships is what is tested. Chromium's fake
// media device stands in for a camera, so the enable path runs for real.
import { expect } from '@playwright/test';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';
import { startServer } from '../../tools/static_server.mjs';
import { quaternionFromDeviceOrientation } from '../src/access/orientation.ts';

export const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../..');

export const dist = resolve(repoRoot, 'dist');

// The same base the bundle was built with, so the suite exercises the mount the deploy will
// actually use: Pages serves a project site from /<repo>/, and a bundle built for that prefix
//404s every asset when served at /. Verifying a deploy against the wrong mount verifies nothing.
export const basePath = process.env.SPHANORAMA_BASE ?? '/';

export async function serve() {
  return startServer({ roots: [dist], basePath });
}

/**
 * Every candidate the session holds, across every cell.
 *
 * Summed rather than short-circuited on the first non-empty cell: "did this capture bank anything
 * at all" is the question both callers are asking, and a loop that returns the first cell's count
 * answers a narrower one.
 */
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

export const RAD_TO_DEG = 180 / Math.PI;

/**
 * The device-orientation triple that would make the viewfinder look along `target`.
 *
 * The inverse of the adapter's own conversion, and it exists so a test can point the phone at a
 * cell the plan actually has instead of guessing angles until one sticks. `toCoreFrame` composes
 * `EARTH_TO_CORE ⊗ device ⊗ screen`; `screen.orientation.angle` is 0 on this runner, so the
 * device attitude is `EARTH_TO_CORE⁻¹ ⊗ target` and what is left is reading intrinsic Z-X'-Y''
 * angles back out of it — the same decomposition `DeviceOrientationEvent` is defined by.
 *
 * The caller checks the result against the real conversion rather than trusting this, which is
 * what keeps a wrong sign here from becoming a fifteen-second timeout somewhere else.
 */
export function deviceOrientationLookingAt(target) {
  // EARTH_TO_CORE⁻¹ ⊗ target. Written out because importing a quaternion library to conjugate one
  // constant is more machinery than the constant.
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

  // Gimbal lock, and on this plan it is not an edge case — it is the horizon.
  //
  // At `beta = ±90°` the Z and Y rotations act about the same axis, so only their sum (or
  // difference) is determined and `atan2(-m01, m11)` reads `atan2(0, 0)`: the azimuth is thrown
  // away and every cell on the ring maps to the same triple. `Math.asin`'s clamp does not help —
  // it guards against drifting *past* 1, not against being at it.
  //
  // Elevation zero is exactly `beta = 90°` in this frame, so the whole horizon ring is degenerate.
  // A reviewer measured it: azimuth 45° round-trips to |dot| 0.9239, 90° to 0.7071, 180° to
  // 0.0000, and cells 13-19 of the shipped plan fail the check below. It had not bitten only
  // because `aimAtACell` walks the plan in order and the rings engine emits a pole first.
  //
  // The convention out is the usual one: fold the free rotation into `alpha` and take `gamma` as
  // zero. Roll about the view axis is what `gamma` contributes here, and the tests that aim do
  // not care how the phone is rolled — the ones that do care dispatch their own triples.
  if (m21 > 1 - 1e-7) {
    // One sign, not two. `m21` works out to the cosine of the cell's elevation, and a plan's
    // elevations live in [-90°, 90°], so it is never negative — a `beta = -90°` branch was
    // written here and could not be reached by any plan, which a reviewer showed by deleting it
    // with every browser test still green. A branch no input reaches is not defence, it is a
    // second thing to keep true.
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
 * Points the phone at a cell that still needs shooting, and waits for the core to agree.
 *
 * This replaces waiting for `#capture` to become enabled, which is what most of this suite used
 * as its "the app is ready to capture" signal until ADR 0044 took the button away. That signal
 * had always been a slightly dishonest one: it went enabled because this runner reports *no*
 * orientation until a test dispatches one, so every assertion under it ran the sensorless path —
 * the one path the app no longer has.
 *
 * One event, not a stream, and that is deliberate: an attitude anchors the pose and guidance
 * starts naming the cell the camera is inside, while the dwell stays at zero because it only
 * advances on ticks a sample arrived on (ADR 0043). So a test that wants to arm a burst itself
 * still can, and only a test that keeps dispatching gets one fired for it.
 *
 * The cell is read from the plan the core made and the candidates it holds, so calling this again
 * after a burst aims at a different cell rather than back at the one just filled.
 */
// The first cell nothing was captured in, or with `offAxis` the one whose centre is nearest thirty
// degrees off the horizon, a quarter turn round: where a frame turned about the vertical, flipped
// either way, or drawn at the image's middle lands somewhere else. The first cell is a pole's, the
// plan's first horizon cell looks straight down -Z, which is the middle of the image, and any cell
// on the horizon is its own reflection top to bottom.
export async function aimAtACell(page, { offAxis = false } = {}) {
  // The listener has to be installed before an event can reach it, and it is installed several
  // worker round trips after `#stage` says the session started. Without this wait the dispatch
  // below lands in an empty room and the assertion that follows waits out its whole timeout.
  await expect(page.locator('#motion-state')).toContainText('DeviceOrientation', {
    timeout: 15000,
  });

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
  // Checked against the adapter's own conversion, not assumed. A sign error in the inverse would
  // otherwise show up as whichever assertion came next timing out, fifteen seconds later and in
  // a test about something else entirely.
  const round = quaternionFromDeviceOrientation(alpha, beta, gamma, 0);
  const dot = round.w * target.orientation.w + round.x * target.orientation.x
    + round.y * target.orientation.y + round.z * target.orientation.z;
  expect(Math.abs(dot), `aimed at ${JSON.stringify(target.orientation)}`).toBeGreaterThan(0.9999);

  await page.evaluate(({ alpha: a, beta: b, gamma: g }) => {
    window.dispatchEvent(new DeviceOrientationEvent('deviceorientation',
      { alpha: a, beta: b, gamma: g }));
  }, { alpha, beta, gamma });
  await expect(page.locator('#guidance')).toContainText(/hold still/, { timeout: 15000 });
  // The angles come back with the cell so a caller can keep dispatching the same attitude — which
  // is what maturing a dwell takes, since it only advances on ticks a sample arrived on.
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
 * Waits for the viewfinder to be delivering frames, which is not the same as being able to aim.
 *
 * Guidance says `HoldStill` once the camera is inside a cell's cone — a fact about where the
 * camera is pointing, not about whether it is producing frames. The grabber refuses a video with no data or no dimensions and the loop only grabs at all
 * once a burst is armed, so a burst armed before the first frame arrives spends its whole settle
 * (ADR 0032) waiting for one that is not there and then fails with `CameraUnavailable`. On a loaded
 * runner that window is wide enough to fail a test, which is how this was found: one job, one
 * assertion, "the page has not grabbed a frame yet".
 *
 * The same condition the grabber itself checks (`preview-frame.ts`'s `createFrameGrabber`, both
 * guards), so this waits for the thing that actually has to be true rather than for a length of
 * time.
 *
 * It is usually satisfied the moment it is asked: this runner has the video at `readyState 4` and
 * its full size by the time `#stage` says `capturing`, so the wait returns in single-digit
 * milliseconds and no assertion here depends on it. That is what it is for. `srcObject` is
 * assigned several worker round trips before the stage text changes, so the ordering is not
 * guaranteed by anything, and the failure it prevents — `CameraUnavailable`, the page has not
 * grabbed a frame yet — is one CI has actually produced on a branch that touched none of this.
 */
export async function viewfinderIsLive(page) {
  await page.waitForFunction(() => {
    const video = document.querySelector('video');
    return video !== null && video.readyState >= 2
      && video.videoWidth > 0 && video.videoHeight > 0;
  }, null, { timeout: 15000 });
}

/**
 * Leaves the origin a database newer than the build asks for, committed before the app loads, so
 * the worker's open fails with a VersionError. From a page of the same origin outside the app,
 * so nothing of it is running yet: an init script's open and the worker's are on different
 * threads, and nothing made the page's reach the database first.
 */
export async function commitNewerDatabase(page, server) {
  await page.goto(new URL('/not-the-app', server.appUrl).href);
  await page.evaluate(() => new Promise((resolve, reject) => {
    const request = indexedDB.open('sphanorama', 999);
    request.onsuccess = () => { request.result.close(); resolve(undefined); };
    request.onerror = () => reject(request.error);
  }));
}

/** Starts a capture on a freshly loaded page, shoots one cell and writes it to disk. */
export async function captureOneCell(page) {
  await page.locator('#enable').click();
  await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
  await aimAtACell(page);
  await viewfinderIsLive(page);
  expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
  await expect(page.locator('#guidance')).toContainText(/captured/, { timeout: 15000 });
  await page.evaluate(() => window.sphanoramaHost.flush());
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
