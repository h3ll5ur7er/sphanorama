import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { MOTION_SAMPLE_LAYOUT } from '../src/access/capture-host.ts';
import { StatusCodeValues } from '../src/bridge/codec.generated.ts';
import { aimAtACell, dist, serve, viewfinderIsLive } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('every camera capability the core reads crosses the seam it reads it through', async ({ page }) => {
  // The seam nothing was holding. `host_camera_metric` and `capture-host.ts` agree by an integer
  // index and a property name, and neither was checked by anything: `maxBurstFps` was in
  // `CameraCapabilities` for the life of the field, had no `case` in that switch, and read as
  // zero — which the manager is right to treat as "the platform will not say", so a floor that was
  // never wired looked exactly like a browser declining to answer. Nothing failed.
  //
  // Every test written when the field was finally wired sat on the TypeScript side of the
  // boundary, so renaming `case 8` to `case 9` left the native suite, vitest and the browser suite
  // all green with the floor dead again. This is the assertion that fails instead — the only one
  // in the tree that reads the whole struct back through the seam.
  //
  // Not "the only one that runs `BrowserCameraAccess::Open`", which this said: `Begin` opens the
  // camera, so almost every test that clicks `#enable` runs it. Almost, and the exceptions are
  // ADR 0044's — `RequireMotion()` comes first, so a device with no motion sensor refuses before a
  // camera is asked for, which is the whole point of that ordering and is what three tests in this
  // file assert, one of them on `__cameraAsked === 0`. What none of them did was look at what
  // `Open` answered, which is a different and much smaller claim.
  //
  // Chromium's `--use-fake-device-for-media-stream` reports a real resolution and a real frame
  // rate, so the values are the device's rather than a fixture's, and the assertions are about
  // *shape and plausibility* rather than exact numbers a runner is entitled to change.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await viewfinderIsLive(page);

    const seen = await page.evaluate(async () => {
      const got = await window.sphanoramaCore.captureSession.cameraInUse();
      return got.ok ? got.value : { error: got.status };
    });

    expect(seen.error, `the core would not say what camera it has: ${JSON.stringify(seen.error)}`)
      .toBeUndefined();

    // **Against what the page itself sees, field by field, rather than against `> 0`.**
    //
    // The first version of this asserted presence — every number greater than zero, every boolean
    // a boolean — and a reviewer showed what that buys: renumbering `case 4`, `5` or `7` left it
    // green, because `typeof x === 'boolean'` is satisfied by the codec rather than by the switch,
    // and swapping `case 0` with `case 1` or `case 2` with `case 3` left it green too, because a
    // transposed pair is still two positive numbers. A transposed field of view sizes the
    // tessellation from the wrong axis.
    //
    // So the assertion is identity: the page reads the same track through its own adapter, and
    // every field the core reports has to equal what the page sees. That is the seam's whole
    // claim, and it catches any transposition and any renumbering — of seven of the eight cases.
    //
    // **`supportsTorch` is the eighth and is unobservable here**, measured by renumbering each case
    // in turn: Chromium's fake camera reports no torch, so the page says `false`, and a core that
    // never reads the metric says `false` too. Equality cannot separate them. It is not a hole in
    // the assertion but in the runner — on a device with a torch this catches it like the rest —
    // and it is written down because "the seam is pinned" was the claim a reviewer disproved once
    // already, and half-pinned is what it actually is.
    const pageSees = await page.evaluate(() => window.sphanoramaCameraCapabilities());
    expect(seen.maxWidth, 'maxWidth').toBe(pageSees.maxWidth);
    expect(seen.maxHeight, 'maxHeight').toBe(pageSees.maxHeight);
    expect(seen.maxBurstFps, 'maxBurstFps').toBe(pageSees.maxBurstFps);
    expect(seen.supportsTorch, 'supportsTorch').toBe(pageSees.supportsTorch);
    expect(seen.supportsExposureLock, 'supportsExposureLock').toBe(pageSees.supportsExposureLock);
    expect(seen.supportsFocusLock, 'supportsFocusLock').toBe(pageSees.supportsFocusLock);

    // The field of view is derived in the host from the resolution rather than read from a metric,
    // and the page adapter's own `CameraCapabilities` has no field for it at all — so there is no
    // page-side value to compare against and identity is impossible here, rather than merely weak.
    //
    // These two lines cannot fail in this test, and the reason is better than the assertion would
    // have been. Measured by renumbering `case 2` off the end and rebuilding the core: the metric
    // reads 0, `Begin` refuses with "the lens field of view is unknown; nothing can be
    // tessellated", and the test dies fifty lines above this at `#stage` never reaching
    // "capturing" — as does every other browser test that opens a camera. So cases 2 and 3 are the
    // most strongly pinned metrics in the switch: a session cannot begin without them.
    //
    // They stay because zero here is the contract's "the platform will not say", and a build where
    // that reached the client rather than refusing would fail at the nearest assertion instead of
    // wherever it happened to matter. What nothing catches is a *wrong constant* — nothing
    // measures the angle at all; see the field-of-view entry in `docs/06-roadmap.md`.
    //
    // What stands in for identity is the orientation check below: the pair is oriented the way the
    // frame is — a landscape frame has the wider angle across — which is the transposition this
    // file's own tessellation depends on.
    expect(seen.horizontalFovDeg, 'horizontalFovDeg').toBeGreaterThan(0);
    expect(seen.verticalFovDeg, 'verticalFovDeg').toBeGreaterThan(0);
    expect(seen.maxWidth > seen.maxHeight
      ? seen.horizontalFovDeg > seen.verticalFovDeg
      : seen.verticalFovDeg > seen.horizontalFovDeg,
    `the field of view is transposed against the frame: ${seen.maxWidth}x${seen.maxHeight} `
    + `reported as ${seen.horizontalFovDeg}x${seen.verticalFovDeg}`).toBe(true);
  } finally {
    await server.close();
  }
});

