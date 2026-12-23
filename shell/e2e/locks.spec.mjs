import { test, expect } from '@playwright/test';
import { resolve } from 'node:path';
import { existsSync } from 'node:fs';

import { aimAtACell, countCandidates, dist, serve, viewfinderIsLive } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('the camera the core paces a burst by is the one the locks left behind', async ({ browser }) => {
  // ADR 0045 end to end, and the three pieces of it that nothing else holds.
  //
  // The decision is that `CaptureSessionManager::ArmBurst` re-asks its camera port after applying
  // the locks, because applying them is what changes the answer: pinning an exposure long is what
  // drops a camera from 30 fps to 15, and `maxBurstFps` is the floor the manager puts under a
  // burst's interval and settle (ADR 0018, ADR 0032). A burst paced at 30 on a camera making 15
  // fills with duplicates of one exposure, and selection then ranks a frame against copies of
  // itself.
  //
  // Three things have to be true for that to work, and a reviewer showed each could be deleted
  // with every suite green:
  //
  //   * the page pushes the live capability set after the lock write settles (`main.ts`), because
  //     the port is resident (ADR 0014) — it answers from the worker's cache, and a pull with
  //     nothing pushing behind it reads what `open` said;
  //   * `BrowserCameraAccess::Capabilities()` reads the host's metrics rather than returning an
  //     empty struct — the contract suite runs a fake and cannot see this one at all;
  //   * `ArmBurst` actually calls it.
  //
  // Deleting any one of the three leaves the core pacing by 30. The camera below is made to slow
  // when its exposure is pinned, so 30 and 15 are the two answers and only the right wiring
  // produces the second.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const modes = ['continuous', 'manual'];
    let settled = {};
    const settings = MediaStreamTrack.prototype.getSettings;
    MediaStreamTrack.prototype.getCapabilities = function () {
      return { exposureMode: modes, whiteBalanceMode: modes, focusMode: modes };
    };
    MediaStreamTrack.prototype.getSettings = function () {
      // The three modes are stated rather than passed through, and that is not tidiness: Chromium's
      // fake device reports `exposureMode: 'manual'` from the moment it opens, so a fake that let
      // the real settings show through would have `setLocks` find the lock already held, apply no
      // constraint at all, and change nothing. The camera has to start out adapting for pinning it
      // to be an event.
      const adapting = { exposureMode: 'continuous', whiteBalanceMode: 'continuous', focusMode: 'continuous' };
      const now = { ...settings.call(this), ...adapting, ...settled };
      // The whole point of the fake: a pinned exposure costs frame rate. Real cameras do this and
      // it is why the re-ask exists.
      return { ...now, frameRate: now.exposureMode === 'manual' ? 15 : 30 };
    };
    MediaStreamTrack.prototype.applyConstraints = function (constraints) {
      for (const asked of constraints?.advanced ?? []) settled = { ...settled, ...asked };
      return Promise.resolve();
    };
  });

  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await viewfinderIsLive(page);

    const rateInCore = () => page.evaluate(async () => {
      const got = await window.sphanoramaCore.captureSession.cameraInUse();
      return got.ok ? got.value.maxBurstFps : null;
    });

    // What `open` reported, which is the number the core would keep for ever without the push.
    expect(await rateInCore(), 'the free-running rate never reached the core').toBe(30);

    await aimAtACell(page);
    const armed = await page.evaluate(() => window.sphanoramaCapture());
    // No arm, no `SetLocks`, no re-ask — and the assertion below would then be about nothing.
    expect(armed, 'nothing was armed, so no lock was ever applied').toBe(true);

    expect(await rateInCore(),
      'the core is pacing this burst by the camera it had before it pinned the exposure')
      .toBe(15);
  } finally {
    await server.close();
    await context.close();
  }
});

test('a session ended mid-burst still says which locks that burst had', async ({ browser }) => {
  // `#locks` reads "no burst has run yet" from an empty `lastLocksLine`, and `onCloseCamera` writes
  // that same empty string to mean "the record was discarded". Two writers, one reading — and
  // `End()` runs them in the order that collides: it disarms first, which queues the release, and
  // closes second, which clears the line before the release resolves and paints. The row then
  // reports "no burst has run yet" about a burst whose locks it had just given back.
  //
  // The camera is slowed so a burst is genuinely in flight when the session ends, which is the
  // arrangement the collision needs; on an instant camera the burst is over before `end()` lands.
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
    await aimAtACell(page);
    await viewfinderIsLive(page);

    // Fired and not awaited, so the session can be ended while the burst is still filling.
    await page.evaluate(() => { window.__capturing = window.sphanoramaCapture(); });
    await expect(page.locator('#locks')).not.toHaveText('—', { timeout: 15000 });
    const held = await page.locator('#locks').textContent();
    expect(held).toMatch(/exposure|focus|white balance|does not report/i);

    await page.evaluate(async () => { await window.sphanoramaCore.captureSession.end(); });

    // Waited for the release to actually land before judging the row, because the clear happens
    // *while* the release is in flight: for the first second the row still shows the arm's line and
    // a negative assertion passes against the defect. Measured under sabotage as the arm line at
    // +300 ms and "no burst has run yet" from +900 ms on.
    //
    // Either outcome, because which one this is is genuinely a race and neither is the defect
    // under test. `End()` posts `releaseLocks` and then `closeCamera` as two message tasks, and
    // `writeLocks` chains: with the chain idle the release enters `camera.setLocks` on a microtask
    // *before* the close stops the track and comes back `released`; with the chain busy — the
    // arm's own write is up to three seconds — it enters afterwards and the adapter refuses,
    // because a lock read off a dead track is the invented success ADR 0022 exists to prevent.
    // A reviewer measured both. What this test is about is the row not forgetting *which* locks
    // the burst had, which both sentences carry and the two assertions below check.
    await expect(page.locator('#locks'))
      .toContainText(/released|the camera went before/, { timeout: 15000 });
    // And now: whatever else it says, it must not claim nothing has run. "no burst has run yet" is
    // the row forgetting a burst it had already described a second earlier.
    await expect(page.locator('#locks')).not.toContainText('no burst has run yet');
    await expect(page.locator('#locks')).toContainText(held.split(' · ')[0]);
  } finally {
    await server.close();
    await context.close();
  }
});

