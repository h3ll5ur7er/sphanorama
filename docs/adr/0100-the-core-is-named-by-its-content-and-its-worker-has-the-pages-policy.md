# 0100 — The core is named by its content, and its worker has the page's policy

**Status:** accepted; amends [0092](0092-a-page-and-a-core-compare-their-contracts.md)

## Context

The core is 0.7 MB of the app's 0.8. Its address was the same in every deploy, so the service worker fetched it
past the browser's cache: twice on a first visit, and again with every deploy. A new page could also meet an old
core.

The page's Content-Security-Policy lets nothing be sent to another origin. The worker that has the photos
took its policy from its own response, and GitHub Pages sends none.

## Decision

**The build puts the core in a directory named by a hash of its files** and writes that name into the page.
OpenCV's build time and kernel version stay out of the core, or each build would have a new name.

**The app opens from the phone.** The service worker keeps one whole deploy and answers from it, without asking
the network. Behind the open app the browser looks for a new deploy, and the service worker takes it in. The next
launch opens it. A deploy that does not arrive whole is not taken, and is tried again.

**The page's script carries the worker's, and starts it from a blob.** Such a worker takes over the policy of the
page that made it.

## Consequences

- A first visit downloads the core once, the next none, and a deploy only a core that changed.
- A page and a core of two deploys never meet. The check of ADR 0092 stays, for a checkout whose core was
  built from other contracts.
- **A new version shows at the second launch after a deploy.** A launch never waits for a signal, however weak.
- A tab that is open through a deploy keeps running, in the middle of a capture too.
- The service worker has no policy, and never has a photo. No policy stops a page from navigating elsewhere.
- CI tests this in Chromium. By hand, a first visit, a deploy and a start without a network also worked in
  Firefox 162 and WebKitGTK 2.52. Not tried in Safari on a phone.

## Rejected alternatives

- **The page from the network first.** On a slow line the page's 3 KB arrived, and the app then waited 38 seconds
  for its core, with a whole version on the phone.
- **A blob that only imports the worker's file.** Firefox asks the site for that file, and not the service
  worker. The first launch after a deploy did not start there, and none without a network.
- **The service worker adds the header to the worker's file.** That covers neither the first visit nor a browser
  without a service worker.
- **Preloading the module as well as its glue.** Ready 0.4 s sooner at 1.6 Mbit/s, but a browser that does not
  join the page's request and the worker's would download it twice.
