import { test, expect } from '@playwright/test';
import { resolve } from 'node:path';
import { existsSync } from 'node:fs';

import { aimAtACell, countCandidates, dist, serve, viewfinderIsLive } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a second arm while the first is still crossing the worker says so', async ({ page }) => {
  // The one exit from `armAt` that used to report nothing, and the dwell's retry is what made it
  // reachable: a `Fire` the core re-offers two seconds later lands while the first arm is still in
  // flight — `armOnce` waits on a lock write bounded at three seconds — and the ring has restarted
  // from zero meanwhile, because the core resets its counter when it fires. So the user watched
  // the ring fill, saw nothing happen, and watched it fill again.
  //
  // Round 6 turned that silence into a line. A reviewer then pointed out that the line was
  // asserted nowhere: the string appears exactly once in the tree, in `main.ts`, and `main.ts` has
  // no unit test of its own — so deleting it, or letting a later reorder put the guidance line
  // after it, would leave every test green. This is the assertion.
  //
  // Driven by calling the hook twice without awaiting the first, which is deterministic rather
  // than a race: `armAt` sets `arming` synchronously, before any await, so the second call is
  // already refused by the time it can yield.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await aimAtACell(page);
    await viewfinderIsLive(page);

    const { first, second, said } = await page.evaluate(async () => {
      const armed = window.sphanoramaCapture();
      const refused = await window.sphanoramaCapture();
      // Read before awaiting the first, which finishes by painting a line of its own over this.
      const line = document.querySelector('#guidance').textContent;
      return { first: await armed, second: refused, said: line };
    });

    // The first arm has to have been a real one. Since ADR 0043 the loop arms on the core's own
    // `Fire`, so a run where the dwell had already matured during `aimAtACell` would send *both*
    // of these calls down the `arming` branch — `second` false, the line still right, and the test
    // green without ever having exercised the thing it is named for.
    expect(first, 'the first call was refused too, so nothing was ever in flight to collide with')
      .toBe(true);
    expect(second, 'a second arm was accepted while one was in flight').toBe(false);
    expect(said, 'the refused arm said nothing, so the user saw the ring restart with no reason')
      .toMatch(/still arming that cell/i);
  } finally {
    await server.close();
  }
});

test('a camera taken away mid-arm does not arm anything', async ({ browser }) => {
  // The guard at the top of `armOnce` is a fact about the moment the arm started, and there is an
  // await between it and the arming. A camera taken away in that window still answers
  // `camera.setLocks`: the adapter's stream is closed only by its own `close()`, which the page
  // never calls, and `applyConstraints` on an ended track rejects into a catch written to swallow
  // exactly that — so the write comes back *answered* and every line after it proceeded.
  //
  // What that armed is a burst the manager holds as firing for the life of the tab, over a loop
  // that had already stopped, with `#locks` rewritten to describe a camera that was gone and
  // `#guidance` saying "capturing without … lock" under a stage line saying to reload.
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
    // 300 ms per constraint opens the window by construction rather than by luck — the same
    // arrangement the shutter test needs, and for the same reason.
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

    // Pressed, then the lens is taken 100 ms later — inside the second the lock writes take.
    const armed = await page.evaluate(async () => {
      const capturing = window.sphanoramaCapture();
      await new Promise((resolve) => setTimeout(resolve, 100));
      const stream = document.querySelector('video').srcObject;
      for (const track of stream.getTracks()) track.dispatchEvent(new Event('ended'));
      return capturing;
    });
    expect(armed).toBe(false);

    await expect(page.locator('#stage')).toContainText(/taken away/i, { timeout: 15000 });
    // Nothing banked, counted late enough that a burst armed after the camera went would have
    // filled by now.
    await page.waitForTimeout(4000);
    expect(await countCandidates(page)).toBe(0);
    // And the page is still saying the camera is gone rather than reporting a capture over it.
    await expect(page.locator('#stage')).toContainText(/taken away/i);
    // Including the locks row, which the refusal's own release paints a second later. It must not
    // end at "no burst has run yet" — the camera really did take and give back three locks, and
    // that string is the row claiming nothing ever ran.
    await expect(page.locator('#locks')).not.toContainText('no burst has run yet');
    await expect(page.locator('#locks')).toContainText(/taken away/i);
  } finally {
    await server.close();
    await context.close();
  }
});

