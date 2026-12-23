# ADR 0090 — Six checkers are retired

**Status:** accepted. Supersedes the checker of
[0059](0059-the-measurement-is-made-in-a-photograph.md); measuring in a photograph stands.

## Context
Six checkers and their tests came to 6,100 lines. The page's own TypeScript is 7,800.

- `asset_provenance`, with `reading` and `tracked` under it: seven files, all but one of them ours, had to
  name an author, a licence and a digest. Nothing asked about the OpenCV, stb and Emscripten code that
  every visitor downloads.
- `check_dist_fresh`: guessed whether a bundle was stale, to save a build of three seconds. It guessed
  wrong for ordinary Playwright filters, for some build inputs and for one of the two cores.
- `conflict_marker_check` and `markdown_table_check`: one slip each, once, in a document.

## Decision
All six go. What they stood for is kept in smaller forms:

- Where the test data comes from is written in `core/test/data/SOURCES.md`.
- The notices of the code we ship are in `third_party/notices/`, one file per pinned version. The build
  joins them into `licences.txt` and fails when a pin has no file.
- The browser tests run after a build, not after a guess.

`no_browser_check` becomes a rule inside `layer_check`. That one, `contract_gen` and `size_budget` stay:
each sees a fault that no compiler, test or reader would.

A new checker needs a fault that has happened, that nothing else would show, and that costs more than
the checker does.

## Consequences
- A binary can be committed without saying where it came from. Review has to ask.
- `npx playwright test` on its own runs against whatever is in `dist/`. Build first, and after a
  C++ or contract change build the core before the page: `npm run build` only copies the core in.
- A merge marker or a broken table in a document is found by reading it.
- Notices are chosen by hand, from the files the linker takes. A new version of OpenCV means reading those
  headers again, and the failing build says so.

## Rejected
*Replace provenance with an off-the-shelf licence linter.* It asks the same question of the same seven
files, and still not of the code that is linked in.
