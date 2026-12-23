import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { aimAtACell, countCandidates, dist, serve, viewfinderIsLive } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a camera taken away mid-session takes the capture loop with it', async ({ page }) => {
  // A `<video>` keeps `readyState 4` and its dimensions after its track ends, so both of the
  // frame grabber's guards pass and every grab returns a copy of the last frame the camera
  // produced. A burst armed after the camera was taken banked five of them: sharp, well scored,
  // all of the same instant, filed under a cell. That is ADR 0041's wrong pixels reached from the
  // other end, and it is undetectable downstream in exactly the same way.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await aimAtACell(page);
    await viewfinderIsLive(page);

    await page.evaluate(() => {
      const stream = document.querySelector('video').srcObject;
      for (const track of stream.getTracks()) track.dispatchEvent(new Event('ended'));
    });
    await expect(page.locator('#camera-state')).toHaveText('taken away', { timeout: 15000 });

    // Refused, through the same path the button takes.
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(false);
    // And nothing banked. This is the assertion the finding is about: before it, this came back 5.
    // Late, for the same reason as the lock-timeout test above: a burst banks its frames over the
    // half second after it is armed, so a count taken straight away agrees with an armed burst.
    await page.waitForTimeout(4000);
    expect(await countCandidates(page)).toBe(0);
    await expect(page.locator('#stage')).toContainText(/taken away/i);
  } finally {
    await server.close();
  }
});

test('a guidance call that rejects does not take the capture loop with it', async ({ browser }) => {
  // `onMotion` does not answer a worker-side failure with `{ok: false}` — it answers with a
  // rejected promise, and `step` awaited it bare. The trailing `requestAnimationFrame(step)` then
  // never runs and the loop ends without a word: the `else` branch that clears the markers is on
  // the resolved path, so what stays on screen is the full field of rings this PR taught the user
  // to read, frozen, under a guidance line still reporting the last answer that worked.
  //
  // Not a hypothetical trigger: `facade.ts` throws when `_malloc` returns 0, which its own comment
  // calls a real outcome on a phone that already has a sphere of frames pinned.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    // Injected where the worker would produce it — a `failed` reply to one `call` — rather than by
    // breaking the core, so what is exercised is the page's handling of a rejection and nothing
    // else. The third guidance call, so the loop is running and the failure is not the first
    // answer the page ever gets.
    const post = Worker.prototype.postMessage;
    // Armed by the test rather than counted here, because the loop asks for guidance once per
    // batch of samples and a batch is however many events landed in one animation frame. A
    // "fail the third call" rule made the injection depend on that timing, and on a fast run
    // there was no third call to fail.
    window.__failNextGuidance = false;
    window.__guidanceFailuresInjected = 0;
    Worker.prototype.postMessage = function (message, transfer) {
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.onMotion'
          && window.__failNextGuidance) {
        window.__failNextGuidance = false;
        window.__guidanceFailuresInjected += 1;
        setTimeout(() => this.dispatchEvent(new MessageEvent('message', {
          data: {
            kind: 'failed', seq: message.seq,
            detail: "core could not allocate 64 bytes for 'CaptureSessionManager.onMotion'",
          },
        })), 0);
        return undefined;
      }
      // `undefined` is not an empty transfer list to `postMessage`, it is a type error — so the
      // two-argument call has to be reconstructed rather than forwarded blindly.
      return transfer === undefined ? post.call(this, message) : post.call(this, message, transfer);
    };
  });

  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await expect(page.locator('#motion-state')).toContainText('DeviceOrientation', {
      timeout: 15000,
    });

    // The loop asks for guidance when a sample arrives, and this runner has no sensor of its own —
    // so the ticking is driven from here. Without it there is exactly one guidance call in a whole
    // session and nothing to observe: measured at 1 call in 2 s on this runner, which is how this
    // test's first draft managed to inject nothing at all.
    const pan = async (alpha) => {
      await page.evaluate((a) => {
        window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', {
          alpha: a, beta: 90, gamma: 0,
        }));
      }, alpha);
    };
    // A normal answer first, so the failure below is not the first thing the page ever hears.
    await pan(10);
    await expect(page.locator('#guidance')).toContainText(/cell \d+/, { timeout: 15000 });

    // Every line `#guidance` shows from here on, because the recovery this test is *for* makes the
    // failure line short-lived: the loop keeps ticking through the samples already queued, so the
    // next successful answer overwrites it within a frame or two. Polling for the text raced that
    // and passed one run in three — which would have read as flakiness rather than as the loop
    // working exactly as intended.
    await page.evaluate(() => {
      window.__guidanceLines = [];
      const row = document.getElementById('guidance');
      new MutationObserver(() => window.__guidanceLines.push(row.textContent))
        .observe(row, { childList: true, characterData: true, subtree: true });
    });
    await page.evaluate(() => { window.__failNextGuidance = true; });
    for (let alpha = 20; alpha < 80; alpha += 10) {
      await pan(alpha);
      if (await page.evaluate(() => window.__guidanceFailuresInjected) > 0) break;
    }
    await expect.poll(() => page.evaluate(() => window.__guidanceFailuresInjected),
                      { timeout: 15000 }).toBe(1);
    // Said out loud rather than swallowed, and with the worker's own reason.
    await expect.poll(() => page.evaluate(
      () => window.__guidanceLines.some((line) => /guidance failed/i.test(line))),
      { timeout: 15000 }).toBe(true);
    expect(await page.evaluate(
      () => window.__guidanceLines.some((line) => /could not allocate/i.test(line)))).toBe(true);

    // The loop is still turning. This is the assertion the whole finding is about: a loop that had
    // died would leave the failure line up for ever, which on screen reads exactly like a loop
    // that recovered and then had nothing more to say — so what is asserted is a *later* line, not
    // the absence of the failure one.
    for (let alpha = 90; alpha < 170; alpha += 10) await pan(alpha);
    await expect.poll(() => page.evaluate(() => {
      const lines = window.__guidanceLines;
      const failed = lines.findIndex((line) => /guidance failed/i.test(line));
      return failed >= 0 && lines.slice(failed + 1).some((line) => /cell \d+/.test(line));
    }), { timeout: 15000 }).toBe(true);
    await expect(page.locator('#cell-layer .cell-ring:not([hidden])'))
      .not.toHaveCount(0, { timeout: 15000 });
  } finally {
    await server.close();
    await context.close();
  }
});

