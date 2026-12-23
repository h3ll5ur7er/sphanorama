import { defineConfig } from 'vite';
import { execFileSync } from 'node:child_process';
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
    // The page preloads no modules, and the polyfill is Vite's own code: left in, it would need a
    // notice of its own.
    modulePreload: { polyfill: false },
  },
  plugins: [{
    name: 'licences',
    async generateBundle() {
      this.emitFile({
        type: 'asset', fileName: 'licences.txt', source: await licences(import.meta.dirname),
      });
    },
  }],
});
