import { test, expect } from '@playwright/test';
import { resolve } from 'node:path';
import { existsSync } from 'node:fs';

import {
  aimAtACell, countCandidates, dist, expectReadable, serve, viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a burst captures real pixels from the viewfinder', async ({ page }) => {
  // The whole pixel path in one assertion (ADR 0021): Chromium's fake camera produces frames, the
  // page draws one into a canvas and transfers the buffer, the worker holds it, and
  // BrowserCameraAccess copies it into the frame store on each peek. Every piece of that is
  // covered against a fake somewhere else; this is the only place they meet, and it is the only
  // check that would notice the port going back to refusing.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });

    // Through the client's own hook rather than the core directly: arming outside the capture
    // loop is the mistake ADR 0018 warned about, so the test must not be able to make it either.
    await aimAtACell(page);
    await viewfinderIsLive(page);
    const armed = await page.evaluate(() => window.sphanoramaCapture());
    expect(armed).toBe(true);

    // A settle of 150 ms and then five frames at 80 ms, so the burst needs the better part of
    // a second of ticks to fill.
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, { timeout: 15000 });

    const candidates = await page.evaluate(async () => {
      const plan = await window.sphanoramaCore.captureSession.getPlan();
      for (const node of plan.value.nodes) {
        const got = await window.sphanoramaCore.captureSession.candidates(node.id);
        if (got.ok && got.value.length > 0) return got.value;
      }
      return [];
    });

    expect(candidates.length).toBe(5);
    // The frames are real: a grabbed frame carries the viewfinder's shape, and a burst that
    // allocated nothing would still have produced five candidates pointing at empty handles.
    expect(candidates[0].frame.width).toBeGreaterThan(0);
    expect(candidates[0].frame.height).toBeGreaterThan(0);
    // Distinct allocations, which is what the camera contract requires of repeated peeks and
    // what makes selecting a best frame from a burst mean anything.
    expect(new Set(candidates.map((c) => c.frame.id)).size).toBe(5);
  } finally {
    await server.close();
  }
});

test('a burst locks the camera when the camera can be locked', async ({ browser }) => {
  // Chromium's fake device lists `manual` for exposure and focus and no whiteBalanceMode at all,
  // and it *starts* in manual — so it grants those two before anything is asked. This patches in
  // a track that grants all three and, more to the point, honours the request rather than having
  // been there already: locks asked for, confirmed by reading the settings back, and the burst
  // armed holding them (ADR 0022).
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    // A camera that can lock, and honours the request. Patched on the prototype so it applies to
    // whatever track getUserMedia hands back.
    const modes = ['continuous', 'manual'];
    let settled = {};
    const settings = MediaStreamTrack.prototype.getSettings;
    MediaStreamTrack.prototype.getCapabilities = function () {
      return { exposureMode: modes, whiteBalanceMode: modes, focusMode: modes };
    };
    // The three modes are stated rather than passed through, and it is load-bearing: Chromium's
    // fake device reports `exposureMode: 'manual'` from the moment it opens, so a fake that let
    // the real settings show through has `setLocks` find the locks already held and skip the
    // negotiation the delay below is measuring: the acquisition loop breaks on its first check for
    // each of the three and applies nothing, so all that is left of a burst's lock traffic is the
    // release. The camera has to start out adapting for pinning it to be an event.
    //
    // The first version of this note said "apply no constraint at all", which is wrong about the
    // release; a reviewer then counted four constraint sets per arm before and six after, and a
    // second reviewer pointed out that four does not decompose the way the correction implied.
    // The mechanism above is what is actually established. Anyone wanting the numbers should count
    // `applyConstraints` calls per arm on both fakes rather than trust either sentence.
    MediaStreamTrack.prototype.getSettings = function () {
      const adapting = {
        exposureMode: 'continuous', whiteBalanceMode: 'continuous', focusMode: 'continuous',
      };
      return { ...settings.call(this), ...adapting, ...settled };
    };
    MediaStreamTrack.prototype.applyConstraints = async function (constraints) {
      // Merged, the way a track's settings actually behave: each lock is negotiated in a set of
      // its own now, so replacing wholesale would leave only whichever went last.
      for (const asked of constraints?.advanced ?? []) settled = { ...settled, ...asked };
    };
    window.__locksApplied = () => settled;
  });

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

    // Arming took the locks. If the client had asked for them without confirming, or the core
    // had refused them, the burst above would not have completed at all.
    expect(await page.evaluate(() => window.__locksApplied())).toMatchObject({
      exposureMode: 'continuous',   // released again once the burst committed
    });

    // And the cell captured with them, which is the point: five candidates a selection engine
    // can compare on sharpness because they share an exposure.
    const count = await page.evaluate(async () => {
      const plan = await window.sphanoramaCore.captureSession.getPlan();
      for (const node of plan.value.nodes) {
        const got = await window.sphanoramaCore.captureSession.candidates(node.id);
        if (got.ok && got.value.length > 0) return got.value.length;
      }
      return 0;
    });
    expect(count).toBe(5);
  } finally {
    await server.close();
    await context.close();
  }
});

