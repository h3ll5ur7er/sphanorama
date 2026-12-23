# Fix plan: every finding of both reviews

Covers all 62 findings of [REVIEW.md](REVIEW.md), all 86 of [REVIEW-2.md](REVIEW-2.md), its nits, and the 11
open issues. Written at 6e70476. Strike work as it lands, and delete this file with the two reviews.

## In short

Six pull requests, one per wave. Inside a wave, Opus subagents work in parallel, and **no two of them own
the same file**. A script checked that against the file list, and checked that every finding has exactly one
task that closes it. Two are yours: [R1](REVIEW-2.md#r1) and [#81](https://github.com/h3ll5ur7er/sphanorama/issues/81).

| Wave | What you get | Agents |
| --- | --- | --- |
| 0. Prepare | Nothing visible. The shared files are split so the rest can run in parallel | me |
| 1. First aid and clearing | The start button asks, instructions are visible, licences ship, about 10,000 lines go, CI runs once per PR | 10 |
| 2. Core rework | Rooms stitch, a full disk is reported, one capture loop, the preview about 5 times faster | 8 |
| 3. Captures and page | One file per capture, a list with delete, retakes, markers right in landscape | 5 |
| 4. Export and speed | Share the panorama, faster bursts, smaller downloads, a speed check in CI | 4 |
| 5. Sweep | Leftover comment history, names, formatter. The review files go | 5, then me |

Every wave leaves the app working, so you can stop after any of them.

## Decisions

My recommendation is yes to all four. "Go" accepts them.

1. **Delete what REVIEW-2 lists** under "What I would delete": about 10,000 lines, and close to 40,000 words
   of roadmap, status report and diary ADRs. All of it stays in the git history.
2. **Reverse earlier decisions.** Drop the threaded build (ADR 0011), do not build the kept lens (ADR 0067), and
   give each capture its own file (ADRs 0030, 0034, 0035, 0063, 0083). Each gets a new ADR saying why.
3. **One PR per wave**, on `claude/rotation-averaging`, with one commit per finding or small group. The other
   way is one PR per task: easier to read, but 32 of them, and it needs your permission for more branches.
4. **At most two review rounds per PR.** What is left after that comes to you as a list.

## What only you can do

- **Now, a minute: the ruleset** ([R1](REVIEW-2.md#r1)). Add the default branch to `mainProtect`. Add the required checks only
  after wave 1, because it renames the CI jobs, and a required check that no longer exists blocks every merge.
- **After wave 3, ten minutes: one recorded session** ([S5](REVIEW-2.md#s5)). Capture a sphere on your phone and send me the file
  that "save this session" writes. **This repository is public, so pick a place you are happy to publish.**
  Until then, the stitching is tuned on rendered rooms.
- **After waves 2 and 3: a try on the phone.** Three things cannot be settled here: how long a sensor may go quiet
  while the phone is still ([L6](REVIEW-2.md#l6)), whether the screen stays on (M20), and peak memory plus an iPhone run ([#81](https://github.com/h3ll5ur7er/sphanorama/issues/81)).
- **Merge each PR.** I never do.

## How conflicts are avoided

1. **Split the shared files first.** Four of them would otherwise be in everyone's way. That is wave 0.
2. **Delete before fixing.** Nobody repairs code that is about to go.
3. **One owner per file per wave.** An agent that needs a change in someone else's file hands it back to me.
   There is one planned exception: `core-deletions` changes the single `onMotion([])` call in `main.ts`.
4. **Agree on shared names first.** Each wave starts with a small commit from me that declares what two tasks
   share, such as a new field or method. Then neither waits for the other.
5. **Generated files are never merged by hand.** I take either side and run the generator again.
6. **Three shared documents belong to me** after wave 1: the ADR index, the numbered docs and the review files.
   Agents write their own ADR under a number reserved below, and hand me the sentences that changed.
7. **Whatever touches every file goes last**: the formatter, the renames and the remaining comment clean-up.

---

## Wave 0: prepare

**Done.** Merged in [#117](https://github.com/h3ll5ur7er/sphanorama/pull/117).

I do this alone. It moves code and changes no behaviour. The proof is the same tests passing before and after,
and generated code that differs only where it names a header.

- `types.h` (1,002 lines) becomes about ten headers under `types/`, included by the old name.
- `capture_session_manager_test.cpp` (7,071 lines) becomes one file per topic, with one shared rig.
- `shell.spec.mjs` (4,528 lines) becomes one file per topic.
- The CMake source lists find files by pattern, so adding or deleting one touches no shared list.
- `.gitattributes` (N2), and a compiler cache if this machine can install one, so that agents need not each
  rebuild OpenCV.

## Wave 1: first aid and clearing

**Done.** Everything in the last column is closed.

| Task | Owns | Does | Closes |
| --- | --- | --- | --- |
| **page-first-aid** | `index.html`, `main.ts` (small edits only), `capture.css`, `resume`, `status`, `clients/panorama/` | Labels and guards the button that erases a capture. Moves the guidance line out of the folded panel. Warns before a capture in a second tab. Adds an interim "Save image" button and a content security policy. | [B1](REVIEW-2.md#b1), [B4](REVIEW-2.md#b4), [L1](REVIEW-2.md#l1), M16, M18, M33, [P4](REVIEW-2.md#p4), [P5](REVIEW-2.md#p5), [P6](REVIEW-2.md#p6) |
| **review-panel** | `clients/review/` | Marks the selected cell as soon as it is tapped, names it in the heading, and keeps keyboard focus. | M17, [P3](REVIEW-2.md#p3) |
| **documents** | `document-host`, `indexeddb-store` | Drops the 250 ms delay on saving, retries a failed last write, and lets go of the database when a newer version opens it. | [L5](REVIEW-2.md#l5), M21, M22, [#83](https://github.com/h3ll5ur7er/sphanorama/issues/83) |
| **core-deletions** | `contracts/`, `capture_session_manager`, the unused utilities, the null engines, their tests | Deletes the uncalled methods and utilities, `OfferFrame`, the copied planner and the `OnMotion` parameter. Adds the capture, resume, save, resume test. | [CAP-2](REVIEW.md#cap-2), [D1](REVIEW-2.md#d1), [D2](REVIEW-2.md#d2), [D3](REVIEW-2.md#d3), [D7](REVIEW-2.md#d7), [RA-6](REVIEW.md#ra-6), [T1](REVIEW-2.md#t1), [#54](https://github.com/h3ll5ur7er/sphanorama/issues/54) |
| **ci** | `.github/`, `gate.sh`, presets, `cmake/`, `package.json`, Playwright and vitest config, size budget | One CI run per PR. Tests run in parallel, and the accuracy suite once. Working caches, pinned actions, and a deploy that needs CI. Drops the threaded and contracting builds. Takes in the three waiting Dependabot updates. | [BND-2](REVIEW.md#bnd-2), [D8](REVIEW-2.md#d8), M31, M32, N3, [R2](REVIEW-2.md#r2), [R3](REVIEW-2.md#r3), [TL-1](REVIEW.md#tl-1), [TL-3](REVIEW.md#tl-3), [TL-4](REVIEW.md#tl-4), [TL-5](REVIEW.md#tl-5), [TL-6](REVIEW.md#tl-6), [TL-12](REVIEW.md#tl-12), [TL-13](REVIEW.md#tl-13), [TL-14](REVIEW.md#tl-14) |
| **checkers** | `tools/` checkers, `build_sw`, `stage_core`, `static_server` | Keeps `layer_check` and deletes the other checkers here. Makes it see every include spelling and the TypeScript side. Builds `licences.txt` into the bundle. | [B7](REVIEW-2.md#b7), [R4](REVIEW-2.md#r4), [TL-2](REVIEW.md#tl-2), [TL-8](REVIEW.md#tl-8), [TL-9](REVIEW.md#tl-9), [TL-10](REVIEW.md#tl-10), [TL-11](REVIEW.md#tl-11), [#77](https://github.com/h3ll5ur7er/sphanorama/issues/77) |
| **harness** | dataset support, `core/test/data/`, `synth_dataset.py` | Adds the rooms the review used (sparse office, repeated poster, arm's length) as measured scenes, **before** the stitching changes. Cuts the tests of the test loader. | [TL-7](REVIEW.md#tl-7) |
| **boundary** | `contract_gen.py`, `wire`, `facade`, `core`, `worker`, the C++ browser ports, `project_manager` (title check) | A JavaScript exception ends the module cleanly. The generator refuses what it would get wrong. Titles are checked. | [BND-1](REVIEW.md#bnd-1), [BND-3](REVIEW.md#bnd-3), [BND-4](REVIEW.md#bnd-4), [BND-5](REVIEW.md#bnd-5), [BND-6](REVIEW.md#bnd-6), [BND-7](REVIEW.md#bnd-7), [BND-8](REVIEW.md#bnd-8), [BND-9](REVIEW.md#bnd-9) |
| **docs** | `docs/00`-`06`, `CLAUDE.md`, `README.md`, both skills | One page of "what runs", a one-page roadmap, a short `CLAUDE.md`, and a README that works when followed. | [DOC-1](REVIEW.md#doc-1), [DOC-2](REVIEW.md#doc-2), [DOC-3](REVIEW.md#doc-3), [DOC-4](REVIEW.md#doc-4), [DOC-6](REVIEW.md#doc-6), [DOC-7](REVIEW.md#doc-7), [DOC-8](REVIEW.md#doc-8), [DOC-9](REVIEW.md#doc-9), [DOC-10](REVIEW.md#doc-10), [DOC-11](REVIEW.md#doc-11), [R5](REVIEW-2.md#r5), [W2](REVIEW-2.md#w2), [W3](REVIEW-2.md#w3), [#76](https://github.com/h3ll5ur7er/sphanorama/issues/76) |
| **adrs** | existing files in `docs/adr/` | Cuts the nine diary ADRs to four short sections each. They keep their numbers, because 83 comments cite them. Repairs the links. | [DOC-5](REVIEW.md#doc-5), M12 |

**Agreed first:** the notices are served as `licences.txt`; which commands CI still runs; the list of deleted
names, so the docs drop them too.

## Wave 2: core rework

**Done.** Everything in the last column is closed, M13 only as far as [below](#findings-that-close-without-a-repair).

The riskiest wave: it changes the four busiest files at once. I merge the tasks one at a time, in the order store,
capture-core, projects-and-builds, quality, composition, registration, sensors, page-split, and run the native
tests after each, so a break points at its task.

| Task | Owns | Does | Closes |
| --- | --- | --- | --- |
| **page-split** | `main.ts` and the modules it becomes, arming and loop browser tests | Splits `pump` into session, camera, burst arming, loop and guidance view. One loop at a time, "Try again" after a refused camera, everything stops when the sphere is done. | [D6](REVIEW-2.md#d6), [P1](REVIEW-2.md#p1), [P8](REVIEW-2.md#p8), [SH-1](REVIEW.md#sh-1), [SH-2](REVIEW.md#sh-2), [SH-5](REVIEW.md#sh-5), [#50](https://github.com/h3ll5ur7er/sphanorama/issues/50) |
| **sensors** | `motion`, `orientation`, `camera`, `capture-host` | A laptop with no sensor is told so within about two seconds. | [P2](REVIEW-2.md#p2), [SH-3](REVIEW.md#sh-3), [#56](https://github.com/h3ll5ur7er/sphanorama/issues/56) |
| **capture-core** | `capture_session_manager`, planner and pose engines, camera and motion fakes | Rebuilds the state as one optional session holding one optional burst. Drops a burst on a silent sensor, reports a full disk, reopens cells whose photos are gone, and spills one frame per tick. | [B2](REVIEW-2.md#b2), [CAP-3](REVIEW.md#cap-3), [CAP-5](REVIEW.md#cap-5), [CAP-6](REVIEW.md#cap-6), [CAP-7](REVIEW.md#cap-7), [D5](REVIEW-2.md#d5), [L6](REVIEW-2.md#l6), M1, M4, M5, M23, M28, [#53](https://github.com/h3ll5ur7er/sphanorama/issues/53), [#55](https://github.com/h3ll5ur7er/sphanorama/issues/55), [#59](https://github.com/h3ll5ur7er/sphanorama/issues/59) |
| **projects-and-builds** | `session_document`, `project_manager`, `panorama_build_manager`, `clients/panorama/` | One reader for saved captures, with its own tests. The build says how many frames could not be matched. | [B5](REVIEW-2.md#b5), [BLD-2](REVIEW.md#bld-2), [BLD-3](REVIEW.md#bld-3), [BLD-4](REVIEW.md#bld-4), [CAP-1](REVIEW.md#cap-1), [CAP-4](REVIEW.md#cap-4), M3, M6, M7, [T2](REVIEW-2.md#t2) |
| **registration** | registration engine, `rotation_averaging`, `kept_lens` (deleted) | Spreads features over the frame, tightens the prior bound to about 15 degrees, drops the worst pair and re-solves. Calls the focal fit a scale, not a lens. Moves the accuracy table in the same commit. | [ENG-2](REVIEW.md#eng-2), [ENG-3](REVIEW.md#eng-3), [ENG-5](REVIEW.md#eng-5), M9, M10, M14, N5, [S1](REVIEW-2.md#s1), [S2](REVIEW-2.md#s2), [S3](REVIEW-2.md#s3), [S4](REVIEW-2.md#s4) |
| **composition** | composition engine, `quaternion`, `equirect`, `camera_model` | The 5-times-faster preview, with identical output. Then averaging instead of one sample, which does change the output, as its own commit. | M13, N4, [RA-5](REVIEW.md#ra-5), [S6](REVIEW-2.md#s6) |
| **quality** | quality and thumbnail engines | Exposure judged over the whole burst, sharpness that is not brightness, and a penalty for turning. | [ENG-1](REVIEW.md#eng-1), [ENG-4](REVIEW.md#eng-4), M25, [S7](REVIEW-2.md#s7) |
| **store** | frame store, spill sink interface and its fake | Refuses impossible geometry and identities, hashes eight bytes at a time, and can say whether it still has a frame. | [F3](REVIEW-2.md#f3), [RA-1](REVIEW.md#ra-1), [RA-2](REVIEW.md#ra-2), [RA-3](REVIEW.md#ra-3), [RA-4](REVIEW.md#ra-4) |

**Agreed first:** mean brightness on a candidate's score and in the saved document; the count of unmatched
frames on a build's progress; "camera still locked" on the guidance; the status codes `NotAimed` and `Busy`; the
spill sink's "do you have this frame?".

## Wave 3: captures and page

| Task | Owns | Does | Closes |
| --- | --- | --- | --- |
| **capture-files** | `spill-host`, `tier-claim` (mostly deleted), `worker`, spill sink, frame store, `capture_session_manager`, `project_manager` | One file per capture. Two index copies, flushed, with hashes. Deleting a project deletes its photos. Losers are stored smaller. | [B3](REVIEW-2.md#b3), [BLD-1](REVIEW.md#bld-1), [L2](REVIEW-2.md#l2), [L3](REVIEW-2.md#l3), M2 |
| **page-capture** | the capture modules, `overlay`, `painter`, `sighting`, `guidance` | Markers right in landscape, the arrow, honest counts, no pointless redraws, a muted camera noticed, the screen kept on. | M19, M20, M24, [P7](REVIEW-2.md#p7), [SH-4](REVIEW.md#sh-4), [T4](REVIEW-2.md#t4), [#52](https://github.com/h3ll5ur7er/sphanorama/issues/52) |
| **page-library** | `index.html`, `resume`, `status`, `clients/review/`, a new `clients/library/` | A list of captures with delete, a check for free space, a retake button, messages that name the real cause, and "save this session" for the recording. | [L4](REVIEW-2.md#l4), M8, M15, [SH-6](REVIEW.md#sh-6) |
| **engine-tidy** | all engines, `session_document`, `panorama_build_manager`, `types/` | One safe way to read a frame instead of five. The preview painted in bands, one per `Poll`. Deletes the fields nobody reads. | [D4](REVIEW-2.md#d4), [F1](REVIEW-2.md#f1), M11 |
| **port-suites** | port contract tests, `bridge/test/`, the document fake | The contract suites run over the real browser ports under node. | M27, [T3](REVIEW-2.md#t3) |

**Agreed first:** opening and removing a capture's file by project.

## Wave 4: export and speed

| Task | Owns | Does | Closes |
| --- | --- | --- | --- |
| **worker-paths** | `preview-frame`, `capture-host`, `worker`, camera and export ports, `clients/panorama/` | Reads frames back in the worker. Then the real export port with a share button, replacing the interim one. | [B6](REVIEW-2.md#b6), [F2](REVIEW-2.md#f2) |
| **delivery** | `shell/public/`, `build_sw`, `stage_core`, `vite.config` | A core file named by its content, so it is downloaded once. Preloads and icons. | M26, N1 |
| **replay** | recorded-session support and data | Replays your recorded session natively and checks the thresholds against it. **Waits for your recording.** | [S5](REVIEW-2.md#s5) |
| **speed-guard** | `build_time`, size budget, `ci.yml` | A timed 38-cell build in CI, and a budget near the real size. | [F4](REVIEW-2.md#f4) |

## Wave 5: sweep

| Task | Owns | Does | Closes |
| --- | --- | --- | --- |
| **sweep-core** | `core/src/`, `contracts/` | Comments that tell their own history. | - |
| **sweep-core-tests** | `core/test/` | The same. | - |
| **sweep-shell** | `shell/src/` | The same, and moves the test hooks out of production. | N6 |
| **sweep-browser-tests** | `shell/e2e/`, `bridge/` | The same, and tests wait on state attributes instead of English sentences. | M29 |
| **sweep-tools** | `tools/`, `cmake/`, `.github/` | The same. | - |

Then I finish alone, in separate commits: the renames (M34), a version and first release (N7), and last the
formatter and linter (M30). Every wave trims the comments in the files it owns, so [W1](REVIEW-2.md#w1) closes here with whatever
is left. The three planning files go in the same PR.

For M34 I would rename `HeapEncoded` and write down what "tier" and "cell" mean, but not rename node to cell in 44
files. That is a large diff for one word.

---

## Findings that need more than one task

| Finding | Closed by | Parts done elsewhere |
| --- | --- | --- |
| [B2](REVIEW-2.md#b2) | capture-core (wave 2) | store (wave 2) |
| [B3](REVIEW-2.md#b3) | capture-files (wave 3) | page-first-aid (wave 1) |
| [B6](REVIEW-2.md#b6) | worker-paths (wave 4) | page-first-aid (wave 1) |
| [BLD-1](REVIEW.md#bld-1) | capture-files (wave 3) | projects-and-builds (wave 2) |
| [CAP-1](REVIEW.md#cap-1) | projects-and-builds (wave 2) | capture-core (wave 2) |
| [D4](REVIEW-2.md#d4) | engine-tidy (wave 3) | projects-and-builds (wave 2) |
| [DOC-3](REVIEW.md#doc-3) | docs (wave 1) | core-deletions (wave 1) |
| [F1](REVIEW-2.md#f1) | engine-tidy (wave 3) | composition (wave 2) |
| [L4](REVIEW-2.md#l4) | page-library (wave 3) | capture-files (wave 3) |
| M8 | page-library (wave 3) | capture-core (wave 2), projects-and-builds (wave 2) |
| [P2](REVIEW-2.md#p2) | sensors (wave 2) | page-split (wave 2) |
| [R4](REVIEW-2.md#r4) | checkers (wave 1) | harness (wave 1) |
| [S5](REVIEW-2.md#s5) | replay (wave 4) | harness (wave 1), page-library (wave 3) |
| [SH-2](REVIEW.md#sh-2) | page-split (wave 2) | capture-core (wave 2) |
| [T3](REVIEW-2.md#t3) | port-suites (wave 3) | capture-core (wave 2) |
| [T4](REVIEW-2.md#t4) | page-capture (wave 3) | quality (wave 2), capture-core (wave 2) |
| [W1](REVIEW-2.md#w1) | finish (wave 5) | every task, in its own files |
| [#77](https://github.com/h3ll5ur7er/sphanorama/issues/77) | checkers (wave 1) | page-first-aid (wave 1) |

## Findings that close without a repair

- **By deletion:** [CAP-2](REVIEW.md#cap-2), [#54](https://github.com/h3ll5ur7er/sphanorama/issues/54), [BND-2](REVIEW.md#bnd-2), [BND-9](REVIEW.md#bnd-9), [TL-8](REVIEW.md#tl-8), [TL-9](REVIEW.md#tl-9), [TL-10](REVIEW.md#tl-10), [D1](REVIEW-2.md#d1), [D2](REVIEW-2.md#d2), [D7](REVIEW-2.md#d7), [D8](REVIEW-2.md#d8), [R4](REVIEW-2.md#r4), M32.
- **By correcting the record:** M12 (the ADR said the solver was missing, and it is there). [#53](https://github.com/h3ll5ur7er/sphanorama/issues/53) no longer happens as
  titled; [CAP-3](REVIEW.md#cap-3) is what remains of it.
- **Partly, on purpose:** M13. The distortion code is careful and it is written. It only leaves the per-pixel loop.

## How each task is run

**Every agent** is an Opus subagent in its own worktree. Its brief is its row above, the findings it closes, the
detailed reviewer report, and the engineering skill. It must:

- write the failing test first, and reproduce the finding before fixing it;
- touch only the files it owns;
- commit locally, one finding or small group at a time, and never push;
- report what it fixed, what it could not reproduce, and what it needs changed elsewhere.

**I** read every diff, merge the tasks, run the whole gate, and run the app in Chromium for anything a user sees.
Then two to four review agents read the combined diff, I fix what they prove, and open the PR.

**If this machine is replaced,** the detailed reports and the reviewers' test scenes go with it, since they are not
in the repository. The agents would then work from the two review files alone. Wave 1 commits the scenes.

**If a task goes wrong,** I leave it out of that wave's PR. The others stand, because they share no files.

**Reserved ADR numbers:** 0088 ci, 0089 core-deletions, 0090 checkers, 0091 and 0092 the review of
wave 1, 0093 capture-core, 0094 projects-and-builds, 0095 registration, 0096 quality, 0097 capture-files,
0098 engine-tidy, 0099 worker-paths, 0100 delivery.

## Cost

Rough figures, scaled up from the last two review agents: 34 and 50 minutes, and about 400,000 tokens each.

- **Tokens:** about 20 million for 32 fix agents and the reviews.
- **Time:** about 3 to 5 hours of running for each of waves 1 to 3, and less for the others. This machine has four
  cores, so only about three agents can compile C++ at once. The rest queue.
- **Yours:** six merges, the ruleset, one recording and two tries on the phone.

## Appendix: the minor findings and nits by number

M1 to M34 are the rows of REVIEW-2's "Minor" table, in order. N1 to N7 are its nits.

| ID | Finding | Closed by |
| --- | --- | --- |
| M1 | `Plan(spec, lens)` ignores the lens; two members and a document line exist to carry it | 2 · capture-core |
| M2 | Five functions read the capture's document, each with its own rules for "exists" and "whose" | 3 · capture-files |
| M3 | `Result<T>` can be `Ok` with no value; neither it nor `Status` is `[[nodiscard]]` (adding it raises no warnings) | 2 · projects-and-builds |
| M4 | A captured cell is reported as a failed tick when the camera will not unlock | 2 · capture-core |
| M5 | A sensor that refuses to start is ignored | 2 · capture-core |
| M6 | Adding a build stage means index arithmetic in three functions, and four stages are coming | 2 · projects-and-builds |
| M7 | `Export` takes a project it does not use and a panorama it cannot vouch for | 2 · projects-and-builds |
| M8 | `FailedPrecondition` means ten things; the page tells them apart by component name | 3 · page-library |
| M9 | A pair is weighed by its match count, not by what the matches can determine | 2 · registration |
| M10 | The inlier gate is in pixels: half as generous at the size that ships | 2 · registration |
| M11 | Reading a frame safely is written five times, and the copies have diverged | 3 · engine-tidy |
| M12 | ADR 0066 rejects bundle adjustment for want of a solver; `cv::LMSolver` is already in the build | 1 · adrs |
| M13 | 216 lines of lens distortion for a lens that never has any | 2 · composition |
| M14 | `AverageRotations`, `Solve`, `RenderPreview`, `FindGaps`: 174 to 225 lines each. Split the first two | 2 · registration |
| M15 | There is no way to retake a cell, though comments refer to "the retake flow" | 3 · page-library |
| M16 | Messages advise things the app cannot do: "delete an old sphere", "try a smaller sphere" | 1 · page-first-aid |
| M17 | Picking a candidate, or a cell completing, drops keyboard focus to the page | 1 · review-panel |
| M18 | Two client files import from a resource access (makes issue #77 concrete) | 1 · page-first-aid |
| M19 | The first cell announces "captured · 0/38 done"; after 38 of 38 the build wants 41 more frames | 3 · page-capture |
| M20 | Nothing asks the screen to stay on, and nobody touches it for minutes. Check on a phone | 3 · page-capture |
| M21 | A document write that fails last is never retried | 1 · documents |
| M22 | An open tab will block the next database upgrade. Add `onversionchange` now or it is too late | 1 · documents |
| M23 | Every captured cell ends in a 141-213 ms stall: five frames spilled in one tick | 2 · capture-core |
| M24 | A phone held still rewrites the page 830 times a second with the same values | 3 · page-capture |
| M25 | Scoring a burst measures 15 frames instead of 5 | 2 · quality |
| M26 | The first visit downloads the module twice, and every deploy downloads it again | 4 · delivery |
| M27 | The store fake refuses a write at once; the browser accepts it and fails later | 3 · port-suites |
| M28 | Removing `sensor_.Stop()` from `End` survives; 150 managers are built by hand in one test file | 2 · capture-core |
| M29 | Browser tests steer by English: `'core ready'` is awaited 92 times | 5 · sweep-browser-tests |
| M30 | No linter or formatter for either language. ESLint finds only 22 things, so adding one is cheap | 5 · finish |
| M31 | Dependabot's happy-dom and pillow updates have waited since October; #115 fixes the critical Vite one | 1 · ci |
| M32 | The contracting job tests fused arithmetic that no shipped build performs | 1 · ci |
| M33 | Nothing enforces "no pixel ever leaves the device". A CSP works and costs one tag | 1 · page-first-aid (the page), 4 · delivery (the core's worker, which the tag does not reach) |
| M34 | `HeapEncoded` is not encoded; "tier" means three things; a cell is a node is a cell | 5 · finish |
| N1 | App icon and favicon | 4 · delivery |
| N2 | `.gitattributes` | 0 · prepare |
| N3 | WebAssembly presets ask for `-Oz` and get `-O3` | 1 · ci |
| N4 | `AngleBetween` uses `acos` | 2 · composition |
| N5 | RANSAC draws three points where two will do | 2 · registration |
| N6 | Four test hooks on `window` in production | 5 · sweep-shell |
| N7 | No version, tag or release | 5 · finish |