test('a lock write that answers late leaves the row explaining the refusal', async ({ browser }) => {
  // `unlock()` snapshots the locks row to say what its release is a release *of*, and this branch
  // queued the release one statement before writing its own record — so the snapshot was the
  // previous burst's line, or, on the first arm of a session, the empty string. When the release
  // finally landed it painted that over the diagnosis: "no burst has run yet", on the path where a
  // burst was attempted and refused, deleting the only on-screen record of why.
  //
  // A camera that answers everything, slowly — 1500 ms per constraint — rather than one that never
  // answers. The 30 s camera in the test above is a dead track wearing a slow one's clothes: its
  // release needs minutes to land, so the row is still correct when the assertions run.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const modes = ['continuous', 'manual'];
    const settings = MediaStreamTrack.prototype.getSettings;
    MediaStreamTrack.prototype.getCapabilities = function () {
      return { exposureMode: modes, whiteBalanceMode: modes, focusMode: modes };
    };
    // A camera that never *reaches* the mode it is asked for, so every key is asked in both
    // holding modes and the write is six constraints rather than one.
    //
    // Stated here rather than inherited from the device, which is the whole point: Chromium's fake
    // track already reports `manual` for exposure and focus, so a stub that echoes its settings
    // makes `holding()` true before anything is asked and `setLocks` issues at most two
    // constraints — inside the 3 s bound, and then the arm succeeds and this test is about nothing.
    // A reviewer read the missing echo as the bug; the echo is what breaks it, and the honest fix
    // is to pin the arrangement instead of depending on either default.
    //
    // 700 ms × 6 = 4.2 s for the arm, so the caller gives up at 3 s with the write still going;
    // the release queued behind it is three more and lands at 6.3 s, which is when the row is
    // judged. The first version used 1500 ms, where the release lands at 13.5 s — past where the
    // test stopped looking, which is why it passed against the defect it was written for.
    MediaStreamTrack.prototype.getSettings = function () {
      return {
        ...settings.call(this),
        exposureMode: 'continuous', whiteBalanceMode: 'continuous', focusMode: 'continuous',
      };
    };
    MediaStreamTrack.prototype.applyConstraints = function () {
      return new Promise((resolve) => setTimeout(resolve, 700));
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

    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(false);
    await expect(page.locator('#locks')).toContainText(/did not answer/i, { timeout: 15000 });

    // The release queued by the refusal lands a few seconds later. Whatever it appends, it must
    // append it to the diagnosis rather than replace it: measured before the fix as the row
    // flipping to "no burst has run yet" at t=7.5 s.
    await page.waitForTimeout(8000);   // past 6.3 s, where the release lands
    await expect(page.locator('#locks')).toContainText(/did not answer/i);
    await expect(page.locator('#locks')).not.toContainText('no burst has run yet');
  } finally {
    await server.close();
    await context.close();
  }
});