test('a held cell fires one burst, not one per tick', async ({ browser }) => {
  // What is left of `the shutter stays taken from the press until the burst is over` once the
  // shutter is gone (ADR 0044). That test watched the button for a window in which a second press
  // would have been accepted; the window it was about is still there, and now nothing but the
  // core closes it — the dwell's counter restarts when it fires and needs a whole two seconds
  // again, `armAt` refuses a second arm while one is in flight, and a burst in flight overwrites
  // the action guidance reports, so the dwell resets rather than continuing to mature underneath
  // it.
  //
  // Three guards for one property, and they are not independent — which is worth writing down,
  // because the obvious sentence here ("break any one and the phone re-arms") is false and was
  // measured to be, twice.
  //
  // Neither of the two core-side guards is what this test measures. Removing the counter's
  // restart changes nothing here, and neither does letting the dwell keep serving while a burst
  // is in flight: this runner's burst finishes in about 1.4 seconds and the dwell needs two, so
  // the second `Fire` never arrives before the cell is captured and the question stops being
  // asked. Both are pinned natively instead, where a burst can be paced long enough to outlast a
  // dwell — `AFireNobodyActedOnComesRoundAgainWhileTheCellIsStillHeld` and
  // `ABurstInFlightDoesNotServeTheDwellThatFiredIt`.
  //
  // What this one isolates is the coverage rule: making `Locate` answer `HoldStill` on a cell it
  // has already captured fires a second burst into it, and the count below comes back 8 — the
  // per-cell cap (ADR 0037), which is what ten frames become.
  //
  // The camera is slowed on purpose, as it was here before: on one that takes the locks instantly
  // the window is a few frames and the test would be hoping to land in it rather than opening it.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const modes = ['continuous', 'manual'];
    let settled = {};
    const settings = MediaStreamTrack.prototype.getSettings;
    MediaStreamTrack.prototype.getCapabilities = function () {
      return { exposureMode: modes, whiteBalanceMode: modes, focusMode: modes };
    };
    // The three modes are stated rather than passed through, and it is load-bearing: Chromium's
    // fake device reports `exposureMode: 'manual'` from the moment it opens, so a fake that let
    // the real settings show through has `setLocks` find the locks already held and skip the
    // negotiation the delay below is measuring: the acquisition loop breaks on its first check for
    // each of the three and applies nothing, so all that is left of a burst's lock traffic is the
    // release. The camera has to start out adapting for pinning it to be an event.
    //
    // The first version of this note said "apply no constraint at all", which is wrong about the
    // release; a reviewer then counted four constraint sets per arm before and six after, and a
    // second reviewer pointed out that four does not decompose the way the correction implied.
    // The mechanism above is what is actually established. Anyone wanting the numbers should count
    // `applyConstraints` calls per arm on both fakes rather than trust either sentence.
    MediaStreamTrack.prototype.getSettings = function () {
      const adapting = {
        exposureMode: 'continuous', whiteBalanceMode: 'continuous', focusMode: 'continuous',
      };
      return { ...settings.call(this), ...adapting, ...settled };
    };
    // 300 ms per constraint set, three of them: about a second of arming, well inside the three
    // the page allows one write, and long enough that a dwell left running underneath it would
    // mature again many frames before the burst ends.
    MediaStreamTrack.prototype.applyConstraints = function (constraints) {
      return new Promise((resolve) => setTimeout(() => {
        for (const asked of constraints?.advanced ?? []) settled = { ...settled, ...asked };
        resolve();
      }, 300));
    };
  });

  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    const aim = await aimAtACell(page);
    await viewfinderIsLive(page);

    // Held, without pause, right through the burst the hold starts and well past the end of it.
    // The hold has to continue while the burst runs: the dwell only advances on ticks a sample
    // arrived on, so a test that stopped dispatching would be watching a dwell that had stopped
    // for a reason of its own.
    let sawFiring = false;
    for (let i = 0; i < 200; i += 1) {
      await page.evaluate(({ a, b, g }) => {
        window.dispatchEvent(new DeviceOrientationEvent('deviceorientation',
          { alpha: a, beta: b, gamma: g }));
      }, { a: aim.alpha, b: aim.beta, g: aim.gamma });
      await page.waitForTimeout(50);
      const text = await page.locator('#guidance').textContent();
      if (/capturing/i.test(text)) sawFiring = true;
      if (sawFiring && /already captured/i.test(text)) break;
    }
    expect(sawFiring, 'the hold never fired a burst at all').toBe(true);

    // One burst, and this is the whole assertion: five candidates in the cell that was held, not
    // ten. Read from the cell by name rather than summed, so a second burst that landed somewhere
    // else would fail the count below instead of hiding in this one.
    const inCell = await page.evaluate(async (id) => {
      const got = await window.sphanoramaCore.captureSession.candidates(id);
      return got.ok ? got.value.length : -1;
    }, aim.id);
    expect(inCell).toBe(5);
    expect(await countCandidates(page)).toBe(5);
  } finally {
    await server.close();
    await context.close();
  }
});