test('a guidance call that rejects mid-burst does not abandon the burst', async ({ browser }) => {
  // The other half of routing a rejection into the refusal branch, and the half that was wrong.
  // Clearing `firing` and `armed` there rests on the manager disarming an armed burst on every
  // failing tick — true of every answer that *reached* it, and false of a rejection, which means
  // the call threw on the way in and the manager never ran. The burst is then still armed inside
  // the core, its frames still pinned, its locks still applied.
  //
  // What clearing them costs is that the burst *stalls*, and the size of the stall is the whole
  // finding. A burst advances one frame per tick and on nothing else (ADR 0018), and the page
  // grabs the frame it advances over only `if (armed || firing)` — so with the flags dropped, the
  // tick gate falls back to the 250 ms heartbeat and the burst stops dead for a quarter of a
  // second while the camera's exposure lock is held.
  //
  // This test used to argue something stronger and false: that the two flags were "the only true
  // terms left in the tick gate" on a phone producing no motion samples, so clearing them left the
  // capture "dead for good — stuck part way through a burst, locks held". That has not been true
  // since the 250 ms heartbeat arrived. `quiet` is a fifth term, it reopens the gate by itself,
  // and the tick it opens answers `Firing`, which sets `firing` straight back. A reviewer found
  // the premise and the measurement settled it: with the hold neutered this test was green, five
  // candidates banked, in 2.6 s. Both the candidate count and the number of preview frames the
  // page pushed were still in the same range (21 against 30) — neither could tell the two apart.
  //
  // So the assertion is the one thing the hold actually decides: whether the loop asks for
  // guidance again on the *next animation frame* or a quarter of a second later. Counted over the
  // 120 ms after the rejection, that is about seven calls against none, which is a gap no runner's
  // load can close from either side. No orientation events are dispatched here, which keeps this
  // on the sample-less configuration UC-4 describes — the one where the heartbeat is the only
  // other term in the gate.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const post = Worker.prototype.postMessage;
    window.__failNextGuidance = false;
    window.__guidanceFailuresInjected = 0;
    // Every guidance call the loop makes, and how many of them fall in the 120 ms after the
    // rejection — the window in which a held burst keeps ticking and a dropped one is waiting on
    // the heartbeat.
    window.__guidanceCalls = 0;
    window.__callsRightAfterTheRejection = null;
    Worker.prototype.postMessage = function (message, transfer) {
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.onMotion') {
        window.__guidanceCalls += 1;
      }
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.onMotion'
          && window.__failNextGuidance) {
        window.__failNextGuidance = false;
        window.__guidanceFailuresInjected += 1;
        // Snapshotted here rather than read from the test, because the window opens at the moment
        // the failing call is made: `lastGuidedMs` was set by this very call, so the heartbeat's
        // 250 ms is counted from now.
        const before = window.__guidanceCalls;
        setTimeout(() => { window.__callsRightAfterTheRejection = window.__guidanceCalls - before; },
                   120);
        setTimeout(() => this.dispatchEvent(new MessageEvent('message', {
          data: {
            kind: 'failed', seq: message.seq,
            detail: "core could not allocate 64 bytes for 'CaptureSessionManager.onMotion'",
          },
        })), 0);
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
    // Waiting for guidance to name a cell rather than for `#capture` to light up: ADR 0044 deleted
    // that button, and this test came from a branch where it was the readiness signal.
    await expect(page.locator('#guidance')).toContainText(/cell \d+/, { timeout: 15000 });
    // Aimed, because ADR 0041 refuses a burst at a cell the camera is not pointing at and this
    // test needs a real one in flight. It predates that rule and used to arm from wherever the
    // fake camera happened to be looking.
    await aimAtACell(page);
    await viewfinderIsLive(page);

    // Armed, then the very next guidance call is made to reject — so the failure lands with a
    // burst genuinely in flight, which is the state the argument is about.
    await page.evaluate(() => {
      window.__capturing = window.sphanoramaCapture();
      window.__failNextGuidance = true;
    });
    await expect.poll(() => page.evaluate(() => window.__guidanceFailuresInjected),
                      { timeout: 15000 }).toBe(1);
    // The burst finishes anyway.
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, { timeout: 15000 });
    expect(await page.evaluate(() => window.__capturing)).toBe(true);
    const banked = await page.evaluate(async () => {
      const plan = await window.sphanoramaCore.captureSession.getPlan();
      let total = 0;
      for (const node of plan.value.nodes) {
        const got = await window.sphanoramaCore.captureSession.candidates(node.id);
        if (got.ok) total += got.value.length;
      }
      return total;
    });
    expect(banked).toBe(5);

    // And it did not stall getting there. This is the assertion the flags decide: held, the loop
    // asks again on the next animation frame; dropped, it waits for the heartbeat and the burst
    // sits for 250 ms holding the camera's exposure lock. Measured at about seven calls against
    // none, so `>= 2` is a threshold neither a fast runner nor a loaded one can cross by accident.
    const kept = await page.evaluate(() => window.__callsRightAfterTheRejection);
    expect(kept, 'the rejection stalled the burst until the heartbeat reopened the tick gate')
      .toBeGreaterThanOrEqual(2);
  } finally {
    await server.close();
    await context.close();
  }
});

