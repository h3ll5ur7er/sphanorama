# 5. Build, checks and tests

What the tools are and what the checks prove. The [README](../README.md) has the commands. Why we work this
way is in [`00-principles.md`](00-principles.md).

## 5.1 Languages

| Language | Used for | Why |
| --- | --- | --- |
| **C++20** | Managers, engines, contracts, most resource access | One implementation of the logic, built for the browser and natively for tests. OpenCV is C++ |
| **TypeScript** | The screens, the browser's camera, sensors and storage, the service worker | Thin on purpose. If a `.ts` file does geometry or works on pixels, it is in the wrong layer |
| **Python** | The code generator, the checkers, the dataset renderer | Nothing written in it reaches the phone |

Python always runs through `uv`: `uv run --locked tools/…`, and `uv add` to add a dependency, never pip
(ADR 0048). `--locked` fails if `uv.lock` does not match `pyproject.toml`, so that CI never runs on
versions nobody recorded. The dataset renderer needs `uv run --locked --group datasets …`, because numpy
and Pillow are in a group of their own. The checkers use the standard library only.

## 5.2 The build

- **CMake presets:** `native-debug` is the one to work with. `native-asan` adds the address and undefined
  behaviour sanitizers. `wasm-release` is what ships. `native-release` and `wasm-debug` are for timing
  something or chasing something by hand, and nothing builds them for you.
- **One WebAssembly build ships,** with SIMD and without threads (ADR [0088](adr/0088-one-build-ships.md)).
  It produces `sphanorama-core.wasm` and `sphanorama-core.js`. `tools/stage_core.mjs` copies them to where
  the page loads them from, into a directory named by their content, so that a phone downloads them again
  only when they changed (ADR [0100](adr/0100-the-core-is-named-by-its-content-and-its-worker-has-the-pages-policy.md)).
- **OpenCV** is built from source at a pinned commit, which is checked after the download, and cut down
  to six modules: `core`, `imgproc`, `features2d`, `calib3d`, `photo`, `flann` (ADR 0047). Its `stitching`
  module is not used: it does the whole job in one piece, and could not redo one cell (ADR 0005).
- **Vite** builds the page. `tools/build_sw.mjs` then writes the list of files into the service worker,
  which is written by hand (`shell/public/sw.js`). The build also joins the notices in
  `third_party/notices/` into `licences.txt`, and fails if a library that ships has none for its version.
- **The icons** are PNG files that `tools/icons.mjs` draws from `shell/public/icon.svg`. It needs a browser, which a
  build does not, so they are committed.
- **Size:** the core must stay under the limit in `tools/size_budgets.toml`, compressed, because people load it
  over mobile data. The limit is what the core took when it was set, and a tenth more.

## 5.3 What is checked

`tools/gate.sh` runs what CI runs. CI is one workflow, `ci.yml`: once for each pull request, and once for
each push to `main`, where the last job publishes the site if all the others passed.

| Part | What it runs |
| --- | --- |
| `rules` | **Layers:** `tools/layer_check.py` reads the C++ includes and the TypeScript imports and refuses an edge that [03 §3.3](03-architecture.md) forbids, or browser code in `core/`. **Generated files:** `tools/contract_gen.py --check` writes them again and compares. The tests of the tools themselves, because a checker that passes everything looks like a green light. The type check, the layout of the code and Biome's linter ([ADR 0107](adr/0107-the-code-is-formatted-by-a-tool.md)), and the unit tests of the page |
| `native` | Builds the core and runs all its tests, with the accuracy tests |
| `asan` | The same tests under the address and undefined behaviour sanitizers |
| `web` | Builds the core for WebAssembly and checks its size. Runs the contract suites over the browser's ports, measures accuracy again in that build and counts what a sphere costs it (5.7), under Node. Builds the app and runs the browser tests against it |

The accuracy tests need `uv` to make their pictures. Where it is missing they skip, except in the gate,
where they fail. The gate uses `ccache` if you have it, so that OpenCV is compiled only once.

## 5.4 The tests

| What | How |
| --- | --- |
| Engines and utilities | GoogleTest, natively, with the input in the test and an invariant or a value to check |
| Accuracy | See 5.5 |
| Managers | GoogleTest, with the real manager and fake resource access from `core/test/support/` |
| Resource access | `core/test/resource_access/`. The project store, the frame store, the camera, the motion sensor and the export have a suite for the contract (ADR 0010), and each suite lists what it runs over. Natively that is the fakes and what needs no browser. The browser's camera, sensor, project store, export and photo files only exist in the WebAssembly build, so `bridge/test/ports.mjs` runs the suites there, under Node, over the page's own hosts and a made-up browser. The codec has tests of its own |
| The boundary | The same bytes are checked in C++ and in TypeScript. The calls are tested natively, and with the real module in a browser (`bridge/test/`) |
| The page's logic | Vitest: what is shown, what is said, what happens when a call fails. Never pixels |
| The app | Playwright, against the built bundle in headless Chromium, with Chromium's fake camera and a phone held still (`shell/e2e/phone.mjs`), which the test turns with motion events. The tests wait for `data-` attributes that say what the page is doing, and for a sentence only where they are about its words. What they call past the buttons is on `window` only where a test asks for it before the page loads |