test('a slow camera captures, rather than being refused for being slow', async ({ browser }) => {
  // **The clock itself is held by `lock-writes.test.ts`, not here.** This test was named for it —
  // the 3 s bound starting when a write joined the chain rather than when it reached the track —
  // and a reviewer showed it cannot fail against that defect: reintroduced, at 400 ms and again at
  // 700 ms per constraint, all 65 browser tests stayed green. Nothing in this arrangement ever
  // puts two writes on the chain at once, so the two clocks are indistinguishable through the
  // page. Contention takes one line in a unit test and is a race to construct here.
  //
  // What this one is still worth having for is the thing a unit test cannot say: that a camera
  // slow enough to be interesting still gets a cell captured, through the real page, the real
  // worker and the real core. The history is worth keeping too — measured at 700 ms per
  // constraint, the first burst succeeded, the second was refused after 3007 ms of which 2463 were
  // spent in the queue, and every burst after it failed the same way while the track answered
  // fourteen constraints back to back without an idle moment. One cell per session, blamed on a
  // camera that was answering everything it was asked.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const modes = ['continuous', 'manual'];
    let settled = {};
    const settings = MediaStreamTrack.prototype.getSettings;
    MediaStreamTrack.prototype.getCapabilities = function () {
      return { exposureMode: modes, whiteBalanceMode: modes, focusMode: modes };
    };
    // The three modes are stated rather than passed through, and it is load-bearing: Chromium's
    // fake device reports `exposureMode: 'manual'` from the moment it opens, so a fake that let
    // the real settings show through has `setLocks` find the locks already held and skip the
    // negotiation the delay below is measuring: the acquisition loop breaks on its first check for
    // each of the three and applies nothing, so all that is left of a burst's lock traffic is the
    // release. The camera has to start out adapting for pinning it to be an event.
    //
    // The first version of this note said "apply no constraint at all", which is wrong about the
    // release; a reviewer then counted four constraint sets per arm before and six after, and a
    // second reviewer pointed out that four does not decompose the way the correction implied.
    // The mechanism above is what is actually established. Anyone wanting the numbers should count
    // `applyConstraints` calls per arm on both fakes rather than trust either sentence.
    MediaStreamTrack.prototype.getSettings = function () {
      const adapting = {
        exposureMode: 'continuous', whiteBalanceMode: 'continuous', focusMode: 'continuous',
      };
      return { ...settings.call(this), ...adapting, ...settled };
    };
    // Slow, and never silent: 400 ms per constraint set, a 3x outlier over the 120 ms this
    // codebase has measured.
    //
    // It was 700 ms, and the arithmetic stopped working when the fake above started forcing
    // `continuous`. `writeLocks` bounds a whole *write* at 3 s, and a write is three constraint
    // sets — so 700 became 2100, and a reviewer measured runs at 2109–2180 ms against that bound.
    // A loaded runner tips that into the abandoned-write branch, which is a different test.
    // 1200 ms leaves 1800 ms of margin and exercises the same queue.
    MediaStreamTrack.prototype.applyConstraints = function (constraints) {
      return new Promise((resolve) => setTimeout(() => {
        for (const asked of constraints?.advanced ?? []) settled = { ...settled, ...asked };
        resolve();
      }, 400));
    };
  });

  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await aimAtACell(page);
    await viewfinderIsLive(page);

    // Three in a row, because the failure is cumulative: the first one always worked and it was
    // the second and third that were refused by a queue the first one had lengthened.
    for (let attempt = 0; attempt < 3; attempt += 1) {
      expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
      await expect(page.locator('#guidance'))
        .toContainText(/captured|cell done/i, { timeout: 30000 });
      await aimAtACell(page);
    }
    await expect(page.locator('#locks')).not.toContainText(/did not answer/i);
  } finally {
    await server.close();
    await context.close();
  }
});