test('calls a manager through the generated facade', async ({ page }) => {
  // The round trip end to end in a real browser: encode arguments, dispatch across the C ABI,
  // decode a Result. The unit tests cover each half against a fake; this is the only place both
  // halves and the real WASM build meet.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    // ProjectManager.list needs no resource-access port, so what it proves is the marshalling,
    // not a pipeline that is not built.
    await expect(page.locator('#facade')).toContainText(/\d+ methods · \d+ projects/,
                                                        { timeout: 15000 });
  } finally {
    await server.close();
  }
});

test('the core tells the page which motion layout it reads', async ({ page }) => {
  // What the page checks before it asks for a camera (ADR 0074): the shipped core's
  // `kMotionSampleLayout`, through the worker's boot, against the page's MOTION_SAMPLE_LAYOUT. A
  // constant moved on one side alone refuses every capture, which the tests that press `#enable`
  // would also see; this one says why, and agrees with a bump made on both sides together.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const layout = await page.evaluate(() => window.sphanoramaCore.motionSampleLayout());
    expect(layout).toBe(MOTION_SAMPLE_LAYOUT);
  } finally {
    await server.close();
  }
});

// Answers for the core as the page assigns it, which is after the boot asked the real core for its
// capabilities and before the page decides what to offer. The shipped core always matches the
// page, so this is how a skew is made; `window.sphanoramaCore` is the object the page holds.
function answerForTheCore({ layout, sameContracts }) {
  let core;
  Object.defineProperty(window, 'sphanoramaCore', {
    configurable: true,
    get: () => core,
    set: (value) => {
      if (layout !== undefined) value.motionSampleLayout = () => layout;
      if (sameContracts !== undefined) value.sameContracts = () => sameContracts;
      core = value;
    },
  });
}

for (const [what, reported] of [
  [`motion layout ${MOTION_SAMPLE_LAYOUT + 1}`, { layout: MOTION_SAMPLE_LAYOUT + 1 }],
  ['no motion layout', { layout: null }],
  ['other contracts', { sameContracts: false }],
]) {
  test(`a core that reports ${what} is refused at boot, with nothing offered`,
    async ({ page }) => {
    // `#enable` is visible from first paint, so hiding it is something the check has to do, and
    // hidden is what keeps the camera from being asked for. `null` is every core from before the
    // layout was named.
    await page.addInitScript(answerForTheCore, reported);
    const server = await serve();
    try {
      await page.goto(server.appUrl);
      await expect(page.locator('#stage')).toContainText('different updates', { timeout: 15000 });
      await expect(page.locator('#enable')).toBeHidden();
    } finally {
      await server.close();
    }
  });
}

