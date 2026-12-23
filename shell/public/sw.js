// Offline shell. Written by hand, because a generator would be more configuration than this is code.
//
// tools/build_sw.mjs fills in the three placeholders once the bundle exists. A worker that cannot name
// what it caches caches nothing on install, and one whose cache name never changes serves the first
// build it saw forever.
const CACHE = 'sphanorama-shell-__BUILD_ID__';
// These have a hash of their content in the name, so one of that name is the right one wherever it is.
const NAMED_BY_CONTENT = __NAMED_BY_CONTENT__;
// These have the same name in every deploy, whatever is in them.
const SAME_NAME = __SAME_NAME__;

// Every cache this app has ever made shares this prefix. Nothing else on the origin does — which
// matters on GitHub Pages, where every project site of an account shares one origin and deleting
// "all caches except mine" would take out someone else's app.
const CACHE_PREFIX = 'sphanorama-shell-';

// How long somebody who opens the app waits for a signal too weak to answer, where the cache could.
const LAUNCH_MS = 3000;

self.addEventListener('install', (event) => {
  // The page that is open has loaded all it needs, so nothing is waited for: a phone's tab may stay open
  // for weeks (ADR 0100).
  self.skipWaiting();
  // The first visit is not controlled by this worker, so its requests never reach the fetch handler
  // below, and going offline after that visit would find an empty cache.
  event.waitUntil((async () => {
    const cache = await caches.open(CACHE);
    await Promise.all([
      ...NAMED_BY_CONTENT.map(async (url) => {
        // From the last deploy's cache, or else from what the browser kept of the page's own requests.
        const kept = await caches.match(url);
        if (kept) await cache.put(url, kept);
        else await cache.add(new Request(url, { cache: 'force-cache' }));
      }),
      // Past what the browser kept, which can be the last deploy's.
      cache.addAll(SAME_NAME.map((url) => new Request(url, { cache: 'reload' }))),
    ]);
  })());
});

self.addEventListener('activate', (event) => {
  event.waitUntil((async () => {
    const names = await caches.keys();
    await Promise.all(names
      .filter((name) => name.startsWith(CACHE_PREFIX) && name !== CACHE)
      .map((name) => caches.delete(name)));
    await self.clients.claim();
  })());
});

self.addEventListener('fetch', (event) => {
  const request = event.request;
  if (request.method !== 'GET' || new URL(request.url).origin !== self.location.origin) return;

  event.respondWith((async () => {
    const cache = await caches.open(CACHE);

    // The page comes from the network, so that somebody who opens the app gets this deploy and not the
    // last. Asked for anew, because an old page names files that the site no longer has, and the browser
    // would keep one for ten minutes. Not stored, because the cache holds one whole build: a newer page
    // in it would name a core that it lacks, and the app would not open offline.
    if (request.mode === 'navigate') {
      const cached = await cache.match(request) ?? await cache.match('index.html');
      const fresh = fetch(request, { cache: 'no-cache' });
      if (!cached) return fresh;
      const late = new Promise((resolve) => { setTimeout(resolve, LAUNCH_MS, cached); });
      return Promise.race([fresh.catch(() => cached), late]);
    }

    const cached = await cache.match(request);
    if (cached) return cached;
    const response = await fetch(request);
    // Awaited: respondWith can settle and the worker be terminated before an unawaited put has
    // written anything, so the entry silently never lands.
    if (response.ok) await cache.put(request, response.clone());
    return response;
  })());
});