test('an arm still in flight does not hand back a camera the core has closed', async ({ browser }) => {
  // ADR 0045's push, landing after the thing it describes is gone.
  //
  // `armOnce` pushes two facts into the worker on its way to arming — the locks the camera
  // confirmed, and the capability set read live off the track — and both sit behind an
  // `await writeLocks(...)` that takes as long as `applyConstraints` takes. `End()` inside that
  // window runs `closeCamera` in the worker, which sets the host's camera to null, and then the
  // page's `onCloseCamera` stops the tracks. The arm then wakes up and pushes anyway: the host
  // takes the struct, `cameraOpen()` reads true again, and the core believes it has a camera.
  //
  // What that costs is the next session. `Begin` refuses with CameraUnavailable when the page has
  // no camera open, and that refusal is the whole reason the page and the core cannot disagree
  // about whether a capture is possible. With a stale push standing in for one, `Begin` succeeded
  // and planned a full tessellation — against `maxWidth 0, maxHeight 0`, because the struct was
  // read off a track that had already ended, so the field of view came from the host's assumed
  // fallback rather than from a lens.
  //
  // `cameraLost()` is not the guard for this and could not have been: it reads `cameraTakenAway`,
  // which only the `ended` listener writes, and `track.stop()` — how the core's own close ends a
  // track — fires no `ended`. `cameraHeld()` asks the tracks, so it is true of every way a camera
  // goes away, an orderly End included.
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
    // 600 ms a constraint, three constraints: 1.8 s of window, comfortably inside `writeLocks`'
    // own three-second bound. Slower than that and the write is abandoned instead, which takes a
    // different branch out of `armOnce` and would make this test pass without ever reaching the
    // pushes it is about.
    MediaStreamTrack.prototype.applyConstraints = function (constraints) {
      return new Promise((resolve) => setTimeout(() => {
        for (const asked of constraints?.advanced ?? []) settled = { ...settled, ...asked };
        resolve();
      }, 600));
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

    // Armed, then the session ended 200 ms later — while the lock write is still parked.
    const armed = await page.evaluate(async () => {
      const capturing = window.sphanoramaCapture();
      await new Promise((resolve) => setTimeout(resolve, 200));
      await window.sphanoramaCore.captureSession.end();
      return capturing;
    });
    // The arm has to have been a real one in a real window. `false` here is what the fix produces
    // *and* what an arm refused before it ever started produces, so the assertions below are what
    // carry the test; this one only says the arm did not somehow succeed over a closed camera.
    expect(armed, 'a burst armed over a camera the core had closed').toBe(false);
    // And it was refused by *this* guard, in the window this test is about. `false` is also what
    // an arm refused before it ever started returns — a reviewer showed the test staying green
    // with `armAt` refusing everything outright — so the premise needs its own assertion. This
    // line is written by one branch in the tree: the mid-arm check, after the lock write settled
    // and found the camera closed under it.
    await expect(page.locator('#locks'))
      .toContainText('the camera was closed mid-arm', { timeout: 15000 });

    // The fact the whole thing turns on: with the camera closed, the core must not think it has
    // one. Asked through `Begin`, because that is the caller whose refusal matters — a session
    // that starts here is one that plans a sphere against a lens nobody measured.
    const begun = await page.evaluate(async () => {
      const core = window.sphanoramaCore;
      const project = await core.project.create('a second capture, after the first was ended');
      const started = await core.captureSession.begin(project.value, {
        strategy: 'Rings', horizontalFovDeg: 0, verticalFovDeg: 0, overlapTarget: 0.3,
        acceptanceConeDeg: 4, coverPoles: true, motion: 'None',
      });
      if (!started.ok) return { code: started.status.code };
      const plan = await core.captureSession.getPlan();
      return { code: null, cells: plan.ok ? plan.value.nodes.length : -1 };
    });
    expect(begun.code,
      `the core still had a camera and planned ${begun.cells} cells over a closed one`)
      .toBe('CameraUnavailable');
  } finally {
    await server.close();
    await context.close();
  }
});

