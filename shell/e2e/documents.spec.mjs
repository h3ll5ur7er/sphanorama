import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { aimAtACell, dist, serve, viewfinderIsLive } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a pick made just before a reload is kept, every time', async ({ page }) => {
  test.setTimeout(120_000);
  // Nothing here flushes, and Chromium does not deliver the page's `pagehide` flush to the worker on
  // a reload, so what is kept is only what was already on its way to the disk when the pick answered.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    const { id: node } = await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, { timeout: 15000 });
    const { project, candidates } = await page.evaluate(async (cell) => {
      await window.sphanoramaHost.flush();
      const listed = await window.sphanoramaCore.project.list();
      const banked = await window.sphanoramaCore.captureSession.candidates(cell);
      return { project: listed.value[0].id, candidates: banked.value.map((one) => one.id) };
    }, node);
    expect(candidates.length).toBeGreaterThan(1);

    const reloads = 15;
    let kept = 0;
    for (let round = 0; round < reloads; round += 1) {
      // Never the one already on disk, so a pick that was lost cannot read as one that was kept.
      const pick = candidates[round % candidates.length];
      await Promise.all([
        page.waitForEvent('load'),
        page.evaluate(async (chosen) => {
          const answered = await window.sphanoramaCore.project.setSelection(...chosen);
          if (!answered.ok) throw new Error(JSON.stringify(answered.status));
          location.reload();
        }, [project, node, pick]),
      ]);
      await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
      const read = await page.evaluate(async (cell) =>
        (await window.sphanoramaCore.project.getSelection(...cell)).value, [project, node]);
      if (read === pick) kept += 1;
    }
    expect(kept).toBe(reloads);
  } finally {
    await server.close();
  }
});

test('a save that failed is tried again without another write', async ({ page }) => {
  // The last write of a finished sphere has nothing after it to carry it to the disk.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const origin = new URL(server.appUrl).origin;
    const cdp = await page.context().newCDPSession(page);
    await cdp.send('Storage.overrideQuotaForOrigin', { origin, quotaSize: 1 });
    await page.evaluate(() => window.sphanoramaCore.project.create('last one'));
    await expect(page.locator('#core-caps')).toContainText('not saving', { timeout: 15000 });
    await cdp.send('Storage.overrideQuotaForOrigin', { origin });
    await expect(page.locator('#core-caps')).not.toContainText('not saving', { timeout: 15000 });

    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const titles = await page.evaluate(async () =>
      (await window.sphanoramaCore.project.list()).value.map((project) => project.title));
    expect(titles).toEqual(['last one']);
  } finally {
    await server.close();
  }
});

test('an open page lets a newer version upgrade the database, and says it stopped saving',
     async ({ page, context }) => {
  // The builds already on phones when the version moves are the ones that have to let go, so the
  // page that asks is a stand-in for one that does not exist yet.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(page.locator('#core-caps')).toContainText('SIMD');
    await expect(page.locator('#core-caps')).not.toContainText('not saving');

    const newer = await context.newPage();
    await newer.goto(new URL('/not-the-app', server.appUrl).href);
    expect(await newer.evaluate(() => new Promise((resolve) => {
      const request = indexedDB.open('sphanorama', 2);
      request.onblocked = () => resolve('blocked');
      request.onerror = () => resolve(String(request.error));
      request.onsuccess = () => { request.result.close(); resolve('opened'); };
    }))).toBe('opened');

    await expect(page.locator('#core-caps')).toContainText('not saving', { timeout: 15000 });
    await page.evaluate(() => window.sphanoramaCore.project.create('after'));
    expect(await page.evaluate(() => window.sphanoramaHost.flush())).toContain('another tab');
  } finally {
    await server.close();
  }
});
