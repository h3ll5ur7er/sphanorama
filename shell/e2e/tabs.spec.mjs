import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import {
  captureOneCell, dist, expectReadable, openPage, reload, test, untilReady,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a second tab says that its capture will not be kept and that another may be waiting',
  async ({ page, context, server }) => {
  // It gets a file of its own for its photos, which no later page reads (ADR 0063).
  await openPage(page, server);
  await captureOneCell(page);
  const second = await context.newPage();
  await openPage(second, server);
  for (const tab of [page, second]) {
    await expect(tab.locator('#core-caps')).not.toContainText('no spill tier');
  }
  await expect(second.locator('#stage')).toContainText(/a capture may be waiting/i);
  await expect(second.locator('#resume')).toBeHidden();

  await second.locator('#enable').click();
  await expectReadable(second.locator('#ask-text'));
  await expect(second.locator('#ask-text')).toContainText(/lost/);
  await expect(second.locator('#ask-text')).toContainText(/other tab/);
  await second.locator('#ask-go').click();
  await expect(second.locator('#stage')).toContainText('capturing', { timeout: 15000 });

  // The tab that holds the photos is the one that offers them back.
  await reload(page);
  await expect(page.locator('#resume')).toBeVisible();
});

test('the resident spill tier is handed to the page that replaces its holder, and to no other', async ({ page, context, server }) => {
  // The right to the resident pair is a Web Lock the page holds for its life; a page that replaced
  // its holder a moment ago queues for it, and every other page only asks if it is free (ADR 0063).
  // The console carries both the page's and the worker's account of which tier each one got.
  const notesOf = (tab) => {
    const notes = [];
    tab.on('console', (message) => {
      if (message.text().startsWith('sphanorama spill')) notes.push(message.text());
    });
    return async () => {
      await untilReady(tab);
      const seen = [...notes];
      notes.length = 0;
      return seen;
    };
  };
  // Origin-wide, so it counts holders rather than saying which tab: there must only ever be one.
  const holders = (tab) => tab.evaluate(async () =>
    (await navigator.locks.query()).held.filter((lock) => lock.name === 'sphanorama-spill-resident').length);

  const first = notesOf(page);
  await page.goto(server.appUrl);
  expect(await first()).toEqual([]);
  expect(await holders(page)).toBe(1);

  // A second tab leaves the pair alone, and so does its reload.
  const second = await context.newPage();
  const secondNotes = notesOf(second);
  await second.goto(server.appUrl);
  expect(await secondNotes()).toEqual([expect.stringContaining('refused (ResidentElsewhere')]);
  await second.reload();
  expect(await secondNotes()).toEqual([expect.stringContaining('refused (ResidentElsewhere')]);
  expect(await holders(second)).toBe(1);

  // A departure that names someone other than the holder is no claim: it does not queue.
  await second.evaluate(() => sessionStorage.setItem('sphanorama-resident-tier',
    JSON.stringify({ token: 'not-the-holder', leftAt: Date.now() })));
  await second.reload();
  expect(await secondNotes()).toEqual([expect.stringContaining('refused (ResidentElsewhere')]);

  // The first tab's reload is handed the right and the pair, with the second tab still open — as
  // its successor, which the departure it finds on arrival shows: an idle old worker lets go at
  // once, so the pair alone could not tell a successor from a page that merely found it free.
  const holderBefore = await page.evaluate(() =>
    JSON.parse(localStorage.getItem('sphanorama-resident-holder') ?? 'null'));
  await page.addInitScript(() => {
    window.__departure = sessionStorage.getItem('sphanorama-resident-tier');
  });
  await page.reload();
  expect(await first()).toEqual([]);
  expect(await holders(page)).toBe(1);
  const departure = JSON.parse(await page.evaluate(() => window.__departure) ?? 'null');
  expect(departure).toEqual({ token: holderBefore.token, leftAt: expect.any(Number) });
});
