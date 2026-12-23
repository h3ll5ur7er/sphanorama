// Copies the built WASM core into the shell's static assets.
//
// The core is an artifact of the C++ build, not a source file, so it is staged rather than
// committed. It goes into a directory named by its content, so that a phone which has it can keep it
// for as long as the name stays the same (ADR 0100). One name for both files, because the glue finds
// the module beside it and neither works with another build's.
import { createHash } from 'node:crypto';
import { access, cp, mkdir, readFile, readdir, rm } from 'node:fs/promises';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const from = resolve(repoRoot, 'build/wasm-release/bridge');
const to = resolve(repoRoot, 'shell/public/core');

try {
  await access(from);
} catch {
  console.error(
    `no core build at ${from}\n` +
      `build it first:\n  source ~/emsdk/emsdk_env.sh\n  cmake --preset wasm-release && cmake --build build/wasm-release`,
  );
  process.exit(1);
}

// Everything the link step emitted for the module: the set moves with the toolchain, and a file left behind is a 404 on the phone rather than a failed build.
const emitted = (await readdir(from))
  .filter((name) => name.startsWith('sphanorama-core.') && !name.endsWith('.a'))
  .sort();

if (!emitted.includes('sphanorama-core.js') || !emitted.includes('sphanorama-core.wasm')) {
  console.error(
    `${from} has no linked module — expected sphanorama-core.js and .wasm, found: ` +
      `${emitted.join(', ') || '(nothing)'}`,
  );
  process.exit(1);
}

// OpenCV writes how it was built into the module, and cmake/opencv.cmake leaves out what differs in each
// build. Left in, every deploy would be another core for every phone to download.
const [byChance] =
  (await readFile(resolve(from, 'sphanorama-core.wasm'), 'latin1')).match(
    /^ *(Timestamp: +\S+|Host: +\S+ \d\S*)/m,
  ) ?? [];
if (byChance) {
  console.error(
    `the core says "${byChance.trim()}", so that no two builds of it are the same.\n` +
      'Build it again, or fetch one: node tools/fetch_core.mjs',
  );
  process.exit(1);
}

const digest = createHash('sha256');
for (const name of emitted) digest.update(name).update(await readFile(resolve(from, name)));
const named = digest.digest('hex').slice(0, 16);

// The whole of shell/public ships, so the core staged before this one has to go.
await rm(to, { recursive: true, force: true });
await mkdir(resolve(to, named), { recursive: true });
for (const name of emitted) {
  await cp(resolve(from, name), resolve(to, named, name));
}
console.log(`staged the core into shell/public/core/${named}: ${emitted.join(', ')}`);
