import { test, expect } from '@playwright/test';
import { resolve } from 'node:path';
import { existsSync } from 'node:fs';

import { aimAtACell, dist, serve, viewfinderIsLive } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a stored capture is offered back and then withdrawn on a device that cannot place frames',
  async ({ page }) => {
  // The resume half of ADR 0044, and the case that made the first version of the page's guard
  // wrong. `enable` is the one path a resume takes too, so the no-sensor branch returns before
  // `pickUp` runs — which means `describeResumeRefusal`'s own `SensorUnavailable` handling, added
  // in the same commit, is never reached here. The branch has to withdraw the offer itself, and
  // the first draft only re-enabled it: a live `#resume` under a sentence saying to change a
  // setting and reload, which is the two-dead-buttons failure that helper exists to prevent.
  //
  // One page throughout, because the session document has to survive into the sensorless load:
  // `addInitScript` applies from the next navigation, so the capture happens first and the
  // sensors are taken away across the reload.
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
    await page.evaluate(() => window.sphanoramaHost.flush());

    await page.addInitScript(() => {
      delete window.AbsoluteOrientationSensor;
      delete window.DeviceOrientationEvent;
      delete window.DeviceMotionEvent;
      window.__cameraAsked = 0;
      const media = navigator.mediaDevices;
      const real = media.getUserMedia.bind(media);
      media.getUserMedia = (constraints) => {
        window.__cameraAsked += 1;
        return real(constraints);
      };
    });
    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });

    // Offered, because whether a project has a session to come back to is a fact about the
    // project and is read without touching a sensor or a camera (ADR 0036).
    await expect(page.locator('#resume')).toBeVisible({ timeout: 15000 });
    await page.locator('#resume').click();

    // And withdrawn, with the reason, and without a camera prompt on the way.
    await expect(page.locator('#stage')).toContainText(/motion sensors/i, { timeout: 15000 });
    await expect(page.locator('#resume')).toBeHidden();
    await expect(page.locator('#enable')).toBeHidden();
    expect(await page.evaluate(() => window.__cameraAsked)).toBe(0);

    // The capture is still there. A refusal that took the document with it would turn "not on
    // this device" into "not ever".
    const stillThere = await page.evaluate(async () => {
      const listed = await window.sphanoramaCore.project.list();
      return listed.ok && listed.value.some((p) => p.hasSession);
    });
    expect(stillThere).toBe(true);
  } finally {
    await server.close();
  }
});

test('nothing to come back to means nothing is offered', async ({ page }) => {
  // The other half of the pair below, and the one that keeps the offer meaningful: a page that
  // proposed resuming on every load would train the button out of being read, and the state it
  // proposes resuming into does not exist.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(page.locator('#resume')).toBeHidden();

    // And a project on its own is not a capture. `project.create` writes a title and nothing
    // else, so a page that read "a project exists" as "there is a session" would offer to resume
    // every sphere anyone ever named — including one whose capture never began.
    const created = await page.evaluate(async () => {
      const result = await window.sphanoramaCore.project.create('named but never captured');
      await window.sphanoramaHost.flush();
      return result.ok ? result.value : null;
    });
    expect(created).not.toBeNull();

    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(page.locator('#facade')).toContainText('1 projects');
    await expect(page.locator('#resume')).toBeHidden();
    await expect(page.locator('#stage')).toHaveText('core ready — start a new capture');
  } finally {
    await server.close();
  }
});