Not covered: a real phone. Nothing here says how many seconds a build takes on one, or how much memory. What
it costs in work is 5.7.

## 5.5 How accuracy is measured

A stitch that is half a degree out looks right until you find the seam, so it is measured, against
pictures whose truth is known.

- **Making the pictures.** `tools/synth_dataset.py` takes a panorama and writes the photos a phone would
  have taken in it, with the exact direction of each. It has its own copy of the lens mathematics on
  purpose: if it used the core's, a mistake in it would cancel out and the result would look perfect.
  Both are held to the same numbers, worked out by hand (ADR 0050).
- **The panorama** is a photograph of a hangar, not a drawn pattern. In a repeating pattern many places
  look the same, so a matcher that fails there has done nothing wrong (ADR 0059).
- **The start.** The engine is given sensor directions that are three degrees out, as a phone's are. Given
  the exact ones it would only prove that it can copy them (ADR 0057).
- **The score** is the angle between each found direction and the true one. A panorama has no fixed
  north, so the common rotation of all frames is removed first. The median is the number to quote
  (ADR 0049).

The [table in the roadmap](06-roadmap.md#how-accurate-it-is) has the results and the target.
`core/test/engines/registration_accuracy_test.cpp` makes them. Its own limits are tighter than the target:
they are there to notice when the engine gets worse.

Three more suites use the same idea. `core/test/engines/whole_capture_test.cpp` takes a whole sphere in drawn
rooms that are hard: an almost empty office, the same one tiled all over, a hall where the same picture hangs
twice, a kitchen whose doors are all alike, a furnished room with the phone held at arm's length.
`core/test/engines/composition_accuracy_test.cpp` compares a finished preview with the photograph itself,
and can see a tenth of a degree (ADR 0068).
`core/test/engines/whole_capture_preview_test.cpp` photographs drawn rooms as a phone does, each photo with an
exposure, a tint and dark corners of its own, and measures how much a person sees of the borders between
them (ADR 0111).

**What the photograph ring does not have:** noise, motion blur, a rolling shutter, changes of exposure, things that
move. The renderer can bend the picture as a real lens does (`--k1` to `--p2`), but the published numbers
are for a perfect lens. A recorded capture from a real phone has all of it, and there is none yet that can be
published: a recording shows the place it was taken in.

## 5.6 A recording of a real capture

Open the app with `?record` after its address. Each capture in the list that is not open then has a button,
"Save this session", which saves the capture as `sphanorama-<project>.tar` in the browser's downloads. It
goes nowhere else. The file is about as large as the photos are, so about 350 MB for a whole sphere. With
`?record=small` it has one photo for each cell, the one a build uses, as `photos/<frame>.jpg`: about 10 MB, and
enough to look into a build that came out wrong.

It is a plain `ustar` archive, which `tar -xf` and Python's `tarfile` read:

| Name | What is in it |
| --- | --- |
| `documents/title` | The title, as text |
| `documents/session` | The session document, byte for byte as the core wrote it ([04 §4.3](04-runtime-topology.md)). `core/src/utilities/session_document.cpp` reads it |
| `documents/selection/<cell>` | The photo that the user picked for a cell, where there is one |
| `photos/<frame>` | One photo as it is stored, without a header: the brightness of each pixel, a byte each from the top row down, then a blue and a red difference for every two by two pixels. That is NV12 with JPEG's levels (ADR 0103). A photo from an earlier version is plain RGBA, four bytes a pixel |

A `candidate` line of the session says what a photo is: its third number is the `<frame>` above, its fifth
the pixel format in memory, where 1 is RGBA8, and the three after that are the width, the height and the bytes
of a row there.
A frame that the session names and the archive lacks is one that the disk had no room for.

## 5.7 What building a sphere costs

`tools/sphere_cost.mjs` fails when a build does more work than before. It runs the core that ships, under Node:
takes a sphere of 38 cells in a drawn room (`bridge/test/sphere.mjs`), builds it one `Poll` at a time and counts
the instructions of each stage. It also counts those of the longest `Poll`, since the guide on the page stands
still for that long. It takes less than half a minute.

- **Why not milliseconds.** In twenty runs on a machine that others were using, the seconds of one stage
  differed by half. The count was the same every time, to the last instruction. So a limit can be a twentieth above
  it and still never fail for nothing.
- **What it cannot see.** An instruction that waits for the one before it, or for memory, counts no more than one
  that does not. One that copies memory counts every byte it copies. A hash that took a photo a byte at a time made the first stage 16% slower and its count 5%
  higher. The page's own code is not counted either. The tool prints the seconds beside the counts: compare them
  on one quiet machine before and after a change meant to make something faster.
- **When it fails,** or the size does: make the change cheaper, or raise the limit in the same commit and say in
  its message what the work or the bytes buy. A change that makes a stage much cheaper lowers its limit, or the
  next slowdown fits into the room it leaves.
