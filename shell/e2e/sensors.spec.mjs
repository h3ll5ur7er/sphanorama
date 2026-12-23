import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { dist, serve } from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

/**
 * Makes this page a phone held upright and still: Chromium sends the attitude, once, to whoever starts
 * listening. Without it the machine is a laptop, with every sensor constructor and never a reading.
 */
async function holdUpright(page) {
  const devtools = await page.context().newCDPSession(page);
  await devtools.send('DeviceOrientation.setDeviceOrientationOverride', { alpha: 0, beta: 90, gamma: 0 });
}

/** Records every line the stage shows, so a test can say that a word never appeared on it. */
async function watchStage(page) {
  await page.evaluate(() => {
    const stage = document.getElementById('stage');
    window.__stageSaid = [stage.textContent];
    new MutationObserver(() => window.__stageSaid.push(stage.textContent))
      .observe(stage, { childList: true, characterData: true, subtree: true });
  });
  return () => page.evaluate(() => window.__stageSaid);
}

/** The cells the core has planned, or -1 where no session was begun. */
const plannedCells = (page) => page.evaluate(async () => {
  const plan = await window.sphanoramaCore.captureSession.getPlan();
  return plan.ok ? plan.value.nodes.length : -1;
});

test('asks iOS for motion before it goes anywhere near the camera', async ({ browser }) => {
  // Reported from an iPhone: `motion unavailable`, in every orientation, forever. iOS grants
  // DeviceOrientationEvent only during a transient user activation, and awaiting a permission
  // prompt spends it — so a motion request made after `getUserMedia` is refused unread, and the
  // phone can never aim itself. The adapter was already careful not to spend the activation
  // between its own two requests; the activation was gone before it was called at all.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    window.__asked = [];
    // An iPhone has no Generic Sensor API, which is the whole reason it reaches the gated
    // orientation event at all. Leaving Chromium's in place would take the ungated path and test
    // nothing about iOS.
    delete window.AbsoluteOrientationSensor;
    const media = navigator.mediaDevices;
    const real = media.getUserMedia.bind(media);
    media.getUserMedia = (constraints) => {
      window.__asked.push('camera');
      return real(constraints);
    };
    // The iOS gate, which Chromium does not have. Recording when it is *called* rather than when
    // it resolves is the whole point: what iOS checks is whether the gesture was still live at
    // the moment of the call.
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
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });

    const asked = await page.evaluate(() => window.__asked);
    expect(asked).toContain('motion');
    expect(asked.indexOf('motion')).toBeLessThan(asked.indexOf('camera'));
  } finally {
    await server.close();
    await context.close();
  }
});

test('says why motion is unavailable rather than only that it is', async ({ browser }) => {
  // One word for every cause is what made the iPhone reading unreadable: a declined grant, a
  // gesture that had expired and a device with no sensors all printed `unavailable`, and the
  // status that told them apart was thrown away at this line. The `locks` row learned this
  // lesson already (ADR 0022).
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    // No Generic Sensor API, and a gate that rejects rather than declines — which is what iOS
    // does when the call did not follow a user gesture. `start` fails outright here, and that is
    // the path that had only one word for every cause.
    delete window.AbsoluteOrientationSensor;
    window.DeviceOrientationEvent.requestPermission = async () => {
      throw new Error('requestPermission requires a user gesture');
    };
  });

  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();

    await expect(page.locator('#motion-state')).toContainText(/gesture/i, { timeout: 15000 });
  } finally {
    await server.close();
    await context.close();
  }
});

