// Finishes the service worker against the build it will actually ship with.
//
// Two things sw.js cannot know from source: what the assets are called (Vite hashes them, and the
// WASM core is staged in by tools/stage_core.mjs) and which build this is. Both have to be
// stamped in after the bundle exists, or the worker caches nothing on install and serves the
// first build it ever saw for as long as sw.js stays byte-identical.
//
// Usage: node tools/build_sw.mjs [directory]      without one, dist/
import { readFile, writeFile, readdir, stat } from 'node:fs/promises';
import { createHash } from 'node:crypto';
import { dirname, join, relative, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const dist = resolve(repoRoot, process.argv[2] ?? 'dist');
const base = process.env.SPHANORAMA_BASE ?? '/';

// Everything the app needs to start with no network. Source maps and the worker itself are not
// on it: one is a debugging aid and the other is what is doing the caching. Nor are the PNG icons,
// which a phone reads once, when it puts the app on the home screen.
const PRECACHE_EXTENSIONS = ['.html', '.css', '.js', '.wasm', '.webmanifest', '.svg', '.txt'];
const EXCLUDED = new Set(['sw.js']);

async function walk(directory) {
  const found = [];
  for (const entry of await readdir(directory)) {
    const full = join(directory, entry);
    if ((await stat(full)).isDirectory()) found.push(...(await walk(full)));
    else found.push(full);
  }
  return found;
}

const files = (await walk(dist))
  .map((file) => relative(dist, file).split('\\').join('/'))
  .filter((name) => !EXCLUDED.has(name))
  .filter((name) => !name.endsWith('.map'))
  .filter((name) => PRECACHE_EXTENSIONS.some((extension) => name.endsWith(extension)))
  .sort();

if (files.length === 0) {
  console.error(`nothing to precache in ${dist} — run the build first`);
  process.exit(1);
}

// The build id is a hash of the bytes, not a timestamp or a counter: two builds of the same
// source produce the same id, so a redeploy that changed nothing does not evict a warm cache,
// and any deploy that changed something gets a new one for free. The worker's own script is among them, or a
// new one would fill the cache that the one in charge answers from.
let source = await readFile(join(dist, 'sw.js'), 'utf8');
const digest = createHash('sha256').update(source);
for (const name of files) {
  digest.update(name);
  digest.update(await readFile(join(dist, name)));
}
const buildId = digest.digest('hex').slice(0, 16);

// Only a name that visibly ends in a hash from Vite or tools/stage_core.mjs. Anything else is fetched
// again with every deploy, which costs a download where the other mistake would keep a stale file.
const namedByContent = (name) =>
  /^assets\/.+-[\w-]{8}\.\w+$/.test(name) || /^core\/[0-9a-f]{16}\//.test(name);
const url = (name) => `${base}${name}`.replace(/\/{2,}/g, '/');

const filled = {
  __BUILD_ID__: buildId,
  __PAGE_HASH__: createHash('sha256')
    .update(await readFile(join(dist, 'index.html')))
    .digest('hex'),
  __NAMED_BY_CONTENT__: JSON.stringify(files.filter(namedByContent).map(url), null, 2),
  __SAME_NAME__: JSON.stringify(files.filter((name) => !namedByContent(name)).map(url), null, 2),
};

for (const [placeholder, value] of Object.entries(filled)) {
  if (!source.includes(placeholder)) {
    // A placeholder left in ships a worker that will not even start. Better to fail the build.
    console.error(`sw.js has no ${placeholder} to replace — did the template change?`);
    process.exit(1);
  }
  source = source.replace(placeholder, value);
}

await writeFile(join(dist, 'sw.js'), source);

console.log(`sealed sw.js: build ${buildId}, ${files.length} precached files`);
