// A camera's pictures on their way to the core (ADR 0099): the browser's own frames, read in the worker,
// and the page's canvas where a browser cannot do that.
//
// The camera is a film of one picture, so that two captures can be compared, and it is one that a phone's
// camera would send: brightness and colour apart, in the range that a video keeps to.
import { expect } from '@playwright/test';
import { existsSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';

import {
  aimAtACell,
  countCandidates,
  dist,
  hold,
  openPage,
  shoot,
  shootACell,
  startCapturing,
  test as phone,
  untilGuided,
  viewfinderIsLive,
} from './support.mjs';

const WIDTH = 1280;
const HEIGHT = 960;

/** Brightness and the two colours of each quarter: black, white, a red and a blue. */
const QUARTERS = [
  [16, 128, 128],
  [235, 128, 128],
  [90, 100, 200],
  [60, 200, 100],
];

/** One picture as a Y4M film, in quarters that are all different, so that none of its turns looks right. */
function film() {
  const plane = (width, height, of) => {
    const bytes = Buffer.alloc(width * height);
    for (let y = 0; y < height; y += 1) {
      for (let x = 0; x < width; x += 1) {
        bytes[y * width + x] = QUARTERS[(y < height / 2 ? 0 : 2) + (x < width / 2 ? 0 : 1)][of];
      }
    }
    return bytes;
  };
  const picture = [plane(WIDTH, HEIGHT, 0), plane(WIDTH / 2, HEIGHT / 2, 1), plane(WIDTH / 2, HEIGHT / 2, 2)];
  return Buffer.concat([
    Buffer.from(`YUV4MPEG2 W${WIDTH} H${HEIGHT} F30:1 Ip A1:1 C420jpeg\n`),
    ...[0, 1].flatMap(() => [Buffer.from('FRAME\n'), ...picture]),
  ]);
}

const test = phone.extend({
  launchOptions: [
    async ({ launchOptions }, use, info) => {
      const file = path.join(tmpdir(), `sphanorama-film-${process.pid}-${info.workerIndex}.y4m`);
      writeFileSync(file, film());
      await use({
        ...launchOptions,
        args: [...launchOptions.args, `--use-file-for-fake-video-capture=${file}`],
      });
    },
    { scope: 'worker' },
  ],
});

test.skip(!existsSync(dist), 'run: npm run build');

/** Counts, on the page, what it reads back itself, and keeps every frame it makes of the video. */
const watchThePage = (page) =>
  page.addInitScript(() => {
    window.__reads = 0;
    window.__frames = [];
    const read = CanvasRenderingContext2D.prototype.getImageData;
    CanvasRenderingContext2D.prototype.getImageData = function (...args) {
      window.__reads += 1;
      return read.apply(this, args);
    };
    if (!window.VideoFrame) return;
    window.VideoFrame = new Proxy(window.VideoFrame, {
      construct(Real, args) {
        const frame = new Real(...args);
        window.__frames.push(frame);
        return frame;
      },
    });
  });

/** The same in the worker. A second listener gets the very frames that the worker's own code gets. */
const watchTheWorker = (worker) =>
  worker.evaluate(() => {
    self.__reads = 0;
    self.__frames = [];
    const read = OffscreenCanvasRenderingContext2D.prototype.getImageData;
    OffscreenCanvasRenderingContext2D.prototype.getImageData = function (...args) {
      self.__reads += 1;
      return read.apply(this, args);
    };
    self.addEventListener('message', ({ data }) => {
      if (data.kind === 'video-frame') self.__frames.push(data.frame);
    });
  });

/** What was read back on one side, and of the frames it had, how many it had and how many are open. */
const seenBy = (side) =>
  side.evaluate(() => ({
    reads: self.__reads,
    frames: self.__frames.length,
    // A closed frame has no format.
    open: self.__frames.filter((frame) => frame.format !== null).length,
  }));

/** The first photo that the core kept: its size, and it drawn small. */
const firstPhoto = (page, node) =>
  page.evaluate(async (id) => {
    const { captureSession } = window.sphanoramaCore;
    const [first] = (await captureSession.candidates(id)).value;
    const drawn = await captureSession.candidatePreview(id, first.id, 128);
    return {
      size: [first.frame.width, first.frame.height],
      drawn: [drawn.value.width, drawn.value.height],
      pixels: [...drawn.value.pixels],
    };
  }, node);

test("the core gets the same picture from the browser's own frames as from the page's canvas", async ({
  browser,
  server,
}) => {
  const capture = async (withFrames) => {
    const context = await browser.newContext();
    const page = await context.newPage();
    if (!withFrames)
      await page.addInitScript(() => {
        delete window.VideoFrame;
      });
    await watchThePage(page);
    await openPage(page, server);
    await startCapturing(page);
    const { id } = await shootACell(page);
    const photo = await firstPhoto(page, id);
    const { reads, frames } = await seenBy(page);
    await context.close();
    return { photo, reads, frames };
  };
  const byFrame = await capture(true);
  const byCanvas = await capture(false);
  // Each went its own way, or this compares one of them with itself.
  expect(byFrame.reads).toBe(0);
  expect(byFrame.frames).toBeGreaterThan(0);
  expect(byCanvas.reads).toBeGreaterThan(0);

  expect(byFrame.photo.size).toEqual([WIDTH, HEIGHT]);
  expect(byCanvas.photo.size).toEqual([WIDTH, HEIGHT]);
  expect(byFrame.photo.drawn).toEqual(byCanvas.photo.drawn);
  const apart = byFrame.photo.pixels.map((value, at) => Math.abs(value - byCanvas.photo.pixels[at]));
  expect(Math.max(...apart)).toBeLessThanOrEqual(2);

  // And it is the film's: each quarter where it was, black and white all the way.
  const {
    pixels,
    drawn: [width, height],
  } = byFrame.photo;
  const at = (x, y) => {
    const from = (Math.floor(y * height) * width + Math.floor(x * width)) * 4;
    return pixels.slice(from, from + 3);
  };
  for (const value of at(0.25, 0.25)) expect(value).toBeLessThanOrEqual(4);
  for (const value of at(0.75, 0.25)) expect(value).toBeGreaterThanOrEqual(251);
  const [red, , blueOfRed] = at(0.25, 0.75);
  expect(red).toBeGreaterThan(blueOfRed + 60);
  const [redOfBlue, , blue] = at(0.75, 0.75);
  expect(blue).toBeGreaterThan(redOfBlue + 60);
});

test('only the pictures that the core takes are read, and every frame is closed', async ({
  page,
  server,
}) => {
  await watchThePage(page);
  await openPage(page, server);
  const [worker] = page.workers();
  await watchTheWorker(worker);
  await startCapturing(page);
  await shootACell(page);
  expect(await countCandidates(page)).toBe(5);
  const { reads, frames, open } = await seenBy(worker);
  expect({ reads, open }).toEqual({ reads: 5, open: 0 });
  // The page sends one a tick, since it cannot know which of them the core will take.
  expect(frames).toBeGreaterThan(5);
  expect(await seenBy(page)).toEqual({ reads: 0, frames, open: 0 });

  // And after a burst that ended early, whose last frame nobody read.
  const aimed = await aimAtACell(page, { offAxis: true });
  await viewfinderIsLive(page);
  expect(await shoot(page, aimed)).toBe(true);
  await hold(page, { ...aimed, alpha: aimed.alpha + 20 });
  await untilGuided(page, 'TooFast');
  const after = await seenBy(worker);
  expect(after.frames).toBeGreaterThan(frames);
  expect(after.open).toBe(0);
  expect((await seenBy(page)).open).toBe(0);
});

for (const [how, fails] of [
  ['fails', true],
  ['draws nothing and does not say so', false],
]) {
  test(`where the worker's reading of a frame ${how}, the page's canvas takes over`, async ({
    page,
    server,
  }) => {
    await watchThePage(page);
    await openPage(page, server);
    const [worker] = page.workers();
    await startCapturing(page);
    await shootACell(page);
    await worker.evaluate((throws) => {
      const draw = OffscreenCanvasRenderingContext2D.prototype.drawImage;
      OffscreenCanvasRenderingContext2D.prototype.drawImage = function (source, ...rest) {
        if (!(source instanceof VideoFrame)) return draw.call(this, source, ...rest);
        if (throws) throw new Error('no such format');
      };
    }, fails);

    const aimed = await aimAtACell(page);
    expect(await shoot(page, aimed)).toBe(true);
    // The burst that found out is dropped, rather than filled with the last photo of the cell before. The
    // phone is still held there, so the next one fires by itself.
    await expect(page.locator('#guidance')).toContainText('No picture came from the camera');
    expect(await countCandidates(page)).toBe(5);
    await expect.poll(() => countCandidates(page), { timeout: 15000 }).toBe(10);
    expect((await seenBy(page)).reads).toBeGreaterThanOrEqual(5);
  });
}
