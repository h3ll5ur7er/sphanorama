import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { askForHooks } from './phone.mjs';
import {
  dist,
  openPage,
  reload,
  resume,
  serve,
  startCapturing,
  untilCapturing,
  untilGuided,
  untilSaved,
  viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

/**
 * Makes this page a phone held upright and still: Chromium sends the attitude, once, to whoever starts
 * listening. Without it the machine is a laptop, with every sensor constructor and never a reading.
 */
async function holdUpright(page) {
  const devtools = await page.context().newCDPSession(page);
  await devtools.send('DeviceOrientation.setDeviceOrientationOverride', { alpha: 0, beta: 90, gamma: 0 });
}

/** Puts the page away, or brings it back. */
const setHidden = (page, hidden) =>
  page.evaluate(
    (now) => {
      Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => now });
      document.dispatchEvent(new Event('visibilitychange'));
    },
    hidden ? 'hidden' : 'visible',
  );

/** Records everything the stage says of the capture, so that a test can tell that it never ran. */
async function watchStage(page) {
  await page.evaluate(() => {
    const { dataset } = document.getElementById('stage');
    window.__stageSaid = [dataset.session];
    new MutationObserver(() => window.__stageSaid.push(dataset.session)).observe(
      document.getElementById('stage'),
      { attributeFilter: ['data-session'] },
    );
  });
  return () => page.evaluate(() => window.__stageSaid);
}

/** The cells the core has planned, or -1 where no session was begun. */
const plannedCells = (page) =>
  page.evaluate(async () => {
    const plan = await window.sphanoramaCore.captureSession.getPlan();
    return plan.ok ? plan.value.nodes.length : -1;
  });

test('asks iOS for motion before it goes anywhere near the camera', async ({ browser }) => {
  // iOS takes the question only during a press, and waiting for the camera's answer ends the press. Asked
  // after it, an iPhone answers `motion unavailable` for ever and can never aim.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    window.__asked = [];
    // An iPhone has no Generic Sensor API. With that of Chromium in place, the question would never be
    // asked.
    delete window.RelativeOrientationSensor;
    delete window.AbsoluteOrientationSensor;
    const media = navigator.mediaDevices;
    const real = media.getUserMedia.bind(media);
    media.getUserMedia = (constraints) => {
      window.__asked.push('camera');
      return real(constraints);
    };
    // Recorded when it is called and not when it resolves: what iOS checks is whether the press was still
    // going on at the call.
    window.DeviceOrientationEvent.requestPermission = async () => {
      window.__asked.push('motion');
      return 'granted';
    };
    window.DeviceMotionEvent.requestPermission = async () => {
      window.__asked.push('rates');
      return 'granted';
    };
  });

  await holdUpright(page);
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);

    const asked = await page.evaluate(() => window.__asked);
    expect(asked).toContain('motion');
    expect(asked.indexOf('motion')).toBeLessThan(asked.indexOf('camera'));
  } finally {
    await server.close();
    await context.close();
  }
});

test('says why motion is unavailable rather than only that it is', async ({ browser }) => {
  // A declined question, a press that had ended and a device with no sensors need different answers from
  // whoever reads the row, and `unavailable` alone is the same for all three.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    // As iOS does when the call did not come from a press.
    delete window.RelativeOrientationSensor;
    delete window.AbsoluteOrientationSensor;
    window.DeviceOrientationEvent.requestPermission = async () => {
      throw new Error('requestPermission requires a user gesture');
    };
  });

  const server = await serve();
  try {
    await openPage(page, server);
    await page.locator('#enable').click();

    await expect(page.locator('#motion-state')).toContainText(/gesture/i, { timeout: 15000 });
  } finally {
    await server.close();
    await context.close();
  }
});

