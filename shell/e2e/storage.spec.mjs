import { test, expect } from './phone.mjs';
import { resolve } from 'node:path';
import { existsSync } from 'node:fs';

import {
  aimAtACell, commitNewerDatabase, countCandidates, dist, openPage, photosReadBack, reload, serve,
  shoot, shootACell, startCapturing, storedFiles, untilSaved, viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

/** What another app that takes the camera looks like from here. */
const loseTheCamera = (page) => page.evaluate(() => {
  for (const track of document.querySelector('video').srcObject.getTracks()) {
    track.dispatchEvent(new Event('ended'));
  }
});

test('a document store that will not open is not read as having nothing', async ({ page }) => {
  // A newer build's database, which an older build meets after a rollback. The host starts empty and
  // nothing fails, but a capture may still be on disk, so the line must not say that none is (ADR 0078).
  const server = await serve();
  try {
    await commitNewerDatabase(page, server);
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('the saved projects did not load',
                                                       { timeout: 15000 });
    await expect(page.locator('#stage')).toContainText('A new capture would not be saved');
    await expect(page.locator('#stage')).toContainText('VersionError');
    await expect(page.locator('#stage')).not.toContainText('start a new capture');
    // Said where it stays up for the life of the page, since the stage line is rewritten by the
    // capture it warns about; and the diagnostic row does not count an unread store as empty.
    await expect(page.locator('#core-caps')).toContainText('not saving');
    await expect(page.locator('#facade')).toContainText('projects not loaded');
    await expect(page.locator('#facade')).not.toContainText('0 projects');
    // A flush has persisted nothing, and says so rather than answering durable.
    expect(await page.evaluate(() => window.sphanoramaHost.flush())).toContain('VersionError');

    // And still on screen once a capture is running, which is when it matters: the panel folds
    // away when one starts and takes the capabilities row with it.
    await page.locator('#enable').click();
    await page.locator('#ask-go').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await expect(page.locator('#core-caps')).toBeHidden();
    await expect(page.locator('#panel-toggle')).toBeVisible();
    await expect(page.locator('#panel-toggle')).toContainText('not saving');
  } finally {
    await server.close();
  }
});

test('a store that stops saving mid-session says so, and stops once it saves', async ({ page }) => {
  // A disk that fills after the boot, by shrinking the origin's quota. The page has to hear it from
  // the save that failed, and hear the next one go through (ADR 0079).
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await expect(page.locator('#core-caps')).toContainText('SIMD');
    await expect(page.locator('#core-caps')).not.toContainText('not saving');

    const origin = new URL(server.appUrl).origin;
    const cdp = await page.context().newCDPSession(page);
    // Folded first, so the toggle that stays on screen is held to it as well as the row.
    await page.locator('#panel-toggle').click();
    await expect(page.locator('#panel-toggle')).toHaveText('details');

    await cdp.send('Storage.overrideQuotaForOrigin', { origin, quotaSize: 1 });
    await page.evaluate(() => window.sphanoramaCore.project.create('refused'));
    await expect(page.locator('#core-caps')).toContainText('not saving', { timeout: 15000 });
    await expect(page.locator('#panel-toggle')).toHaveText('details · not saving');
    // And a flush's reply says the same, rather than answering durable.
    expect(await page.evaluate(() => window.sphanoramaHost.flush())).not.toBeNull();

    await cdp.send('Storage.overrideQuotaForOrigin', { origin });
    await page.evaluate(() => window.sphanoramaCore.project.create('kept'));
    await expect(page.locator('#core-caps')).not.toContainText('not saving', { timeout: 15000 });
    await expect(page.locator('#panel-toggle')).toHaveText('details');
    expect(await page.evaluate(() => window.sphanoramaHost.flush())).toBeNull();
  } finally {
    await server.close();
  }
});

