import { test, expect } from '@playwright/test';
import { existsSync } from 'node:fs';

import { quaternionFromDeviceOrientation } from '../src/access/orientation.ts';
import {
  aimAtACell, deviceOrientationLookingAt, dist, expectReadable, serve, viewfinderIsLive,
} from './support.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

test('enabling plans a sphere sized from the camera and guides toward a cell', async ({ page }) => {
  // The whole capture chain in one go: the page opens a camera and tells the host, the core reads
  // it through a synchronous port, the planner tessellates for it, and the sensor loop comes back
  // with a target cell. Chromium's fake camera supplies the resolution; the field of view is the
  // documented assumption in capture-host.ts, not a measurement.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();

    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    // Guidance only appears once onMotion has answered, so this also proves the loop runs.
    await expect(page.locator('#guidance')).toContainText(/cell \d+/, { timeout: 15000 });

    const plan = await page.evaluate(async () => {
      const got = await window.sphanoramaCore.captureSession.getPlan();
      return got.ok ? got.value : null;
    });
    expect(plan).not.toBeNull();
    // A tessellation, not a placeholder: rings from pole to pole, denser around the equator.
    expect(plan.nodes.length).toBeGreaterThan(8);
    expect(plan.spec.horizontalFovDeg).toBeGreaterThan(0);
    expect(new Set(plan.nodes.map((n) => n.ringIndex)).size).toBeGreaterThan(2);
  } finally {
    await server.close();
  }
});

test('every cell of the plan can be aimed at, not just the one a test happens to pick',
  async ({ page }) => {
  // The helper the whole suite aims with, checked against the plan it will be asked for rather
  // than against the one cell a given test reaches. `aimAtACell` verifies its own round trip and
  // fails loudly, but only for the cell it picked — and it picks the first uncaptured one, which
  // on this tessellation is a pole. A reviewer found the horizon ring degenerate: elevation zero
  // is exactly the gimbal-lock singularity of the Z-X'-Y'' decomposition, so cells 13-19 threw
  // their azimuth away and would have failed the guard as an opaque fifteen-second timeout in
  // whichever test first reached one.
  //
  // Nothing about the app is under test here. It is the arithmetic the tests are written on, and
  // a harness that is wrong for a seventh of the sphere is one that decides what the suite is
  // able to check.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });

    const nodes = await page.evaluate(async () => {
      const plan = await window.sphanoramaCore.captureSession.getPlan();
      return plan.ok ? plan.value.nodes.map((n) => n.targetOrientation) : [];
    });
    expect(nodes.length).toBeGreaterThan(8);

    // And that the plan still puts a cell *at* the singularity, which is what makes this test about
    // anything. The rings engine always lays a ring on the horizon, and `beta = 90°` is exactly
    // that ring — but the test never said so, so a tessellation that stopped doing it (the
    // strategy enum already names `Geodesic`) would leave this sweeping cells that were never in
    // danger and reporting nothing.
    const betas = nodes.map((target) => deviceOrientationLookingAt(target).beta);
    expect(betas.some((beta) => Math.abs(beta - 90) < 0.001),
      `no cell of this plan sits at the gimbal-lock singularity; betas: ${betas.map((b) => b.toFixed(1)).join(', ')}`).toBe(true);

    const off = [];
    for (const [index, target] of nodes.entries()) {
      const { alpha, beta, gamma } = deviceOrientationLookingAt(target);
      const round = quaternionFromDeviceOrientation(alpha, beta, gamma, 0);
      const dot = Math.abs(round.w * target.w + round.x * target.x
        + round.y * target.y + round.z * target.z);
      if (dot < 0.9999) off.push(`${index} (|dot| ${dot.toFixed(4)}, beta ${beta.toFixed(1)})`);
    }
    expect(off, `cells the aim helper cannot reach: ${off.join(', ')}`).toEqual([]);
  } finally {
    await server.close();
  }
});