test('a cell banked on the last tick before the camera went still reaches the map', async ({ browser }) => {
  // The map is a record of work done, so a terminal state must not freeze it one cell short.
  //
  // `refreshCoverage` used to return early on `loopStopped`, so a read in flight when the camera
  // was taken landed with the flag set and never painted — and there is no later tick to correct
  // it, which is the whole of the argument that put the guard there and is what makes losing the
  // cell permanent. A marker is a claim about where to point a camera that may be gone; a filled
  // cell is a record of a frame that was banked, and stays true whatever happens to the loop.
  //
  // The read is held open deliberately rather than raced: every `coverage` reply is delayed, so
  // the one for the completed cell is guaranteed to be in flight when the track ends.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const post = Worker.prototype.postMessage;
    Worker.prototype.postMessage = function (message, transfer) {
      if (message && message.kind === 'call' && message.method === 'CaptureSessionManager.coverage') {
        const self = this;
        const send = () => post.call(self, message);
        setTimeout(send, 1200);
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

    const covered = page.locator('#coverage-map .cell:not([data-state="hole"])');
    await expect(covered, 'a cell was covered before anything was captured').toHaveCount(0);

    // A whole cell, banked. Armed through the client's own hook rather than waited for from the
    // dwell, which needs a held phone this test is not simulating; the tick path is the same one
    // either way. `CellDone` is what starts the coverage read this test holds open.
    const armed = await page.evaluate(() => window.sphanoramaCapture());
    expect(armed, 'nothing was captured, so there is no cell to lose').toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, { timeout: 20000 });

    // And the camera goes while that read is still out.
    await page.evaluate(() => {
      const stream = document.querySelector('video').srcObject;
      for (const track of stream.getTracks()) {
        track.stop();
        track.dispatchEvent(new Event('ended'));
      }
    });
    await expect(page.locator('#stage')).toContainText(/taken away/i, { timeout: 15000 });

    // The record survives the loop that stopped. Without the un-gating this stays at zero for the
    // life of the tab, and nothing on screen says a cell was ever filled.
    await expect(covered, 'the map lost the cell the user had just captured')
      .toHaveCount(1, { timeout: 15000 });
    // The markers do not, and that is the half the flag still does: they describe where to point a
    // camera that is gone.
    await expect(page.locator('#cell-layer .cell-ring:not([hidden])')).toHaveCount(0);
  } finally {
    await server.close();
    await context.close();
  }
});