test('a store whose site data is cleared mid-session says so for the rest of the page',
     async ({ page }) => {
  // Nothing reconnects: a clear is as often the user deleting the documents, and "saving" would be
  // said of a disk that no longer has the rest (ADR 0079).
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#enable')).toBeEnabled({ timeout: 15000 });
    await expect(page.locator('#core-caps')).not.toContainText('not saving');
    expect(await page.evaluate(async () => {
      await window.sphanoramaCore.project.create('before');
      return window.sphanoramaHost.flush();
    })).toBeNull();

    const origin = new URL(server.appUrl).origin;
    const cdp = await page.context().newCDPSession(page);
    await cdp.send('Storage.clearDataForOrigin', { origin, storageTypes: 'indexeddb' });
    // Said at the clear, not at the next write, which a capture under review may never make.
    await expect(page.locator('#core-caps')).toContainText('not saving', { timeout: 15000 });
    // And a flush with nothing to save does not take it back.
    expect(await page.evaluate(() => window.sphanoramaHost.flush())).not.toBeNull();
    await page.evaluate(() => window.sphanoramaCore.project.create('after'));
    await page.evaluate(() => window.sphanoramaCore.project.create('and after that'));
    expect(await page.evaluate(() => window.sphanoramaHost.flush())).not.toBeNull();
    await expect(page.locator('#core-caps')).toContainText('not saving');
    // And nothing reconnected behind the indicator: the disk holds none of the writes since.
    expect(await page.evaluate(() => new Promise((resolve, reject) => {
      const request = indexedDB.open('sphanorama');
      request.onerror = () => reject(request.error);
      request.onsuccess = () => {
        const db = request.result;
        if (!db.objectStoreNames.contains('documents')) {
          db.close();
          resolve([]);
          return;
        }
        const read = db.transaction('documents', 'readonly').objectStore('documents').getAll();
        read.onsuccess = () => { db.close(); resolve(read.result); };
        read.onerror = () => { db.close(); reject(read.error); };
      };
    }))).toEqual([]);
  } finally {
    await server.close();
  }
});

test('a boot that fails after the store is heard keeps its failure on screen', async ({ page }) => {
  // The worker is still alive to push, and a lost database must not replace the failure on screen
  // (ADR 0079). The listing is renamed on its way to the worker, so the core refuses it.
  await page.addInitScript(() => {
    const post = Worker.prototype.postMessage;
    let renamed = false;
    Worker.prototype.postMessage = function (message, transfer) {
      if (!renamed && message?.kind === 'call' && message.method === 'ProjectManager.list') {
        renamed = true;
        message = { ...message, method: 'ProjectManager.noSuchMethod' };
      }
      return transfer === undefined ? post.call(this, message) : post.call(this, message, transfer);
    };
  });
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toHaveText('The core failed to load.', { timeout: 15000 });
    await expect(page.locator('#core-caps')).toContainText('no method');
    // Folded, so the push is seen arriving on the toggle: open, it reads "hide" either way.
    await page.locator('#panel-toggle').click();
    await expect(page.locator('#panel-toggle')).toHaveText('details');
    const origin = new URL(server.appUrl).origin;
    const cdp = await page.context().newCDPSession(page);
    await cdp.send('Storage.clearDataForOrigin', { origin, storageTypes: 'indexeddb' });
    await expect(page.locator('#panel-toggle')).toContainText('not saving', { timeout: 15000 });
    await expect(page.locator('#core-caps')).toContainText('no method');
  } finally {
    await server.close();
  }
});

test('a listing that failed is not read as one with nothing waiting', async ({ page }) => {
  // No store in this build fails a session read, so the listing is made to fail at the page's own
  // handle on the core, which it assigns before it lists (ADR 0078).
  await page.addInitScript(() => {
    let held;
    Object.defineProperty(window, 'sphanoramaCore', {
      configurable: true,
      get: () => held,
      set: (core) => {
        core.project.list = async () => ({
          ok: false, status: { code: 'Internal', component: 'ProjectManager', detail: 'refused' },
        });
        held = core;
      },
    });
  });
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage'))
      .toContainText('could not tell whether a capture is waiting', { timeout: 15000 });
  } finally {
    await server.close();
  }
});

const cellsDone = (page) => page.evaluate(async () => (
  (await window.sphanoramaCore.captureSession.coverage()).value.nodesSatisfied));

