# Sphanorama

A web app that captures a photo sphere with a phone and stitches it on that phone. No pixel leaves
the device. A C++20 core, compiled to WebAssembly, decides everything; a thin TypeScript shell holds
the screen and the browser's APIs; Python holds the tooling. Components are split by what is likely
to change (iDesign's "decomposition by volatility").

**Read `.claude/skills/sphanorama-engineering/SKILL.md` before working here.** It has the layer
rules, how to test each layer, where files go and what "done" means.

## The five things that are most expensive to get wrong

1. **Write the test first.** A stitch that is half a degree out looks right, and the target device is
   a phone. Where you do not know the right output, assert an invariant: `docs/00-principles.md` §0.2
   lists them.
2. **Respect the layers.** Clients call managers only. Managers never call managers. Engines hold no
   state and touch one resource access, the frame store. CI fails on an include that breaks this.
3. **Change the documents in the same commit** as the code that makes them false. Write a decision
   record when `docs/00-principles.md` § "When an ADR is required" says to.
4. **Before you add a component, name what it absorbs.** If `docs/02-volatility-map.md` already has an
   owner for that kind of change, extend the owner.
5. **Comments say why, never what,** about the code as it is now. The history of a change belongs in
   its commit message. A good name beats a comment, because it cannot go stale.

## Where things are

| Path | What |
| --- | --- |
| `contracts/cpp/` | The interfaces and value types. Everything else is written against these |
| `core/` | Managers, engines, resource access and utilities, with their tests. No browser code |
| `bridge/` | The WebAssembly boundary, and the only C++ that may use Emscripten |
| `shell/` | The page: `clients/` for screens, `access/` for browser APIs, `bridge/` for the worker and the calls into the core, `e2e/` for the browser tests |
| `tools/` | Generators, checkers, the dataset renderer, `gate.sh` |
| `docs/` | `01` scope and glossary, `03` architecture, `04` what runs where, `05` build and tests, `06` what is done and what is next, `adr/` decisions |

`contracts/ts/contracts.d.ts`, `contracts/cpp/sphanorama/codec.h`, `bridge/facade.generated.cpp` and
`shell/src/bridge/*.generated.ts` are generated. Change the C++ header and run
`uv run --locked tools/contract_gen.py`. Never edit them.

## Run and check

The README says what to install.

```sh
npm ci && node tools/fetch_core.mjs && npm run build:core && npm run dev   # the page, Node only
tools/format.sh                     # lays the code out, and says what the linter finds
tools/gate.sh                       # every check CI runs; read its last line
tools/gate.sh rules                 # one part of it: rules, native, asan or web
```

**Python runs through `uv`, never pip:** `uv run --locked tools/…` to run a tool, `uv add` to add a
dependency. The one exception is the dataset renderer, which needs its group named:
`uv run --locked --group datasets tools/synth_dataset.py`. The checkers stay standard library only.

## How work is reviewed and merged

- **Every change gets a pull request,** documents included. Its description is a few short bullets:
  what changed, what it decides, what is open.
- **Review it with `.claude/skills/sphanorama-review/SKILL.md`,** not with an outside bot. It starts
  one reviewer agent per lens. They publish their findings on the pull request, and the answers go
  there too, so that the reasons outlive the session.
- **Two rounds at most.** What is still open after the second goes to the maintainer as a list, and
  the maintainer decides.
- **The maintainer merges.** Never merge a pull request you were not asked to merge.
