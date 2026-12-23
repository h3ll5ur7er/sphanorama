import { defineConfig } from 'vite';
import { execFileSync } from 'node:child_process';
import { existsSync, readdirSync, readFileSync } from 'node:fs';
import { licences } from './tools/notices.mjs';

/**
 * Which version and commit this bundle came from, so that a screenshot from a phone can be traced to one.
 * `-dirty` says that uncommitted edits went in. An archive export has no git to ask, and still
 * builds.
 */
function buildId() {
  const { version } = JSON.parse(readFileSync(new URL('package.json', import.meta.url), 'utf8'));
  return `${version} (${commit()})`;
}

function commit() {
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
 * Names the core in the page, so that a browser fetches it while it is still reading the page and not only
 * once the scripts that ask for it have run. `main.ts` takes the core's address from here, so a new core
 * changes the page and no script.
 */
function nameTheCore() {
  let base;
  return {
    name: 'name-the-core',
    configResolved(config) {
      base = config.base;
    },
    transformIndexHtml: {
      order: 'post',
      handler() {
        const staged = new URL('shell/public/core/', import.meta.url);
        const core = existsSync(staged) && readdirSync(staged).find((name) => /^[0-9a-f]{16}$/.test(name));
        if (!core) throw new Error('there is no core to load: npm run build:core');
        const href = `${base}core/${core}/sphanorama-core.js`;
        return [{ tag: 'link', attrs: { rel: 'modulepreload', id: 'core-module', href }, injectTo: 'head' }];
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
  // The kind that `vite dev` starts.
  worker: { format: 'es' },
  plugins: [
    nameTheCore(),
    {
      name: 'licences',
      async generateBundle() {
        this.emitFile({
          type: 'asset',
          fileName: 'licences.txt',
          source: await licences(import.meta.dirname),
        });
      },
    },
  ],
});