test('a capture interrupted by a reload is offered back with its cells', async ({ page }) => {
  // The whole point of the machinery, from the outside: capture a cell, lose the tab, and find
  // the sphere still there. Everything under it is covered against fakes — the document, the
  // stored plan (ADR 0077), the adoption (ADR 0029), the durable spill index (ADR 0030) — and this
  // is the only place they meet a real browser, a real OPFS file and a page the user has to press.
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
    const before = await page.evaluate(async () => {
      const state = await window.sphanoramaCore.captureSession.coverage();
      // Asked for rather than raced: durability is eventual by design (ADR 0014), and the
      // reload below is exactly the event that does not wait for a flush timer.
      await window.sphanoramaHost.flush();
      return state.ok ? state.value.nodesSatisfied : 0;
    });
    expect(before).toBeGreaterThan(0);

    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    // Offered without anything having been tried: no camera has been opened on this load, which
    // is the property the flag exists for (ADR 0036).
    await expect(page.locator('#resume')).toBeVisible();
    expect(await page.evaluate(() => document.querySelector('video').srcObject)).toBeNull();

    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });

    const after = await page.evaluate(async () => {
      const state = await window.sphanoramaCore.captureSession.coverage();
      const plan = await window.sphanoramaCore.captureSession.getPlan();
      let restored = 0;
      for (const node of plan.value.nodes) {
        const got = await window.sphanoramaCore.captureSession.candidates(node.id);
        if (got.ok) restored += got.value.length;
      }
      return { satisfied: state.ok ? state.value.nodesSatisfied : 0, restored };
    });
    expect(after.satisfied).toBe(before);
    // The candidates came back too, not just the count of cells. A resume that restored the
    // coverage map and nothing else is the artefact ADR 0029 refused to produce: a sphere that
    // says it is captured and builds into nothing.
    expect(after.restored).toBe(5);
  } finally {
    await server.close();
  }
});

test('a resume the core refuses says why and still lets a new capture start', async ({ page }) => {
  // `Resume` can honestly say no — a document from a shape this build does not read is the case
  // ADR 0029 named, and it keeps the document rather than deleting it. What the page must not do
  // is offer a resume, have it refused, and leave nothing to press: the reason goes on screen and
  // starting over stays one press away.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });

    const created = await page.evaluate(async () => {
      const result = await window.sphanoramaCore.project.create('interrupted');
      await window.sphanoramaHost.flush();
      return result.ok ? result.value : null;
    });
    expect(created).not.toBeNull();

    // Written underneath the core rather than through it, because no contract writes a document
    // this shape — that is the point of it. The store is hydrated once at startup, so this has to
    // land before the reload that reads it.
    await page.evaluate(async (project) => {
      const db = await new Promise((resolve, reject) => {
        const request = indexedDB.open('sphanorama', 1);
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
      });
      await new Promise((resolve, reject) => {
        const transaction = db.transaction('documents', 'readwrite');
        transaction.objectStore('documents').put('sphanorama-session 99\n', `${project}/session`);
        transaction.oncomplete = resolve;
        transaction.onerror = () => reject(transaction.error);
      });
    }, created);

    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(page.locator('#resume')).toBeVisible();

    await page.locator('#resume').click();
    // The component's own words, not a sentence about https: `Unsupported` means one thing in the
    // camera adapter and another everywhere else, and only the first is about a secure origin.
    await expect(page.locator('#stage')).toContainText('Could not resume', { timeout: 15000 });
    await expect(page.locator('#stage')).toContainText('this build cannot read');
    await expect(page.locator('#stage')).not.toContainText('https');

    // And the offer is gone. Nothing this user can press changes which build is running, so an
    // offer left up is one that fails identically every time (ADR 0039). `enable` had already
    // hidden it on the way in, so what this pins is that the refusal did not put it back — which
    // is exactly what the refusal in the test of a press that could clear it does.
    await expect(page.locator('#resume')).toHaveJSProperty('hidden', true);

    // And not stranded: a new sphere from here, on the camera the refused resume already opened.
    // The message says the capture is kept for a version that can read it, so starting over it asks.
    await expect(page.locator('#new-capture')).toBeVisible();
    await page.locator('#new-capture').click();
    await expect(page.locator('#ask-text')).toContainText(/erases/);
    await page.locator('#ask-stay').click();
    await expect(page.locator('#new-capture')).toBeFocused();
    await page.locator('#new-capture').click();
    await page.locator('#ask-go').click();
    await expect(page.locator('#stage')).toContainText(/capturing.*cells planned/,
                                                       { timeout: 15000 });
    await aimAtACell(page);

    // And gone once that capture is running. It is the only thing on screen that starts a render
    // loop, so leaving it pressable would let a second one run over the same session — two sets
    // of frame callbacks draining the same sensor and drawing the same overlay.
    //
    // The property rather than `toBeHidden`, which was the first thing written here and could not
    // fail: `beginSession` folds the panel this button sits in, so it is invisible either way and
    // the assertion passed with nothing hiding it at all.
    await expect(page.locator('#new-capture')).toHaveJSProperty('hidden', true);
  } finally {
    await server.close();
  }
});

