#!/usr/bin/env bash
# Formats the code. With --check it changes nothing, and fails on what is not formatted.
# Both also fail on what the linter finds in the page's code. The styles are in .clang-format and biome.json.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

if [ "${1:-}" = --check ]; then
  cpp=(--dry-run --Werror)
  web=format:check
else
  cpp=(-i)
  web=format
fi

# Both halves run, so that one round shows everything. A file that git does not know yet counts.
failed=0
git ls-files -z --cached --others --exclude-standard '*.cpp' '*.h' |
  xargs -0 uv run --locked --group format clang-format "${cpp[@]}" || failed=1
npm run --silent "$web" || failed=1
exit "$failed"
