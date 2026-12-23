# Second review: cold read, bad mood

`main` at 099c64a, 2026-12-22. [REVIEW.md](REVIEW.md) asked whether each part does what it says. This
one asks what a stranger with high standards asks: does it work when you use it, is it right for the
job, is it fast enough, and would I want to maintain it? [FIX-PLAN.md](FIX-PLAN.md) says which findings are
closed. Delete the file when all are.

Most of these commits are Claude's, so much of the bad mood is aimed at home.

## Verdict

The engineering is careful, and the care went to the wrong places. This repository can prove a licence
file is not a named pipe. It cannot tell a user that the button they are about to press deletes the
sphere they shot this morning.

- **It loses captures through ordinary use, while the screen says all is well** ([B1](#b1)-[B3](#b3)).
- **It hides every instruction and every failure while someone is capturing** ([B4](#b4)).
- **It comes apart on an ordinary room, knows that it did, and reports success** ([B5](#b5)).
- **The good parts are buried.** There are 532,000 words of prose around 55,500 lines of code, and
  6,400 lines of home-made checkers that nothing needs.

The core idea holds up: the layering, the heap discipline, the privacy promise. So this is worth fixing.

**7 blockers, 45 major, 34 minor.** REVIEW.md said that nothing it found loses a capture through
ordinary use. Taken as a statement about the app, that is wrong: see
[Corrections](#corrections-to-reviewmd).

## How it was done

Seven reviewers who had not seen the code each took one question, and could not open REVIEW.md until
their own findings were written. The app was run this time: the production bundle in Chromium, with a
faked camera and sensor, real OPFS, real IndexedDB and real Web Locks. Nobody had a phone or Safari.

Tags: **[2x]** I ran it again myself, or checked it at the source. **[run]** the reviewer reproduced or
measured it. **[read]** shown from the code.

Weights: **blocker** means I would refuse to ship it. **Major** costs real time or will bite soon.
**Minor** means fix it when you are next there.

## Fix first

| # | What | Size |
| --- | --- | --- |
| 1 | [B1](#b1): label the button "Start over (deletes the last capture)" and ask once | an hour |
| 2 | [B4](#b4): move the guidance line out of the folded panel | an hour |
| 3 | [B7](#b7): ship the licence notices | an hour |
| 4 | [R1](#r1): point the `main` ruleset at `main` | a minute |
| 5 | [F1](#f1): three small changes make the preview 5 times faster, byte for byte identical | about 25 lines |
| 6 | [B5](#b5), [S1](#s1), [S4](#s4): spread the features, drop the worst pair, say what did not match | days |
| 7 | [B2](#b2), [B3](#b3), [L2](#l2): one spill file per capture, and believe a refused write | the real fix |

---

## Blockers

### B1

**"Enable camera & motion" erases the user's last sphere without a word.** [2x]

- **Where:** `shell/index.html:77-78`, `shell/src/main.ts:1791`, `shell/src/clients/capture/resume.ts:204-209`
- **What happens:** capture two cells and reload. The page offers "Resume the last capture" and "Enable
  camera & motion", touching each other. Press the second: no dialog, and the spill file goes from
  49,152,000 bytes to 0. It is also the button the user pressed to start every capture before. Nothing
  can be exported yet, so there is no other copy.
- **The defence:** ADR 0034 clears late so that a *refused* start costs nothing. It never considers a
  start the user did not mean. The page does warn that a new capture "would clear one", but only when it
  could not tell whether there was one.
- **Do:** relabel it, ask once, put space between the two. Then [L2](#l2) removes the need.

### B2

**On a full disk the page says 38 of 38 captured, and 177 of 190 photographs do not exist.** [2x]

- **Where:** `core/src/managers/capture_session_manager/capture_session_manager.cpp:1127` drops the
  refusal; `:527` believes `Adopt`
- **What happens:** with a 70 MiB quota, the file stops growing during the third cell. Every later cell
  reports "captured". The screen never changes and `flush()` answers "durable". After a reload,
  coverage reads 38/38, 13 frames have pixels, and the build fails: "the spilled frame could not be
  read back".
- **The defence:** ADR 0023 says the cell "is already captured". Only until the tab closes, and this
  tier exists for when the tab closes.
- **Do:** report the refusal through the "not saving" message that already exists. Let the sink answer
  "do you have this frame?", and have `Resume` reopen the cells whose pixels are gone.

### B3

**A capture in a second tab, or in an app reopened within two seconds, goes to a throwaway file.** [2x for
the second tab]

- **Where:** `shell/src/bridge/tier-claim.ts:119-121`, `:151`; `shell/src/clients/capture/status.ts:89-104`
- **What happens:** with one tab idle, capture in another. Nothing on screen differs. Reload, and the
  file is deleted. The page then says a capture "may be waiting": close the other tab and reload to find
  out. I did. There was nothing, because the first reload had deleted it.
- **The defence:** ADR 0063 and 0083 record this honestly, as a consequence. Nobody tells the user.
- **Do:** say so before the capture starts. The page already knows. [L2](#l2) removes the case.

### B4

**While capturing, every instruction, count and failure is hidden.** [2x: seen in the screenshots]

- **Where:** `shell/index.html:59,69`; `shell/src/main.ts:600`
- **What happens:** `#guidance` sits inside the panel that folds away when a capture starts. "Hold still",
  "captured", "moved, nothing kept" and "sphere complete" are all written to an invisible line that is
  also hidden from screen readers. The user sees "capturing — 38 cells planned" from the first second to
  the last. The screenshots for *you moved, nothing kept* and *all 38 cells done* read the same.
- **The defence:** ADR 0028 folds the panel so that it does not cover the markers. Right about the panel;
  it never mentions the line inside it. `main.ts` spends about 30 comment lines on how many milliseconds
  a message there survives. Nobody can see it.
- **Do:** put the line next to the reticle with "n of 38", and assert that it is visible.

### B5

**An ordinary sparse room comes back in fourteen pieces, and the page says "Nothing the capture planned
is missing."** [2x]

- **Where:** `core/src/managers/panorama_build_manager/panorama_build_manager.cpp:317-417`;
  `shell/src/clients/panorama/build.ts:69`
- **What happens:** a rendered 8 x 6 m office: painted walls, white ceiling, windows, doors, shelves.
  Perfect pivot, exact lens. 19 of 91 pairs match. 16 of 32 frames are over a degree out, and 8 are
  placed by the compass alone. The solver knows: it fills in `pieces`, `priorOnlyFrames`,
  `droppedFrames`, `maxEdgeErrorDeg` and more. **No product code reads any of them.**
- **The defence:** `types.h` argues at length for the honesty of each field. Honesty nobody reads is not
  honesty.
- **Do:** show it: "8 of 32 frames could not be matched and were placed by the sensor". Then
  [S1](#s1), which takes this room from 14 pieces to 3.

### B6

**The panorama cannot leave the app, and the next capture ends it.** [read] Known: the export port is the
roadmap's next step.

- **Where:** `shell/src/clients/panorama/build.ts:177-184`
- **What happens:** a whole sphere ends as a canvas 376 pixels wide with no zoom, save or share. There is
  no list of captures and no delete.
- **Do:** until the port lands, a "Save image" button over `canvas.toBlob`. The picture is already there.

### B7

**The deployed app ships OpenCV with no licence text anywhere.** [2x: checked at the source and live]

- **Where:** `cmake/opencv.cmake`, `tools/build_sw.mjs`
- **What happens:** the browser runs OpenCV's ORB. The header of `orb.cpp` says binary redistributions
  "must reproduce the above copyright notice". OpenCV itself is Apache-2.0, which asks that recipients
  get a copy. `LICENSE`, `NOTICE` and `THIRD_PARTY_NOTICES.txt` all answer 404 on the live site.
- **The defence:** none. 2,613 lines of checker demand an author, a licence and a digest for a 304-byte
  icon drawn in this repository, and nothing asks about the 700 KB of other people's code.
- **Do:** concatenate the notices into `dist/` at build time and link them from the page. About 20 lines.

---

## Major: losing a capture

### L1

**When a resume fails, the only button left destroys what you were resuming.** [2x for the dropped camera]
`shell/src/main.ts:173`, `:558`, `:1785-1787`. If the camera drops once during a resume, the page offers
only "Enable camera & motion", which starts a new capture and empties the file. A capture from a newer
version is worse: the page says it "is kept for one that can" read it, beside one button, which deletes
it. **Do:** put back the button that was pressed.

### L2

**One fixed-name file for every capture is the cause of B1, B3 and L1.** [read]
`shell/src/access/spill-host.ts:445`, `:528-610`; `shell/src/bridge/tier-claim.ts`. One file means a new
capture must delete the old one, tabs must fight over it, and documents need a token to say whose bytes
it holds. ADRs 0030, 0034, 0035, 0063 and 0083 are all payments on that choice. ADR 0030 rejected a file
per capture because the name is not known at boot. It is known one round trip before it is needed.
**Do:** `spill-<project>`, opened by `begin` or `resume`. Most of `tier-claim.ts` goes.

### L3

**The index has one copy, is overwritten in place, and is never flushed or checked.** [run]
`shell/src/access/spill-host.ts:20-28`, `:229-247`. There are zero `fsync`s on the pixel file, while the
document's database gets them, so a dead battery can leave a document naming pixels that never landed.
Cut one byte off the index and the page says "enable the camera to continue" over 49 MB of intact frames.
Change one digit and it serves the wrong frame as a success. The store hashes every frame and never
writes the hash down. **Do:** flush, alternate two index files, store the hash. About 3 ms a frame.

### L4

**A sphere costs 934 MB, nobody checks for room, and it cannot be deleted.** [run]
`bridge/resource_access/camera_access/browser_camera_access.cpp:203`;
`core/src/managers/project_manager/project_manager.cpp:118`. Raw RGBA, five frames a cell, four of which
lost their ranking. `storage.estimate()` and `persist()` are never called. `Delete` empties the database
and leaves the photographs. The full-disk message says "delete an old sphere", which nobody can.
**Do:** ask `estimate()` before starting, encode the losers, and add a delete that deletes.

### L5

**Issue #83 has a one-line fix.** [run] `shell/src/access/document-host.ts:63`. A pick made just before a
reload survives 4 to 6 times in 15 with the 250 ms debounce, and 15 in 15 without it. A document is
written once per burst. There is nothing to debounce.

### L6

**A burst keeps shooting on a dead sensor and files five frames at full confidence.** [2x]
`capture_session_manager.cpp:732`, `:1188-1212`. The dwell refuses to count a tick with no sample, "a
cell the phone may have left". A few lines earlier, with the same empty batch in hand, the burst takes
its picture. **Do:** stamp the last sample's arrival and drop the burst when it is stale. Eight lines.

## Major: the stitching

These come from rendered rooms, not photographs. That is still more variety than the test suite has
([S5](#s5)).

### S1

**The 500 features are the 500 strongest, wherever they are, so one poster takes them all.** [run]
`core/src/engines/registration_engine/feature_registration_engine.cpp:99`, `:365-372`.

| The room from B5 | pairs | pieces | frame error, median |
| --- | --- | --- | --- |
| shipped: 500 strongest | 19 of 91 | 14 | 1.08° |
| 2,000 strongest | 25 | 11 | 0.38° |
| **500 spread over a grid, lower FAST threshold** | **66** | **3** | **0.11°** |

The memory and the matching cost stay the same. About ten lines.

### S2

**The focal fit reads the length of the user's arm as focal length, and claims 0.06%.** [2x for the 30 cm
row and the kept lens] `feature_registration_engine.cpp:1302-1538`; `core/src/utilities/kept_lens.cpp`.
Nobody turns a phone about its lens. At 30 cm in a 5 x 4 m room the fitted focal length is 17% too long;
at 10 cm, 5.6%. As a fudge factor it helps the picture. As *the lens* it is wrong, and `kept_lens` would
store it: after one arm's-length capture and one perfect one, it keeps a lens 1.1% out, claims 0.04%, and
will not be corrected. "Parallax" does not appear in ADR 0066 or 0067. **Do:** keep the fit, stop calling
it a lens, and do not build the kept-lens writer.

### S3

**The same picture on two walls registers 36 degrees wrong, with 417 of 451 inliers.** [2x]
`feature_registration_engine.cpp:764-778`. Neighbouring cells are 36 degrees apart and the gate is 45, a
figure chosen on a checkerboard. The prior is the relative turn between neighbours, which the gyroscope
knows to a degree or two. **Do:** gate at about 15 degrees. One constant.

### S4

**The solver has no notion of a wrong pair.** [2x] `core/src/utilities/rotation_averaging.cpp:365-463`.
One pair 36 degrees wrong in a 32-cell sphere puts 15 frames over half a degree and the worst nearly 6
degrees out. Dropping the worst pair and solving again gives 0.04. The code has 55 lines and two ADRs for
errors that cancel half a turn apart, and nothing for this. **Do:** drop and re-solve. Eight lines.

### S5

**Every threshold rests on one 1024-pixel JPEG, magnified 3.4 times.** [run]
`core/test/data/panoramas/`. No parallax, no blank wall, no repeated object: S1 to S4. ADR 0061 keeps a
known half-pixel error because fixing it makes this file worse; on three sharp scenes, fixing it is a
quarter to a third *better*. **Do:** save one real session from the phone that has already captured a
sphere, and replay it. It is worth more than any further synthetic round.

### S6

**The preview takes one sample where it should average nine, and that is what gets exported.** [run]
`core/src/engines/composition_engine/nearest_centre_composition_engine.cpp:97-119`. Frames shrink 3 to
4.3 times per axis through a two-by-two tap: shimmer on fine texture, and all the noise kept. Fair for a
diagnostic view, until ADR 0087 made it the exported file. **Do:** box-reduce first. That code exists.

### S7

**"Sharpness" is mostly brightness, so a smeared bright frame beats a sharp dim one.** [2x]
`core/src/engines/frame_quality_engine/sharpness_frame_quality_engine.cpp:264-292`. At 1.5 times the
exposure, a frame smeared by 8 pixels scores 763 against 687 and is kept. This is on phones that will not
lock exposure, and it is separate from REVIEW.md ENG-1. `Score` is handed the turn rate and ignores it.
**Do:** divide by mean luma squared, and penalise turn rate.

## Major: the page

### P1

**Refusing the camera once is a dead end.** [run] `shell/src/main.ts:500-507`. No retry, only `hide`. A
camera lost mid-session says "reload to start again", which reads as lost work.

### P2

**REVIEW.md SH-1 and SH-3 are now reproduced in a browser.** [run] `shell/src/main.ts:554-563`,
`:677-689`; `shell/src/access/motion.ts:169-183`. After a camera recovery there are 120 callbacks a
second, 4 guidance calls and 0 rings. On a laptop with no sensor: "capturing — 38 cells planned", and no
message. The camera route needs none of the presses issue #50 describes.

### P3

**The coverage map marks no cell, or the wrong one, as selected.** [run]
`shell/src/clients/review/panel.ts:231`, `:367`. The pressed state is written only when coverage changes.
The comment says it "is set before the await". The test calls `show()` again just before it asserts,
which hides the bug.

### P4

**Outdoors, the open panel is unreadable.** [run] `shell/src/clients/capture/capture.css:137-142`. Contrast
over a bright sky is 1.14:1 on the close button and 1.38:1 on headings; the standard asks 4.5:1 and 3:1.
The close button scrolls out of reach. **Do:** a solid background, and the button outside the scroller.

### P5

**In landscape there is no visible way to start.** [run] `shell/index.html:60-78`. The button begins at
y=433 on a 412-pixel screen, below eight rows of status. **Do:** button first.

### P6

**The first screen is telemetry.** [2x: seen] `shell/index.html:60-72`, `:99`. "facade 27 methods · 0
projects", then "Phase 0 walking skeleton", ADR 0071 and ADR 0028. Nothing says what the app makes or how
to hold the phone. **Do:** one sentence for people, and the rest behind "Diagnostics".

### P7

**Turn the phone mid-capture and the markers point at the wrong place.** [run]
`shell/src/clients/capture/overlay.ts:106-109`. Exact in portrait, up to 118 px out in landscape. ADR 0082
leaves it open. **Do:** swap the two angles when the orientation differs. One line.

### P8

**A session never ends.** [run] `shell/src/main.ts:1298-1626`. Under "sphere complete" the camera, the
sensor and 60 round trips a second carry on until the tab closes. **Do:** stop on `SphereDone` and on
hide. The gap fill already has a button that can reopen them.

## Major: performance

Load, the capture tick and memory are fine: 35 MB of WebAssembly heap for a 934 MB sphere is excellent.
Leave them alone.

### F1

**The preview is one uninterruptible call, slow for three small reasons.** [2x]
`nearest_centre_composition_engine.cpp`; `core/src/utilities/quaternion.cpp:11-21`. It takes about 60% of
the build: 23 s at 4x CPU throttling, with the guide frozen and the progress bar at 0.994.

- Sines and cosines are recomputed for every pixel.
- Frames that cannot see a pixel are projected anyway.
- Every rotation calls `std::fma` three times, and WebAssembly does that in software.

| 2048 wide, 38 frames, shipped WASM flags | time | output |
| --- | --- | --- |
| shipped | 3.60 s | `bbc7831e65c06c80` |
| without the software `fma` (one line) | 1.62 s | identical |
| tables, matrices and a visibility test | 0.66 s | identical |

ADR 0062 accepted the `fma` cost "at today's call counts". They changed; nobody looked again. **Do:** these,
then a band of rows per `Poll`.

### F2

**A burst reads 25 full frames back on the main thread to keep 5.** [run]
`shell/src/access/preview-frame.ts:74-90`. Each blocks for 12 ms, or 55-59 ms at 4x throttling, and only
11 of the 25 are distinct camera frames. A `VideoFrame` handed to the worker costs 0.2 ms. ADR 0021 says
that needs an API Safari lacks; it does not need that API. Tried in Chromium only.

### F3

**The most expensive function in the core is a byte-at-a-time hash.** [run]
`core/src/resource_access/frame_store_access/memory_frame_store_access.cpp:18-25`. 18% of all CPU over a
capture and a build, to decide whether a write can be skipped. **Do:** eight bytes at a time.

### F4

**Nothing would notice a slowdown, and the size budget cannot notice bloat.** [2x]
`tools/size_budgets.toml`. The budget is 8,388,608 bytes and the module is 710,055: it could grow
elevenfold and stay green. The benchmark and trace budget in `docs/05` do not exist. **Do:** budget the
actual size plus 10%, and time one 38-cell build in node.

## Major: the design

The layers earn their keep. What does not is everything declared before anybody needed it.

### D1

**35 of 97 contract methods have no caller outside tests.** [2x for the utilities and engine methods]
`IArena`, `IConfigStore`, `IDiagnosticsSink`, `IEventBus` and `ILogger` are 845 lines with tests, and
nothing builds one. The event bus is documented as "the only sanctioned channel between managers", and
nobody publishes. `IComputeDeviceAccess` has no implementation. Four blending methods have already needed
new signatures, or will, when somebody first tries them. **Do:** delete about 1,030 lines, and bring each
back in the commit that calls it.

### D2

**`OfferFrame` has no caller, and most of the subtle ownership code exists for it.** [read]
`capture_session_manager.cpp:1302-1365`. An offered frame can be neither resumed nor built, so it cannot do
the import it was declared for. Issue #54 is its bug. **Do:** delete it with `burst_owned_`: about 125
lines of code and contract, and 543 of tests.

### D3

**`OnMotion(samples)`: the only client always passes nothing.** [read] `shell/src/main.ts:1444`. Empty
secretly means "drain the port yourself". 25 tests take the path nobody ships and 5 take the real one, and
that has already hidden one dead feature. **Do:** drop the parameter.

### D4

**Fields that answer without looking.** [run] `contracts/cpp/sphanorama/types.h:471-497`, `:596-609`,
`:963-969`. Every project summary reports 0 cells, no date and no build, as a success. A build at tier
`Maximum` gives the same preview as any other. Four of six selection weights are read by nothing, and
`CLAUDE.md` says they "all turn something". **Do:** delete the fields, refuse the settings.

### D5

**`CaptureSessionManager` is 21 loose members and a paragraph for each.** [read]
`capture_session_manager.h:134-207`. Six mean something only during a burst, eleven only during a session,
and three functions reset them by hand. The build manager next door has one `std::optional<Build>`.
**Do:** the same: an optional `Session` holding an optional `Burst`.

### D6

**`pump` is one 950-line function over fourteen shared variables.** [2x] `shell/src/main.ts:677-1626`. No unit
test can reach it, so 17 to 26 browser tests exist to try, and they take more than half that suite's
time. P2 lives in this gap. `lock-writes.ts` and `coverage-refresh.ts` were lifted out of it and are good.
**Do:** finish the job: session state, camera, burst arming, loop, guidance view.

### D7

**The null planner is the real planner copied by hand, and the manager's tests run on the copy.** [2x]
`core/src/engines/coverage_planner_engine/null_coverage_planner_engine.cpp:47-198`. 81 identical lines. Its
comment says the copy is deliberate so that the two agree, which is an argument for having one.

### D8

**The threaded WebAssembly build goes nowhere.** [2x] ADR 0011. GitHub Pages cannot serve it and no product
code starts a thread. ADR 0011 calls it "cheap: one extra preset", which was before OpenCV had to be
cross-compiled for it: about 6 minutes of every CI run. **Do:** drop it until there is a host that can
serve it.

## Major: the tests

Coverage is about 97% of lines, and 16 of 56 plausible one-line bugs still survived. The engine tests are a
real net. The holes are around the fakes, the saved file and `main.ts`.

### T1

**Delete one line and every resumed capture loses its photographs at the next save. All tests pass.** [2x]
`capture_session_manager.cpp:568`. A control mutation in the same loop fails nine tests. Nothing checks
that a resumed session can be saved. **Do:** capture, resume, end, resume, compare. Twenty lines.

### T2

**The session document, the one thing a capture survives in, has no test of its own.** [run]
`core/src/utilities/session_document.cpp`. 6 of 11 field swaps survive, one of which would reset every
restored frame's sharpness to 0. Five utilities nobody calls have a test file each. **Do:** one round trip
with a distinct value in every field.

### T3

**The fakes are kinder than the browser.** [run] `core/test/support/fake_camera_access.cpp:64-83`. The fake
camera cannot refuse a lock and ignores two of the three, so ignoring a refused lock survives. ADR 0010's
"one suite, every implementation" runs over one fake per port, and the four C++ browser ports run against
no suite at all. **Do:** run the suites over the real ports under node, as the accuracy test already does.

### T4

**Other one-line bugs a user would meet, all green.** [run]

- The arrow points down for a cell above (`overlay.ts:155`): tests only turn left and right.
- Exposure agreement is never averaged (`sharpness_frame_quality_engine.cpp:323`): every test has exactly
  one sibling.
- Four frames in 48 ms after one late tick (`capture_session_manager.cpp:1219`): no test is ever late.

## Major: the prose

### W1

**The contracts are 69% prose, and the prose is wrong in at least eleven places.** [run]
`contracts/cpp/sphanorama/`. `capture_session_manager.h` has 24 lines of code and 251 of comment;
`registration_engine.h` has 15 and 170, and its longest paragraph describes a runtime that has not existed
since ADR 0071. Across the repository a fifth of comment lines sit in blocks about reviewers or earlier
wordings. The house rule bans exactly that; since it was written, mentions of "reviewer" in the code have
gone from 303 to 315. **Do:** three to six lines a method and a table of refusals. Delete every sentence
containing "reviewer", "round", "first version" or "used to say".

### W2

**The architecture documents describe things that do not exist, in the present tense.** [run]
`docs/04-runtime-topology.md:7-11`, `:40-42`, `:144-175`. Two of five thread contexts exist. Two of four
memory tiers. No tiles, no cached build graph, no `bench/`, no undo journal. **Do:** "what runs" on one
page, "what we left room for" on half of one.

### W3

**The roadmap, `CLAUDE.md` and the ADRs have become diaries.** [run]

- The roadmap is 16,000 words, of which phases 3 to 5 get 312.
- `CLAUDE.md` is 88% status report, contradicts itself, and is loaded into every session.
- An ADR "is four short sections"; the median has gone from 413 words to 2,365, and nine of them
  (21,300 words) record how a test harness came to be trusted.
- The ADR index spends 779 words on a census of banners.

ADR 0003 is 206 words and says everything. That is the house style. **Do:** see
[What I would delete](#what-i-would-delete).

## Major: the process

### R1

**`main` is protected by a ruleset that matches no branch, and the site deploys before CI finishes.** [2x]
Ruleset `mainProtect` is active with an empty branch list, so the rules on `main` are `[]`. For 099c64a the
deploy finished at 22:27 with CI still running. Adds to REVIEW.md TL-1, which had not checked the rulesets.
**Do:** include the default branch, require the CI jobs, and make deploy a job that needs them.

### R2

**Every pull request runs CI twice, and each run repeats its slowest tests.** [2x for the double run]
`.github/workflows/ci.yml:3-6`, `:129-193`. A run is 50 runner-minutes. `ctest` uses one of four cores.
Then the accuracy tests run *again*, 9 minutes, to prove that they ran. **Do:** `push` on `main` only,
`ctest -j4`, and an environment variable that turns a skip into a failure. About 200 lines go.

### R3

**The WebAssembly caches restore every time and save nothing.** [run] `ci.yml:373-409`. A comment there says
so. The log is 91 MB with 47,693 warnings, all OpenCV's. **Do:** `ccache`, and `-w` for OpenCV.

### R4

**6,400 lines of checkers and their suites guard almost nothing.** [run]

- `asset_provenance.py` with its helpers and tests: 3,440 lines for seven files.
- `check_dist_fresh.mjs`: 1,919 lines that decide whether to skip a three-second build, wrongly in three
  known ways (REVIEW.md TL-8 to TL-10).
- The test dataset's loader has 68 tests, plus a binary that checks for leaks when memory runs out inside
  a test helper, plus a suppression file because that binary leaks.

**Do:** build before testing. Keep `layer_check`, `contract_gen` and `size_budget`.

### R5

**The README is wrong in five places and leaves out what a newcomer needs.** [run] `README.md:61-82`.
`npm ci` does not install the browser. clang is missing. There are seven presets, not six. "Nothing else
is slow" covers four OpenCV builds. It gives neither the app's address nor a way to run it. `npm run dev`
works, with hot reload, once a core is in place, and no document mentions it. **Do:** a script that
fetches the last deployed core, so a TypeScript change needs only Node.

---

## Minor

| Finding | Where |
| --- | --- |
| `Plan(spec, lens)` ignores the lens; two members and a document line exist to carry it | `rings_coverage_planner_engine.cpp:222` |
| Five functions read the capture's document, each with its own rules for "exists" and "whose" | `project_manager.cpp:50`, `panorama_build_manager.cpp:47` |
| `Result<T>` can be `Ok` with no value; neither it nor `Status` is `[[nodiscard]]` (adding it raises no warnings) | `types.h:65-94` |
| A captured cell is reported as a failed tick when the camera will not unlock | `capture_session_manager.cpp:1285` |
| A sensor that refuses to start is ignored | `capture_session_manager.cpp:388` |
| Adding a build stage means index arithmetic in three functions, and four stages are coming | `panorama_build_manager.cpp:219-244`, `:510-534` |
| `Export` takes a project it does not use and a panorama it cannot vouch for | `project_manager.cpp:194-226` |
| `FailedPrecondition` means ten things; the page tells them apart by component name | `status.ts:65-86` |
| A pair is weighed by its match count, not by what the matches can determine | `feature_registration_engine.cpp:1706` |
| The inlier gate is in pixels: half as generous at the size that ships | `feature_registration_engine.cpp:717` |
| Reading a frame safely is written five times, and the copies have diverged | the engines and the codec |
| ADR 0066 rejects bundle adjustment for want of a solver; `cv::LMSolver` is already in the build | ADR 0066 |
| 216 lines of lens distortion for a lens that never has any | `camera_model.cpp:53-224` |
| `AverageRotations`, `Solve`, `RenderPreview`, `FindGaps`: 174 to 225 lines each. Split the first two | the engines and utilities |
| There is no way to retake a cell, though comments refer to "the retake flow" | `guidance.ts:78-83` |
| Messages advise things the app cannot do: "delete an old sphere", "try a smaller sphere" | `status.ts:41-52` |
| Picking a candidate, or a cell completing, drops keyboard focus to the page | `panel.ts:243`, `:359` |
| Two client files import from a resource access (makes issue #77 concrete) | `status.ts:9`, `resume.ts:14` |
| The first cell announces "captured · 0/38 done"; after 38 of 38 the build wants 41 more frames | `main.ts:1508-1519` |
| Nothing asks the screen to stay on, and nobody touches it for minutes. Check on a phone | the shell |
| A document write that fails last is never retried | `document-host.ts:152-167` |
| An open tab will block the next database upgrade. Add `onversionchange` now or it is too late | `indexeddb-store.ts:58` |
| Every captured cell ends in a 141-213 ms stall: five frames spilled in one tick | `capture_session_manager.cpp:1109` |
| A phone held still rewrites the page 830 times a second with the same values | `main.ts:1482-1521` |
| Scoring a burst measures 15 frames instead of 5 | `sharpness_frame_quality_engine.cpp:292` |
| The first visit downloads the module twice, and every deploy downloads it again | `shell/public/sw.js:20-31` |
| The store fake refuses a write at once; the browser accepts it and fails later | `fake_project_store_access.h:33` |
| Removing `sensor_.Stop()` from `End` survives; 150 managers are built by hand in one test file | `capture_session_manager_test.cpp` |
| Browser tests steer by English: `'core ready'` is awaited 92 times | `shell/e2e/shell.spec.mjs` |
| No linter or formatter for either language. ESLint finds only 22 things, so adding one is cheap | the root |
| Dependabot's happy-dom and pillow updates have waited since October; #115 fixes the critical Vite one | [#102](https://github.com/h3ll5ur7er/sphanorama/pull/102), [#107](https://github.com/h3ll5ur7er/sphanorama/pull/107), [#115](https://github.com/h3ll5ur7er/sphanorama/pull/115) |
| The contracting job tests fused arithmetic that no shipped build performs | `CMakePresets.json` |
| Nothing enforces "no pixel ever leaves the device". A CSP works and costs one tag | `shell/index.html` |
| `HeapEncoded` is not encoded; "tier" means three things; a cell is a node is a cell | `types.h:205`, `docs/01-scope.md` |

**Nits.** No `apple-touch-icon` and no favicon. `.gitattributes` is missing, so a Windows checkout fails the
provenance check before you touch anything. The WebAssembly presets ask for `-Oz` and get `-O3`.
`AngleBetween` uses `acos`, and a 40-line comment elsewhere explains the consequences. RANSAC draws three
points where two will do. Four `sphanorama*` test hooks ship on `window`. No version, tag or release.

## What I would delete

| What | Now | After | What is lost |
| --- | --- | --- | --- |
| Provenance, reading, tracked, dist-fresh, fused, marker and table checkers, with suites | 6,397 lines | about 60 | Nothing measured |
| Unused utilities, compute access, null composer, uncalled engine methods | 1,030 lines | 0 | A drawing |
| `OfferFrame` and its ownership rules, with tests | about 670 lines | 0 | An import that could not work |
| Tests of the test dataset's loader | 2,000 lines | about 250 | Nothing a user meets |
| The null planner | 209 lines | a one-cell plan in the tests | A second answer |
| The threaded build | 6 min of each CI run | 0 | A host nobody has |
| `docs/06-roadmap.md` | 16,000 words | a page, and issues | History `git log` keeps |
| `CLAUDE.md` from line 37 | 2,700 words | 0 | Nothing I could not find in an ADR |
| ADRs 0049, 0050, 0053, 0055-0057, 0059-0061 | 21,300 words | one page | How each number was once wrong |

And the way it got here: PR #69 ran fifteen rounds, and the last change to production code was in round 9.
Most of the sediment above is that process, not the code. **Two rounds, then somebody decides.**

## Credit where due

1. **The layering works.** Whole captures run in a test on a hundred lines of rig. No layer should go.
2. **Heap discipline.** 35 MB for a 934 MB sphere, and six builds in a row did not grow it by a byte.
3. **A killed browser loses almost nothing.** Ten `SIGKILL`s mid-write, ten clean reopens. The danger is the
   buttons, not the crashes.
4. **The privacy promise is true.** No third-party requests, no runtime npm dependencies.
5. **The planner checks its plan** instead of trusting its formula. It held until the lens was 8 degrees
   narrower than assumed.
6. **The tests do not flake.** 40 commits ran twice, and no pair disagreed.
7. **The early ADRs.** 0003 and 0012 are models of the form.

## Corrections to REVIEW.md

- **"No finding … loses a capture" described its findings, not the app.** The app does: B1, B2, B3.
- **Two things it listed as sound are not.** `Begin`'s late `Clear` is a correct ordering that produces B1.
  The focal fit's arithmetic is right; its premise is not (S2).
- **It never checked the issue tracker.** CAP-2 is issue #54 and SH-1 is a relative of #50. Issue #53 as
  titled no longer happens; what remains of it is CAP-3.
- **CAP-1 has a smaller fix.** Eight of the 26 numbers on a candidate's line have no reader, the one that
  breaks among them. Stop writing them.
- **TL-8 to TL-10** should be fixed by deletion (R4).

## Not reached

- A phone, Safari, Firefox, a screen reader, a real power cut, battery drain. Everything about iOS here is
  from stubs or platform knowledge.
- Real photographs. The stitching findings need [S5](#s5)'s recorded session to confirm them.
- The threaded build in use, `contract_gen.py` line by line, and `synth_dataset.py`.
