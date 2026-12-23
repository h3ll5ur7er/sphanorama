---
name: sphanorama-engineering
description: Engineering principles, architecture rules, TDD workflow and repo structure for the Sphanorama photo-sphere codebase. Use this skill whenever you are writing, reviewing, planning or reorganising anything in this repository — code, tests, contracts, docs, ADRs, or commits — and especially before adding a component, changing an interface in contracts/, deciding where a new file belongs, or starting a feature. Also use it when asked where something should live, whether a change needs an ADR, why a layer rule exists, or how to test a piece of this system. Consult it before writing the first line, not after, since most of its value is in decisions that are expensive to reverse once code exists.
---

# Sphanorama engineering

A web app that captures a photo sphere and stitches it on the phone: a C++20 core compiled to
WebAssembly, a thin TypeScript shell, Python tooling. It is decomposed by volatility (iDesign). The
reasons are in `docs/`; this is the working reference.

Three things are not negotiable, each because of a specific way this project would go wrong:

1. **Tests come first.** You cannot tell a correct stitch from a nearly correct one by looking, and the
   target device is a phone, the worst debugger available.
2. **Documents are deliverables.** One that lags reality is worse than none, because people trust it.
3. **The layer rules are enforced in CI**, not merely written down.

## Before writing anything: where does this belong?

Most proposed components are variations of an existing one.

1. **Which volatility does it absorb?** Name it in one sentence. If `docs/02-volatility-map.md` has that
   axis, the owner exists: extend it.
2. **A new axis?** Add it to the map, with an ADR. This is rare.
3. **Which layer?**
   - Sequence, state, orchestration → **manager** (there are three; a fourth needs a strong case)
   - An algorithm, without state → **engine**
   - Adapting a device, store or API → **resource access**
   - Presentation and user intent → **client**
   - If it looks like two of these, it is two components.
4. **Could a client do this by calling the managers in order?** Then it is a client change.

If a feature fits nowhere, the volatility analysis missed an axis. Say so; do not force it into the
nearest component.

## The layer rules

```
Clients  →  Managers  →  Engines
                      →  ResourceAccess  →  Resources
```

- Clients call **managers only**. In `shell/src`, `clients/` never imports from `access/`; `main.ts` wires
  them together. A client reaching past a manager is doing business logic, or a manager method is
  missing.
- Managers call engines, resource accesses and utilities. They may skip the engine layer.
- Managers **never call other managers.** Where a use case spans two, the client sequences it.
- Engines hold **no state**, never call managers, never call each other, and touch one resource access:
  `IFrameStoreAccess`. Everything else is an argument. If an engine has to remember something, that is a
  named value the manager owns and passes back in (ADR 0016).
- A resource access talks to its resource only: no policy, no orchestration. It may also use
  `IFrameStoreAccess`, because a port that produces pixels has to put them somewhere (ADR 0021).
- Nothing calls upward. Results are return values. Progress is asked for, as `Poll` does.

`tools/layer_check.py` fails the build on a violating include or import. An exception is an ADR, not a
comment.

## Contracts

`contracts/cpp/sphanorama/` is the source of truth and the include root, with one interface per header
(ADR 0008). Its [README](../../../contracts/README.md) has the full rules. The ones people trip over:

- **Never edit a generated file:** `contracts/ts/contracts.d.ts`, `codec.h`, `bridge/facade.generated.cpp`,
  `shell/src/bridge/*.generated.ts`. Change the header and run `uv run --locked tools/contract_gen.py`. The
  generator refuses what it does not understand, so a header it cannot mirror fails the build.
- **`// @boundary` mirrors an interface into TypeScript; `// @facade` also generates the calls to it.** Only
  managers carry `@facade`.
- **Frames cross as `FrameRef` handles,** and `Pin` is the only way to a frame's bytes. Two reduced images
  leave the core as `FramePreview`s, and both were argued with arithmetic (ADR 0038, ADR 0071).
- **No exceptions.** Everything that can fail returns `Result<T>` with a code from a closed list. One
  product file, the OpenCV engine, is compiled with exceptions and catches them at its own edge
  (ADR 0052). A second one needs the same justification.
- **No `std::string_view` as a member of a contract type.** Nothing would own the bytes after decoding.
- **Declare only what somebody calls** (ADR 0089). A method comes in with its first caller.
- **Not every resource access has a second implementation.** `docs/03-architecture.md` §3.5 has the table.

Changing a contract is an architecture change: it needs an ADR and is reviewed as prose.

## Tests first

Write the test. See it fail for the reason you meant. Make it pass. Clean up.

| Layer | Write this first |
| --- | --- |
| Engine | A native GoogleTest with explicit inputs and an asserted output or invariant |
| Manager | A sequence test against the fakes in `core/test/support/`. If a manager is hard to test, a dependency has leaked |
| Resource access | A case in the shared suite in `core/test/resource_access/`, so that every implementation agrees (ADR 0010) |
| Boundary | The same bytes checked in C++ and in TypeScript, for each new value type |
| Client | What is decided: which reticle, what is said, what state. Never pixels |

**"I don't know the right answer yet"** is usually false. You know an invariant.
`docs/00-principles.md` §0.2 has the list worth reaching for, and the honest exceptions to all this:
spikes you throw away, browser plumbing, how a picture looks.