test('a core from another update is refused at boot, and a stored capture is not offered',
  async ({ page }) => {
  // The same check with a capture stored, so that `#resume` would be offered if the check were not
  // there: on a page with nothing stored it ships hidden and proves nothing.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#guidance'))
      .toContainText(/captured|cell done/i, { timeout: 15000 });
    await page.evaluate(() => window.sphanoramaHost.flush());

    await page.addInitScript(answerForTheCore, { layout: MOTION_SAMPLE_LAYOUT + 1 });
    await page.reload();

    await expect(page.locator('#stage')).toContainText('different updates', { timeout: 15000 });
    await expect(page.locator('#resume')).toBeHidden();
    await expect(page.locator('#enable')).toBeHidden();
  } finally {
    await server.close();
  }
});

test('a manager failure crosses the boundary as a status, not a crash', async ({ page }) => {
  // A domain failure has to arrive as something the client can branch on. If it came back as a
  // trap the page would go blank with nothing to explain it.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const outcome = await page.evaluate(async () => {
      const core = window.sphanoramaCore;
      const refused = await core.project.create('');          // an untitled project is refused
      const project = await core.project.create('a project to capture into');
      const spec = {
        strategy: 'Rings', horizontalFovDeg: 0, verticalFovDeg: 0, overlapTarget: 0.3,
        acceptanceConeDeg: 4, coverPoles: true, motion: 'None',
      };
      const started = await core.captureSession.begin(project.value, spec);
      const orphaned = await core.captureSession.begin(4040, spec);
      return {
        refusedCode: refused.ok ? null : refused.status.code,
        startedCode: started.ok ? null : started.status.code,
        startedDetail: started.ok ? null : started.status.detail,
        orphanedCode: orphaned.ok ? null : orphaned.status.code,
      };
    });
    expect(outcome.refusedCode).toBe('InvalidArgument');
    // Both ports are real now and nothing on this page has enabled either: no camera is open, and
    // the host has not been told a motion capability, so it answers `None`. Since ADR 0044 that
    // is the first refusal `Begin` reaches — it establishes the sensor before it asks for a
    // camera, so a session that cannot start never raises the permission prompt.
    expect(outcome.startedCode).toBe('SensorUnavailable');
    expect(outcome.startedDetail).toContain('motion');
    // And a session for a project nobody created never gets as far as either. That check is still
    // first: a `Begin` naming a project that does not exist would otherwise leave a titleless one
    // in the user's list.
    expect(outcome.orphanedCode).toBe('NotFound');
  } finally {
    await server.close();
  }
});

// Serves the core behind a factory that hands it a document host which throws when a document's
// text is `poison`: an exception out of a port, which the shipped hosts are written never to raise.
async function serveAHostThatThrows(page, poison, alsoInTheWorker = '') {
  await page.route('**/core/sphanorama-core.js', (route) => route.fulfill({
    contentType: 'text/javascript',
    body: `import create from './sphanorama-core.js?shipped';
      ${alsoInTheWorker}
      export default (options) => {
        const { write } = options.sphHost;
        options.sphHost.write = (project, key, text) => {
          if (text === ${JSON.stringify(poison)}) throw new TypeError('the host threw');
          write(project, key, text);
        };
        return create(options);
      };`,
  }));
}

