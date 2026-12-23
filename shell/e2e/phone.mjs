// The tests' own `test`: every page it opens is a phone, held still, with a motion sensor that answers.
//
// Without this the machine is a laptop, which has a phone's sensor constructors and never sends a
// reading, and a capture is refused on it (ADR 0044). Chromium itself sends the attitude, once, to
// whoever starts listening. `sensors.spec.mjs` tests the laptop and so does not use this.
import { test as base, expect } from '@playwright/test';

// Between cells, so nothing is held or armed until a test aims.
const RESTING = { alpha: 17, beta: 112, gamma: 0 };

export { expect };

export const test = base.extend({
  // The browser and not the page, because a test that needs settings of its own makes its own context.
  browser: [async ({ browser }, use) => {
    const openContext = browser.newContext.bind(browser);
    browser.newContext = async (options) => {
      const context = await openContext(options);
      const openPage = context.newPage.bind(context);
      context.newPage = async () => {
        const page = await openPage();
        const devtools = await context.newCDPSession(page);
        await devtools.send('DeviceOrientation.setDeviceOrientationOverride', RESTING);
        return page;
      };
      return context;
    };
    await use(browser);
    browser.newContext = openContext;
  }, { scope: 'worker' }],
});
