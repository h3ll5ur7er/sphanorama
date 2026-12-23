import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, openPage, reload, test } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a project written through the core survives a reload', async ({ page, server }) => {
  // The whole point of the port, end to end: a manager in C++ writes through a synchronous
  // contract, the page persists it asynchronously behind that, and it is there next time.
  // Everything below the facade is exercised here — dispatch, codec, port, host, IndexedDB.
  await openPage(page, server);

  const created = await page.evaluate(async () => {
    const result = await window.sphanoramaCore.project.create('kitchen sphere');
    // Durability is eventual by design (ADR 0014), so the test asks for it rather than
    // racing the flush timer.
    await window.sphanoramaHost.flush();
    return result.ok ? result.value : null;
  });
  expect(created).not.toBeNull();

  await reload(page);

  const after = await page.evaluate(async () => {
    const listed = await window.sphanoramaCore.project.list();
    return listed.ok ? listed.value : null;
  });
  expect(after).not.toBeNull();
  expect(after.map((p) => p.title)).toContain('kitchen sphere');
  expect(after.map((p) => p.id)).toContain(created);
});

test('a tab that loaded before another created a project does not create over it', async ({ page, context, server }) => {
  // Each tab holds the documents it loaded, so neither sees what the other writes after. Ids
  // counted one past the highest a tab could see were the same id in both, and the stale tab's
  // title went over the other's project on disk (ADR 0081).
  const create = (tab, title) => tab.evaluate(async (name) => {
    const result = await window.sphanoramaCore.project.create(name);
    await window.sphanoramaHost.flush();
    return result.ok ? result.value : null;
  }, title);

  await openPage(page, server);
  const second = await context.newPage();
  await openPage(second, server);

  const theirs = await create(second, 'theirs');
  const mine = await create(page, 'mine');
  expect(theirs).not.toBeNull();
  expect(mine).not.toBeNull();

  await reload(page);
  const listed = await page.evaluate(async () => {
    const result = await window.sphanoramaCore.project.list();
    return result.ok ? result.value : null;
  });
  expect(listed.map((p) => p.title).sort()).toEqual(['mine', 'theirs']);
});

test('a store holding the last id a double holds creates no project', async ({ page, server }) => {
  // Past 2^53 two ids are one number, so the host issues nothing rather than an id the bridge
  // would carry as its neighbour, and the core refuses the create (ADR 0081). Seeded from a page
  // of the same origin outside the app, so it is on disk before the worker loads.
  await page.goto(new URL('/not-the-app', server.appUrl).href);
  await page.evaluate(() => new Promise((resolve, reject) => {
    const request = indexedDB.open('sphanorama', 1);
    request.onupgradeneeded = () => request.result.createObjectStore('documents');
    request.onerror = () => reject(request.error);
    request.onsuccess = () => {
      const transaction = request.result.transaction('documents', 'readwrite');
      transaction.objectStore('documents').put('last', `${Number.MAX_SAFE_INTEGER}/title`);
      transaction.oncomplete = () => { request.result.close(); resolve(undefined); };
      transaction.onerror = () => reject(transaction.error);
    };
  }));
  await openPage(page, server);

  const refused = await page.evaluate(async () => {
    const result = await window.sphanoramaCore.project.create('one too many');
    return result.ok ? null : result.status.code;
  });
  expect(refused).toBe('FailedPrecondition');
  const listed = await page.evaluate(async () => (await window.sphanoramaCore.project.list()).value);
  expect(listed.map((p) => p.title)).toEqual(['last']);
});

test('deleting a project removes it for good', async ({ page, server }) => {
  await openPage(page, server);

  const remaining = await page.evaluate(async () => {
    const core = window.sphanoramaCore;
    const created = await core.project.create('to be deleted');
    await core.project.delete(created.value);
    await window.sphanoramaHost.flush();
    const listed = await core.project.list();
    return listed.value.map((p) => p.title);
  });
  expect(remaining).not.toContain('to be deleted');

  await reload(page);
  const afterReload = await page.evaluate(async () => {
    const listed = await window.sphanoramaCore.project.list();
    return listed.value.map((p) => p.title);
  });
  expect(afterReload).not.toContain('to be deleted');
});
