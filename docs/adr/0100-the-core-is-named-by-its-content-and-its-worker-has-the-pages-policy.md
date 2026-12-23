# 0100 — The core is named by its content, and its worker has the page's policy

**Status:** accepted; amends [0092](0092-a-page-and-a-core-compare-their-contracts.md)

## Context

The core is 0.7 MB of the app's 0.8. Its address was the same in every deploy, so the service worker had to
fetch it past the browser's cache: a first visit downloaded it twice, and every deploy once more. A new page
could also meet an old core.

The page's Content-Security-Policy lets nothing be sent to another origin. The worker that has the photos
took its policy from its own response, and GitHub Pages sends none.

## Decision

**The build puts the core in a directory named by a hash of its files** and writes that name into the page.
OpenCV's build time and kernel version stay out of the core, or each build would have a new name.

**The app opens from the phone.** The service worker keeps one whole deploy and answers from it, without asking
the network. Behind the open app the browser looks for a new deploy, and the service worker takes it in: a file named
by its content from the cache before or from the browser's own, everything else anew. The next launch opens it.
A deploy that does not arrive whole, or with another deploy's page, is not taken, and is tried again.

**The page starts the worker from a blob that imports it.** Such a worker takes over the policy of the page
that made it.

## Consequences

- A first visit downloads the core once, the next none, and a deploy only a core that changed. The old one
  goes with its cache.
- A page and a core of two deploys never meet. The check of ADR 0092 stays, for a checkout whose core was
  built from other contracts.
- **A new version shows at the second launch after a deploy.** The first finds it.
- A launch never waits for a signal, however weak.
- A tab that is open through a deploy keeps running, in the middle of a capture too: it has loaded all it
  needs. For one that is still starting, the last deploy's cache stays until the deploy after.
- `worker-src` allows blobs, which are held by the same policy.
- The service worker has no policy, and never has a photo. No policy stops a page from navigating elsewhere.
- Tested in Chromium. For Safari and Firefox we have only read that a blob's worker takes over the policy and
  the service worker.

## Rejected alternatives

- **The page from the network first, and from the cache after three seconds.** Somebody would get each deploy at
  once. But the page is 3 KB and the core 700: on a slow line the page arrived and the app then waited 38
  seconds for its core, with a whole version on the phone.
- **The service worker adds the header to the worker's file.** The first visit would not be covered, nor a
  browser that has no service worker.
- **Preloading the module as well as its glue.** The app is ready 0.4 s sooner at 1.6 Mbit/s. But the tag is
  the page's and the request the worker's. Chromium joins them; a browser that does not would download twice.
