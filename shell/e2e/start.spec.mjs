// The first screen, and what pressing its buttons costs.
import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import {
  captureOneCell, commitNewerDatabase, dist, expectReadable, serve,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

async function open(page, server) {
  await page.goto(server.appUrl);
  await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
}

/** How many cells the running session holds, asked of the core. */
const cellsDone = (page) => page.evaluate(async () => {
  const state = await window.sphanoramaCore.captureSession.coverage();
  return state.ok ? state.value.nodesSatisfied : -1;
});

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

test('starting over a stored capture asks first, and keeping it keeps it', async ({ page }) => {
  // A new capture empties the store that holds the last one's photos (ADR 0034), and there is no
  // other copy of them.
  await page.setViewportSize({ width: 915, height: 412 });
  const server = await serve();
  try {
    await open(page, server);
    // With nothing stored there is nothing to ask, which `captureOneCell` going straight to a
    // capture shows.
    await captureOneCell(page);

    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await expectReadable(page.locator('#resume'));
    await expectReadable(page.locator('#enable'));
    const gap = await page.evaluate(() => {
      const [a, b] = ['resume', 'enable'].map((id) => document.getElementById(id).getBoundingClientRect());
      return Math.max(b.left - a.right, b.top - a.bottom);
    });
    expect(gap).toBeGreaterThanOrEqual(16);

    // The second tap of a double one, which lands where the button that erases has just appeared.
    await page.evaluate(() => {
      document.getElementById('enable').click();
      document.getElementById('ask-go').click();
    });
    await expectReadable(page.locator('#ask-text'));
    await expect(page.locator('#ask-text')).toContainText(/erases/);
    await expect(page.locator('#ask-stay')).toBeFocused();
    // Nothing else can be pressed under the question, and nothing has been asked of the camera.
    await expect(page.locator('#resume')).toBeHidden();
    await expect(page.locator('#enable')).toBeHidden();
    expect(await page.evaluate(() => document.querySelector('video').srcObject)).toBeNull();

    await page.locator('#ask-stay').click();
    await expect(page.locator('#ask')).toBeHidden();
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await cellsDone(page)).toBe(1);

    // And the other answer does what it says.
    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await page.locator('#ask-go').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await expect(page.locator('#ask')).toHaveJSProperty('hidden', true);
    expect(await cellsDone(page)).toBe(0);
  } finally {
    await server.close();
  }
});

test('starting asks first when the page could not tell whether a capture is stored', async ({ page }) => {
  await page.addInitScript(() => {
    let held;
    Object.defineProperty(window, 'sphanoramaCore', {
      configurable: true,
      get: () => held,
      set: (core) => {
        core.project.list = async () => ({
          ok: false, status: { code: 'Internal', component: 'ProjectManager', detail: 'refused' },
        });
        held = core;
      },
    });
  });
  const server = await serve();
  try {
    await open(page, server);
    await page.locator('#enable').click();
    await expect(page.locator('#ask-text')).toContainText(/may be/);
    await page.locator('#ask-go').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
  } finally {
    await server.close();
  }
});

test('a second tab is told its capture will not be kept, before it starts one',
  async ({ page, context }) => {
  // Its photos go to a file of its own that no later page will read (ADR 0063).
  const server = await serve();
  try {
    await open(page, server);
    const second = await context.newPage();
    await open(second, server);

    await second.locator('#enable').click();
    await expectReadable(second.locator('#ask-text'));
    await expect(second.locator('#ask-text')).toContainText(/lost/);
    await expect(second.locator('#ask-text')).toContainText(/other tab/);
    expect(await second.evaluate(() => document.querySelector('video').srcObject)).toBeNull();
    await second.locator('#ask-go').click();
    await expect(second.locator('#stage')).toContainText('capturing', { timeout: 15000 });
  } finally {
    await server.close();
  }
});

