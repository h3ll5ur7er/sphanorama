// The panorama leaves the app as a file: written by the core, sent through the worker, and given to the
// browser, which either downloads it or has it shared.
import { existsSync, readFileSync } from 'node:fs';

import { dist, openPage, shootACell, startCapturing, test, untilBuilt, untilSaved } from './support.mjs';
import { expect } from './phone.mjs';

test.skip(!existsSync(dist), 'run: npm run build');

const note = (page) => page.locator('#build-save-note');
const button = (page) => page.locator('#build-save');

async function build(page) {
  await page.locator('#build-button').click();
  await untilBuilt(page);
  await expect(button(page)).toBeVisible();
}

async function buildOneCell(page, server) {
  await openPage(page, server);
  await startCapturing(page);
  await shootACell(page);
  await untilSaved(page);
  await page.locator('#panel-toggle').click();
  await build(page);
}

/** The properties of a sphere that the file carries for whoever opens it. */
function sphereOf(file) {
  const [, packet] = /<x:xmpmeta[\s\S]*?>([\s\S]*?)<\/x:xmpmeta>/.exec(file.toString('latin1')) ?? [];
  return Object.fromEntries(
    [...(packet ?? '').matchAll(/GPano:(\w+)="([^"]*)"/g)].map(([, name, value]) => [name, value]),
  );
}

test('a panorama is saved as a file that says it is a sphere, as often as it is asked for', async ({
  page,
  server,
}) => {
  const asked = [];
  page.on('request', (request) => asked.push(request.url()));
  await buildOneCell(page, server);
  await expect(button(page)).toHaveText('Save');
  const save = async () => {
    const saving = page.waitForEvent('download');
    await button(page).click();
    const saved = await saving;
    return { name: saved.suggestedFilename(), file: readFileSync(await saved.path()) };
  };
  const { name, file } = await save();

  // Named by the phone's own clock, when the capture began.
  const taken = await page.evaluate(async () => {
    const [{ id }] = (await window.sphanoramaCore.project.list()).value;
    const at = new Date(Math.floor(id / 2 ** 20) * 1000);
    const two = (value) => String(value).padStart(2, '0');
    return (
      `${at.getFullYear()}-${two(at.getMonth() + 1)}-${two(at.getDate())}` +
      `-${two(at.getHours())}${two(at.getMinutes())}`
    );
  });
  expect(taken).toMatch(/^20\d\d-/);
  expect(name).toBe(`sphere-${taken}.jpg`);
  await expect(note(page)).toHaveText(`Saving ${name} to your downloads.`);

  expect(sphereOf(file)).toMatchObject({
    ProjectionType: 'equirectangular',
    UsePanoramaViewer: 'True',
    FullPanoWidthPixels: '2048',
    FullPanoHeightPixels: '1024',
    CroppedAreaImageWidthPixels: '2048',
    CroppedAreaImageHeightPixels: '1024',
    CroppedAreaLeftPixels: '0',
    CroppedAreaTopPixels: '0',
  });
  // And its picture is the one on the screen.
  const shown = await page.evaluate(
    async (bytes) => {
      const image = await createImageBitmap(new Blob([Uint8Array.from(bytes)], { type: 'image/jpeg' }));
      const read = (source) => {
        // On black, which is what a JPEG makes of the parts nothing was captured for.
        const context = new OffscreenCanvas(2048, 1024).getContext('2d');
        context.fillRect(0, 0, 2048, 1024);
        context.drawImage(source, 0, 0);
        return context.getImageData(0, 0, 2048, 1024).data;
      };
      const [got, want] = [read(image), read(document.getElementById('build-canvas'))];
      let off = 0;
      for (let at = 0; at < got.length; at += 1) off += Math.abs(got[at] - want[at]);
      return { width: image.width, height: image.height, off: off / got.length };
    },
    [...file],
  );
  expect(shown).toMatchObject({ width: 2048, height: 1024 });
  expect(shown.off).toBeLessThan(3);

  const again = await save();
  expect(again.name).toBe(name);
  expect(again.file.equals(file)).toBe(true);
  // Nothing of it went over the network.
  const own = new URL(server.appUrl).origin;
  expect(asked.filter((url) => !url.startsWith(own) && !url.startsWith(`blob:${own}`))).toEqual([]);
});

test('a phone that shares files shares it, and a share that is cancelled is no error', async ({
  page,
  server,
}) => {
  await page.addInitScript(() => {
    window.__shared = [];
    // What the next share ends with: the name of an error, or nothing.
    window.__next = null;
    navigator.canShare = ({ files }) => files?.[0]?.type === 'image/jpeg';
    navigator.share = async ({ files: [file] }) => {
      const pressed = navigator.userActivation.isActive;
      window.__shared.push({
        name: file.name,
        type: file.type,
        pressed,
        start: [...new Uint8Array(await file.slice(0, 3).arrayBuffer())],
      });
      if (window.__next !== null) throw new DOMException('no', window.__next);
    };
  });
  await buildOneCell(page, server);
  await expect(button(page)).toHaveText('Share');
  const about = await note(page).textContent();
  let downloads = 0;
  page.on('download', () => {
    downloads += 1;
  });
  const share = async (next) => {
    const before = await page.evaluate((name) => {
      window.__next = name;
      return window.__shared.length;
    }, next);
    await button(page).click();
    await expect.poll(() => page.evaluate(() => window.__shared.length)).toBe(before + 1);
    await expect(button(page)).toBeEnabled();
  };

  await share('AbortError');
  await expect(note(page)).toHaveText(about);
  await share('NotAllowedError');
  await expect(note(page)).toHaveText('The file is ready. Press Share again.');
  await share(null);
  await expect(note(page)).toHaveText('Shared.');
  const shared = await page.evaluate(() => window.__shared);
  for (const one of shared) {
    expect(one).toMatchObject({ type: 'image/jpeg', pressed: true, start: [0xff, 0xd8, 0xff] });
    expect(one.name).toMatch(/^sphere-[\d-]+\.jpg$/);
  }
  expect(downloads).toBe(0);
});

test('a build that is gone when its file is asked for says so, and the next one has its own', async ({
  page,
  server,
}) => {
  const gone = 'The file was not made. This build is not in the app any more. Build again.';
  await buildOneCell(page, server);
  const project = await page.evaluate(async () => {
    const { panoramaBuild, project: projects } = window.sphanoramaCore;
    await panoramaBuild.cancel(1);
    return (await projects.list()).value[0].id;
  });
  await button(page).click();
  await expect(note(page)).toHaveText(gone);
  await expect(button(page)).toBeEnabled();

  await build(page);
  await expect(note(page)).not.toHaveText(gone);
  await page.evaluate(async (id) => {
    const replaced = await window.sphanoramaCore.panoramaBuild.start(id, {
      tier: 'Preview',
      projection: 'Equirectangular',
      outputWidth: 2048,
      ghostAware: false,
    });
    if (!replaced.ok) throw new Error(replaced.status.detail);
    await window.sphanoramaCore.panoramaBuild.cancel(replaced.value);
  }, project);
  await button(page).click();
  await expect(note(page)).toHaveText(gone);

  await build(page);
  const saving = page.waitForEvent('download');
  await button(page).click();
  expect((await saving).suggestedFilename()).toMatch(/^sphere-/);
});
