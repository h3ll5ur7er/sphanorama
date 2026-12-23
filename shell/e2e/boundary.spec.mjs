import { test, expect } from './phone.mjs';
import { existsSync } from 'node:fs';

import { MOTION_SAMPLE_LAYOUT } from '../src/access/capture-host.ts';
import { StatusCodeValues } from '../src/bridge/codec.generated.ts';
import {
  captureOneCell,
  dist,
  openPage,
  reload,
  serve,
  startCapturing,
  untilNoCore,
  untilSaving,
  viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('every camera capability the core reads crosses the seam it reads it through', async ({ page }) => {
  // `host_camera_metric` in the C++ port and `capture-host.ts` agree on a number for each field, and
  // nothing but this reads them all through both. A field without its number arrives as zero, which the
  // core takes for a browser that does not say, so nothing would fail.
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await viewfinderIsLive(page);

    const seen = await page.evaluate(async () => {
      const got = await window.sphanoramaCore.captureSession.cameraInUse();
      return got.ok ? got.value : { error: got.status };
    });

    expect(
      seen.error,
      `the core would not say what camera it has: ${JSON.stringify(seen.error)}`,
    ).toBeUndefined();

    // Against what the page reads off the same track, field by field: that a number is above zero also
    // holds where two of them have changed places.
    //
    // `supportsTorch` proves nothing here. Chromium's fake camera has no torch, so a core that never read
    // the field would answer the same.
    const pageSees = await page.evaluate(() => window.sphanoramaCameraCapabilities());
    expect(seen.maxWidth, 'maxWidth').toBe(pageSees.maxWidth);
    expect(seen.maxHeight, 'maxHeight').toBe(pageSees.maxHeight);
    expect(seen.maxBurstFps, 'maxBurstFps').toBe(pageSees.maxBurstFps);
    expect(seen.supportsTorch, 'supportsTorch').toBe(pageSees.supportsTorch);
    expect(seen.supportsExposureLock, 'supportsExposureLock').toBe(pageSees.supportsExposureLock);
    expect(seen.supportsFocusLock, 'supportsFocusLock').toBe(pageSees.supportsFocusLock);

    // The page has no field of view to compare with: the host works it out from the size of the picture. A
    // session does not begin without one, so what is left to see is that the two angles have not changed
    // places. That 66 degrees is a guess is in docs/06-roadmap.md.
    expect(seen.horizontalFovDeg, 'horizontalFovDeg').toBeGreaterThan(0);
    expect(seen.verticalFovDeg, 'verticalFovDeg').toBeGreaterThan(0);
    expect(
      seen.maxWidth > seen.maxHeight
        ? seen.horizontalFovDeg > seen.verticalFovDeg
        : seen.verticalFovDeg > seen.horizontalFovDeg,
      `the field of view is transposed against the frame: ${seen.maxWidth}x${seen.maxHeight} ` +
        `reported as ${seen.horizontalFovDeg}x${seen.verticalFovDeg}`,
    ).toBe(true);
  } finally {
    await server.close();
  }
});

test('calls a manager through the generated facade', async ({ page }) => {
  // A call and its answer through the module that ships, in a browser. The unit tests have a stand-in on
  // the one side or the other.
  const server = await serve();
  try {
    await openPage(page, server);
    await expect(page.locator('#facade')).toContainText(/\d+ methods · \d+ projects/, { timeout: 15000 });
  } finally {
    await server.close();
  }
});

test('the core tells the page which motion layout it reads', async ({ page }) => {
  // What the page checks before it asks for a camera (ADR 0074): the `kMotionSampleLayout` of the core that
  // ships against the page's MOTION_SAMPLE_LAYOUT. One that was changed on one side alone would refuse
  // every capture, and this says why.
  const server = await serve();
  try {
    await openPage(page, server);
    const layout = await page.evaluate(() => window.sphanoramaCore.motionSampleLayout());
    expect(layout).toBe(MOTION_SAMPLE_LAYOUT);
  } finally {
    await server.close();
  }
});

// Answers for the core as the page puts it on `window`, which is before it decides what to offer. The core
// that ships always fits the page, so this is how one that does not is made.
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
  test(`a core that reports ${what} is refused at boot, with nothing offered`, async ({ page }) => {
    // `#enable` is on the screen from the first paint, so the check has to hide it. A core from before the
    // layout had a number answers `null`.
    await page.addInitScript(answerForTheCore, reported);
    const server = await serve();
    try {
      await page.goto(server.appUrl);
      await untilNoCore(page, 'refused');
      await expect(page.locator('#enable')).toBeHidden();
    } finally {
      await server.close();
    }
  });
}