test('an exception out of a port ends the core, and keeps what it had written', async ({ page }) => {
  // The core does not unwind, so a module that went on answering after one would be running on a
  // stack and a state nothing restored. What must not end with it is the documents: the last one
  // written is still only in the worker the page is about to terminate.
  const server = await serve();
  try {
    await serveAHostThatThrows(page, 'poison');
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });

    const said = await page.evaluate(async () => {
      const { project } = window.sphanoramaCore;
      const outcome = (call) => call.then((answer) => (answer.ok ? 'answered' : answer.status.code),
                                          (cause) => cause.message);
      return [
        await outcome(project.create('written just before')),
        await outcome(project.create('poison')),
        await outcome(project.list()),
      ];
    });
    expect(said[0]).toBe('answered');
    expect(said[1]).toMatch(/core stopped.*the host threw/);
    expect(said[2], 'the module was entered again').toBe(said[1]);
    await expect(page.locator('#core-caps')).toContainText('not saving');

    await page.unroute('**/core/sphanorama-core.js');
    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const titles = await page.evaluate(async () =>
      (await window.sphanoramaCore.project.list()).value.map((project) => project.title));
    expect(titles).toEqual(['written just before']);
  } finally {
    await server.close();
  }
});

test('a core that stops is said to have, even where its documents will not save', async ({ page }) => {
  // The call that stopped it has no answer until then, and a capture waits on that answer without
  // a word on the screen.
  const server = await serve();
  try {
    // A write whose transaction never ends, so neither does the save.
    await serveAHostThatThrows(page, 'poison', `IDBObjectStore.prototype.put = function hold() {
      this.get('').onsuccess = () => hold.call(this);
    };`);
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const said = await page.evaluate(async () => {
      const { project } = window.sphanoramaCore;
      await project.create('never saved');
      return Promise.race([
        project.create('poison').catch((cause) => cause.message),
        new Promise((done) => setTimeout(() => done('nothing'), 5000)),
      ]);
    });
    expect(said).toMatch(/core stopped.*the host threw/);
  } finally {
    await server.close();
  }
});

// Creates a project whose title is these bytes, encoded by hand because the proxy only takes a
// string, and answers with the core's status code.
function createFromBytes(page, title) {
  return page.evaluate(async (bytes) => {
    const args = new Uint8Array(4 + bytes.length);
    new DataView(args.buffer).setInt32(0, bytes.length, true);
    args.set(bytes, 4);
    const reply = await window.sphanoramaCore.call('ProjectManager.create', args);
    return new DataView(reply.buffer).getInt32(0, true);
  }, title);
}

test('a title comes back as it was given, or is refused', async ({ page }) => {
  // The page's store keeps JavaScript strings. Every title here either has bytes one cannot hold,
  // or is one that decoding it carelessly would change.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    for (const bytes of [[0x61, 0, 0x62], [0], [0x61, 0x62, 0xf0], [0xf7, 0x80, 0x80, 0x80]]) {
      expect(await createFromBytes(page, bytes), `title ${bytes}`)
        .toBe(StatusCodeValues.indexOf('InvalidArgument'));
    }
    const kept = ['\ufeffa mark before more than sixteen bytes', 'sphère · 全景 😀'];
    const listed = await page.evaluate(async (titles) => {
      const { project } = window.sphanoramaCore;
      for (const title of titles) await project.create(title);
      return (await project.list()).value.map((each) => each.title);
    }, kept);
    expect(listed).toEqual(kept);
  } finally {
    await server.close();
  }
});

test('a stored title that is not text loses only what is not', async ({ page }) => {
  // Half a surrogate pair, which only something other than the core can have stored. It has no
  // UTF-8 of its own, and what follows it is still the title.
  const server = await serve();
  try {
    await page.goto(new URL('/not-the-app', server.appUrl).href);
    await page.evaluate(() => new Promise((done, failed) => {
      const request = indexedDB.open('sphanorama', 1);
      request.onupgradeneeded = () => request.result.createObjectStore('documents');
      request.onerror = () => failed(request.error);
      request.onsuccess = () => {
        const transaction = request.result.transaction('documents', 'readwrite');
        transaction.objectStore('documents').put('\ud800全 \udec0', '7/title');
        transaction.oncomplete = () => { request.result.close(); done(undefined); };
        transaction.onerror = () => failed(transaction.error);
      };
    }));
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const title = await page.evaluate(async () =>
      (await window.sphanoramaCore.project.list()).value[0].title);
    expect(title).toBe('\ufffd全 \ufffd');
  } finally {
    await server.close();
  }
});
