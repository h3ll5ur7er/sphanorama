// A whole sphere, taken and built with the core that ships, for tools/sphere_cost.mjs to see what it
// costs.
//
// The hosts are the page's own. Made up are the disk, the time and the room the photos are of, so that it
// is the same capture on every machine and nothing in it waits.
import { openCaptureFiles } from '../../shell/src/access/capture-files';
import { createCaptureHost, flattenImuSamples } from '../../shell/src/access/capture-host';
import { createDocumentHost } from '../../shell/src/access/document-host';
import { fakeDisk } from '../../shell/src/access/fake-files';
import { toImuSample } from '../../shell/src/access/orientation';
import { coreFrom, loadCoreRuntime } from '../../shell/src/bridge/core';
import { callWithStores, openStores } from '../../shell/src/bridge/stores';
import { rotateInto } from '../../shell/src/clients/spherical';

const WIDTH = 1280;
const HEIGHT = 960;
const LONG_EDGE_FOV_DEG = 66;
// The most that a photo is turned from where the sensor said (ADR 0057), or a pair has nothing to find out.
const SENSOR_ERROR_DEG = 3;
const TICK_MS = 50;
// Far more than it takes to be seen on a cell, or to fill and save a burst.
const MOST_TICKS = 200;

const radians = (degrees) => (degrees * Math.PI) / 180;

/** Numbers in (0, 1), the same ones every time. */
function draws(seed) {
  let state = seed;
  return () => {
    state = (state * 48271) % 2147483647;
    return state / 2147483647;
  };
}

/** `a`, turned by `b` about its own axes. */
const turned = (a, b) => ({
  w: a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
  x: a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
  y: a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
  z: a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
});

/**
 * The room as brightness by azimuth and elevation: slabs and discs over each other, many small ones for
 * each large one as in a photograph, so that every photo has as many corners as a photo of a room has.
 */
function drawRoom() {
  const width = 4096;
  const height = 2048;
  const luma = new Uint8Array(width * height).fill(128);
  const draw = draws(1);
  for (let i = 0; i < 40000; i += 1) {
    const size = 1 / Math.sqrt(1 / 300 ** 2 + (1 / 4 ** 2 - 1 / 300 ** 2) * draw());
    const halfWidth = (size * (0.6 + 0.8 * draw())) / 2;
    const halfHeight = size / 2;
    const cx = draw() * width;
    const cy = draw() * height;
    const brightness = 20 + 215 * draw();
    const disc = draw() < 0.4;
    const bottom = Math.min(height, cy + halfHeight);
    for (let y = Math.max(0, Math.ceil(cy - halfHeight)); y < bottom; y += 1) {
      for (let x = Math.ceil(cx - halfWidth); x < cx + halfWidth; x += 1) {
        if (disc && ((x - cx) / halfWidth) ** 2 + ((y - cy) / halfHeight) ** 2 > 1) continue;
        luma[y * width + ((x + width) % width)] = brightness;
      }
    }
  }
  return { width, height, luma };
}

/** What a phone held at `orientation` photographs of the room, with a little of the sensor's noise. */
function photograph(room, orientation, draw) {
  const toWorld = { ...orientation, x: -orientation.x, y: -orientation.y, z: -orientation.z };
  const right = rotateInto(toWorld, { x: 1, y: 0, z: 0 });
  const up = rotateInto(toWorld, { x: 0, y: 1, z: 0 });
  const ahead = rotateInto(toWorld, { x: 0, y: 0, z: -1 });
  const focal = WIDTH / 2 / Math.tan(radians(LONG_EDGE_FOV_DEG / 2));
  const bytes = new Uint8ClampedArray(WIDTH * HEIGHT * 4);
  let at = 0;
  for (let row = 0; row < HEIGHT; row += 1) {
    const rise = (HEIGHT / 2 - row - 0.5) / focal;
    for (let column = 0; column < WIDTH; column += 1) {
      const run = (column + 0.5 - WIDTH / 2) / focal;
      const x = ahead.x + run * right.x + rise * up.x;
      const y = ahead.y + run * right.y + rise * up.y;
      const z = ahead.z + run * right.z + rise * up.z;
      const across = (Math.atan2(x, -z) / (2 * Math.PI) + 0.5) * room.width;
      const down = (0.5 - Math.atan2(y, Math.sqrt(x * x + z * z)) / Math.PI) * (room.height - 1);
      const left = Math.floor(across);
      const top = Math.floor(down);
      const upper = top * room.width;
      const lower = Math.min(top + 1, room.height - 1) * room.width;
      const next = (left + 1) % room.width;
      const inX = across - left;
      const inY = down - top;
      const level =
        (room.luma[upper + (left % room.width)] * (1 - inX) + room.luma[upper + next] * inX) * (1 - inY) +
        (room.luma[lower + (left % room.width)] * (1 - inX) + room.luma[lower + next] * inX) * inY;
      bytes[at] = bytes[at + 1] = bytes[at + 2] = level + 6 * (draw() - 0.5);
      bytes[at + 3] = 255;
      at += 4;
    }
  }
  return bytes;
}