test('a cell whose photos found no room is open again after a reload', async ({ page }) => {
  // Why a reloaded page could not have the stored photos is only ever said here.
  const warnings = [];
  page.on('console', (message) => {
    if (message.type() === 'warning' && message.text().includes('sphanorama files')) warnings.push(message.text());
  });
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await shootACell(page);
    await untilSaved(page);

    // Room for what is written about a capture, and for no photo.
    const origin = new URL(server.appUrl).origin;
    const cdp = await page.context().newCDPSession(page);
    const used = await page.evaluate(async () => (await navigator.storage.estimate()).usage);
    await cdp.send('Storage.overrideQuotaForOrigin', { origin, quotaSize: used + 300_000 });
    await shootACell(page);
    await expect(page.locator('#panel-toggle')).toContainText('not saving', { timeout: 15000 });
    expect(await cellsDone(page)).toBe(2);
    expect(await page.evaluate(() => window.sphanoramaHost.flush())).toBeNull();

    // The room comes back only once the old page is gone, or it could still save the photos in it.
    await reload(page);
    await cdp.send('Storage.overrideQuotaForOrigin', { origin });
    expect(warnings).toEqual([]);
    await expect(page.locator('#library-list li')).toContainText('1 of');
    await expect(page.locator('#stage')).toContainText('Resume');
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await cellsDone(page)).toBe(1);
    expect(await countCandidates(page)).toBe(5);
    // And the capture goes on from there.
    await shootACell(page);
    await untilSaved(page);
    expect(await cellsDone(page)).toBe(2);
  } finally {
    await server.close();
  }
});

test('a cell that finishes as the page goes out of sight is there after a reload', async ({ page }) => {
  // Its photos are written after it is done, one at a time, and a page out of sight gets no more paints.
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    const aimed = await aimAtACell(page);
    await viewfinderIsLive(page);
    await page.evaluate(() => {
      const line = document.getElementById('guidance');
      new MutationObserver((_, watching) => {
        if (!/captured/.test(line.textContent)) return;
        watching.disconnect();
        Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'hidden' });
        window.requestAnimationFrame = () => 0;
        document.dispatchEvent(new Event('visibilitychange'));
      }).observe(line, { childList: true, characterData: true, subtree: true });
    });
    expect(await shoot(page, aimed)).toBe(true);
    await expect(page.locator('#camera-state')).toHaveText('off', { timeout: 15000 });
    await page.waitForTimeout(3000);
    await reload(page);
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await cellsDone(page)).toBe(1);
    expect(await countCandidates(page)).toBe(5);
  } finally {
    await server.close();
  }
});

test('a capture at rest does not call anything kept once the site data is cleared',
  async ({ page }) => {
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await loseTheCamera(page);
    await expect(page.locator('#stage')).toContainText('What you captured is kept');
    const cdp = await page.context().newCDPSession(page);
    await cdp.send('Storage.clearDataForOrigin',
                   { origin: new URL(server.appUrl).origin, storageTypes: 'indexeddb' });
    await expect(page.locator('#stage')).toContainText('may be lost when you close it');
  } finally {
    await server.close();
  }
});

test('photos that found no room are saved once there is some, though the capture has stopped',
  async ({ page }) => {
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    const origin = new URL(server.appUrl).origin;
    const cdp = await page.context().newCDPSession(page);
    const used = await page.evaluate(async () => (await navigator.storage.estimate()).usage);
    await cdp.send('Storage.overrideQuotaForOrigin', { origin, quotaSize: used + 300_000 });
    await shootACell(page);
    await expect(page.locator('#panel-toggle')).toContainText('not saving', { timeout: 15000 });
    await loseTheCamera(page);
    await expect(page.locator('#stage')).toContainText('Not all of your photos are saved');

    await cdp.send('Storage.overrideQuotaForOrigin', { origin });
    await expect(page.locator('#stage')).toContainText('What you captured is kept', { timeout: 15000 });
    await reload(page);
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await countCandidates(page)).toBe(5);
  } finally {
    await server.close();
  }
});

/** Leaves the app for a page of the same origin, where a test can get at its files and documents. */
async function leaveTheApp(page, server) {
  await page.goto(new URL('/not-the-app', server.appUrl).href);
}

/**
 * Stores the only capture as the version before did: in one pair of files, with a number that only the
 * session document repeats (ADR 0097), and the photos at four bytes a pixel (ADR 0103). Answers how many
 * bytes they take.
 */
