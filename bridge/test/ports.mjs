// Runs the contract suites of core/test/resource_access over the browser's C++ ports, under node.
//
// The ports and the hosts they call are the ones that ship. Made up is what a browser gives those
// hosts: a camera, a sensor and a database. A test plays the browser through `Module.page`
// (browser_ports.h).
//
// Usage:  node bridge/test/ports.mjs [build/wasm-release] [--gtest_filter=...]
import { resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { runnerImport } from 'vite';

// Until the tests say otherwise: a program that never got to them has not passed.
process.exitCode = 1;

const [build = 'build/wasm-release', ...flags] = process.argv.slice(2);
const program = pathToFileURL(resolve(build, 'bin/sphanorama_port_tests.mjs')).href;

process.chdir(fileURLToPath(new URL('../../', import.meta.url)));
const load = async (path) => (await runnerImport(path, { configFile: false })).module;
const { createCaptureHost, flattenImuSamples } = await load('./shell/src/access/capture-host.ts');
const { createDocumentHost } = await load('./shell/src/access/document-host.ts');

const WIDTH = 32;
const HEIGHT = 24;
const EVERY_LOCK = { exposure: true, whiteBalance: true, focus: true };
const CAMERA = {
  maxWidth: WIDTH, maxHeight: HEIGHT, maxBurstFps: 30, supportsTorch: false,
  supportsExposureLock: true, supportsWhiteBalanceLock: true, supportsFocusLock: true,
};

/** A document store with a Map for a database, which can fill up. */
async function openDocuments() {
  const saved = new Map();
  const disk = { full: false };
  const host = await createDocumentHost({
    loadAll: async () => Object.fromEntries(saved),
    async put(key, value) {
      if (disk.full) throw new Error('QuotaExceededError');
      saved.set(key, value);
    },
    async remove(prefix) {
      for (const key of [...saved.keys()]) if (key.startsWith(prefix)) saved.delete(key);
    },
  });
  return { host, disk };
}

// Opened before the program runs, because opening one is asynchronous and a test is not. More than
// there are tests; one that found none left would fail.
const unused = await Promise.all(Array.from({ length: 100 }, openDocuments));
let documents;

const module = { arguments: flags, onExit: (code) => process.exit(code) };
module.page = {
  openCamera() {
    module.sphHost = createCaptureHost();
    module.sphHost.setCamera(CAMERA);
    module.sphHost.setCameraLocks(EVERY_LOCK);
    module.sphHost.setPreviewFrame({
      width: WIDTH, height: HEIGHT, bytes: new Uint8ClampedArray(WIDTH * HEIGHT * 4).fill(200),
    });
  },
  holdLocks(exposure, whiteBalance, focus) {
    module.sphHost.setCameraLocks({
      exposure: !!exposure, whiteBalance: !!whiteBalance, focus: !!focus,
    });
  },
  // A camera just opened, which has had nothing grabbed from it.
  dropPicture: () => module.sphHost.setCamera(CAMERA),
  endStream: () => module.sphHost.clearCamera(),

  openMotion() { module.sphHost = createCaptureHost(); },
  grantMotion: () => module.sphHost.setMotion('GyroAccel'),
  feed: (sample) => module.sphHost.pushMotion(flattenImuSamples([sample])),

  openDocuments() {
    documents = unused.pop();
    module.sphHost = documents.host;
  },
  fillDisk() { documents.disk.full = true; },
};

const { default: run } = await import(program);
await run(module);