test('a laptop, with sensor constructors and no sensor, is told so and never seems to capture', async ({
  page,
}) => {
  // Every desktop browser has the constructors, so only a reading says that there is a sensor. A capture
  // begun without one would fold the panel away and wait for ever.
  const server = await serve();
  try {
    await askForHooks(page);
    await openPage(page, server);
    expect(
      await page.evaluate(() =>
        [
          'RelativeOrientationSensor',
          'AbsoluteOrientationSensor',
          'DeviceOrientationEvent',
          'DeviceMotionEvent',
        ].filter((name) => !(name in window)),
      ),
    ).toEqual([]);
    const said = await watchStage(page);
    await page.locator('#enable').click();

    const stage = page.locator('#stage');
    await expect(stage).toContainText(/needs motion sensors/i, { timeout: 15000 });
    await expect(page.locator('#motion-state')).toContainText(/no reading/i);
    expect(await said()).not.toContain('capturing');
    expect(await plannedCells(page)).toBe(-1);
  } finally {
    await server.close();
  }
});

test('a phone whose quaternion sensor works is read through that sensor', async ({ page }) => {
  const devtools = await page.context().newCDPSession(page);
  await devtools.send('Emulation.setSensorOverrideEnabled', { enabled: true, type: 'absolute-orientation' });
  const h = Math.SQRT1_2;
  await devtools.send('Emulation.setSensorOverrideReadings', {
    type: 'absolute-orientation',
    reading: { quaternion: { x: h, y: 0, z: 0, w: h } },
  });
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await expect(page.locator('#motion-state')).toContainText('AbsoluteOrientationSensor');
    await expect(page.locator('#orientation')).toContainText('el 0°');
  } finally {
    await server.close();
  }
});

/**
 * Makes this page a phone with a gyroscope and a compass, held upright, as Chromium's own sensors report
 * it. Answers how to turn what one of them reads this many degrees to the left.
 */
async function withBothSensors(page) {
  const devtools = await page.context().newCDPSession(page);
  const turn = (type, degrees) => {
    const [c, s] = [Math.cos((degrees * Math.PI) / 360), Math.sin((degrees * Math.PI) / 360)];
    const quaternion = { x: c * Math.SQRT1_2, y: s * Math.SQRT1_2, z: s * Math.SQRT1_2, w: c * Math.SQRT1_2 };
    return devtools.send('Emulation.setSensorOverrideReadings', { type, reading: { quaternion } });
  };
  for (const type of ['relative-orientation', 'absolute-orientation']) {
    await devtools.send('Emulation.setSensorOverrideEnabled', { enabled: true, type });
  }
  return turn;
}

test('a phone with a gyroscope and a compass takes north from the one and is read through the other', async ({
  page,
}) => {
  const turn = await withBothSensors(page);
  await turn('relative-orientation', 10);
  await turn('absolute-orientation', 50);
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await expect(page.locator('#motion-state')).toContainText('RelativeOrientationSensor');
    await expect(page.locator('#orientation')).toContainText('az 50°');
    // Bent by the radiator that the phone has just come near.
    await turn('relative-orientation', 30);
    await expect(page.locator('#orientation')).toContainText('az 70°');
    // Twice, since it counts only from a phone that is held still.
    await turn('absolute-orientation', 100);
    await page.waitForTimeout(300);
    await turn('absolute-orientation', 100.2);

    // Gone for a while, and back in the same place, where the gyroscope begins anew. What the compass says
    // there was noted before, so the capture faces as it did.
    const comeBack = async (leave) => {
      await page.waitForTimeout(300);
      await leave();
      await turn('relative-orientation', 200);
      await turn('absolute-orientation', 101);
    };
    await comeBack(() => setHidden(page, true));
    await setHidden(page, false);
    await untilCapturing(page);
    await expect(page.locator('#orientation')).toContainText('az 71°');
    await turn('relative-orientation', 220);
    await expect(page.locator('#orientation')).toContainText('az 91°');

    // And a page that was closed in between.
    await comeBack(async () => {
      await setHidden(page, true);
      await reload(page);
    });
    await resume(page);
    await expect(page.locator('#orientation')).toContainText('az 71°');
  } finally {
    await server.close();
  }
});

