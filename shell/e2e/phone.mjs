// The tests' own `test`: every page it opens is a phone, held still, with a motion sensor that answers,
// and has the hooks below.
//
// Without this the machine is a laptop, which has a phone's sensor constructors and never sends a
// reading, and a capture is refused on it (ADR 0044). Chromium itself sends the attitude, once, to
// whoever starts listening. `sensors.spec.mjs` tests the laptop and so does not use this.
import { test as base, expect } from '@playwright/test';

// Between cells, so nothing is held or armed until a test aims.
const RESTING = { alpha: 17, beta: 112, gamma: 0 };

export { expect };

/**
 * Has the page put on `window` what the tests call it by, past its buttons: `sphanoramaCore`,
 * `sphanoramaHost`, `sphanoramaCapture` and `sphanoramaCameraCapabilities`. From the next load on, and
 * for every page where a context is given. A person's page has none of them.
 */
export const askForHooks = (pages) =>
  pages.addInitScript(() => {
    window.sphanoramaHooks = true;
  });

export const test = base.extend({
  // The browser and not the page, because a test that needs settings of its own makes its own context.
  browser: [
    async ({ browser }, use) => {
      const openContext = browser.newContext.bind(browser);
      browser.newContext = async (options) => {
        const context = await openContext(options);
        await askForHooks(context);
        // The tests turn the phone with events. The one that Chromium makes up has a gyroscope beside them,
        // which they would not move, and the page would listen to that.
        await context.addInitScript(() => delete window.RelativeOrientationSensor);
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
    },
    { scope: 'worker' },
  ],
});
