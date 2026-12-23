import { expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import {
  commitNewerDatabase,
  dist,
  expectReadable,
  openPage,
  shootACell,
  startCapturing,
  test,
  untilReady,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('a page that saves nothing says so on the folded panel, and before it starts a capture', async ({
  page,
  server,
}) => {
  // Folded before the boot knows whether the store loaded, so its label has to be drawn again.
  await page.addInitScript(() => {
    document.addEventListener('DOMContentLoaded', () => {
      document.getElementById('panel-toggle')?.click();
    });
  });
  await commitNewerDatabase(page, server);
  await page.goto(server.appUrl);
  await untilReady(page);
  const toggle = page.locator('#panel-toggle');
  await expect(toggle).toHaveAttribute('aria-expanded', 'false');
  await expect(toggle).toContainText('not saving');
  await toggle.click();
  await expect(toggle).toContainText('not saving');
  // The second tap of a double one, which lands where the button to go on has just appeared.
  await page.evaluate(() => {
    document.getElementById('enable').click();
    document.getElementById('ask-go').click();
  });
  await expectReadable(page.locator('#ask-text'));
  await expect(page.locator('#ask-text')).toContainText(/will be lost/);
  await expect(page.locator('#ask-stay')).toBeFocused();
  await expect(page.locator('#resume')).toBeHidden();
  await expect(page.locator('#enable')).toBeHidden();
  expect(await page.evaluate(() => document.querySelector('video').srcObject)).toBeNull();
});

test('the panel gets out of the picture while a capture is running', async ({ page, server }) => {
  await openPage(page, server);
  const share = async () =>
    page.evaluate(
      () =>
        document.querySelector('#panel').getBoundingClientRect().height /
        document.querySelector('#app').getBoundingClientRect().height,
    );
  expect(await share()).toBeGreaterThan(0.25);
  // From the served file, because the script has set both on the page by now, and a slow phone shows
  // what the markup says first.
  const markup = await (await page.request.get(server.appUrl)).text();
  const button = markup.match(/<button id="panel-toggle"[\s\S]*?<\/button>/)[0];
  expect(button).toContain('aria-expanded="true"');
  expect(button).toMatch(/>\s*hide\s*</);

  const toggle = page.locator('#panel-toggle');
  await expect(toggle).toHaveAttribute('aria-expanded', 'true');
  await expect(toggle).toHaveText('hide');

  await startCapturing(page);
  await expect.poll(share, { timeout: 10000 }).toBeLessThan(0.25);
  await expect(toggle).toHaveAttribute('aria-expanded', 'false');
  await expect(toggle).toHaveText('details');

  await toggle.click();
  await expect.poll(share, { timeout: 10000 }).toBeGreaterThan(0.25);
  await expect(toggle).toHaveAttribute('aria-expanded', 'true');
  await expect(toggle).toHaveText('hide');
});

/**
 * The worst contrast an element's text can have against whatever the camera sees, from computed
 * colours: every background between the text and the page is laid over white, which is the sky.
 */
const contrastOverWhite = (locator) =>
  locator.evaluate((element) => {
    const parse = (colour) => {
      const [r, g, b, a = 1] = colour.match(/[\d.]+/g).map(Number);
      return { r, g, b, a };
    };
    const over = (top, under) => ({
      r: top.r * top.a + under.r * (1 - top.a),
      g: top.g * top.a + under.g * (1 - top.a),
      b: top.b * top.a + under.b * (1 - top.a),
      a: 1,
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

test('the panel and the guidance can be read against a bright sky, and the panel can be closed', async ({
  page,
  server,
}) => {
  await page.setViewportSize({ width: 412, height: 838 });
  await openPage(page, server);
  await startCapturing(page);
  await shootACell(page);

  const readable = async (selector) => {
    expect(await contrastOverWhite(page.locator(selector).first()), selector).toBeGreaterThanOrEqual(4.5);
  };
  for (const selector of ['#guidance', '#aim-off', '#stage', '#panel-toggle']) {
    await readable(selector);
  }
  await page.locator('#panel-toggle').click();
  // On an upright phone the open panel reaches past the circle the line belongs to.
  await expectReadable(page.locator('#guidance'));
  await page.locator('#coverage-map .cell[data-state="covered"]').first().click();
  await expect(page.locator('#strip button')).toHaveCount(5, { timeout: 15000 });
  // The pick draws the strip again, so the colours are read once the new one is there.
  await page.locator('#strip button').nth(1).click();
  await expect(page.locator('#strip button').nth(1)).toHaveAttribute('aria-pressed', 'true');
  for (const selector of [
    '#panel-toggle',
    '#stage',
    '#review-heading',
    '#strip-heading',
    '#strip button[aria-pressed="false"]',
    '#strip button[aria-pressed="true"]',
    '#build-heading',
    '#build-button',
    '#build-status',
    '#diagnostics summary',
    '#licences',
  ]) {
    await readable(selector);
  }

  // The panel scrolls, and the button that closes it stays where it is.
  const licences = page.locator('#licences');
  await licences.scrollIntoViewIfNeeded();
  await expectReadable(licences);
  await expectReadable(page.locator('#panel-toggle'));
  await page.locator('#panel-toggle').click();
  await expect(licences).toBeHidden();
});