test('a laptop, with sensor constructors and no sensor, is told so and never seems to capture',
  async ({ page }) => {
  // Every desktop browser has the constructors, so only a reading says that there is a sensor. A capture
  // begun without one would fold the panel away and wait for ever.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    expect(await page.evaluate(() => [
      'AbsoluteOrientationSensor', 'DeviceOrientationEvent', 'DeviceMotionEvent',
    ].filter((name) => !(name in window)))).toEqual([]);
    const said = await watchStage(page);
    await page.locator('#enable').click();

    const stage = page.locator('#stage');
    await expect(stage).toContainText(/needs motion sensors/i, { timeout: 15000 });
    await expect(page.locator('#motion-state')).toContainText(/no reading/i);
    expect((await said()).filter((line) => /capturing/.test(line))).toEqual([]);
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
    type: 'absolute-orientation', reading: { quaternion: { x: h, y: 0, z: 0, w: h } },
  });
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await expect(page.locator('#motion-state')).toContainText('AbsoluteOrientationSensor');
    await expect(page.locator('#orientation')).toContainText('el 0°');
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
      ['motion', window.DeviceOrientationEvent], ['rates', window.DeviceMotionEvent],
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
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    const said = await watchStage(page);
    await page.locator('#enable').click();

    const stage = page.locator('#stage');
    await expect(stage).toContainText(/permission/i, { timeout: 15000 });
    await expect(stage).toContainText(/settings/i);
    await expect(page.locator('#motion-state')).toContainText(/permission denied/i);
    expect((await said()).filter((line) => /capturing/.test(line))).toEqual([]);

    const asked = await page.evaluate(() => window.__asked);
    expect(asked.slice(0, 2)).toEqual(expect.arrayContaining([['motion', true], ['rates', true]]));
  } finally {
    await server.close();
    await context.close();
  }
});

test('an orientation event moves the pose through the sensor port', async ({ page }) => {
  // The pull path end to end: a browser event lands in the adapter's buffer, the client hands it
  // to the host, IMotionSensorAccess::Drain reads it out of the heap as flat doubles, and
  // PoseEngine folds it in. A silently empty drain would leave guidance sitting on whatever cell
  // the identity orientation happens to be nearest, which is why the assertion is that the target
  // cell *changes* rather than that guidance merely exists.
  await holdUpright(page);
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#guidance')).toContainText(/cell \d+/, { timeout: 15000 });
    // AbsoluteOrientationSensor exists in this browser and refuses to start, having no gyroscope
    // behind it, so this is the adapter's fallback on a real engine.
    await expect(page.locator('#motion-state')).toContainText('DeviceOrientation');

    const before = await page.locator('#guidance').textContent();

    // Straight up. Whatever cell the phone starts on, it is not the zenith.
    await page.evaluate(() => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', {
        alpha: 0, beta: 180, gamma: 0,
      }));
    });

    await expect(page.locator('#guidance')).not.toHaveText(before, { timeout: 15000 });
    // And the orientation readout followed the same samples, in the frame the plan is written in
    // rather than the triple the browser reported.
    await expect(page.locator('#orientation')).toContainText('el 90°');
  } finally {
    await server.close();
  }
});