test('the coverage map shows the whole plan before anything is captured', async ({ page }) => {
  // A coverage map is most useful before a capture, not after: it is what tells you where to
  // point. Drawing it only when a cell completes — which is the only moment coverage *changes* —
  // means the panel is empty at exactly the moment it is worth reading, and the first thing it
  // ever shows is one cell filled in a field of nothing.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });

    // The panel folds itself away when a capture starts, so the picture is not covered while the
    // user is aiming. Reading what is inside it means opening it, which is what a person does.
    await page.locator('#panel-toggle').click();
    const cells = page.locator('#coverage-map .cell');
    await expect.poll(async () => cells.count(), { timeout: 15000 }).toBeGreaterThan(8);

    const planned = await page.evaluate(async () => {
      const got = await window.sphanoramaCore.captureSession.getPlan();
      return got.ok ? got.value.nodes.length : 0;
    });
    expect(await cells.count()).toBe(planned);
    // Every one of them a hole, because nothing has been captured yet — a map that opened with
    // cells already filled would be describing a capture that never happened.
    expect(await page.locator('#coverage-map .cell[data-state="hole"]').count()).toBe(planned);
  } finally {
    await server.close();
  }
});

test('the cell straight ahead can actually be clicked', async ({ page }) => {
  // The map draws a dashed guide down its centre, and the centre is where the straight-ahead cell
  // sits. Both it and the dots are absolutely positioned with no z-index, so the guide — a
  // generated box, painted after its siblings — is on top of the one dot a user is most likely to
  // reach for first. A decoration that eats the click is invisible in a unit test, because there
  // is no layout there to overlap: this needs a real browser hit-test, which is what a click is.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });

    await page.locator('#panel-toggle').click();
    const ahead = page.locator('#coverage-map .cell[style*="left: 50%"]').first();
    await expect(ahead).toBeVisible({ timeout: 15000 });
    // Playwright clicks the element's centre and refuses to click through something else, so an
    // intercepting guide fails here rather than being clicked instead of the dot.
    await ahead.click({ timeout: 5000 });

    // Nothing has been captured, so the strip says so — the assertion is that the click arrived
    // at the button at all.
    await expect(page.locator('#strip-heading')).toContainText(/nothing captured/i);

    // And the guide says outright that it is not interactive, rather than being harmless by
    // accident. It is currently a zero-width box with a one-pixel border, and that is the only
    // reason the dot wins the hit test today: give the guide a width to make it easier to see and
    // the click it swallows would be the one on the cell a capture starts from.
    const interactive = await page.evaluate(() => getComputedStyle(
      document.querySelector('#coverage-map'), '::after').pointerEvents);
    expect(interactive).toBe('none');
  } finally {
    await server.close();
  }
});

test('the cells you can see are marked in the viewfinder', async ({ page }) => {
  // The overlay end to end: the plan the core built, projected through the attitude the sensor
  // reported, into elements on the page. planOverlay's own tests cover which rings should exist
  // and where; what they cannot see is whether any of it reaches the DOM, which is the half that
  // has to survive a build.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });

    // The adapter hands over to the event because AbsoluteOrientationSensor refuses to start in
    // this browser; waiting for that is what makes the dispatch below land somewhere.
    await expect(page.locator('#motion-state')).toContainText('DeviceOrientation', {
      timeout: 15000,
    });
    // Level and facing forward, which is where the plan puts a whole ring of cells.
    await page.evaluate(() => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', {
        alpha: 0, beta: 90, gamma: 0,
      }));
    });

    const rings = page.locator('#cell-layer .cell-ring:not([hidden])');
    await expect.poll(async () => rings.count(), { timeout: 15000 }).toBeGreaterThan(0);

    // Positioned as a fraction of the viewfinder, not left at the corner.
    const placed = await rings.first().evaluate((ring) => ({
      left: ring.style.left, top: ring.style.top,
    }));
    expect(placed.left).toMatch(/%$/);
    expect(placed.top).toMatch(/%$/);

    // And a fraction of the picture means a fraction of the *picture*. The layer used to stop
    // where the panel began, which squeezed the whole field of view into the strip above it: the
    // cell you were aiming at drew a third of a screen clear of the reticle sitting on it. What
    // the video occupies is what the markers are measured against, and nothing else is.
    const boxes = await page.evaluate(() => {
      const layer = document.querySelector('#cell-layer').getBoundingClientRect();
      const video = document.querySelector('#viewfinder').getBoundingClientRect();
      return { layer: [layer.left, layer.top, layer.width, layer.height],
               video: [video.left, video.top, video.width, video.height] };
    });
    expect(boxes.layer.map(Math.round)).toEqual(boxes.video.map(Math.round));
  } finally {
    await server.close();
  }
});

