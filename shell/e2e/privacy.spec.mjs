// The photos stay on the device: the browser is told to refuse the page any other destination.
import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';
import { createServer } from 'node:http';

import { dist, serve } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('the page cannot send anything to another origin', async ({ page }) => {
  // A server that would welcome the request, so that only the page's own policy can refuse it.
  const reached = [];
  const elsewhere = createServer((request, response) => {
    reached.push(request.url);
    response.writeHead(200, { 'access-control-allow-origin': '*' });
    response.end('welcome');
  });
  await new Promise((resolve) => { elsewhere.listen(0, '127.0.0.1', resolve); });
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const attempt = await page.evaluate(async (url) => {
      const refusals = [];
      document.addEventListener('securitypolicyviolation',
        (event) => refusals.push(event.effectiveDirective));
      const fetched = await fetch(`${url}fetch`).then(() => 'answered', () => 'refused');
      const beacon = navigator.sendBeacon(`${url}beacon`, 'a photo');
      const image = await new Promise((resolve) => {
        const probe = new Image();
        probe.onload = () => resolve('loaded');
        probe.onerror = () => resolve('refused');
        probe.src = `${url}image?a-photo`;
      });
      // The page's own origin still answers.
      const own = await fetch('manifest.webmanifest').then((response) => response.ok);
      return { fetched, image, own, beacon, refusals };
    }, `http://127.0.0.1:${elsewhere.address().port}/`);
    expect(attempt).toMatchObject({ fetched: 'refused', image: 'refused', own: true });
    expect(attempt.refusals).toContain('connect-src');
    expect(attempt.refusals).toContain('img-src');
    expect(reached).toEqual([]);
  } finally {
    await server.close();
    await new Promise((resolve) => { elsewhere.close(resolve); });
  }
});