test('holding a cell fires a burst with nobody pressing anything', async ({ page }) => {
  // ADR 0043, end to end: the core counts the dwell, reports it on the guidance the page already
  // reads, and the page arms on `Fire`. Nothing here presses anything.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await expect(page.locator('#motion-state')).toContainText('DeviceOrientation', {
      timeout: 15000,
    });
    await viewfinderIsLive(page);

    // One attitude, held. The dwell only counts ticks a sample arrived on, so the samples have to
    // keep coming — which is what a phone in a hand does, and what a phone on a table does not.
    const hold = async () => {
      await page.evaluate(() => {
        window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', {
          alpha: 0, beta: 90, gamma: 0,
        }));
      });
      await page.waitForTimeout(50);
    };
    await hold();
    await expect(page.locator('#guidance')).toContainText(/hold still/, { timeout: 15000 });
    // And no shutter anywhere on the page, because the dwell is the only way a burst starts now
    // (ADR 0044). Asserted as absence rather than as a hidden element: a `toBeHidden` on a
    // control that no longer exists passes for the wrong reason, and would go on passing if
    // somebody put a disabled one back.
    expect(await page.evaluate(() => document.querySelectorAll('button').length > 0)).toBe(true);
    expect(await page.evaluate(() => document.getElementById('capture'))).toBe(null);

    // Held, and watched while it is held. The ring has to be sampled *during* the hold rather than
    // after it: the dwell only advances on ticks a sample arrives on, so a poll that dispatches
    // nothing watches a dwell that is not running — which is how the first version of this test
    // failed, waiting fifteen seconds for a ring that had every reason to stay empty.
    const offsets = [];
    let fired = false;
    for (let i = 0; i < 120 && !fired; i += 1) {
      await hold();
      const seen = await page.evaluate(() => ({
        offset: (() => {
          const fill =
            document.querySelector('#cell-layer .cell-ring[data-target="true"] .ring-fill');
          return fill === null ? -1 : Number.parseFloat(fill.style.strokeDashoffset);
        })(),
        guidance: document.getElementById('guidance').textContent ?? '',
      }));
      offsets.push(seen.offset);
      fired = /captured|cell done|capturing/i.test(seen.guidance);
    }

    // A burst, with nobody pressing anything.
    expect(fired).toBe(true);
    await expect.poll(() => countCandidates(page), { timeout: 30000 }).toBe(5);

    // And the ring told the user it was coming. A part-drawn arc — neither empty nor full — is the
    // whole of what `heldFraction` buys: the number the core counted, on screen, before it fired.
    const partial = offsets.filter((offset) => offset > 0.5 && offset < 56);
    expect(partial.length, `offsets seen: ${offsets.join(', ')}`).toBeGreaterThan(0);
  } finally {
    await server.close();
  }
});

test('a burst the phone turns away from keeps nothing, and the cell is still wanted',
  async ({ page }) => {
  // Every frame of a burst is taken only with the camera on the cell it was armed at (ADR 0075).
  // Unit tests pin the core's answer and the sentence; this is the page receiving the edge it had
  // never been sent before, from a turn made while the burst waits out its settle.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    // Off the poles, where a turn of heading is a turn of aim rather than of roll.
    const aimed = await aimAtACell(page, { offAxis: true });
    await viewfinderIsLive(page);
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    // Past the settle, so the burst has a frame to keep and "keeps nothing" can fail, and short of
    // its end: five frames cannot be taken in less than the settle and four intervals, 470 ms of
    // the core's clock (`main.ts`), so a slow runner only delays the first frame.
    await page.waitForTimeout(300);
    // Twenty degrees of heading, seventeen of aim at thirty degrees up, well outside the cell's
    // cone. A reading with no fresh rate is taken whole (ADR 0074), so the pose is there on the
    // next tick.
    await page.evaluate(({ alpha, beta, gamma }) => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation',
        { alpha: alpha + 20, beta, gamma }));
    }, aimed);
    await expect(page.locator('#guidance')).toContainText(/moved while capturing/,
      { timeout: 15000 });
    await expectReadable(page.locator('#guidance'));
    const kept = await page.evaluate(async (id) => {
      const got = await window.sphanoramaCore.captureSession.candidates(id);
      return got.ok ? got.value.length : -1;
    }, aimed.id);
    expect(kept).toBe(0);
    // And the cell is still the one to shoot: aimed back at it, guidance holds still on it again.
    await page.evaluate(({ alpha, beta, gamma }) => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', { alpha, beta, gamma }));
    }, aimed);
    await expect(page.locator('#guidance')).toContainText(`cell ${aimed.id} · hold still`,
      { timeout: 15000 });
  } finally {
    await server.close();
  }
});