test('a camera that will not answer a lock request does not get a burst', async ({ browser }) => {
  // The chain behind `writeLocks` deliberately does not cancel a write it has stopped waiting for
  // — a cancelled one could be overtaken by the release queued behind it and end a session with
  // the camera locked. So a write the caller gave up on still reaches the track, and on a camera
  // that answers late it reaches it *during* the burst that would otherwise have been armed here:
  // five frames straddling an exposure and focus change, which is the failure ADR 0022 exists to
  // prevent, with the core told no locks were held and the row calling it a refusal.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const modes = ['continuous', 'manual'];
    MediaStreamTrack.prototype.getCapabilities = function () {
      return { exposureMode: modes, whiteBalanceMode: modes, focusMode: modes };
    };
    // Late rather than dead: it resolves, well past the three seconds the page waits. A track that
    // never settles at all would prove less — the interesting case is the one where the write does
    // eventually land, because that is the one that can land inside a burst.
    MediaStreamTrack.prototype.applyConstraints = function () {
      return new Promise((resolve) => setTimeout(resolve, 30000));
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

    // Refused, and no pixels banked. Before this, the timeout was manufactured into the same
    // `{ok: false, CameraUnavailable}` a camera that *says no* produces, and arming went ahead on
    // it — so this returned true and a cell was filled from a burst nobody could explain.
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(false);
    await expect(page.locator('#locks')).toContainText(/did not answer/i, { timeout: 15000 });
    // Counted late, and that is the whole of this assertion.
    //
    // A burst does not bank anything at the moment it is armed: five frames at 80 ms with a 150 ms
    // settle take about half a second, one per tick. Read straight after the arm, the count is 0
    // whether the burst was armed or refused — a reviewer removed the refusal, dropped this test's
    // two sibling assertions, and watched this one pass. With the wait it comes back 5.
    await page.waitForTimeout(4000);
    const captured = await countCandidates(page);
    expect(captured).toBe(0);
  } finally {
    await server.close();
    await context.close();
  }
});

test('the page says which locks the burst actually got', async ({ page }) => {
  // The question a burst's numbers raise and the strip could not answer: is the camera free to
  // re-expose and refocus between these five frames? On a Pixel one cell's candidates scored
  // 1186, 1180, 459, 458, 458 — two frames from one regime and three from another — with nothing
  // on screen to say whether that was the camera hunting or the selection policy.
  //
  // Chromium's fake camera lists `["manual", "continuous"]` for exposure and for focus, and
  // nothing for white balance — measured, against the pinned browser this suite runs. So it holds
  // two of the three, and the row is the two it holds. White balance is not named at all: it was
  // never asked for, which is a different fact from a refusal and reads differently on purpose.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await page.locator('#panel-toggle').click();

    // Nothing said yet: this is about a burst, and none has been fired.
    await expect(page.locator('#locks')).toHaveText('—');

    await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#locks')).not.toHaveText('—', { timeout: 15000 });
    await expect(page.locator('#locks')).toHaveText('exposure · focus');
  } finally {
    await server.close();
  }
});

test('a refused lock says what the camera does offer', async ({ page }) => {
  // The Pixel row — `focus · exposure refused` — and the reason it was worth extending: it says a
  // lock did not take, and nothing about whether there was one to be had. This camera advertises
  // three exposure modes and then will not leave continuous, which is a camera contradicting
  // itself; the alternative reading, a camera with nothing to give, now looks different on screen
  // (ADR 0033).
  await page.addInitScript(() => {
    const settings = MediaStreamTrack.prototype.getSettings;
    let settled = {};
    MediaStreamTrack.prototype.getCapabilities = function () {
      return {
        exposureMode: ['continuous', 'manual', 'single-shot'],
        focusMode: ['continuous', 'manual'],
      };
    };
    // Whatever is asked, the exposure stays where it is — which is what `applyConstraints`
    // resolving and the mode not moving looks like from the page (ADR 0022).
    MediaStreamTrack.prototype.getSettings = function () {
      return { ...settings.call(this), ...settled, exposureMode: 'continuous' };
    };
    MediaStreamTrack.prototype.applyConstraints = async function (constraints) {
      for (const asked of constraints?.advanced ?? []) {
        if ('exposureMode' in asked) continue;
        settled = { ...settled, ...asked };
      }
    };
  });

  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await page.locator('#panel-toggle').click();

    await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#locks')).not.toHaveText('—', { timeout: 15000 });
    await expect(page.locator('#locks'))
      .toHaveText('focus · exposure refused (offers continuous, manual, single-shot)');
  } finally {
    await server.close();
  }
});

test('a browser that will not say is not reported as a camera with nothing to give', async ({ page }) => {
  // A browser that answers nothing: `getCapabilities` is optional and a track may simply not have
  // it. Every lock is then unasked and unheld, which is exactly what a camera with no manual modes
  // looks like from here — and the row used to say so, out loud, about a camera nobody had
  // managed to ask (ADR 0033).
  //
  // The settings are stubbed as well as the capabilities, and that is the point of the stub
  // rather than a convenience: Chromium's fake device *starts* in manual and reports so, and a
  // browser that answers no question about its camera while the camera sits in a mode it was
  // never asked for is not a device that exists. What is being modelled is a camera adapting
  // freely and a browser with nothing to say about it, which is the pair this branch is for.
  await page.addInitScript(() => {
    delete MediaStreamTrack.prototype.getCapabilities;
    const settings = MediaStreamTrack.prototype.getSettings;
    MediaStreamTrack.prototype.getSettings = function () {
      return { ...settings.call(this), exposureMode: 'continuous', focusMode: 'continuous' };
    };
  });

  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await page.locator('#panel-toggle').click();

    await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#locks')).not.toHaveText('—', { timeout: 15000 });
    await expect(page.locator('#locks')).toHaveText(/does not report/i);
    await expect(page.locator('#locks')).not.toHaveText(/no manual modes/i);
  } finally {
    await server.close();
  }
});