function storeAsTheVersionBefore(page) {
  return page.evaluate(async () => {
    const root = await navigator.storage.getDirectory();
    const names = [];
    for await (const name of root.keys()) names.push(name);
    const photos = names.find((name) => /^sphanorama-capture-\d+$/.test(name));
    const project = photos.split('-').at(-1);

    let newest = null;
    for (const copy of [`${photos}.index-a`, `${photos}.index-b`]) {
      const text = (await (await (await root.getFileHandle(copy)).getFile()).text()).trimEnd();
      const index = text === '' ? null : JSON.parse(text.slice(8));
      if (index !== null && index.n > (newest?.n ?? 0)) newest = index;
      await root.removeEntry(copy);
    }
    const packed = new Uint8Array(await (await (await root.getFileHandle(photos)).getFile()).arrayBuffer());
    await root.removeEntry(photos);
    const spill = await (await root.getFileHandle('sphanorama-spill-resident', { create: true }))
      .createWritable();
    const slots = [];
    let end = 0;
    for (const [frame, offset, length] of newest.slots) {
      const pixels = length / 1.5;
      const raw = new Uint8Array(pixels * 4).fill(255);
      // The brightness comes first, a byte a pixel.
      for (let at = 0; at < pixels; ++at) raw.fill(packed[offset + at], 4 * at, 4 * at + 3);
      await spill.write(raw);
      slots.push([frame, end, raw.length]);
      end += raw.length;
    }
    await spill.close();
    const index = await (await root.getFileHandle('sphanorama-spill-resident.index', { create: true }))
      .createWritable();
    await index.write(JSON.stringify({
      v: 2, g: 4711, end, slots, free: [],
    }).padEnd(16384));
    await index.close();

    await new Promise((resolve, reject) => {
      const request = indexedDB.open('sphanorama', 1);
      request.onerror = () => reject(request.error);
      request.onsuccess = () => {
        const documents = request.result.transaction('documents', 'readwrite').objectStore('documents');
        documents.get(`${project}/session`).onsuccess = ({ target }) => {
          if (!/^tier 0$/m.test(target.result)) reject(new Error('no tier line'));
          documents.put(target.result.replace(/^tier 0$/m, 'tier 4711'), `${project}/session`);
        };
        documents.transaction.oncomplete = () => { request.result.close(); resolve(undefined); };
        documents.transaction.onabort = () => reject(documents.transaction.error);
      };
    });
    return end;
  });
}

test('a capture from the version before this one is resumed with its photos', async ({ page }) => {
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await shootACell(page);
    await untilSaved(page);
    await leaveTheApp(page, server);
    const size = await storeAsTheVersionBefore(page);

    await openPage(page, server);
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await cellsDone(page)).toBe(1);
    expect((await photosReadBack(page)).filter((said) => said !== 'ok')).toEqual([]);
    // And it goes on in files of its own, with the next photos beside those at three eighths of the size.
    await shootACell(page);
    await untilSaved(page);
    await reload(page);
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await photosReadBack(page)).toEqual(Array(10).fill('ok'));
    const files = await storedFiles(page);
    expect(files.filter(({ name }) => name.startsWith('sphanorama-spill-'))).toEqual([]);
    expect(Math.max(...files.map((file) => file.size))).toBe(size * 11 / 8);
  } finally {
    await server.close();
  }
});

test('a phone with no room left can make some by deleting what the version before left', async ({ page }) => {
  // The first start after the update: nothing of this version is on the disk, and nothing fits.
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await shootACell(page);
    await untilSaved(page);
    await leaveTheApp(page, server);
    await storeAsTheVersionBefore(page);
    const used = await page.evaluate(async () => {
      await (await navigator.storage.getDirectory()).removeEntry('sphanorama-probe');
      return (await navigator.storage.estimate()).usage;
    });
    const cdp = await page.context().newCDPSession(page);
    await cdp.send('Storage.overrideQuotaForOrigin',
                   { origin: new URL(server.appUrl).origin, quotaSize: used });

    await openPage(page, server);
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('There is no room for more photos', { timeout: 15000 });
    const capture = page.locator('#library-list li');
    await expect(capture).toContainText('1 of');
    await capture.getByRole('button', { name: 'Delete' }).click();
    await capture.locator('.capture-ask').getByRole('button', { name: 'Delete' }).click();
    await expect(page.locator('#library')).toBeHidden();
    await expect.poll(() => storedFiles(page)).toEqual([]);
  } finally {
    await server.close();
  }
});