test('the capture this tier holds is offered over a newer one from another tab',
  async ({ page }) => {
  // A tab beside the one holding the resident tier captures into a tier of its own (ADR 0063), so
  // its capture can have the larger id and still be one this page cannot give back. Offering the
  // newest outright offered that one, `Resume` refused it, the refusal kept the offer up
  // (ADR 0039), and the capture this tier does hold was never offered (ADR 0083).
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

    const held = await page.evaluate(async () => {
      await window.sphanoramaHost.flush();
      const listed = await window.sphanoramaCore.project.list();
      const withSession = listed.ok ? listed.value.filter((p) => p.hasSession) : [];
      return withSession.length === 1 ? withSession[0].id : null;
    });
    expect(held).not.toBeNull();
    // Issued after the capture, so its id is the larger: the store issues ids in ascending order
    // within a page (ADR 0081).
    const beside = await page.evaluate(async () => {
      const created = await window.sphanoramaCore.project.create('captured in another tab');
      await window.sphanoramaHost.flush();
      return created.ok ? created.value : null;
    });
    expect(beside).not.toBeNull();
    expect(beside).toBeGreaterThan(held);

    // Another tab's capture, as its document would read: this one's, with its own tier's token.
    // Written underneath the core, which is hydrated once at startup, so before the reload.
    const written = await page.evaluate(async ({ from, to }) => {
      const db = await new Promise((resolve, reject) => {
        const request = indexedDB.open('sphanorama', 1);
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
      });
      const document = await new Promise((resolve, reject) => {
        const request = db.transaction('documents').objectStore('documents').get(`${from}/session`);
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
      });
      if (typeof document !== 'string' || !/^tier \d+$/m.test(document)) return null;
      const elsewhere = document.replace(/^tier \d+$/m, 'tier 999999999');
      await new Promise((resolve, reject) => {
        const transaction = db.transaction('documents', 'readwrite');
        transaction.objectStore('documents').put(elsewhere, `${to}/session`);
        transaction.oncomplete = resolve;
        transaction.onerror = () => reject(transaction.error);
      });
      return elsewhere;
    }, { from: held, to: beside });
    // Asserted rather than assumed: without the tier line found, both documents would name this
    // tier and the newer would be offered for the right reason.
    expect(written).toContain('tier 999999999');

    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const listed = await page.evaluate(async () => {
      const result = await window.sphanoramaCore.project.list();
      if (!result.ok) return null;
      return result.value.map((p) => [p.id, p.hasSession, p.sessionInAnotherTier]);
    });
    expect(listed).toEqual(expect.arrayContaining([[held, true, false], [beside, true, true]]));

    // And the press resumes the capture this tier holds. Offered the newer one, it refused it as
    // captured into a spill tier this device no longer holds.
    await expect(page.locator('#resume')).toBeVisible();
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    await expect(page.locator('#stage')).not.toContainText('spill tier');
  } finally {
    await server.close();
  }
});

test('a tab on a tier of its own says a capture may be waiting, and the tab holding it offers it',
  async ({ page, context }) => {
  // The second tab takes a tier of its own (ADR 0063), so the first tab's capture reads as in
  // another tier there and is not offered. It is still on disk, and the line says a reload may find
  // it rather than that there is nothing (ADR 0083).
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
    // Written down before the second tab loads, since a page hydrates its documents once.
    await page.evaluate(() => window.sphanoramaHost.flush());

    const second = await context.newPage();
    await second.goto(server.appUrl);
    await expect(second.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(second.locator('#stage')).toContainText('a capture may be waiting');
    await expect(second.locator('#resume')).toHaveJSProperty('hidden', true);
    await expect(second.locator('#enable')).toBeEnabled();

    // And the tab holding the resident tier offers it, its reload handed the pair (ADR 0063).
    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(page.locator('#resume')).toBeVisible();

    // And the resident tab says nothing of a capture in another tier, which there is one it will
    // not give back. Its only capture is made one, so nothing readable is offered and the hint's
    // other conditions hold: only the tier the page holds keeps the line plain.
    const rewritten = await page.evaluate(async () => {
      const listed = await window.sphanoramaCore.project.list();
      const held = listed.ok ? listed.value.find((p) => p.hasSession) : undefined;
      if (held === undefined) return null;
      const db = await new Promise((resolve, reject) => {
        const request = indexedDB.open('sphanorama', 1);
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
      });
      const key = `${held.id}/session`;
      const document = await new Promise((resolve, reject) => {
        const request = db.transaction('documents').objectStore('documents').get(key);
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
      });
      if (typeof document !== 'string' || !/^tier \d+$/m.test(document)) return null;
      const elsewhere = document.replace(/^tier \d+$/m, 'tier 999999999');
      await new Promise((resolve, reject) => {
        const transaction = db.transaction('documents', 'readwrite');
        transaction.objectStore('documents').put(elsewhere, key);
        transaction.oncomplete = resolve;
        transaction.onerror = () => reject(transaction.error);
      });
      return elsewhere;
    });
    expect(rewritten).toContain('tier 999999999');
    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(page.locator('#resume')).toHaveJSProperty('hidden', true);
    await expect(page.locator('#stage')).toHaveText('core ready — start a new capture');
  } finally {
    await server.close();
  }
});

