import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { GRAB_MAX_EDGE } from '../src/access/preview-frame.ts';
import { dist, serve } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('enabling starts the camera and the viewfinder gets a stream', async ({ page }) => {
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();

    await expect(page.locator('#camera-state')).not.toHaveText('—', { timeout: 15000 });
    const hasStream = await page.evaluate(
      () => document.querySelector('video').srcObject !== null);
    expect(hasStream).toBe(true);
  } finally {
    await server.close();
  }
});

test('the camera is opened at the resolution the frames are stored at', async ({ page }) => {
  // Left unasked, getUserMedia hands back the browser's own default rather than the camera's
  // best: 640x480 in Chromium, against a grabber that keeps 1280 on the long edge. So the cap
  // that exists to bound memory was bounding nothing, and every frame the core scored was a
  // quarter of the pixels it had budgeted for. What the camera settled on is on screen, because
  // the coverage plan is sized from it.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#camera-state')).not.toHaveText('—', { timeout: 15000 });

    const shown = await page.locator('#camera-state').textContent();
    const [width, height] = (shown ?? '').split('\u00d7').map((part) => Number(part.trim()));
    expect(Number.isFinite(width) && Number.isFinite(height)).toBe(true);
    // Asserted against the grabber's own cap rather than a number typed twice: the ask exists to
    // match it, so the two move together or this fails.
    expect(Math.max(width, height)).toBeGreaterThanOrEqual(GRAB_MAX_EDGE);

    // And the taller mode, not the wide one. Vertical field of view is what sets the ring count,
    // so a 16:9 frame plans a third more cells than a 4:3 one for the same sphere — measured,
    // 44 against 32. On a phone the 4:3 mode is the sensor's own and 16:9 is the crop of it, so
    // this asks for more of the picture rather than a differently shaped piece of it.
    expect(Math.max(width, height) / Math.min(width, height)).toBeCloseTo(4 / 3, 2);
  } finally {
    await server.close();
  }
});

test('a declined camera explains itself instead of failing silently', async ({ browser }) => {
  // The most common first-run outcome on a real phone, and the one where a bare error code
  // loses the user.
  const context = await browser.newContext({ permissions: [] });
  const page = await context.newPage();
  await page.addInitScript(() => {
    navigator.mediaDevices.getUserMedia = () => {
      const error = new Error('Permission denied');
      error.name = 'NotAllowedError';
      return Promise.reject(error);
    };
  });
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/permission/i, { timeout: 15000 });
    await expect(page.locator('#camera-state')).toHaveText('unavailable');
    // A prompt dismissed by mistake can be answered again.
    await expect(page.locator('#enable')).toBeVisible();
    await expect(page.locator('#enable')).toBeEnabled();
  } finally {
    await server.close();
    await context.close();
  }
});

test('a camera that dies while the page is still enabling does not start a capture', async ({ browser }) => {
  // `opened.ok` is a fact about a call that has already returned. Two awaits sit between it and
  // the decision to begin — the motion capability and the sensor start — and a track that ends
  // inside that window used to leave the page announcing "capturing — 32 cells planned", panel
  // folded and shutter enabled, with `#camera-state` saying the camera had been taken away, all
  // on screen at once.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    // Handed back already dead, which is the harder half of the same case: the `ended` event has
    // fired before anything could listen for it, so only asking the track its `readyState` finds
    // this. `stop()` puts a track into `ended` synchronously.
    const real = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
    navigator.mediaDevices.getUserMedia = async (...args) => {
      const stream = await real(...args);
      for (const track of stream.getTracks()) track.stop();
      return stream;
    };
  });

  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();

    await expect(page.locator('#stage')).toContainText(/taken away/i, { timeout: 15000 });
    // And no session behind it. `capturing` is what `beginSession` writes, and it is the word the
    // page had no business saying.
    await expect(page.locator('#stage')).not.toContainText('capturing');
    // And no session behind it, asserted against the core rather than against the page. This used
    // to read the shutter's `disabled` attribute, and the obvious replacement — that
    // `window.sphanoramaCapture()` answers false — is satisfied by a default: it returns false on
    // a page that has done nothing at all, because the hook has no target cell to arm until a
    // plan exists. It would have passed if `enable` had never run.
    //
    // `getPlan` refuses unless a session is active, which is the fact this test is about — and it
    // is worth being exact, because the obvious stronger claim is false: this does not prove no
    // session was ever begun, only that none is open now. What makes it enough here is that
    // `enable` is the only path that begins one and it never reached `beginSession`.
    const planned = await page.evaluate(async () => {
      const got = await window.sphanoramaCore.captureSession.getPlan();
      return got.ok ? got.value.nodes.length : -1;
    });
    expect(planned).toBe(-1);

    // And a way forward. `enable` hides `#enable` and `#resume` before it learns the camera went,
    // and the `pump` behind this message hides `#new-capture` — so this line arrived with all
    // three controls hidden and reload was the only way on. A reviewer found it; round 15's
    // `#new-capture` fork had just made the same window reachable from a third button.
    //
    // `#enable` specifically, because what is missing is a camera and opening one is what that
    // button does.
    await expect(page.locator('#enable')).toBeVisible();
    await expect(page.locator('#enable')).toBeEnabled();
  } finally {
    await server.close();
    await context.close();
  }
});

test('a camera lost while the project is created leaves a button to press', async ({ page }) => {
  // `begin` is then refused, after `enable` has already finished with the buttons.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.evaluate(() => {
      const { project } = window.sphanoramaCore;
      const create = project.create;
      project.create = async (title) => {
        const created = await create(title);
        // Read here, since the button can be back before a test that watches for it has looked.
        window.offeredWhileCreating = !document.getElementById('enable').hidden;
        for (const track of document.querySelector('video').srcObject.getTracks()) {
          track.stop();
          track.dispatchEvent(new Event('ended'));
        }
        return created;
      };
    });
    await page.locator('#enable').click();
    await expect.poll(() => page.evaluate(() => window.offeredWhileCreating), { timeout: 15000 })
      .toBe(false);
    await expect(page.locator('#enable')).toBeVisible({ timeout: 15000 });
    await expect(page.locator('#enable')).toBeEnabled();
    await expect(page.locator('#stage')).toContainText(/camera/i);
  } finally {
    await server.close();
  }
});