test('a camera taken away while the arm is in the core says so, and keeps saying it', async ({ browser }) => {
  // The window after `armBurst` is sent and before it answers. The check before it covers the lock
  // write; this covers the round trip after it, and the reason it matters is not the arm — there is
  // no page route to `Disarm`, so a burst armed here stays armed whatever anything returns — but
  // the *message*. Everything `armOnce` says after this point goes to `#guidance` through
  // `sayForAWhile`, which writes it directly, and the loop has already taken its terminal return:
  // nothing will ever overwrite it. "capturing without focus lock", or an arming refusal telling
  // the user to re-aim, becomes the page's last word for the life of the tab, under a stage line
  // telling them to reload.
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
      }, 100));
    };
    // The arm's round trip, held open for a second so the camera can be taken *inside* it. Delaying
    // the request rather than the reply, because the request is the message this side can hold —
    // and holding it delays the whole trip, which is what the window is made of. A dispatch timed
    // against the lock writes instead would be a guess at when they finished.
    const post = Worker.prototype.postMessage;
    window.__armPosted = false;
    Worker.prototype.postMessage = function (message, transfer) {
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.armBurst') {
        window.__armPosted = true;
        setTimeout(() => {
          if (transfer === undefined) post.call(this, message);
          else post.call(this, message, transfer);
        }, 1000);
        return undefined;
      }
      return transfer === undefined ? post.call(this, message) : post.call(this, message, transfer);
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

    const armed = await page.evaluate(async () => {
      const capturing = window.sphanoramaCapture();
      // Waited for rather than timed: the arm is posted only once the lock writes have answered,
      // so this is the moment the third window opens.
      while (!window.__armPosted) await new Promise((r) => setTimeout(r, 10));
      const stream = document.querySelector('video').srcObject;
      for (const track of stream.getTracks()) track.dispatchEvent(new Event('ended'));
      return capturing;
    });
    expect(armed).toBe(false);

    // And the page's last word is the true one, two seconds after everything has settled.
    await expect(page.locator('#stage')).toContainText(/taken away/i, { timeout: 15000 });
    await page.waitForTimeout(2000);
    await expect(page.locator('#guidance')).not.toContainText(/capturing without/i);
    await expect(page.locator('#guidance')).not.toContainText(/not aimed at that cell/i);
    await expect(page.locator('#guidance')).toContainText(/taken away/i);
  } finally {
    await server.close();
    await context.close();
  }
});

