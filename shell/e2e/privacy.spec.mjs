// The photos stay on the device: the browser is told to refuse the page any other destination.
import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';
import { createServer } from 'node:http';

import { dist, openPage, test as onAPhone } from './support.mjs';

onAPhone.skip(!existsSync(dist), 'run: npm run build');

const test = onAPhone.extend({
  /** A server that would welcome any request, so that only the page's own policy can refuse one. */
  elsewhere: async ({}, use) => {
    const reached = [];
    const server = createServer((request, response) => {
      reached.push(request.url);
      response.writeHead(200, {
        'access-control-allow-origin': '*',
        'content-type': 'text/javascript',
      });
      response.end('/* welcome */');
    });
    await new Promise((resolve) => {
      server.listen(0, '127.0.0.1', resolve);
    });
    await use({ address: `http://127.0.0.1:${server.address().port}/`, reached });
    await new Promise((resolve) => {
      server.close(resolve);
    });
  },
});

test('the page cannot send anything to another origin', async ({ page, server, elsewhere }) => {
  await openPage(page, server);
  const attempt = await page.evaluate(async (url) => {
    const refusals = [];
    document.addEventListener('securitypolicyviolation', (event) => refusals.push(event.effectiveDirective));
    const fetched = await fetch(`${url}fetch`).then(
      () => 'answered',
      () => 'refused',
    );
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
  }, elsewhere.address);
  expect(attempt).toMatchObject({ fetched: 'refused', image: 'refused', own: true });
  expect(attempt.refusals).toContain('connect-src');
  expect(attempt.refusals).toContain('img-src');
  expect(elsewhere.reached).toEqual([]);
});

test.describe('on a first visit, which no service worker controls yet', () => {
  test.use({ serviceWorkers: 'block' });

  test('the worker that has the photos cannot either', async ({ page, server, elsewhere }) => {
    await openPage(page, server);
    expect(page.workers()).toHaveLength(1);
    const own = new URL('manifest.webmanifest', server.appUrl).href;
    const attempt = await page.workers()[0].evaluate(
      async ([url, ours]) => {
        const refusals = [];
        self.addEventListener('securitypolicyviolation', (event) => refusals.push(event.effectiveDirective));
        const outcome = (sent) =>
          sent.then(
            () => 'answered',
            () => 'refused',
          );
        return {
          fetched: await outcome(fetch(`${url}fetch`, { method: 'POST', body: 'a photo' })),
          imported: await outcome(import(`${url}import?a-photo`)),
          own: await fetch(ours).then((response) => response.ok),
          refusals,
        };
      },
      [elsewhere.address, own],
    );
    expect(attempt).toMatchObject({ fetched: 'refused', imported: 'refused', own: true });
    expect(attempt.refusals).toContain('connect-src');
    expect(elsewhere.reached).toEqual([]);
  });
});
