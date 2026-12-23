// Keeps the whole app on the phone and opens it from there (ADR 0100). Written by hand, because a
// generator would be more configuration than this is code.
//
// tools/build_sw.mjs fills in the placeholders once the bundle exists. A worker that cannot name what it
// caches caches nothing on install, and one whose cache name never changes serves the first build it saw
// forever.
const CACHE = 'sphanorama-shell-__BUILD_ID__';
const PAGE_HASH = '__PAGE_HASH__';
// These have a hash of their content in the name, so one of that name is the right one wherever it is.
const NAMED_BY_CONTENT = __NAMED_BY_CONTENT__;
// These have the same name in every deploy, whatever is in them.
const SAME_NAME = __SAME_NAME__;

// Every cache this app has ever made shares this prefix. Nothing else on the origin does — which
// matters on GitHub Pages, where every project site of an account shares one origin and deleting
// "all caches except mine" would take out someone else's app.
const CACHE_PREFIX = 'sphanorama-shell-';

// The page has two addresses, and this is the one it is cached under.
const PAGE = 'index.html';
const HOME = new URL('./', self.location).pathname;

self.addEventListener('install', (event) => {
  // The page that is open has loaded all it needs, so nothing is waited for: a phone's tab may stay open
  // for weeks.
  self.skipWaiting();
  // A first visit is not controlled by this worker, so its requests never reach the fetch handler below.
  event.waitUntil((async () => {
    const cache = await caches.open(CACHE);
    await Promise.all([
      ...NAMED_BY_CONTENT.map(async (url) => {
        // From the last deploy's cache, or else from what the browser kept of the page's own requests. It
        // also keeps that a file was not there, and then the site is asked.
        const kept = await caches.match(url);
        const add = (how) => cache.add(new Request(url, { cache: how }));
        await (kept ? cache.put(url, kept) : add('force-cache').catch(() => add('reload')));
      }),
      // Past what the browser kept, which can be the last deploy's.
      cache.addAll(SAME_NAME.map((url) => new Request(url, { cache: 'reload' }))),
    ]);
    // The site has a cache of its own in front, which can still have the last deploy's page. Kept with
    // these files, that one would open to nothing. A failed install is tried again at the next launch.
    const page = await (await cache.match(PAGE)).arrayBuffer();
    const hash = [...new Uint8Array(await crypto.subtle.digest('SHA-256', page))]
      .map((byte) => byte.toString(16).padStart(2, '0')).join('');
    if (hash !== PAGE_HASH) throw new Error('the site answered with the page of another deploy');
  })());
});

self.addEventListener('activate', (event) => {
  event.waitUntil((async () => {
    const others = (await caches.keys())
      .filter((name) => name.startsWith(CACHE_PREFIX) && name !== CACHE);
    // They come in the order they were made. The last stays, because the launch that found this version
    // opened that one, and may still be loading it.
    await Promise.all(others.slice(0, -1).map((name) => caches.delete(name)));
    await self.clients.claim();
  })());
});

self.addEventListener('fetch', (event) => {
  const request = event.request;
  const { origin, pathname } = new URL(request.url);
  if (request.method !== 'GET' || origin !== self.location.origin) return;

  event.respondWith((async () => {
    // Never the network first, for the page either: on a weak signal a new page arrives, and the core it
    // needs does not. The launch after the one that finds a new version opens it.
    const cache = await caches.open(CACHE);
    const kept = await cache.match(pathname === HOME ? PAGE : request, { ignoreSearch: true })
      ?? await caches.match(request);
    return kept ?? fetch(request);
  })());
});