Where only accuracy matters, the first test is the **harness**: pictures with known truth, and a bound,
generous at first. `docs/05-toolchain-and-testing.md` §5.5 says how ours works. Do not score a matcher
in a repeating pattern, and do not hand it the exact answer as its starting point.

**Prove that each new test can fail.** Break the code, see that test fail, restore the code. A break that
changes nothing is the commonest trap: say beforehand which test should fail and why, and check that
the edit really applied. Restore with `cp` from a copy, then rebuild, because a restored source is not a
restored binary. Never use `git checkout -- <file>`: it throws away every other change in the file.

## Documents

- **Same commit.** If a change makes a sentence in `docs/` false, fix it in that commit.
- **State a fact once.** If one change makes you edit five documents, there are four copies too many.
- **Write an ADR** when `docs/00-principles.md` § "When an ADR is required" says to: four short sections,
  under 400 words. Never edit an old one into agreement with the present; supersede it, and point forward
  from its Status line.
- **Do not write** what the code already says, a copy of a contract header, or a status report.

## Comments say why

A comment explains why the code is the way it is, in one to three lines, about the code as it is now.
What the code does is the code's job. Spend the effort on a name first: `kPriorBoundDeg` and
`BearingsSpanAPlane` each replace a sentence and cannot go stale.

**Worth a comment:** a measurement and how it was taken; an alternative that lost; a danger the line does
not show; why a guard exists that looks unreachable; where a constant comes from.

**Not worth one:** what the next line does; what the code or the comment used to say, who found it, or
in which review (that is `git log`); a place given by distance or count, such as "twenty lines up".

## Where files go

`docs/00-principles.md` §0.6 has the tree. By **layer, not feature**: a planner's engine goes with the
engines, its test with the tests, its contract with the contracts. An implementation lives in a
directory named for its contract, such as `core/src/engines/pose_engine/orientation_pose_engine.cpp`.
Two implementations of one contract share the directory: they are one component.

## Definition of done

- [ ] The test was written first and failed for the intended reason.
- [ ] The change is the smallest thing that passes it.
- [ ] Documents are true again, in this commit. An ADR exists if one is due.
- [ ] **`tools/gate.sh` is green.** Run all of it, not the parts you think you touched. If a step is slow
      enough to skip, make it faster.

## Commits

One logical change, with its tests and documents. The message says *why*; the diff says what. Renames
and reformats go in their own commit. Never commit a red test to fix later.

## Working while the maintainer is away

This is a standing instruction to carry on, not to stop and wait:

1. **Build the next thing,** to the definition of done.
2. **Review it yourself.** Read the diff as an opponent would. A fix you make here is new code too, and
   needs the same care.
3. **Open a pull request. Every change gets one,** documents included: it is how the maintainer sees that
   work exists. The description is a few short bullets: what changed, what it decides, what is open. The
   reasoning goes into the commits, the ADR and the review threads.
4. **Review it with `sphanorama-review`,** not with an outside bot.
5. **Answer each finding on its thread.** Reproduce it first. Then fix it, or say with evidence why not.
6. **Two rounds at most.** What is left goes to the maintainer as a list, and the maintainer decides.
7. **Never merge** unless you were asked to merge that pull request.

Measure claims about tools. When a finding says what CI, the browser or floating point does, get the
number.

## Recurring mistakes

| Symptom | What it usually means |
| --- | --- |
| Adding a fourth manager | A variation of an existing use case. Check the volatility map |
| An engine holding state between calls | It is a manager, or the state belongs to the caller. If the contract leaves it nowhere else to live, the contract is wrong (ADR 0016) |
| A client importing an engine or a browser port | Business logic in the client, or a manager method that is missing |
| A break that leaves every test green | Often the edit did not apply, or put the old text back without its behaviour. Check that before you blame the test |
| A Python test that behaves like the old source | `__pycache__`. Try breaks with `PYTHONDONTWRITEBYTECODE=1` |
| A test that passes for another reason | Something refused the input earlier. Make the input valid in all but the one respect under test |
| A guard no test can reach | Ask whether the state can happen in life. If so, teach the fake to produce it. If not, delete the guard |
| A test that passes alone and fails in the suite | Run what CI runs. A filtered run is for debugging, not the check |
| A marker or reticle slightly in the wrong place | Ask which box its fractions are fractions *of*: the camera frame, the element, or the pixels on screen (ADR 0028) |
| Reaching for `cv::Stitcher` | ADR 0005. It cannot redo one cell, use the sensor's directions, or steer a seam |
| A rollback that destroys what it protected | Ask what the thing being undone *is*. Forgetting an adopted frame deletes the user's photo. A small leak is cheaper |
| A pixel buffer in an interface | Use `FrameRef`, and pin inside the core |
| Browser types in `core/` | A resource-access contract is missing or leaking |
| Full-size bursts kept in memory for the whole sphere | About 9 GB. Frames are capped at 1280 pixels, and a finished cell goes to the spill file |
| Taking the sensor's direction as truth | It starts and limits the search. Rotations and the focal length are estimated |

## Reading order

`docs/00-principles.md` (why these rules) → `docs/01-scope.md` (what we build, and the glossary) →
`docs/03-architecture.md` (components, call rules, use cases) → `docs/02-volatility-map.md` (who owns which
change) → `contracts/` → `docs/04-runtime-topology.md` (threads, memory, storage).
