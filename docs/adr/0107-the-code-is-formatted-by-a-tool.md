# 0107 — The code is formatted by a tool, and the page's code is linted

**Status:** accepted

## Context

Nothing said how the code is laid out. Two people, or one person and an agent, each laid out what they
touched in their own way, and a reviewer could not tell a change of layout from a change of code. The type
check found wrong types, and nothing found an import that is not used.

## Decision

**`tools/format.sh` formats the core and the page, and `tools/gate.sh rules` fails on what is not
formatted.** It runs two tools:

- **clang-format** for the C++, in Google's style with lines up to 100. It leaves line breaks in comments
  and the groups of includes. It comes through `uv`, in a group of its own, so that everybody runs one version.
- **Biome** for the TypeScript, JavaScript, CSS and JSON, with lines up to 110. It is one program, and the
  linter too. `npm run format` is this half by itself, for whoever has only Node.

**Of Biome's recommended rules, eight are off or narrowed in `biome.json`.** Some forbid what the tests need:
Playwright's empty `{}`, a class with static members in place of a browser's own, and `!` on a value that was
just made, which the page does in six places too. The others found nothing here worth a change.

**Generated files and documents are left out.** The generator decides the first, and the writer the second.

The commits that changed nothing but the layout are listed in `.git-blame-ignore-revs`, so that `git blame`,
on GitHub too, looks past them.

## Consequences

- JavaScript inside C++ is marked `clang-format off`, because `===` would come out as `== =`.
- Two more things to download for whoever runs the check. Neither is in what ships.
- A new version of either tool can lay code out differently. Both are pinned to one version, so that happens
  in a commit of its own.
- A branch from before the change conflicts wherever it touches a line that moved. Running the script on that
  branch first makes most of the conflicts go away.
- The Python tools, the shell scripts, the CMake files and the two HTML pages are laid out by hand. They are few.

## Rejected alternative

**Prettier and ESLint.** They are better known, and ESLint has rules that know types. Together with the
plugins that make them agree they are about a hundred packages, and ESLint had found 22 small things in the
whole page.