test('a photo that was damaged on the disk is not shown as if it were whole', async ({ page }) => {
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await shootACell(page);
    await untilSaved(page);
    await leaveTheApp(page, server);
    // One byte of the first photo.
    await page.evaluate(async () => {
      const root = await navigator.storage.getDirectory();
      for await (const [name, handle] of root.entries()) {
        if (!/^sphanorama-capture-\d+$/.test(name)) continue;
        const [was] = new Uint8Array(await (await handle.getFile()).slice(1000, 1001).arrayBuffer());
        const file = await handle.createWritable({ keepExistingData: true });
        await file.write({ type: 'write', position: 1000, data: new Uint8Array([was ^ 1]) });
        await file.close();
      }
    });

    await openPage(page, server);
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    const damaged = (await photosReadBack(page)).filter((said) => said !== 'ok');
    expect(damaged).toEqual([expect.stringContaining('damaged')]);
    // The next resume finds it gone, and the four others.
    await reload(page);
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await photosReadBack(page)).toEqual(Array(4).fill('ok'));
  } finally {
    await server.close();
  }
});

test.describe('a browser that does not hand out its files', () => {
  // The service worker would answer for the worker's script before the test can.
  test.use({ serviceWorkers: 'block' });

  /** Loads the app with a worker whose file system answers like this. */
  async function openWith(page, server, getDirectory) {
    await page.unrouteAll();
    await page.route('**/assets/worker-*.js', async (route) => {
      const script = await route.fetch();
      await route.fulfill({
        response: script, body: `navigator.storage.getDirectory = ${getDirectory};\n${await script.text()}`,
      });
    });
    await openPage(page, server);
  }
  const SILENT = '() => new Promise(() => {})';
  const REFUSED = "async () => { throw new DOMException('no', 'SecurityError'); }";

  const rows = (page) => page.locator('#library-list li');
  const deleteRow = async (row) => {
    await row.getByRole('button', { name: 'Delete' }).click();
    await row.locator('.capture-ask').getByRole('button', { name: 'Delete' }).click();
  };

  test('is not taken for one that has none: nothing is said to be lost, and nothing is deleted',
    async ({ page }) => {
    const server = await serve();
    try {
      await openPage(page, server);
      await startCapturing(page);
      await shootACell(page);
      await untilSaved(page);
      const kept = (await storedFiles(page)).filter(({ size }) => size > 0);

      await openWith(page, server, SILENT);
      await expect(rows(page)).toContainText('1 of');
      await rows(page).getByRole('button', { name: 'Open' }).click();
      await expect(page.locator('#stage')).toContainText('Reload, then try again', { timeout: 15000 });
      await deleteRow(rows(page));
      await expect(page.locator('#stage')).toContainText(/not deleted.*Reload, then try again/, { timeout: 15000 });
      await expect(rows(page)).toContainText('1 of');

      // A new one is as good here as in a browser with no files: in memory, and deleted at a word.
      await page.locator('#enable').click();
      await page.locator('#ask-go').click();
      await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
      await shootACell(page);
      await untilSaved(page);
      expect(await photosReadBack(page)).toEqual(Array(5).fill('ok'));
      await page.locator('#panel-toggle').click();
      await deleteRow(rows(page).nth(0));
      await expect(rows(page)).toHaveCount(1);

      expect((await storedFiles(page)).filter(({ size }) => size > 0)).toEqual(kept);
      await page.unrouteAll();
      await reload(page);
      await page.locator('#resume').click();
      await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
      expect(await photosReadBack(page)).toEqual(Array(5).fill('ok'));
    } finally {
      await server.close();
    }
  });

  test('because it has none lists what was captured in it as gone, and deletes it', async ({ page }) => {
    const server = await serve();
    try {
      await openWith(page, server, REFUSED);
      await page.locator('#enable').click();
      await page.locator('#ask-go').click();
      await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
      await shootACell(page);
      await untilSaved(page);
      await reload(page);
      await expect(rows(page)).toContainText('its photos are not on this phone');
      await deleteRow(rows(page));
      await expect(page.locator('#library')).toBeHidden();
    } finally {
      await server.close();
    }
  });
});
