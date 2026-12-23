# 0092 — A page and a core compare their contracts before either calls the other

**Status:** accepted; amended by [0100](0100-the-core-is-named-by-its-content-and-its-worker-has-the-pages-policy.md)

## Context

The page and the core are fetched and cached separately, and the core's URL does not change between
deploys. The first launch after a deploy can therefore pair the new page with the old core. Each reads the
other's bytes by position, so a method that lost an argument, or a struct that gained a field, is misread.
Most such calls answer "malformed arguments", but only after others have already gone through: a new
capture could erase the last one and then fail on every photo.

[ADR 0074](0074-heading-is-trusted-slowly-and-tilt-quickly.md) gave the motion data a version of
its own, raised by hand. Nothing did that for the rest of the contract.

## Decision

The generator takes one number from both codecs, from the name, arguments and answer of every method, and
from the text of the `EM_JS` functions in `bridge/`, through which the core calls the page. It writes the number into the core and into the page. At boot the page compares
them. If they differ, or the core has none, it offers nothing and says that the page and the core are from
different updates.

## Consequences

- The first launch after a deploy that changes one of these asks for a reload. A deploy that does not is not
  affected, and nor is a comment.
- A change that leaves the bytes alone, such as a renamed argument, also changes the number. It costs one
  reload.
- Whoever changes an `EM_JS` function runs the generator again. CI fails if they do not.
- The motion data keeps its own version, raised by hand. The order of its numbers is written in
  `motion_sample_layout.cpp` and `capture-host.ts`, where the generator does not look.
- An old page with a new core does not ask, since it does not know the question.

## Rejected

- **A version raised by hand.** Forgetting it is the failure this is for, and it had just been forgotten.
- **Comparing the names of the methods.** The method that broke kept its name.
- **A new URL for the core with each deploy.** It removes the mismatch and is the better end. It needs the
  service worker and the build to agree on the name, and belongs with the work on delivery. Until then a
  mismatch costs a reload, and no capture.
