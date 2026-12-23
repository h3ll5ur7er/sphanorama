import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, serve } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a second tab open on the app gets a spill tier of its own', async ({ page, context }) => {
  // Reported from a phone: the app said "no spill tier" until every other tab running it was
  // closed. A sync access handle is exclusive, and both tabs were asking for the same fixed
  // filename — so the second one captured a sphere capped at RAM and said nothing about why.
  // Two pages in one context share the origin's private file system, which is the whole test.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(page.locator('#core-caps')).not.toContainText('no spill tier');

    const second = await context.newPage();
    await second.goto(server.appUrl);
    await expect(second.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expect(second.locator('#core-caps')).not.toContainText('no spill tier');
    // And the first one is untouched: the newcomer's sweep of abandoned files must not have
    // taken the file the tab beside it is still spilling to.
    await expect(page.locator('#core-caps')).not.toContainText('no spill tier');
  } finally {
    await server.close();
  }
});

test('the resident spill tier is handed to the page that replaces its holder, and to no other', async ({ page, context }) => {
  // The right to the resident pair is a Web Lock the page holds for its life; a page that replaced
  // its holder a moment ago queues for it, and every other page only asks if it is free (ADR 0063).
  // The console carries both the page's and the worker's account of which tier each one got.
  const server = await serve();
  try {
    const notesOf = (tab) => {
      const notes = [];
      tab.on('console', (message) => {
        if (message.text().startsWith('sphanorama spill')) notes.push(message.text());
      });
      return async () => {
        await expect(tab.locator('#stage')).toContainText('core ready', { timeout: 15000 });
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
  } finally {
    await server.close();
  }
});
