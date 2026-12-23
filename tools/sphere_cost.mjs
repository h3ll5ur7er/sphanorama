/**
 * Fails when building a sphere takes more work than it did.
 *
 * It takes one sphere and builds it with the core that ships (bridge/test/sphere.mjs), and counts the
 * instructions that the core runs. Not milliseconds: the same build takes twice as long on a busy machine,
 * and CI gives us another machine each time. The count is the same to the last instruction.
 *
 * It is blind to what an instruction waits for, such as the result of the one before or memory that is in
 * no cache, and to the page's own code. So the time is shown beside it, for a person to read.
 *
 * Usage:  node tools/sphere_cost.mjs [build/wasm-release/bridge]
 */
import { readFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { runnerImport } from 'vite';

import { countInstructions } from './count_instructions.mjs';

const LONGEST = 'longest poll';

/**
 * The most that each stage may run, in millions of instructions: what it ran when the limit was set, and
 * a twentieth more. No more than that, because a slowdown made of instructions that wait for each other
 * adds only a third as much to the count as to the time.
 *
 * The longest poll has a limit too, since the guide on the page stands still for that long. The solve is a
 * single poll and goes round until it settles, which moves with every match, so it has the same one.
 */
export const LIMITS = {
  Features: 40200,
  PairwiseMatching: 7660,
  GlobalSolve: 1160,
  CoverageCheck: 145,
  Projecting: 12600,
  [LONGEST]: 1160,
};

/** What was run beside what may be, and what is wrong with it, or null. */
export function judge(spent, limits) {
  const faultOf = (ran, limit) => {
    if (ran === undefined) return 'DID NOT RUN';
    if (limit === undefined) return 'HAS NO LIMIT';
    return ran > limit ? 'OVER' : null;
  };
  return Object.keys({ ...limits, ...spent }).map((what) =>
    ({ what, ran: spent[what], limit: limits[what], fault: faultOf(spent[what], limits[what]) }));
}

async function measure(build) {
  const { module: { takeSphere } } = await runnerImport(
    fileURLToPath(new URL('../bridge/test/sphere.mjs', import.meta.url)),
    { configFile: false, logLevel: 'warn' },
  );
  const { default: factory } = await import(pathToFileURL(join(build, 'sphanorama-core.js')).href);
  const counting = countInstructions(readFileSync(join(build, 'sphanorama-core.wasm')));

  let counter;
  const sphere = await takeSphere(factory, async (imports, done) => {
    const { instance } = await WebAssembly.instantiate(counting, imports);
    counter = instance.exports.instructions;
    done(instance);
  });

  const spent = {};
  const seconds = {};
  let longest = 0;
  const built = await sphere.build(async (stage, poll) => {
    const [before, started] = [counter.value, process.hrtime.bigint()];
    const answer = await poll();
    const ran = Number(counter.value - before) / 1e6;
    spent[stage] = (spent[stage] ?? 0) + ran;
    seconds[stage] = (seconds[stage] ?? 0) + Number(process.hrtime.bigint() - started) / 1e9;
    longest = Math.max(longest, ran);
    return answer;
  });
  if (built.framesTotal !== sphere.cells) {
    throw new Error(`the build read ${built.framesTotal} photos of ${sphere.cells}`);
  }
  return { cells: sphere.cells, spent: { ...spent, [LONGEST]: longest }, seconds };
}

async function main(build) {
  const { cells, spent, seconds } = await measure(build);
  console.log(`a sphere of ${cells} cells, in millions of instructions`);
  const results = judge(spent, LIMITS);
  for (const { what, ran = 0, limit = 0, fault } of results) {
    const took = what in seconds ? `, ${seconds[what].toFixed(2)} s on this machine` : '';
    console.log(`  ${what}: ${ran.toFixed(1)} of ${limit} ${fault ?? 'ok'}${took}`);
  }
  if (results.every(({ fault }) => fault === null)) return;
  console.error('\nBuilding a sphere takes more work than it may. Make it cheaper, or raise the limit in '
    + 'tools/sphere_cost.mjs in the same commit, and say in its message what the work buys.');
  process.exitCode = 1;
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
  await main(resolve(process.argv[2] ?? 'build/wasm-release/bridge'));
}