test('a resume refused for a reason a press could clear stays on offer, and goes when a capture starts',
  async ({ page }) => {
  // The other half of ADR 0039. A refusal about this attempt, not about the document, is one the
  // next press or load can clear, so the offer survives it here, where it did not for a document
  // shape this build cannot read.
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

    // A real session document, written by the manager at the cell it just committed, so the offer
    // below is the page's own.
    const project = await page.evaluate(async () => {
      await window.sphanoramaHost.flush();
      const listed = await window.sphanoramaCore.project.list();
      const withSession = listed.ok ? listed.value.filter((p) => p.hasSession) : [];
      return withSession.length === 1 ? withSession[0].id : null;
    });
    expect(project).not.toBeNull();

    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(page.locator('#resume')).toBeVisible();

    // A refusal another press could clear, injected at the core the page calls. Since ADR 0083 a
    // tier mismatch is no longer reached through the offer, but a resume can still be refused for
    // the store or the sensor after it was offered, and the page's answer to that is what this
    // pins. Every press is counted, so a second one that never reached the core cannot pass.
    await page.evaluate(() => {
      window.__resumeCalls = 0;
      window.sphanoramaCore.captureSession.resume = async () => {
        window.__resumeCalls += 1;
        return {
          ok: false,
          status: {
            code: 'FailedPrecondition', component: 'CaptureSessionManager',
            detail: 'the store would not take this capture\'s frames back',
          },
        };
      };
    });

    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('would not take', { timeout: 15000 });
    await expect(page.locator('#stage')).toContainText('try again');
    // Still there, and pressable. `enable` hid it on the way in and the refusal put it back.
    await expect(page.locator('#resume')).toBeVisible();
    await expect(page.locator('#resume')).toBeEnabled();

    // And pressing it again really does try again. The camera the first press opened is still
    // held, which is the fact that sends the second press straight at the session rather than
    // back through `enable` — asserted rather than assumed, because the branch is chosen by it.
    expect(await page.evaluate(() => document.querySelector('video').srcObject !== null)).toBe(true);
    // Counted from here, because "retries the session rather than the enabling" is a claim about
    // what the second press does *not* do. Both branches end at the same refusal on screen, so
    // the only thing that tells them apart is whether the camera was asked for a second time.
    await page.evaluate(() => {
      window.__cameraOpens = 0;
      const real = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
      navigator.mediaDevices.getUserMedia = (...args) => {
        window.__cameraOpens += 1;
        return real(...args);
      };
    });
    // The stage is cleared first because the second refusal reads exactly like the first, so an
    // assertion on that sentence would pass against a button whose handler did nothing at all.
    await page.evaluate(() => { document.getElementById('stage').textContent = 'cleared'; });
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('would not take', { timeout: 15000 });
    expect(await page.evaluate(() => window.__cameraOpens)).toBe(0);
    expect(await page.evaluate(() => window.__resumeCalls)).toBe(2);

    // Until something starts. A live offer beside a running capture is a second render loop over
    // the same session one press away, which is the invariant `pump` holds for both buttons.
    await expect(page.locator('#new-capture')).toBeVisible();
    await page.locator('#new-capture').click();
    await page.locator('#ask-go').click();
    await expect(page.locator('#stage')).toContainText(/capturing.*cells planned/,
                                                       { timeout: 15000 });
    await expect(page.locator('#resume')).toHaveJSProperty('hidden', true);
  } finally {
    await server.close();
  }
});