test('a run of rejections is a run, not a lifetime total', async ({ browser }) => {
  // `unreachedTicks` bounds how long the loop holds `firing`/`armed` across a *rejection* — a call
  // that threw on the way in, so the manager never ran. Three of those and the session is over.
  //
  // It was reset only on a failing tick that *reached* the manager, and never on a successful one,
  // so it counted a lifetime: three transient `_malloc` failures spread across a whole capture
  // latched `loopStopped` and ended the session with "the core stopped answering", on a device
  // that had answered a thousand times between them. And the trigger is a phone low on memory
  // mid-capture, which is exactly when a capture is most worth not throwing away.
  //
  // Two pairs with real ticks between them, then a run of three: the first two pairs must leave
  // the loop alive and the run must stop it, which is the difference between a counter and a
  // total.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const post = Worker.prototype.postMessage;
    window.__failGuidanceFor = 0;
    window.__guidanceFailuresInjected = 0;
    window.__guidanceAnswered = 0;
    Worker.prototype.postMessage = function (message, transfer) {
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.onMotion') {
        if (window.__failGuidanceFor > 0) {
          window.__failGuidanceFor -= 1;
          window.__guidanceFailuresInjected += 1;
          setTimeout(() => this.dispatchEvent(new MessageEvent('message', {
            data: { kind: 'failed', seq: message.seq, detail: "core could not allocate 64 bytes" },
          })), 0);
          return undefined;
        }
        window.__guidanceAnswered += 1;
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
    await expect(page.locator('#guidance')).toContainText(/cell \d+/, { timeout: 15000 });
    await viewfinderIsLive(page);

    // Two pairs of rejections, each followed by ticks that work. Five is comfortably more than the
    // one tick the reset needs and few enough not to be a wait.
    for (const pair of [1, 2]) {
      const before = await page.evaluate(() => window.__guidanceAnswered);
      await page.evaluate(() => { window.__failGuidanceFor = 2; });
      await expect.poll(() => page.evaluate(() => window.__guidanceAnswered),
                        { timeout: 15000 }).toBeGreaterThan(before + 5);
      await expect(page.locator('#stage'), `the loop gave up after pair ${pair}`)
        .not.toContainText(/stopped answering/i);
    }
    expect(await page.evaluate(() => window.__guidanceFailuresInjected)).toBe(4);

    // And the bound is still a bound: three in a row, with no successful tick between them, ends
    // it. Without that this test would pass against a counter that never fires at all.
    await page.evaluate(() => { window.__failGuidanceFor = 3; });
    await expect(page.locator('#stage')).toContainText(/stopped answering/i, { timeout: 15000 });
  } finally {
    await server.close();
    await context.close();
  }
});