test('the off-screen arrow is not on screen when there is nothing to point at', async ({ page }) => {
  // The arrow is raised only when the target cell is *out of the picture*, and against a real
  // tessellation a level phone always has a cell in view — so on a fresh capture it should never
  // appear. It appeared always.
  //
  // `#target-arrow { display: grid }` is an author rule and the UA sheet's `[hidden] { display:
  // none }` is a lower origin, so `arrow.hidden = true` changed nothing that could be seen. And
  // because the painter also stops *updating* the arrow when there is no target to point at, what
  // stayed on screen was its last bearing and last distance, unchanging. That is the device report
  // — "the arrow only moves while I am pointing the phone down" — from the other side: it was
  // frozen the rest of the time, not absent.
  //
  // In the browser rather than in a unit test because the defect is a cascade one: the markup and
  // the class both say `hidden`, and only a real stylesheet in a real engine disagrees.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });

    // Before a capture even starts there is no target, so nothing to point at.
    await expect(page.locator('#target-arrow')).toBeHidden();

    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await expect(page.locator('#motion-state')).toContainText('DeviceOrientation', {
      timeout: 15000,
    });

    const turn = async (alpha, beta = 90) => {
      await page.evaluate(([a, b]) => {
        window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', {
          alpha: a, beta: b, gamma: 0,
        }));
      }, [alpha, beta]);
      await page.evaluate(() => new Promise((done) => requestAnimationFrame(() => done())));
    };

    for (let alpha = 0; alpha < 360; alpha += 15) {
      await turn(alpha);
      await expect(page.locator('#target-arrow'), `alpha ${alpha}`).toBeHidden();
    }

    // And it has to be able to appear, or `display: none` on the element unconditionally — the
    // feature deleted — would pass everything above. It did: a reviewer put that exact sabotage in
    // and the whole suite stayed green, because on a fresh capture the target is always on screen
    // and the arrow is correctly raised at none of 2664 attitudes.
    //
    // Capturing a cell is what creates the state: guidance then sends the user to a cell that is
    // still missing, and from where the capture was taken that cell is out of the picture.
    //
    // Level and facing forward, named rather than left wherever the sweep above finished, so the
    // assertion below is about a stated attitude instead of the loop's last value.
    const home = 0;
    await turn(home);
    // Through the hook rather than by pressing `#capture`, which ADR 0043 took away where there is
    // an aim: the dwell fires every burst now, and the button that remains is hidden and disabled
    // except on a device that cannot aim at all. Waiting for it to be enabled waited for ever.
    await expect(page.locator('#cell-layer .cell-ring:not([hidden])'))
      .toHaveCount(1, { timeout: 15000 });
    // The premise this test rests on, named rather than assumed: from here exactly one cell is in
    // view, so capturing it puts *every* remaining hole off screen and the arrow's condition is
    // met by construction. A runner reporting a different field of view would see two, and the
    // assertion below would then fail accusing the arrow of a defect that was really geometry.
    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, { timeout: 15000 });

    // And the cell that was just shot is drawn as captured. The one ring in view is it, so this is
    // an assertion about a known cell rather than about whichever ring happened to be first.
    //
    // Read as a computed colour in a real browser, because the whole feature is a cascade: the
    // page's own rules and the UA's compete, and this PR's other defect was a UA rule losing to a
    // `display: grid` one selector away. `painter.test.ts` pins the attribute reaching the DOM
    // under happy-dom, which has no cascade to get wrong — so deleting both stylesheet rules left
    // the entire gate green and a captured cell pixel-identical to a hole.
    // Polled, because the `data-captured="true"` this selects on is written by `refreshCoverage`'s
    // answer — a worker round trip that starts on the `CellDone` tick and lands whenever it lands.
    // Read once, a loss reads as a CSS failure in the only cascade assertion the gate has.
    await expect(page.locator('#cell-layer .cell-ring[data-captured="true"]:not([hidden])'))
      .toHaveCount(1, { timeout: 15000 });
    const ringColours = await page.evaluate(() => {
      // `:not([hidden])` because a ring that has left the view keeps its element and its
      // attributes: without it this could be satisfied by a stale hidden ring rather than by the
      // one on screen, which is the only assertion in the suite that a captured cell *looks*
      // captured.
      const ring = document.querySelector('#cell-layer .cell-ring[data-captured="true"]:not([hidden])');
      if (ring === null) return null;
      return {
        fill: getComputedStyle(ring.querySelector('.ring-fill')).stroke,
        track: getComputedStyle(ring.querySelector('.ring-track')).stroke,
      };
    });
    // `--captured`, not `--accent`. Stated as the literal colours because that is what a person
    // looking at the screen is comparing, and because a test that read the custom property back
    // would pass against a rule that never applied.
    expect(ringColours).toEqual({ fill: 'rgb(142, 224, 106)', track: 'rgb(142, 224, 106)' });

    // **And the arrow's other half is gone from this test, deliberately.**
    //
    // It used to assert here that the arrow *can* appear, on a premise it stated out loud:
    // capturing the cell you are on sends guidance to a cell that is still missing, and from here
    // that cell is out of the picture. ADR 0041 deleted exactly that — guidance now names the cell
    // the camera is *inside*, captured or not — so the target never leaves the screen and
    // `planOverlay`'s condition (`isTarget && !seen.onScreen && !captured`) is not met.
    //
    // Measured over 247 attitudes covering the whole sphere, at three arrangements — fresh, after
    // capturing the cell in view, and after capturing a neighbourhood: the arrow is raised at none
    // of them. Whether it should point at `targetNode` at all, or at the nearest *hole*, is a
    // question about the feature rather than about this test, and it has an issue of its own.
    //
    // What stays is the half that pins the defect this test was written for: the cascade. The
    // markup and the class both said `hidden` and only a real stylesheet in a real engine
    // disagreed, and every assertion above still fails without `#target-arrow[hidden] { display:
    // none; }`.
    await turn(home);
    await expect(page.locator('#target-arrow')).toBeHidden();
  } finally {
    await server.close();
  }
});