test('a core from another update is refused at boot, and a stored capture is not offered', async ({
  page,
}) => {
  // The same check with a capture stored, so that `#resume` would be offered if the check were not
  // there: on a page with nothing stored it ships hidden and proves nothing.
  const server = await serve();
  try {
    await openPage(page, server);
    await captureOneCell(page);

    await page.addInitScript(answerForTheCore, { layout: MOTION_SAMPLE_LAYOUT + 1 });
    await page.reload();

    await untilNoCore(page, 'refused');
    await expect(page.locator('#resume')).toBeHidden();
    await expect(page.locator('#enable')).toBeHidden();
  } finally {
    await server.close();
  }
});

test('a manager failure crosses the boundary as a status, not a crash', async ({ page }) => {
  // A refusal has to arrive as something the page can act on. A trap would end the core with nothing said.
  const server = await serve();
  try {
    await openPage(page, server);
    const outcome = await page.evaluate(async () => {
      const core = window.sphanoramaCore;
      const refused = await core.project.create(''); // an untitled project is refused
      const project = await core.project.create('a project to capture into');
      const spec = {
        strategy: 'Rings',
        horizontalFovDeg: 0,
        verticalFovDeg: 0,
        overlapTarget: 0.3,
        acceptanceConeDeg: 4,
        coverPoles: true,
        motion: 'None',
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
    // `Begin` asks for the sensor before the camera (ADR 0044), and nothing on this page has switched one
    // on.
    expect(outcome.startedCode).toBe('SensorUnavailable');
    expect(outcome.startedDetail).toContain('motion');
    // The project comes before both, or a session for one that does not exist would leave it in the list,
    // without a title.
    expect(outcome.orphanedCode).toBe('NotFound');
  } finally {
    await server.close();
  }
});

// Serves the core behind a factory that hands it a document host which throws when a document's
// text is `poison`: an exception out of a port, which the shipped hosts are written never to raise.
async function serveAHostThatThrows(page, poison, alsoInTheWorker = '') {
  await page.route('**/core/*/sphanorama-core.js', (route) =>
    route.fulfill({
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
    }),
  );
}

test('an exception out of a port ends the core, and keeps what it had written', async ({ page }) => {
  // The core does not unwind, so a module that went on answering after one would be running on a
  // stack and a state nothing restored. What must not end with it is the documents: the last one
  // written is still only in the worker the page is about to terminate.
  const server = await serve();
  try {
    await serveAHostThatThrows(page, 'poison');
    await openPage(page, server);

    const said = await page.evaluate(async () => {
      const { project } = window.sphanoramaCore;
      const outcome = (call) =>
        call.then(
          (answer) => (answer.ok ? 'answered' : answer.status.code),
          (cause) => cause.message,
        );
      return [
        await outcome(project.create('written just before')),
        await outcome(project.create('poison')),
        await outcome(project.list()),
      ];
    });
    expect(said[0]).toBe('answered');
    expect(said[1]).toMatch(/core stopped.*the host threw/);
    expect(said[2], 'the module was entered again').toBe(said[1]);
    await untilSaving(page, false);

    await page.unroute('**/core/*/sphanorama-core.js');
    await reload(page);
    const titles = await page.evaluate(async () =>
      (await window.sphanoramaCore.project.list()).value.map((project) => project.title),
    );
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
    await serveAHostThatThrows(
      page,
      'poison',
      `IDBObjectStore.prototype.put = function hold() {
      this.get('').onsuccess = () => hold.call(this);
    };`,
    );
    await openPage(page, server);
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
    await openPage(page, server);
    for (const bytes of [[0x61, 0, 0x62], [0], [0x61, 0x62, 0xf0], [0xf7, 0x80, 0x80, 0x80]]) {
      expect(await createFromBytes(page, bytes), `title ${bytes}`).toBe(
        StatusCodeValues.indexOf('InvalidArgument'),
      );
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
    await page.evaluate(
      () =>
        new Promise((done, failed) => {
          const request = indexedDB.open('sphanorama', 1);
          request.onupgradeneeded = () => request.result.createObjectStore('documents');
          request.onerror = () => failed(request.error);
          request.onsuccess = () => {
            const transaction = request.result.transaction('documents', 'readwrite');
            transaction.objectStore('documents').put('\ud800全 \udec0', '7/title');
            transaction.oncomplete = () => {
              request.result.close();
              done(undefined);
            };
            transaction.onerror = () => failed(transaction.error);
          };
        }),
    );
    await openPage(page, server);
    const title = await page.evaluate(
      async () => (await window.sphanoramaCore.project.list()).value[0].title,
    );
    expect(title).toBe('\ufffd全 \ufffd');
  } finally {
    await server.close();
  }
});