function answered(result, what) {
  if (!result.ok) throw new Error(`${what}: ${result.status.code}, ${result.status.detail}`);
  return result.value;
}

/** A photo in every cell the core plans, through its own guidance. */
async function takeEveryCell(core, host, clock, project) {
  answered(
    await core.captureSession.begin(project, {
      strategy: 'Rings',
      horizontalFovDeg: 0,
      verticalFovDeg: 0,
      overlapTarget: 0.3,
      acceptanceConeDeg: 4,
      coverPoles: true,
      motion: 'None',
    }),
    'begin',
  );
  const { nodes } = answered(await core.captureSession.getPlan(), 'the plan');
  const room = drawRoom();
  const draw = draws(2);

  for (const node of nodes) {
    const tickUntil = async (what, seen) => {
      for (let tick = 0; tick < MOST_TICKS; tick += 1) {
        clock.ms += TICK_MS;
        host.pushMotion(
          flattenImuSamples([
            toImuSample({
              timestampNs: clock.ms * 1e6,
              orientation: node.targetOrientation,
              screenAngleDeg: 0,
              headingFromCompass: false,
            }),
          ]),
        );
        if (seen(answered(await core.captureSession.onMotion(), 'guidance'))) return;
      }
      throw new Error(`cell ${node.id} was never ${what}`);
    };

    const half = radians(SENSOR_ERROR_DEG * draw()) / 2;
    const about = 2 * Math.PI * draw();
    host.setPreviewFrame({
      width: WIDTH,
      height: HEIGHT,
      bytes: photograph(
        room,
        turned(node.targetOrientation, {
          w: Math.cos(half),
          x: Math.sin(half) * Math.cos(about),
          y: Math.sin(half) * Math.sin(about),
          z: 0,
        }),
        draw,
      ),
    });
    await tickUntil('aimed at', (seen) => seen.targetNode === node.id && seen.aimKnown);
    answered(
      await core.captureSession.armBurst(node.id, {
        frameCount: 1,
        intervalMs: 0,
        settleMs: 0,
        lockExposure: false,
        lockWhiteBalance: false,
        lockFocus: false,
      }),
      `the burst of cell ${node.id}`,
    );
    // A build reads what was written down, which is a few ticks behind the photo.
    let taken = false;
    await tickUntil('saved', (seen) => {
      taken ||= seen.action === 'CellDone';
      return taken && seen.saveState === 'Saved';
    });
  }
  return nodes.length;
}

/**
 * Takes the sphere with the module that `factory` makes, whose binary `instantiate` starts, and answers
 * how many cells it has and `build`, which builds it. `build` calls `step` with each poll to make and the
 * stage that poll works on.
 */
export async function takeSphere(factory, instantiate) {
  // The core's clock is the page's `performance.now`.
  const clock = { ms: 1000 };
  performance.now = () => clock.ms;

  const saved = new Map();
  const stores = await openStores({
    files: () => openCaptureFiles({ directory: fakeDisk().directory() }),
    documents: () =>
      createDocumentHost({
        loadAll: async () => Object.fromEntries(saved),
        put: async (key, value) => {
          saved.set(key, value);
        },
        remove: async (prefix) => {
          for (const key of saved.keys()) if (key.startsWith(prefix)) saved.delete(key);
        },
      }),
  });
  const host = createCaptureHost();
  host.setCamera({
    maxWidth: WIDTH,
    maxHeight: HEIGHT,
    maxBurstFps: 30,
    supportsExposureLock: false,
    supportsWhiteBalanceLock: false,
    supportsFocusLock: false,
  });
  host.setMotion('GyroAccel');
  const runtime = await loadCoreRuntime(() =>
    factory({
      sphHost: { ...stores.documents, ...host },
      sphSpill: stores.sink,
      instantiateWasm: instantiate,
    }),
  );
  if (!runtime.sameContracts()) throw new Error('this core is older than the contracts: build it again');
  const core = coreFrom({
    ...runtime,
    call: (method, args) => callWithStores(stores, method, args, () => runtime.call(method, args)),
  });

  const project = answered(await core.project.create('a room'), 'a new project');
  const cells = await takeEveryCell(core, host, clock, project);
  return {
    cells,
    async build(step) {
      const id = answered(
        await core.panoramaBuild.start(project, {
          tier: 'Preview',
          projection: 'Equirectangular',
          outputWidth: 2048,
          ghostAware: false,
        }),
        'the build',
      );
      // A poll says which stage the next one works on, and the first begins with the features.
      let progress = answered(await step('Features', () => core.panoramaBuild.poll(id)), 'a step');
      while (progress.stage !== 'Complete') {
        if (progress.stage === 'Failed') throw new Error(`the build failed: ${progress.failure.detail}`);
        progress = answered(await step(progress.stage, () => core.panoramaBuild.poll(id)), 'a step');
      }
      return progress;
    },
  };
}
