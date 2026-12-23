# 0088 — One build ships, and it deploys when CI is green

**Status:** accepted; supersedes [ADR 0011](0011-single-threaded-build-for-github-pages.md), and in part
[ADR 0052](0052-opencv-enters-the-core-behind-a-build-flag.md) (the flag) and
[ADR 0069](0069-opencv-is-cross-compiled-for-the-browser.md) (the threaded build)

## Context

CI built five trees and one of them ships. The threaded WebAssembly build needs headers GitHub Pages
cannot send, and no code here starts a thread. It cost little until OpenCV had to be cross-compiled
for it too: six minutes of every run. The contracting build tested fused multiply-adds, which
WebAssembly does not have.

The deploy was a second workflow. It started on the same push as CI, built its own copy of the core,
and did not wait: a `main` that failed its native tests was published anyway.

## Decision

- **One WebAssembly build**, `wasm-release`, without threads. The threaded and contracting builds go,
  with their presets, budgets and checks. OpenCV stops being optional, since every build has it, and the engine that stood in for it goes.
- **One workflow.** The jobs `rules`, `native`, `asan` and `web` each run one part of
  `tools/gate.sh`. `deploy` needs all of them, runs on `main` only, and publishes the very bundle the
  browser tests ran against.
- **Only `deploy` may write to Pages.** Everything else reads. Actions are pinned by commit.
- **Compiled objects are cached, not build trees.** `ccache` compares content, so a new file date
  does not rebuild OpenCV. `main` saves the cache and pull requests read it.

## Consequences

- A red job on `main` leaves the last good site up.
- Runs on `main` wait for each other, so they deploy in order. Of several waiting, only the last one
  queued runs. A re-run of an older commit checks first whether `main` has moved on, and then deploys
  nothing.
- To deploy again, press "Run workflow" on `main`. "Re-run all jobs" fails at the last step, because
  the run then holds two bundles.
- A native build that fuses multiply-adds, such as one for ARM, is no longer tested.
- `capabilities()` still answers that there are no threads, and the page still shows it.

## Rejected alternative

*Keep the threaded build until there is a host for it.* Every pull request would keep paying for a
build nobody can open. When a host exists it comes back as one preset, OpenCV's thread pool, and tests
served with the two headers. The history has all three.