test('a capture faces as it did though its page was killed', async ({ page, context }) => {
  let turn = await withBothSensors(page);
  await turn('relative-orientation', 10);
  await turn('absolute-orientation', 50);
  await askForHooks(page);
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await viewfinderIsLive(page);
    // To the cell at 90 degrees, where the compass is out by thirty.
    await turn('relative-orientation', 50);
    await expect(page.locator('#orientation')).toContainText('az 90°');
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    // A hand that shakes a little, or the sensors fall silent and the burst is dropped.
    let shake = 0;
    await expect
      .poll(
        async () => {
          shake = shake === 0 ? 0.2 : 0;
          await turn('relative-orientation', 50 + shake);
          await turn('absolute-orientation', 120 + shake);
          return page.locator('#guidance').getAttribute('data-action');
        },
        { intervals: [50], timeout: 15000 },
      )
      .toMatch(/^(CellDone|AlreadyCaptured)$/);
    await untilSaved(page);
    // The answer comes before the process is gone, and a page opened in between can be left waiting for the
    // service worker that dies with it.
    const died = page.waitForEvent('crash');
    await page.goto('chrome://crash').catch(() => {});
    await died;

    const again = await context.newPage();
    turn = await withBothSensors(again);
    await turn('relative-orientation', 200);
    await turn('absolute-orientation', 120);
    await openPage(again, server);
    await resume(again);
    await expect(again.locator('#orientation')).toContainText('az 90°');
  } finally {
    await server.close();
  }
});

test('Chrome is asked for motion during the press, and a no is explained', async ({ browser }) => {
  // Chrome asks for the motion sensors as iOS does. This is its own answer, not a stand-in's: headless
  // refuses whatever a context does not grant.
  const context = await browser.newContext({ permissions: [] });
  const page = await context.newPage();
  await page.addInitScript(() => {
    window.__asked = [];
    for (const [name, event] of [
      ['motion', window.DeviceOrientationEvent],
      ['rates', window.DeviceMotionEvent],
    ]) {
      const real = event.requestPermission.bind(event);
      event.requestPermission = () => {
        window.__asked.push([name, navigator.userActivation.isActive]);
        return real();
      };
    }
    const media = navigator.mediaDevices;
    const open = media.getUserMedia.bind(media);
    media.getUserMedia = (constraints) => {
      window.__asked.push(['camera', navigator.userActivation.isActive]);
      return open(constraints);
    };
  });
  const server = await serve();
  try {
    await openPage(page, server);
    const said = await watchStage(page);
    await page.locator('#enable').click();

    const stage = page.locator('#stage');
    await expect(stage).toContainText(/permission/i, { timeout: 15000 });
    await expect(stage).toContainText(/site.s settings/i);
    await expect(page.locator('#motion-state')).toContainText(/permission denied/i);
    expect(await said()).not.toContain('capturing');

    const asked = await page.evaluate(() => window.__asked);
    expect(asked.slice(0, 2)).toEqual(
      expect.arrayContaining([
        ['motion', true],
        ['rates', true],
      ]),
    );
  } finally {
    await server.close();
    await context.close();
  }
});

test('an orientation event moves the pose through the sensor port', async ({ page }) => {
  // The pull path end to end: from a browser event, through the adapter's buffer, the host and the core's
  // `Drain`, to the pose. A drain that is silently empty leaves guidance on whichever cell it began with,
  // so what is asserted is that the cell changes.
  await holdUpright(page);
  // The upright phone that Chromium makes up has a gyroscope too, which the events below would not turn.
  await page.addInitScript(() => delete window.RelativeOrientationSensor);
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await untilGuided(page, /./);
    // `AbsoluteOrientationSensor` is there and does not start, for want of a compass, so this is the
    // adapter's fallback.
    await expect(page.locator('#motion-state')).toContainText('DeviceOrientation');

    const before = await page.locator('#guidance').getAttribute('data-cell');

    // Straight up. Whatever cell the phone starts on, it is not the zenith.
    await page.evaluate(() => {
      window.dispatchEvent(
        new DeviceOrientationEvent('deviceorientation', {
          alpha: 0,
          beta: 180,
          gamma: 0,
        }),
      );
    });

    await expect(page.locator('#guidance')).not.toHaveAttribute('data-cell', before, { timeout: 15000 });
    // The row in Diagnostics follows, in the angles that the plan is written in.
    await expect(page.locator('#orientation')).toContainText('el 90°');
  } finally {
    await server.close();
  }
});