test('the ring fills when its cell finishes, without waiting for another sample', async ({ page }) => {
  // Coverage is refreshed *after* the tick that reports a cell done, so the tick that drew the
  // markers drew them from the coverage before it. Normally the next tick corrects that — but the
  // loop only asks for guidance when a sample arrives, and a phone held still through the end of
  // a burst gets no more. The map would fill in while the ring for that very cell stayed empty,
  // and nothing would ever put it right. This browser has no gyroscope, so it is that phone.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText('capturing', { timeout: 15000 });
    await aimAtACell(page);
    await viewfinderIsLive(page);

    // One sample and no more — which is what `aimAtACell` dispatches, and the whole arrangement
    // this test needs: nothing arrives after the burst, so the tick that reports the cell done is
    // the last tick there will ever be. A second dispatch here would be a second chance to redraw
    // and would quietly remove the thing under test.
    //
    // Waited for, not assumed. The sample has to be drained, folded into the pose and drawn
    // before the burst starts, or there are no rings for the burst to fill and the poll below
    // times out on a page that was only slow. Rings existing does not weaken what this is about:
    // no *further* sample is sent after the burst, which is the whole point.
    await expect(page.locator('#cell-layer .cell-ring:not([hidden])').first())
      .toBeAttached({ timeout: 15000 });

    expect(await page.evaluate(() => window.sphanoramaCapture())).toBe(true);
    await expect(page.locator('#guidance')).toContainText(/captured|cell done/i, { timeout: 15000 });

    // A ring drawn as full: the dash offset closes to zero only at a fill of one.
    await expect.poll(async () => page.evaluate(() => {
      const fills = document.querySelectorAll('#cell-layer .cell-ring:not([hidden]) .ring-fill');
      return Array.from(fills).filter((arc) => Number(arc.style.strokeDashoffset) === 0).length;
    }), { timeout: 15000 }).toBeGreaterThan(0);
  } finally {
    await server.close();
  }
});

