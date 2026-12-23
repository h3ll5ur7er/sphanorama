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
The service worker copies a file named by its content from the cache before, or from the browser's own. It
fetches everything else anew, the page at each launch. If that takes more than three seconds, the app opens
with the cached page, whose files are cached beside it.

**The page starts the worker from a blob that imports it.** Such a worker takes over the policy of the page
that made it.

## Consequences

- A first visit downloads the core once, the next none, and a deploy only a core that changed. The old one
  goes with its cache.
- A page and a core of two deploys never meet. The check of ADR 0092 stays, for a checkout whose core was
  built from other contracts.
- A tab that is open through a deploy keeps running, in the middle of a capture too: it has loaded all it
  needs. Its next load is the new version. One that is only starting at that moment can miss a file, and needs
  a reload.
- `worker-src` allows blobs, which are held by the same policy.
- The service worker has no policy, and never has a photo. No policy stops a page from navigating elsewhere.
- Tested in Chromium. For Safari and Firefox we have only read that a blob's worker takes over the policy and
  the service worker.

## Rejected alternatives

- **The service worker adds the header to the worker's file.** The first visit would not be covered, nor a
  browser that has no service worker.
- **Preloading the module as well as its glue.** The app is ready 0.4 s sooner at 1.6 Mbit/s. But the tag is
  the page's and the request the worker's. Chromium joins them; a browser that does not would download twice.