test('the horizon rolls in place instead of swinging across the screen', async ({ page }) => {
  // The client writes `rotate(deg 50 50)`, and the stylesheet must not add a centre of its own: the horizon
  // would sail across the viewfinder on an arc, and no test without a layout could see it.
  const server = await serve();
  try {
    await openPage(page, server);

    const hubs = await page.evaluate(async () => {
      const group = document.getElementById('horizon-group');
      const hub = group.querySelector('circle');
      const settle = () => new Promise((done) => setTimeout(done, 200));
      const centres = [];
      // Past the transition each time, or what is read is where the middle was.
      for (const deg of [0, -45, 45, 135, -170]) {
        group.setAttribute('transform', `rotate(${deg} 50 50)`);
        await settle();
        const box = hub.getBoundingClientRect();
        centres.push([box.x + box.width / 2, box.y + box.height / 2]);
      }
      return centres;
    });

    const [origin] = hubs;
    for (const [x, y] of hubs) {
      expect(Math.hypot(x - origin[0], y - origin[1])).toBeLessThan(1);
    }
  } finally {
    await server.close();
  }
});

test('a sensor that dies mid-session says so instead of going quiet', async ({ browser }) => {
  // Seen on a phone: motion simply stopped, with nothing on screen to say why. The fallback can fail
  // too, with no caller left to return the failure to.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    window.AbsoluteOrientationSensor = class {
      constructor() {
        this.quaternion = [Math.SQRT1_2, 0, 0, Math.SQRT1_2];
        this.timestamp = 1;
        this.listeners = {};
        window.__loseSensor = () => this.listeners.error();
      }
      addEventListener(type, callback) {
        this.listeners[type] = callback;
      }
      start() {
        setTimeout(() => this.listeners.reading(), 0);
      }
      stop() {}
    };
    // Nowhere to fall back to, which is what turns a handover into a dead session.
    delete window.DeviceOrientationEvent;
  });
  const server = await serve();
  try {
    await openPage(page, server);
    await startCapturing(page);
    await page.evaluate(() => window.__loseSensor());

    // The reason the fallback could not take over, on the line that already carries the source.
    await expect(page.locator('#motion-state')).toContainText(/orientation events/i, {
      timeout: 15000,
    });
  } finally {
    await server.close();
    await context.close();
  }
});

test('a phone with no motion sensors is told what is required and what is missing', async ({ browser }) => {
  // The message is the whole deliverable (ADR 0044). It has to say that motion is required, that this
  // browser has none, and what is worth trying, because somebody who said no can still change that.
  const context = await browser.newContext();
  const page = await context.newPage();
  await askForHooks(page);
  await page.addInitScript(() => {
    // All of them, since with any but the last the phone still has a sensor.
    delete window.RelativeOrientationSensor;
    delete window.AbsoluteOrientationSensor;
    delete window.DeviceOrientationEvent;
    delete window.DeviceMotionEvent;
    // Counted, because the page asks for the camera itself, before the core can refuse (ADR 0044).
    window.__cameraAsked = 0;
    const media = navigator.mediaDevices;
    const real = media.getUserMedia.bind(media);
    media.getUserMedia = (constraints) => {
      window.__cameraAsked += 1;
      return real(constraints);
    };
  });
  const server = await serve();
  try {
    await openPage(page, server);
    await page.locator('#enable').click();

    // Unavailable, and why.
    await expect(page.locator('#motion-state')).toContainText('unavailable');
    await expect(page.locator('#motion-state')).toContainText(/no motion sensors/i);

    // And the sentence that a person reads. Each thing it has to say on its own, so that none is lost.
    const stage = page.locator('#stage');
    await expect(stage).toContainText(/motion sensors/i, { timeout: 15000 });
    await expect(stage).toContainText(/needs/i);
    await expect(stage).toContainText(/site.s settings/i);
    // Not the status code and not the component's own words.
    await expect(stage).not.toContainText('SensorUnavailable');
    // And no session behind it, on the page or in the core.
    await expect(stage).not.toHaveAttribute('data-session', 'capturing');
    expect(await plannedCells(page)).toBe(-1);

    // And the camera was never asked for: nobody has to answer a question on the way to being told that
    // they cannot capture (ADR 0044).
    expect(await page.evaluate(() => window.__cameraAsked)).toBe(0);

    // And nothing is left to press, because no press changes the answer. Only `#enable` can tell here: with
    // no stored capture the other two are hidden anyway.
    await expect(page.locator('#enable')).toBeHidden();
  } finally {
    await server.close();
    await context.close();
  }
});
