// Whether a phone offers to put the app on its home screen, and with which picture.
import { chromium, expect, test as base } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, serve, untilReady } from './support.mjs';

base.skip(!existsSync(dist), 'run: npm run build');

const test = base.extend({
  // A browser with a profile. The tests' usual pages are incognito, where nothing can be installed.
  app: async ({}, use) => {
    const server = await serve();
    const context = await chromium.launchPersistentContext('', { channel: 'chromium' });
    const page = await context.newPage();
    await page.goto(server.appUrl);
    await untilReady(page);
    await use(page);
    await context.close();
    await server.close();
  },
});

test('Chromium has nothing against installing the app', async ({ app }) => {
  const devtools = await app.context().newCDPSession(app);
  const { errors } = await devtools.send('Page.getAppManifest');
  expect(errors).toEqual([]);
  const { installabilityErrors } = await devtools.send('Page.getInstallabilityErrors');
  expect(installabilityErrors).toEqual([]);
});

test('every PNG icon is the drawing, at the size it is asked for', async ({ app }) => {
  const icons = await app.evaluate(async () => {
    const manifest = await (await fetch(document.querySelector('link[rel=manifest]').href)).json();
    const pixels = async (src, size) => {
      const image = new Image();
      image.src = src;
      await image.decode();
      const canvas = document.createElement('canvas');
      canvas.width = canvas.height = size;
      const context = canvas.getContext('2d');
      context.drawImage(image, 0, 0, size, size);
      return { width: image.width, data: context.getImageData(0, 0, size, size).data };
    };
    const apple = document.querySelector('link[rel="apple-touch-icon"]').getAttribute('href');
    const asked = [
      ...manifest.icons.filter((icon) => icon.type === 'image/png'),
      { src: apple, sizes: '180x180', purpose: 'apple' },
    ];
    const found = [];
    for (const { src, sizes, purpose } of asked) {
      const size = parseInt(sizes, 10);
      const icon = await pixels(src, size);
      const drawing = await pixels('icon.svg', size);
      let difference = 0;
      let outside = 0;
      for (let at = 0; at < icon.data.length; at += 4) {
        const channels = [0, 1, 2, 3];
        difference += channels.reduce(
          (sum, c) => sum + Math.abs(icon.data[at + c] - drawing.data[at + c]),
          0,
        );
        const [x, y] = [(at / 4) % size, Math.floor(at / 4 / size)];
        const away = Math.hypot(x + 0.5 - size / 2, y + 0.5 - size / 2);
        if (away > 0.4 * size && channels.some((c) => icon.data[at + c] !== icon.data[c])) outside += 1;
      }
      found.push({
        purpose,
        size,
        width: icon.width,
        outside,
        difference: difference / icon.data.length,
      });
    }
    return found;
  });
  expect(icons.map(({ purpose, size }) => `${purpose} ${size}`)).toEqual([
    'any 192',
    'any 512',
    'maskable 512',
    'apple 180',
  ]);
  for (const { size, width, outside, difference } of icons) {
    expect(width).toBe(size);
    // Edges may be smoothed another way by another browser. Another drawing is much further off.
    expect(difference, 'run: node tools/icons.mjs').toBeLessThan(0.5);
    // A phone may cut the picture down to a circle of 80% of its width.
    expect(outside).toBe(0);
  }
});