for (const [how, lost] of [
  // A call came in between the camera opening and the capture starting.
  ['dies', /taken away/i],
  // The permission prompt was dismissed.
  ['refused', /permission/i],
]) test(`a resume that loses its camera (${how}) offers the resume again, and it works`, async ({ page }) => {
  const server = await serve();
  try {
    await open(page, server);
    await captureOneCell(page);

    // Only the first camera of the next load is lost.
    await page.addInitScript((failure) => {
      const real = navigator.mediaDevices.getUserMedia.bind(navigator.mediaDevices);
      let done = false;
      navigator.mediaDevices.getUserMedia = async (...args) => {
        if (!done && failure === 'refused') {
          done = true;
          throw Object.assign(new Error('Permission denied'), { name: 'NotAllowedError' });
        }
        const stream = await real(...args);
        if (!done) for (const track of stream.getTracks()) track.stop();
        done = true;
        return stream;
      };
    }, how);
    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText(lost, { timeout: 15000 });

    await expect(page.locator('#resume')).toBeVisible();
    await expect(page.locator('#resume')).toBeEnabled();
    // The other button still costs the capture, so it still asks.
    await page.locator('#enable').click();
    await expect(page.locator('#ask-text')).toContainText(/erases/);
    await page.locator('#ask-stay').click();

    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await cellsDone(page)).toBe(1);
  } finally {
    await server.close();
  }
});

test('a resume the core did not answer offers the resume again', async ({ page }) => {
  const server = await serve();
  try {
    await open(page, server);
    await captureOneCell(page);
    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.evaluate(() => {
      const session = window.sphanoramaCore.captureSession;
      const real = session.resume;
      session.resume = async () => { session.resume = real; throw new Error('no memory'); };
    });
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('could not start', { timeout: 15000 });
    await expect(page.locator('#resume')).toBeVisible();
    await page.locator('#resume').click();
    await expect(page.locator('#stage')).toContainText('resumed', { timeout: 15000 });
    expect(await cellsDone(page)).toBe(1);
  } finally {
    await server.close();
  }
});

test('each question waits before it can be answered, however soon after the last one', async ({ page }) => {
  // The wait is what keeps the second tap of a double one off the button that erases.
  const server = await serve();
  try {
    await open(page, server);
    await captureOneCell(page);
    await page.reload();
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });

    await page.clock.install();
    const press = (id) => page.evaluate((name) => document.getElementById(name).click(), id);
    await press('enable');
    await page.clock.runFor(450);
    await press('ask-stay');
    await press('enable');
    // Past the end of the first question's wait and inside the second one's.
    await page.clock.runFor(300);
    await expect(page.locator('#ask-go')).toBeDisabled();
    await page.clock.runFor(400);
    await expect(page.locator('#ask-go')).toBeEnabled();
  } finally {
    await server.close();
  }
});

test('a capture that will not be saved is asked about, and the panel says so while it is open',
  async ({ page }) => {
  const server = await serve();
  try {
    await commitNewerDatabase(page, server);
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('the saved projects did not load',
                                                       { timeout: 15000 });
    await expect(page.locator('#panel-toggle')).toHaveAttribute('aria-expanded', 'true');
    await expect(page.locator('#panel-toggle')).toContainText('not saving');
    await page.locator('#enable').click();
    await expectReadable(page.locator('#ask-text'));
    await expect(page.locator('#ask-text')).toContainText(/will be lost/);
  } finally {
    await server.close();
  }
});

test('a layer that lets presses through still counts as painted over', async ({ page }) => {
  // The rings, the horizon and the arrow are such layers, and `expectReadable` is what says that
  // none of them covers the text.
  const server = await serve();
  try {
    await open(page, server);
    await expectReadable(page.locator('#enable'));
    await page.evaluate(() => { document.getElementById('cell-layer').style.zIndex = '1'; });
    await expect(expectReadable(page.locator('#enable'))).rejects.toThrow(/"covered": true/);
  } finally {
    await server.close();
  }
});
