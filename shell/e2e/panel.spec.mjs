import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import {
  aimAtACell, commitNewerDatabase, dist, expectReadable, serve, viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a panel folded before the store is known says so once it is', async ({ page }) => {
  // The toggle answers a press from the moment the page's script runs, and the boot that learns
  // whether the store loaded comes later, so a panel folded during "starting…" was labelled before
  // anything was known. The label is redrawn once it is (ADR 0078).
  await page.addInitScript(() => {
    document.addEventListener('DOMContentLoaded', () => {
      document.getElementById('panel-toggle')?.click();
    });
  });
  const server = await serve();
  try {
    await commitNewerDatabase(page, server);
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('the saved projects did not load',
                                                       { timeout: 15000 });
    await expect(page.locator('#panel-toggle')).toHaveAttribute('aria-expanded', 'false');
    await expect(page.locator('#panel-toggle')).toContainText('not saving');
  } finally {
    await server.close();
  }
});

test('the candidate you picked is still readable', async ({ page }) => {
  // A rule that painted the chosen row's background and its text the same colour rendered it as
  // a solid black bar — the one row a user had just chosen was the one row they could not read.
  // Unit tests cannot see it: it needs a browser to resolve the cascade, and `currentColor`
  // resolving against the element's *own* colour is exactly the kind of thing that only shows up
  // once something computes it.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });

    const painted = await page.evaluate(() => {
      const button = document.createElement('button');
      button.type = 'button';
      button.setAttribute('aria-pressed', 'true');
      button.textContent = 'a candidate';
      document.querySelector('#strip').append(button);
      const style = getComputedStyle(button);
      const seen = { background: style.backgroundColor, ink: style.color };
      button.remove();
      return seen;
    });
    expect(painted.background).not.toBe(painted.ink);
  } finally {
    await server.close();
  }
});

test('the panel gets out of the picture while a capture is running', async ({ page }) => {
  // It is more than half the screen, and the screen is what you aim with. Before this it sat over
  // the viewfinder for the whole of a capture, which is why the marker layer had been squeezed
  // into the strip above it — a workaround that moved every marker rather than the panel.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const share = async () => page.evaluate(() => (
      document.querySelector('#panel').getBoundingClientRect().height
      / document.querySelector('#app').getBoundingClientRect().height));

    // Open to begin with: nothing is being aimed at yet, and this is where the camera is enabled.
    expect(await share()).toBeGreaterThan(0.25);
    // The label names the press and `aria-expanded` names the state, so they read as opposites and
    // have to stay in step with each other and with the panel.
    //
    // Read out of the served file, not off the page: the script sets both on startup, so by the
    // time the DOM can be queried it has already covered for whatever the markup said. What is
    // being checked here is the first paint — the page before any of this has run, which on a
    // phone on a slow connection is a real thing somebody sees.
    const markup = await (await page.request.get(server.appUrl)).text();
    const button = markup.match(/<button id="panel-toggle"[\s\S]*?<\/button>/)[0];
    expect(button).toContain('aria-expanded="true"');
    expect(button).toMatch(/>\s*hide\s*</);

    const toggle = page.locator('#panel-toggle');
    await expect(toggle).toHaveAttribute('aria-expanded', 'true');
    await expect(toggle).toHaveText('hide');

    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await expect.poll(share, { timeout: 10000 }).toBeLessThan(0.25);
    await expect(toggle).toHaveAttribute('aria-expanded', 'false');
    await expect(toggle).toHaveText('details');

    // And it comes back on request, because everything it carries is still worth reading. Nothing
    // else reopens it: from the moment a capture starts, whether the picture is covered is the
    // user's call and not the app's.
    await toggle.click();
    await expect.poll(share, { timeout: 10000 }).toBeGreaterThan(0.25);
    await expect(toggle).toHaveAttribute('aria-expanded', 'true');
    await expect(toggle).toHaveText('hide');
  } finally {
    await server.close();
  }
});

/**
 * The worst contrast an element's text can have against whatever the camera sees, from computed
 * colours: every background between the text and the page is laid over white, which is the sky.
 */
const contrastOverWhite = (locator) => locator.evaluate((element) => {
  const parse = (colour) => {
    const [r, g, b, a = 1] = colour.match(/[\d.]+/g).map(Number);
    return { r, g, b, a };
  };
  const over = (top, under) => ({
    r: top.r * top.a + under.r * (1 - top.a), g: top.g * top.a + under.g * (1 - top.a),
    b: top.b * top.a + under.b * (1 - top.a), a: 1,
  });
  const luminance = ({ r, g, b }) => {
    const [red, green, blue] = [r, g, b].map((value) => {
      const share = value / 255;
      return share <= 0.04045 ? share / 12.92 : ((share + 0.055) / 1.055) ** 2.4;
    });
    return 0.2126 * red + 0.7152 * green + 0.0722 * blue;
  };
  const layers = [];
  // Up to the element the camera's picture is painted behind; what is above that is behind it too.
  for (let at = element; at !== null && at.id !== 'app'; at = at.parentElement) {
    layers.unshift(parse(getComputedStyle(at).backgroundColor));
  }
  const behind = layers.reduce((under, top) => over(top, under), { r: 255, g: 255, b: 255, a: 1 });
  const ink = over(parse(getComputedStyle(element).color), behind);
  const [light, dark] = [luminance(ink), luminance(behind)].sort((a, b) => b - a);
  return (light + 0.05) / (dark + 0.05);
});

test('the panel and the guidance can be read against a bright sky, and the panel can be closed',
  async ({ page }) => {
  const server = await serve();
  try {
    await page.setViewportSize({ width: 412, height: 838 });
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await aimAtACell(page);
    await viewfinderIsLive(page);
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured/, { timeout: 15000 });

    const readable = async (selector) => {
      expect(await contrastOverWhite(page.locator(selector).first()), selector)
        .toBeGreaterThanOrEqual(4.5);
    };
    for (const selector of ['#guidance', '#aim-off', '#stage', '#panel-toggle']) {
      await readable(selector);
    }
    await page.locator('#panel-toggle').click();
    // On an upright phone the open panel reaches past the circle the line belongs to.
    await expectReadable(page.locator('#guidance'));
    await page.locator('#coverage-map .cell[data-state="covered"]').first().click();
    await expect(page.locator('#strip-heading')).toContainText(/best first|photos/i,
                                                              { timeout: 15000 });
    for (const selector of ['#panel-toggle', '#stage', '#review-heading', '#strip-heading',
      '#strip button', '#build-heading', '#build-button', '#build-status', '#diagnostics summary',
      '#licences']) {
      await readable(selector);
    }

    // The panel scrolls, and the button that closes it stays where it is.
    const licences = page.locator('#licences');
    await licences.scrollIntoViewIfNeeded();
    await expectReadable(licences);
    await expectReadable(page.locator('#panel-toggle'));
    await page.locator('#panel-toggle').click();
    await expect(licences).toBeHidden();
  } finally {
    await server.close();
  }
});