test('a core that stops answering stops the loop rather than feeding it for ever', async ({ browser }) => {
  // The other end of holding `firing`/`armed` across a rejection. Held for one, a burst survives an
  // allocation that succeeds next time — which is the case the hold exists for. Held for every one,
  // a worker that is gone (`remote-core`'s `dead` is never cleared, and an Emscripten `abort()`
  // makes every later call throw) leaves the loop grabbing and transferring the preview frame at
  // about 4.9 MB a frame for the life of the page, on the very phone whose allocation failure
  // caused it. Before the flags were held at all, the first rejection stopped that — so an
  // unbounded hold is a worse outcome than the bug it fixes, for the same device.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    const post = Worker.prototype.postMessage;
    window.__failAllGuidance = false;
    window.__guidanceFailuresInjected = 0;
    Worker.prototype.postMessage = function (message, transfer) {
      if (message && message.kind === 'call'
          && message.method === 'CaptureSessionManager.onMotion'
          && window.__failAllGuidance) {
        window.__guidanceFailuresInjected += 1;
        setTimeout(() => this.dispatchEvent(new MessageEvent('message', {
          data: { kind: 'failed', seq: message.seq, detail: 'the core is gone' },
        })), 0);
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
    await expect(page.locator('#guidance')).toContainText(/cell \d+/, { timeout: 15000 });
    await viewfinderIsLive(page);

    // Aimed, because a burst in flight is the premise: `firing`/`armed` are what keep the loop
    // ticking, which is exactly the state in which an unbounded hold never lets go. Without an aim
    // ADR 0041 refuses the arm and there is no burst — which is how this test ran for a round,
    // asserting a stopped loop refuses an arm that was already being refused for a different
    // reason entirely.
    await aimAtACell(page);
    const armed = await page.evaluate(async () => {
      window.__capturing = window.sphanoramaCapture();
      return window.__capturing;
    });
    expect(armed, 'no burst was ever in flight, so this test is about nothing').toBe(true);
    await page.evaluate(() => { window.__failAllGuidance = true; });

    await expect(page.locator('#stage')).toContainText(/stopped answering/i, { timeout: 15000 });
    await expect(page.locator('#cell-layer .cell-ring:not([hidden])')).toHaveCount(0);
    // The shutter this used to assert on is gone (ADR 0044). What replaces it is the thing the
    // button's disabling stood for: nothing can arm any more. `captureCell` is what the dwell and
    // the end-to-end hook both go through, and a stopped loop must refuse it.
    //
    // The refusal has to be *this* refusal, not any refusal. A reviewer showed the assertion
    // passing on a run where nothing had been armed at all, because `ArmBurst` was declining the
    // aim — and meanwhile that same call wrote four more `applyConstraints` to a live track after
    // the page had said the core was gone. So the line the guard produces is asserted too.
    expect(await page.evaluate(() => window.sphanoramaCapture()),
      'a stopped loop still armed a burst').toBe(false);
    // `reload to start again`, not `stopped answering`. The shorter phrase is what the loop's own
    // terminal exit already wrote to `#guidance` before this call was made — the `#stage`
    // assertion above waits for it — so asserting it here passes with the guard deleted, which a
    // reviewer measured. The full sentence is `cannotArm`'s and nothing else in the page produces
    // it. Which is the same defect as the one this test was rewritten to fix, in the assertion
    // written to fix it.
    await expect(page.locator('#guidance'))
      .toContainText(/reload to start again/i, { timeout: 5000 });

    // And it really stopped: no further guidance calls after the ones it took to decide.
    const settled = await page.evaluate(() => window.__guidanceFailuresInjected);
    await page.waitForTimeout(1500);
    expect(await page.evaluate(() => window.__guidanceFailuresInjected)).toBe(settled);
  } finally {
    await server.close();
    await context.close();
  }
});
