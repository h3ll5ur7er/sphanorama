import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, openPage, test } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('loads the core and reports its capabilities', async ({ page, server }) => {
  await openPage(page, server);
  await expect(page.locator('#core-caps')).toContainText('single-threaded');
  await expect(page.locator('#core-caps')).toContainText('SIMD');
  // The spill tier is announced only when it is *missing* (ADR 0020), so its absence from this
  // line is the assertion: it says the worker opened an OPFS sync access handle for real. That
  // is the platform risk ADR 0019 took — the handle is worker-only, and the whole reason the
  // core moved off the main thread — so a browser that stopped supporting it must fail here
  // rather than at the moment a capture runs out of memory.
  await expect(page.locator('#core-caps')).not.toContainText('no spill tier');
  // And it is saving, which is said only when it is not (ADR 0078).
  await expect(page.locator('#core-caps')).not.toContainText('not saving');
});

test('the page says which build it is', async ({ page, server }) => {
  // A screenshot from a phone is the only evidence some of this project has — the OPFS spill
  // tier, the lens the camera chose, the cell count — and every one of those readings is worth
  // nothing if nobody can tell which commit produced it. That is not hypothetical: a device
  // report and a fix for it crossed in flight once already, and the only way to tell was to ask.
  await openPage(page, server);
  // A short hash, optionally marked dirty — never the placeholder, which would be a build that
  // cannot say where it came from.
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
