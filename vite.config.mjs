import { defineConfig } from 'vite';
import { execFileSync } from 'node:child_process';
import { existsSync, readdirSync } from 'node:fs';
import { licences } from './tools/notices.mjs';

/**
 * Which commit this bundle came from, so that a screenshot from a phone can be traced to one.
 * `-dirty` says that uncommitted edits went in. An archive export has no git to ask, and still
 * builds.
 */
function buildId() {
  const git = (...args) => execFileSync('git', args, { encoding: 'utf8' }).trim();
  try {
    // Tracked files only: the deploy's own steps leave directories beside the sources, and a clean
    // checkout must not call itself dirty for them.
    const modified = git('status', '--porcelain', '--untracked-files=no');
    return git('rev-parse', '--short', 'HEAD') + (modified ? '-dirty' : '');
  } catch {
    return 'unknown';
  }
}

/**
 * Names the core in the page, and the worker it runs in, so that a browser fetches both while it is still
 * reading the page and not only once the scripts that ask for them have run. `main.ts` takes the core's
 * address from here, so a new core changes the page and no script.
 */
function preloads() {
  let base;
  return {
    name: 'preloads',
    configResolved(config) { base = config.base; },
    transformIndexHtml: {
      order: 'post',
      handler(_html, { bundle }) {
        const staged = new URL('shell/public/core/', import.meta.url);
        const core = existsSync(staged)
          && readdirSync(staged).find((name) => /^[0-9a-f]{16}$/.test(name));
        if (!core) throw new Error('there is no core to load: npm run build:core');
        // `vite dev` has no bundle, and no worker in one file.
        const worker = Object.keys(bundle ?? {}).filter((name) => /^assets\/worker-/.test(name));
        return [{ id: 'core-module', href: `core/${core}/sphanorama-core.js` },
                ...worker.map((name) => ({ href: name }))]
          .map(({ href, ...rest }) => ({
            tag: 'link', attrs: { rel: 'modulepreload', ...rest, href: base + href }, injectTo: 'head',
          }));
      },
    },
  };
}

// base is set from the environment so the same config serves a local dev server at / and GitHub
// Pages at /<repo>/. Hard-coding the repo path would break `npm run dev` for everyone.
export default defineConfig({
  root: 'shell',
  base: process.env.SPHANORAMA_BASE ?? '/',
  define: { __SPHANORAMA_BUILD__: JSON.stringify(buildId()) },
  build: {
    outDir: '../dist',
    emptyOutDir: true,
    target: 'es2022',
    // A browser that does not know `modulepreload` only starts later, and the polyfill is Vite's own code:
    // left in, it would need a notice of its own.
    modulePreload: { polyfill: false },
  },
  plugins: [preloads(), {
    name: 'licences',
    async generateBundle() {
      this.emitFile({
        type: 'asset', fileName: 'licences.txt', source: await licences(import.meta.dirname),
      });
    },
  }],
});