test('the markers follow the crop when the window changes shape', async ({ page }) => {
  // `object-fit: cover` scales the camera frame to fill its box and cuts off what hangs over, so
  // how much of the frame is on screen depends on the shape of the window. Whether a cell is in
  // shot is decided before any of that — so the same phone pointed the same way raises the same
  // rings either way, and only *where they are drawn* may move. If it does not move, the page is
  // handing the overlay no fit at all and every marker is short of the thing it names.
  const server = await serve();
  try {
    await page.setViewportSize({ width: 400, height: 900 });
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await expect(page.locator('#motion-state')).toContainText('DeviceOrientation', {
      timeout: 15000,
    });

    // The video has to have reported a size before any of this means anything: an unmeasured
    // frame passes markers straight through, and two pass-throughs are equal for the wrong reason.
    await expect(page.locator('#camera-state')).toContainText(/\d+×\d+/, { timeout: 15000 });

    const aim = () => page.evaluate(() => {
      // Off the straight-ahead cell on purpose. The centre of the frame is the one point a crop
      // cannot move, so a test aimed dead at a cell would compare 50% with 50% and pass whatever
      // the page did.
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', {
        alpha: 12, beta: 90, gamma: 0,
      }));
    });
    // Both axes. `cover` scales by whichever ratio is larger, so exactly one axis is ever cropped
    // — in a landscape window the horizontal ratio is 1 by construction — and a test watching only
    // `left` would be comparing two untouched numbers and calling the fit missing.
    const spots = () => page.evaluate(() => [...document.querySelectorAll(
      '#cell-layer .cell-ring:not([hidden])')].map((ring) => `${ring.style.left},${ring.style.top}`));

    await aim();
    await expect.poll(async () => (await spots()).length, { timeout: 15000 }).toBeGreaterThan(0);
    const tall = await spots();

    await page.setViewportSize({ width: 900, height: 400 });
    // Re-aimed inside the poll: the capture loop only redraws when a sample arrives, so a resize
    // on its own leaves the previous window's markers on screen for as long as the phone is still.
    await expect.poll(async () => {
      await aim();
      return (await spots()).join(' ');
    }, { timeout: 15000 }).not.toBe(tall.join(' '));
  } finally {
    await server.close();
  }
});

test('the markers go when guidance stops working', async ({ page }) => {
  // Markers describe where cells are *relative to a pose*, and a failed tick produced no pose.
  // Leaving the last set on screen draws a confident answer over a line saying guidance has
  // stopped — so ending the session underneath the loop has to clear them, not freeze them.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await expect(page.locator('#motion-state')).toContainText('DeviceOrientation', {
      timeout: 15000,
    });
    await page.evaluate(() => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', {
        alpha: 0, beta: 90, gamma: 0,
      }));
    });

    const rings = page.locator('#cell-layer .cell-ring:not([hidden])');
    await expect.poll(async () => rings.count(), { timeout: 15000 }).toBeGreaterThan(0);

    // The reticle and the horizon as well as the rings, because `rings.count() === 0` is satisfied
    // by `overlay.show({rings: [], arrow: null})` on its own — so for two rounds the helper that
    // also opens the reticle and levels the horizon could have been deleted with this test still
    // green, and a reviewer measured the consequence: a fully closed "on target" ring sitting over
    // a dead viewfinder for as long as the page stayed open.
    //
    // Aimed at a cell that is *off level*, so all three of the things the helper takes down are
    // saying something at the moment guidance stops: the reticle is closed on a target, it carries
    // the `locked` class, and the horizon is reporting a roll. The attitude was searched for rather
    // than guessed — most orientations give a lock with a level horizon or a tilt with no lock.
    await page.evaluate(() => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', {
        alpha: 0, beta: 50, gamma: -40,
      }));
    });
    const reticle = page.locator('#reticle');
    const horizon = page.locator('#horizon-group');
    await expect(reticle).toHaveClass(/locked/, { timeout: 15000 });
    await expect
      .poll(async () => horizon.getAttribute('transform'), { timeout: 15000 })
      .not.toBe('rotate(0.0 50 50)');

    // Pulled out from under the capture loop, which is what a failing tick looks like from here.
    // Then one more sample, because the loop only asks the core for guidance when there is
    // something new to fold in — without it the failure never happens and the line just stops.
    await page.evaluate(async () => { await window.sphanoramaCore.captureSession.end(); });
    await page.evaluate(() => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', {
        alpha: 10, beta: 80, gamma: 0,
      }));
    });

    await expect(page.locator('#guidance')).toContainText('guidance failed', { timeout: 15000 });
    await expect.poll(async () => rings.count(), { timeout: 15000 }).toBe(0);
    await expect(reticle).not.toHaveClass(/locked/, { timeout: 15000 });
    await expect(reticle).toHaveAttribute('r', '44.0');
    // And the horizon, which was reporting a roll nothing measured this tick.
    await expect(horizon).toHaveAttribute('transform', 'rotate(0 50 50)');
  } finally {
    await server.close();
  }
});

