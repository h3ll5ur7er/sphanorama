// Runs the contract suites of core/test/resource_access over the browser's C++ ports, under node.
//
// The ports and the hosts they call are the ones that ship. Made up is what a browser gives those
// hosts (page.mjs).
//
// Usage:  node bridge/test/ports.mjs [build/wasm-release] [--gtest_filter=...]
import { resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { createContext, Script } from 'node:vm';
import { build as bundle } from 'vite';

// Until the tests say otherwise: a program that never got to them has not passed.
process.exitCode = 1;

const [build = 'build/wasm-release', ...flags] = process.argv.slice(2);
const program = pathToFileURL(resolve(build, 'bin/sphanorama_port_tests.mjs')).href;

const [
  {
    output: [page],
  },
] = await bundle({
  configFile: false,
  logLevel: 'warn',
  build: {
    write: false,
    minify: false,
    target: 'esnext',
    lib: { entry: fileURLToPath(new URL('page.mjs', import.meta.url)), formats: ['iife'], name: 'page' },
  },
});

// Some hosts answer with a promise, and a test cannot wait for one. In a context like this one, what is
// waiting on a promise runs as soon as a script has ended, before `runInContext` returns.
const context = createContext(
  { console, crypto, setTimeout, clearTimeout, TextEncoder, TextDecoder },
  { microtaskMode: 'afterEvaluate' },
);
new Script(page.code).runInContext(context);
const nothing = new Script('');

const module = { arguments: flags, onExit: (code) => process.exit(code) };
module.page = context.page.createPage(module, () => nothing.runInContext(context));

const { default: run } = await import(program);
await run(module);