test('the horizon rolls in place instead of swinging across the screen', async ({ page }) => {
  // A geometry contract between index.html and capture.css, and one that only a browser can
  // check: the client writes `rotate(deg 50 50)`, so the hub of the horizon group sits on the
  // centre of the reticle at every roll. Getting this wrong does not look like a rotation bug --
  // the marker sails across the viewfinder on an arc -- and nothing below the DOM can see it.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });

    const hubs = await page.evaluate(async () => {
      const group = document.getElementById('horizon-group');
      const hub = group.querySelector('circle');
      const settle = () => new Promise((done) => setTimeout(done, 200));
      const centres = [];
      // Past the transition each time: read straight after the write and the answer is where the
      // hub still is, not where it is going, and the test would pass on any transform at all.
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
      addEventListener(type, callback) { this.listeners[type] = callback; }
      start() { setTimeout(() => this.listeners.reading(), 0); }
      stop() {}
    };
    // Nowhere to fall back to, which is what turns a handover into a dead session.
    delete window.DeviceOrientationEvent;
  });
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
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

test('a phone with no motion sensors is told what is required and what is missing',
  async ({ browser }) => {
  // Declining motion on iOS lands here, and so does any desktop without sensors. This test used
  // to be called `a phone with no motion sensors still captures` and asserted the opposite: the
  // core treated the device as a supported configuration, the pose went vision-only, and the page
  // started a session that said "capturing without motion — 32 cells planned, aim by hand".
  //
  // It did capture. What it produced was a folder of pictures with a plan's worth of guessed
  // labels: nothing anywhere verified that a cell's frames came from that cell's direction, and
  // the failure was invisible until a build stage this repo does not have yet. ADR 0044 refuses
  // it instead, and the message is the whole deliverable — it has to say that motion is required,
  // that this browser reports none, and the one thing worth trying, because for a user who
  // declined the prompt this is a choice they can unmake and nothing else on the page says so.
  const context = await browser.newContext();
  const page = await context.newPage();
  await page.addInitScript(() => {
    // All three, because `detect()` reads all three: `DeviceMotionEvent` with either orientation
    // source is `GyroAccel`, either orientation source alone is `OrientationOnly`, and only the
    // absence of every one of them is `None`. Leaving one behind would test a phone that still
    // has a sensor.
    delete window.AbsoluteOrientationSensor;
    delete window.DeviceOrientationEvent;
    delete window.DeviceMotionEvent;
    // Counted, because the order these two questions are asked in is half of ADR 0044. The core
    // refuses before it opens a camera of its own — but the core's camera is this page's, already
    // opened, so the ordering that reaches a person is this one.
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
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();

    // Unavailable *and why*, which for this device is the honest answer that it has none. The
    // exact-text assertion this replaced was pinning the very thing that made an iPhone reading
    // unreadable: one word for a declined grant, an expired gesture and a phone with no sensors.
    await expect(page.locator('#motion-state')).toContainText('unavailable');
    await expect(page.locator('#motion-state')).toContainText(/no motion sensors/i);

    // And the sentence a person reads, on the line every other failure is reported on. Three
    // claims, asserted separately so a message that quietly loses one of them fails here.
    const stage = page.locator('#stage');
    await expect(stage).toContainText(/motion sensors/i, { timeout: 15000 });
    await expect(stage).toContainText(/needs/i);
    await expect(stage).toContainText(/settings/i);
    // Not the status code and not the component's own words.
    await expect(stage).not.toContainText('SensorUnavailable');
    // And no session behind it. Both halves: the word `beginSession` writes when one started, and
    // the plan the core would be holding if one had.
    await expect(stage).not.toContainText('capturing');
    // `-1` for "refused", not `0`: a plan with no cells and no plan at all are different answers,
    // and only one of them is what a refused session leaves behind. The sibling assertion in
    // `a camera that dies while the page is still enabling...` uses the same sentinel for the
    // same reason.
    expect(await plannedCells(page)).toBe(-1);

    // And the camera was never asked for. A user who cannot capture must not be made to answer a
    // permission prompt on the way to being told so, which is the ordering ADR 0044 exists to get
    // right and the one the page — not the core — is the only place that can honour: `enable`
    // calls `getUserMedia` before the core is reached at all.
    expect(await page.evaluate(() => window.__cameraAsked)).toBe(0);

    // And nothing left to press. The offer goes rather than going grey: no press changes the
    // answer, and a live control under a sentence that says to change a setting and reload is the
    // same two-dead-buttons failure the resume path was fixed for one commit earlier.
    //
    // Only `#enable` is asserted here, and that is the point of the restraint. This page has no
    // stored capture, so `#resume` and `#new-capture` ship hidden and would pass a `toBeHidden`
    // whatever the code did — a reviewer showed that reverting `resumeButton.hidden` left those
    // two green. The resume offer is asserted where it can be false, in
    // `a stored capture is offered back and then withdrawn...` below.
    await expect(page.locator('#enable')).toBeHidden();
  } finally {
    await server.close();
    await context.close();
  }
});