test('the guidance line can be read while capturing, and says when the sphere is done',
  async ({ page }) => {
  const server = await serve();
  try {
    await page.setViewportSize({ width: 412, height: 838 });
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    await expect(page.locator('#panel-toggle')).toHaveText('details');
    await aimAtACell(page);

    const line = page.locator('#guidance');
    const cells = await page.evaluate(async () =>
      (await window.sphanoramaCore.captureSession.getPlan()).value.nodes.length);
    await expect(line).toContainText(`0/${cells} done`);
    for (const [width, height] of [[412, 838], [838, 412], [320, 568]]) {
      await page.setViewportSize({ width, height });
      await expectReadable(line);
      // Beside the circle to aim with, not over it.
      const apart = await page.evaluate(() => {
        const circle = document.querySelector('#horizon-group circle').getBoundingClientRect();
        const text = document.getElementById('guidance').getBoundingClientRect();
        return Math.max(circle.top - text.bottom, text.top - circle.bottom);
      });
      expect(apart).toBeGreaterThan(0);
      expect(apart).toBeLessThan(60);
    }

    // The last cell of 38 is minutes of aiming away, so the core's answer is given for it.
    await page.evaluate(() => {
      const session = window.sphanoramaCore.captureSession;
      const real = session.onMotion;
      session.onMotion = async (samples) => {
        const answer = await real(samples);
        return answer.ok ? { ok: true, value: { ...answer.value, action: 'SphereDone' } } : answer;
      };
    });
    await expect(line).toContainText('sphere complete', { timeout: 15000 });
    await expectReadable(line);
  } finally {
    await server.close();
  }
});

test('a screen reader hears what changed in the guidance, not every degree', async ({ page }) => {
  // The angle to the cell moves on every tick. Inside the live region it would be read out for as
  // long as the phone moves, over everything worth hearing.
  const server = await serve();
  try {
    await page.goto(server.appUrl);
    await expect(page.locator('#stage')).toContainText('core ready', { timeout: 15000 });
    await page.locator('#enable').click();
    await expect(page.locator('#stage')).toContainText(/\d+ cells planned/, { timeout: 15000 });
    const aimed = await aimAtACell(page, { offAxis: true });
    const line = page.locator('#guidance');
    expect(await line.evaluate((element) => ({
      live: element.getAttribute('aria-live'), hidden: element.closest('[aria-hidden="true"]') !== null,
    }))).toEqual({ live: 'polite', hidden: false });

    const lookPast = (degrees) => page.evaluate(({ alpha, beta, gamma }) => {
      window.dispatchEvent(new DeviceOrientationEvent('deviceorientation', { alpha, beta, gamma }));
    }, { ...aimed, beta: aimed.beta + degrees });
    // Off the cell and still nearest to it.
    await lookPast(7);
    await expect(page.locator('#aim-off')).toHaveText(/^\d+° off$/, { timeout: 15000 });
    const settled = await line.textContent();
    await line.evaluate((element) => {
      window.__said = 0;
      window.__angles = new Set();
      new MutationObserver((changes) => { window.__said += changes.length; })
        .observe(element, { childList: true, characterData: true, subtree: true });
      const off = document.getElementById('aim-off');
      new MutationObserver(() => window.__angles.add(off.textContent))
        .observe(off, { childList: true, characterData: true, subtree: true });
    });
    for (const degrees of [8, 9, 10, 9, 8, 7, 8, 9, 10]) {
      await lookPast(degrees);
      await page.waitForTimeout(60);
    }
    expect(await page.evaluate(() => window.__angles.size)).toBeGreaterThan(1);
    expect(await line.textContent()).toBe(settled);
    expect(await page.evaluate(() => window.__said)).toBe(0);
  } finally {
    await server.close();
  }
});
