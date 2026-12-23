import { fileURLToPath } from 'node:url';
import path from 'node:path';

import { defineConfig } from '@playwright/test';

const here = path.dirname(fileURLToPath(import.meta.url));

// The tests start their own servers on ports of their own, and each file has a browser profile of
// its own, so files run side by side and tests within a file in order.
export default defineConfig({
  testDir: '.',
  testMatch: ['bridge/test/*.spec.mjs', 'shell/e2e/*.spec.mjs'],
  // Agent worktrees live under `.claude/` and hold a second copy of this file, which Playwright
  // refuses to load. The path is absolute because these globs match absolute paths: a bare
  // `.claude/**` would match every test of a run started inside a worktree.
  testIgnore: ['node_modules/**', 'build/**', path.join(here, '.claude', '**')],
  // A committed `test.only` would otherwise pass on that one test.
  forbidOnly: !!process.env.CI,
  // Half of CI's four cores. Each browser draws its camera picture on the processor, and a few tests
  // time the page in tens of milliseconds.
  workers: process.env.CI ? 2 : undefined,
  reporter: process.env.CI ? 'list' : 'line',
  use: {
    headless: true,
    // The full browser, as `bfcache.spec.mjs` already needs, rather than the cut-down headless one.
    channel: 'chromium',
    // What a phone's owner answers when Chrome asks for the motion sensors. Headless refuses.
    permissions: ['accelerometer', 'gyroscope'],
    launchOptions: {
      // A camera that always exists, so the enable path is exercised rather than skipped.
      args: ['--use-fake-device-for-media-stream', '--use-fake-ui-for-media-stream'],
    },
  },
});
