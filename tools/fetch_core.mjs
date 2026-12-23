// Downloads the core the site is running to where a local WebAssembly build would leave it, so that
// working on the TypeScript needs Node and nothing else.
//
// Usage: node tools/fetch_core.mjs && npm run build:core
import { execFileSync } from 'node:child_process';
import { existsSync } from 'node:fs';
import { mkdir, writeFile } from 'node:fs/promises';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const build = join(repoRoot, 'build/wasm-release');
// A fork deploys to an address of its own.
const site = process.env.SPHANORAMA_SITE ?? 'https://h3ll5ur7er.github.io/sphanorama/';

// Ninja would take a downloaded file, being newer than the sources, for its own output, and then
// never link them again.
if (existsSync(join(build, 'CMakeCache.txt'))) {
  console.error(`${build} is a core built here. Use it (npm run build:core), or delete it first.`);
  process.exit(1);
}

async function download(path) {
  const url = new URL(path, site);
  const response = await fetch(url);
  if (!response.ok) throw new Error(`${url} answered ${response.status}`);
  return Buffer.from(await response.arrayBuffer());
}

/** Both halves, before either is written: half a core loads as a broken one. */
async function deployedCore() {
  // Only the page says what its core is called: the name changes with the content.
  const page = (await download('')).toString();
  const directory = page.match(/core\/[0-9a-f]+(?=\/sphanorama-core\.js)/)?.[0];
  if (directory === undefined) throw new Error(`the page at ${site} names no core`);
  return Promise.all(
    ['sphanorama-core.js', 'sphanorama-core.wasm'].map(async (name) => [
      name,
      await download(`${directory}/${name}`),
    ]),
  );
}

const files = await deployedCore().catch((error) => {
  console.error(`no core downloaded: ${error.message}`, error.cause ?? '');
  process.exit(1);
});

await mkdir(join(build, 'bridge'), { recursive: true });
for (const [name, bytes] of files) await writeFile(join(build, 'bridge', name), bytes);
console.log(`downloaded the core deployed at ${site}. Next: npm run build:core`);

// The page refuses a core built from other contracts (ADR 0092), and can only say "reload". This says
// why beforehand. It compares with `main`, which the site is behind while a deploy runs and for as
// long as `main` is red.
try {
  execFileSync('git', ['diff', '--quiet', 'origin/main', '--', 'contracts', 'bridge'], {
    cwd: repoRoot,
    stdio: 'ignore',
  });
} catch (error) {
  if (error.status === 1) {
    console.warn(
      'warning: contracts/ or bridge/ differ here from origin/main, which that core was ' +
        'built from. If the page says "different updates", build the core yourself.',
    );
  }
}
