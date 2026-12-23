// The WebAssembly accuracy step passes only when every detector was measured. The real program
// always answers well, so these stand a fake one in its place.
import { spawnSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { afterEach, describe, expect, it } from 'vitest';

const repoRoot = join(dirname(fileURLToPath(import.meta.url)), '..');
const PANORAMA = 'core/test/data/panoramas/small_hangar_01_1k.jpg';

let dir;
afterEach(() => rmSync(dir, { recursive: true, force: true }));

function run({ panorama = PANORAMA, solved = 3, exit = 0, runner = true } = {}) {
  dir = mkdtempSync(join(tmpdir(), 'wasm-accuracy-'));
  mkdirSync(join(dir, 'bin'));
  if (runner) {
    writeFileSync(
      join(dir, 'bin', 'sphanorama_wasm_accuracy.cjs'),
      `
      const arg = process.argv[2];
      if (arg === '--detectors') { console.log(3); process.exit(0); }
      if (arg === '--ring') { console.log('2 16 12 ${panorama}'); process.exit(0); }
      require('node:fs').accessSync(arg + '/truth.json');
      for (let i = 0; i < ${solved}; i += 1) console.log('[wasm-solved] detector=' + i);
      process.exit(${exit});
    `,
    );
  }
  const result = spawnSync('bash', [join(repoRoot, 'tools/wasm_accuracy.sh'), dir], {
    cwd: repoRoot,
    encoding: 'utf8',
  });
  return { status: result.status, output: result.stdout + result.stderr };
}

// Rendering starts Python, which can take longer than a unit test is given.
describe('the WebAssembly accuracy step', { timeout: 60_000 }, () => {
  it('passes a program that measured every detector, and shows the table', () => {
    const { status, output } = run();
    expect(output).toContain('[wasm-solved] detector=2');
    expect(status).toBe(0);
  });

  it('fails when a detector was not measured', () => {
    const { status, output } = run({ solved: 2 });
    expect(output).toContain('measured 2 of 3 detectors');
    expect(status).not.toBe(0);
  });

  it('fails when a detector missed its bound', () => {
    expect(run({ exit: 1 }).status).not.toBe(0);
  });

  it('fails when the ring does not render', () => {
    expect(run({ panorama: 'README.md' }).status).not.toBe(0);
  });

  it('fails when the build has no program', () => {
    expect(run({ runner: false }).status).not.toBe(0);
  });
});
