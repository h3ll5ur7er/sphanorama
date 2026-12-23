// @vitest-environment node
// The service worker, run against fakes. It is a classic script with placeholders that
// `tools/build_sw.mjs` fills, so it is filled the same way here and evaluated with a stand-in
// `self` rather than imported.
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import script from '../public/sw.js?raw';

const PAGE = 'https://example.test/index.html';
const CORE = 'https://example.test/core/0123456789abcdef/sphanorama-core.wasm';

interface Installing {
  // What install asked the browser for.
  requests: Request[];
  // What it copied from a cache that was there before.
  copied: string[];
  // Whether the promise install handed `waitUntil` has settled.
  settled: () => boolean;
  // Lets the requests finish.
  fill: () => void;
}

/** Runs the script with one file of each kind to cache, and answers what it does at each event. */
function handlersWith(fakeCaches: unknown, fakeFetch: unknown = undefined) {
  const source = script
    .replace('__BUILD_ID__', 'test')
    .replace('__NAMED_BY_CONTENT__', JSON.stringify([CORE]))
    .replace('__SAME_NAME__', JSON.stringify([PAGE]));
  const handlers = new Map<string, (event: unknown) => void>();
  const fakeSelf = {
    addEventListener: (type: string, handler: (event: unknown) => void) => {
      handlers.set(type, handler);
    },
    skipWaiting: () => {},
    location: new URL(PAGE),
  };
  new Function('self', 'caches', 'fetch', source)(fakeSelf, fakeCaches, fakeFetch);
  return handlers;
}

/** Runs install. `kept` is what an earlier deploy's cache has. */
async function installing({ kept = [] as string[] } = {}): Promise<Installing> {
  const requests: Request[] = [];
  const copied: string[] = [];
  let fill = () => {};
  const filled = new Promise<void>((resolve) => { fill = resolve; });
  const fakeCaches = {
    match: async (url: string) => (kept.includes(url) ? new Response(url) : undefined),
    open: async () => ({
      add: (request: Request) => { requests.push(request); return filled; },
      addAll: (all: Request[]) => { requests.push(...all); return filled; },
      put: async (url: string) => { copied.push(url); },
    }),
  };
  let settled = false;
  handlersWith(fakeCaches).get('install')?.({
    waitUntil: (p: Promise<unknown>) => { void p.finally(() => { settled = true; }); },
  });
  // Long enough for the caches to answer and the requests to be made.
  for (let i = 0; i < 10; i += 1) await Promise.resolve();
  return { requests, copied, settled: () => settled, fill };
}

const asked = (install: Installing) =>
  Object.fromEntries(install.requests.map((request) => [request.url, request.cache]));

describe('the service worker install', () => {
  it('fetches what keeps its name past the HTTP cache, which may hold the last deploy\'s', async () => {
    expect(asked(await installing())[PAGE]).toBe('reload');
  });

  it('takes what is named by its content from the HTTP cache, however old it is there', async () => {
    // On a first visit the page has just downloaded it, on a slow line more than ten minutes ago.
    const install = await installing();
    expect(asked(install)[CORE]).toBe('force-cache');
    expect(install.copied).toEqual([]);
  });

  it('asks for nothing that an earlier deploy\'s cache has under the same content name', async () => {
    const install = await installing({ kept: [CORE, PAGE] });
    expect(install.copied).toEqual([CORE]);
    expect(Object.keys(asked(install))).toEqual([PAGE]);
  });

  it('is not done until the cache is filled', async () => {
    // A worker that activates before its cache holds the shell claims the page and then has
    // nothing to answer it with offline.
    const install = await installing();
    expect(install.settled()).toBe(false);
    install.fill();
    for (let i = 0; i < 10; i += 1) await Promise.resolve();
    expect(install.settled()).toBe(true);
  });
});

describe('opening the app', () => {
  beforeEach(() => { vi.useFakeTimers(); });
  afterEach(() => { vi.useRealTimers(); });

  /** What the app is opened with, or null while it still waits. `network` is what the network does. */
  function opening(network: Promise<Response>, { cached = true } = {}) {
    const answer: { page: string | null; failed: unknown } = { page: null, failed: null };
    handlersWith(
      { open: async () => ({ match: async () => (cached ? new Response('cached') : undefined) }) },
      () => network,
    ).get('fetch')?.({
      request: { method: 'GET', url: PAGE, mode: 'navigate' },
      respondWith: (response: Promise<Response>) => {
        response.then(async (page) => { answer.page = await page.text(); },
          (cause: unknown) => { answer.failed = cause; });
      },
    });
    return answer;
  }
  const never = new Promise<Response>(() => {});

  it('shows what the network has, and what is cached where it has nothing', async () => {
    const online = opening(Promise.resolve(new Response('new')));
    const offline = opening(Promise.reject(new Error('no network')));
    await vi.advanceTimersByTimeAsync(0);
    expect([online.page, offline.page]).toEqual(['new', 'cached']);
  });

  it('does not wait long for a signal too weak to answer', async () => {
    const weak = opening(never);
    await vi.advanceTimersByTimeAsync(2900);
    expect(weak.page).toBeNull();
    await vi.advanceTimersByTimeAsync(200);
    expect(weak.page).toBe('cached');
  });

  it('waits for as long as it takes where nothing is cached', async () => {
    let answer = (_: Response) => {};
    const weak = opening(new Promise((resolve) => { answer = resolve; }), { cached: false });
    await vi.advanceTimersByTimeAsync(60_000);
    expect(weak).toEqual({ page: null, failed: null });
    answer(new Response('new'));
    await vi.advanceTimersByTimeAsync(0);
    expect(weak.page).toBe('new');
  });

  it('says that there is no network where nothing is cached', async () => {
    const offline = opening(Promise.reject(new Error('no network')), { cached: false });
    await vi.advanceTimersByTimeAsync(0);
    expect(String(offline.failed)).toContain('no network');
  });
});
