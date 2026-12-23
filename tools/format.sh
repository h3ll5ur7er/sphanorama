#!/usr/bin/env bash
# Formats the code. With --check it changes nothing, and fails on what is not formatted.
# Both also fail on what the linter finds in the page's code. The styles are in .clang-format and biome.json.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

if [ "${1:-}" = --check ]; then
  cpp=(--dry-run --Werror)
  web=(ci)
else
  cpp=(-i)
  web=(check --write)
fi
git ls-files -z '*.cpp' '*.h' | xargs -0 uv run --locked --group format clang-format "${cpp[@]}"
npx biome "${web[@]}" --error-on-warnings