test('a core that dies while the arm is in it gives the camera its locks back', async ({ browser }) => {
  // The third arm window, widened from "the camera was taken away" to "the loop is not coming
  // back". That widening reaches it with the camera *alive* and pinned at one exposure and focus,
  // and nothing else can release them: the core's own release rides on `AdvanceBurst`, which needs
  // the tick this exit is about. So the viewfinder would stay frozen at one exposure and `#locks`
  // would go on listing three, terminally, under a line telling the user to reload.
  //
  // Arranged as the ordering it is: the arm's round trip is held open, and the core is made to
  // stop answering guidance inside it.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const post = Worker.prototype.postMessage;
    const modes = ['continuous', 'manual'];
    let settled = {};
    const settings = MediaStreamTrack.prototype.getSettings;
    MediaStreamTrack.prototype.getCapabilities = function () {
      return { exposureMode: modes, whiteBalanceMode: modes, focusMode: modes };
    };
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
      }, 100));
    };
    window.__failAllGuidance = false;
    Worker.prototype.postMessage = function (message, transfer) {
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.onMotion'
          && window.__failAllGuidance) {
        setTimeout(() => this.dispatchEvent(new MessageEvent('message', {
          data: { kind: 'failed', seq: message.seq, detail: 'the core is gone' },
        })), 0);
        return undefined;
      }
      // The arm's round trip, held open for a second and a half. Delaying the *request* rather
      // than the reply holds the whole trip, which is what the window is made of; the three
      // guidance rejections that stop the loop all land inside it.
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.armBurst') {
        const self = this;
        window.__failAllGuidance = true;
        setTimeout(() => post.call(self, message), 1500);
        return undefined;
      }
      return transfer === undefined ? post.call(this, message) : post.call(this, message, transfer);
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

    const armed = await page.evaluate(() => window.sphanoramaCapture());
    expect(armed, 'nothing was armed, so no lock was ever taken to give back').toBe(false);
    await expect(page.locator('#stage')).toContainText(/stopped answering/i, { timeout: 15000 });

    // The row's last word, and the camera is alive — so this is a real release of real locks
    // rather than a refusal from a track that is gone.
    await expect(page.locator('#locks'), 'the camera was left pinned with nothing coming to free it')
      .toContainText('released', { timeout: 15000 });
    // Read back off the track itself, because the row is a claim and this is the fact.
    const holding = await page.evaluate(() => {
      const track = document.querySelector('video').srcObject.getVideoTracks()[0];
      const now = track.getSettings();
      return [now.exposureMode, now.whiteBalanceMode, now.focusMode];
    });
    expect(holding, 'the track is still holding a lock the page said it had released')
      .toEqual(['continuous', 'continuous', 'continuous']);
  } finally {
    await server.close();
    await context.close();
  }
});

test('an arm that throws over a stopped loop says the loop stopped, not what threw', async ({ browser }) => {
  // The fourth exit, and the only one that used to speak without asking whether anything was left
  // to speak to. `sayForAWhile` writes `#guidance` directly and a stopped loop has no next tick to
  // overwrite it, so `arming failed: <exception>` becomes the page's last word for the life of the
  // tab, over a stage line telling the user to reload.
  //
  // Reached by making `armBurst` reject rather than answer — which is what a worker that is gone
  // does to every call — while the loop is stopping for the same reason.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const post = Worker.prototype.postMessage;
    window.__failAllGuidance = false;
    Worker.prototype.postMessage = function (message, transfer) {
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.onMotion'
          && window.__failAllGuidance) {
        setTimeout(() => this.dispatchEvent(new MessageEvent('message', {
          data: { kind: 'failed', seq: message.seq, detail: 'the core is gone' },
        })), 0);
        return undefined;
      }
      // The arm throws, a second and a half later — long enough for the loop to have taken its
      // terminal exit first, which is the state this is about.
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.armBurst') {
        const self = this;
        window.__failAllGuidance = true;
        setTimeout(() => self.dispatchEvent(new MessageEvent('message', {
          data: { kind: 'failed', seq: message.seq, detail: 'core could not allocate 96 bytes' },
        })), 1500);
        return undefined;
      }
      return transfer === undefined ? post.call(this, message) : post.call(this, message, transfer);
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

    const armed = await page.evaluate(() => window.sphanoramaCapture());
    expect(armed, 'the arm succeeded, so nothing threw and this test is about nothing').toBe(false);
    await expect(page.locator('#stage')).toContainText(/stopped answering/i, { timeout: 15000 });

    // What the user is left reading. The allocation message is true and useless: there is no tick
    // coming to replace it, and the thing they need to know is on the stage line above.
    await expect(page.locator('#guidance')).toContainText(/reload to start again/i,
                                                          { timeout: 15000 });
    await expect(page.locator('#guidance')).not.toContainText(/could not allocate/i);
  } finally {
    await server.close();
    await context.close();
  }
});
