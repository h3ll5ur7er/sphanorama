import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, openPage, test } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('loads the core and reports its capabilities', async ({ page, server }) => {
  await openPage(page, server);
  await expect(page.locator('#core-caps')).toContainText('single-threaded');
  await expect(page.locator('#core-caps')).toContainText('SIMD');
  // Said only when it is missing (ADR 0020), so this shows that the worker opened its file, which
  // no browser lets a page do (ADR 0019).
  await expect(page.locator('#core-caps')).not.toContainText('no spill tier');
  // And it is saving, which is said only when it is not (ADR 0078).
  await expect(page.locator('#core-caps')).not.toContainText('not saving');
});

test('the page says which build it is', async ({ page, server }) => {
  // A screenshot from a phone is often the only evidence there is, and it has to name its commit.
  await openPage(page, server);
  await expect(page.locator('#build')).toHaveText(/^[0-9a-f]{7,40}(-dirty)?$/);
});

test('leaving the page after the core has stopped raises no error', async ({ page, server }) => {
  const errors = [];
  page.on('pageerror', (error) => { errors.push(error.message); });
  await page.addInitScript(() => {
    const Real = window.Worker;
    window.Worker = class extends Real {
      constructor(...args) { super(...args); window.__worker = this; }
    };
  });
  await openPage(page, server);
  await page.evaluate(async () => {
    window.__worker.dispatchEvent(new ErrorEvent('error', { message: 'out of memory' }));
    window.dispatchEvent(new Event('pagehide'));
    document.dispatchEvent(new Event('visibilitychange'));
    await new Promise((done) => { setTimeout(done, 100); });
  });
  expect(errors).toEqual([]);
});
