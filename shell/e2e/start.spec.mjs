// The first screen.
import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, expectReadable, serve } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

async function open(page, server) {
  await page.goto(server.appUrl);
  await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
}

for (const [name, viewport] of [
  ['a phone held sideways', { width: 915, height: 412 }],
  ['a small phone held sideways', { width: 667, height: 375 }],
  ['a phone held upright', { width: 412, height: 838 }],
  ['a small phone held upright', { width: 320, height: 568 }],
]) {
  test(`the first screen shows how to start without scrolling, on ${name}`, async ({ page }) => {
    await page.setViewportSize(viewport);
    const server = await serve();
    try {
      await open(page, server);
      await expectReadable(page.locator('#enable'));
      await expectReadable(page.locator('#intro'));
      // What a person cannot use is one press away rather than in front of the buttons.
      await expect(page.locator('#core-caps')).toBeHidden();
      await expect(page.locator('#diagnostics')).not.toHaveAttribute('open');
      await page.locator('#diagnostics summary').click();
      await expect(page.locator('#core-caps')).toBeVisible();
    } finally {
      await server.close();
    }
  });
}
