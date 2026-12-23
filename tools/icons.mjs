// Draws the PNG icons that phones ask for from shell/public/icon.svg, into the same directory. They are
// committed, because a build needs no browser and this does. Run it after changing the drawing.
//
// Usage: node tools/icons.mjs
import { readFile } from 'node:fs/promises';
import { join, resolve } from 'node:path';

import { chromium } from '@playwright/test';

const directory = resolve(import.meta.dirname, '../shell/public');
// The manifest asks for the first two. iOS reads the third, from the page, and takes no SVG.
const ICONS = { 'icon-192.png': 192, 'icon-512.png': 512, 'apple-touch-icon.png': 180 };

const drawing = await readFile(join(directory, 'icon.svg'), 'utf8');
const browser = await chromium.launch({ channel: 'chromium' });
try {
  const page = await browser.newPage();
  await page.setContent(`<style>body { margin: 0; } svg { display: block; }</style>${drawing}`);
  for (const [name, size] of Object.entries(ICONS)) {
    await page.setViewportSize({ width: size, height: size });
    await page.screenshot({ path: join(directory, name) });
  }
} finally {
  await browser.close();
}
console.log(`drew ${Object.keys(ICONS).join(', ')}`);
