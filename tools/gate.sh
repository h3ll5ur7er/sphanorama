#!/usr/bin/env bash
# Every check, in four parts. CI runs this script, one part to a job, so the two cannot differ.
#
#   rules    layer rules, generated files, the tools' own tests, types, formatting, lint, shell unit tests
#   native   the native build and its tests, the accuracy suites among them
#   asan     the same under the address and undefined behaviour sanitizers
#   web      the WebAssembly build, its size, ports, accuracy and what a sphere costs it, the bundle,
#            browser tests against it
#
# Usage: tools/gate.sh [part...]      with no part, all four
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.." || exit 2

# Test runners refuse a committed `.only` when this is set.
export CI=1
# Without Python or its packages the accuracy suites skip, and a skip reads as a pass.
export SPHANORAMA_REQUIRE_ACCURACY=1

# OpenCV is built from source, and a compiler cache is what makes that happen once.
ccache=$(command -v ccache)

log=$(mktemp)
trap 'rm -f "$log"' EXIT
failed=0

# Runs one check. A pass is one line, unless `show=1` asks for the figures it measured. A failure
# shows everything but the tests that passed.
step() {
  local name=$1 start=$SECONDS verdict=PASS
  shift
  "$@" >"$log" 2>&1 || verdict=FAIL
  printf '%s  %s (%ds)\n' "$verdict" "$name" $((SECONDS - start))
  if [ $verdict = FAIL ]; then
    grep -vE '^ +Start +[0-9]+:|[.] +Passed +[0-9.]+ sec' "$log"
    failed=1
    return 1
  fi
  [ -z "${show:-}" ] || sed 's/^/      /' "$log"
}

build() { cmake --preset "$1" && cmake --build "build/$1"; }

native_tests() {
  ctest --test-dir "build/$1" --parallel "$(getconf _NPROCESSORS_ONLN)" \
    --no-tests=error --output-on-failure
}

rules() {
  # Before anything asks for a dependency, so that a checker which grew one fails here.
  step "layer rules" uv run --locked tools/layer_check.py
  step "generated files" uv run --locked tools/contract_gen.py --check
  local test
  for test in tools/test_*.py; do
    step "$test" uv run --locked --group datasets "$test"
  done
  step "types" npm run --silent typecheck
  step "formatting and lint" tools/format.sh --check
  step "shell unit tests" npm test
}

native() {
  local -x CMAKE_C_COMPILER_LAUNCHER=$ccache CMAKE_CXX_COMPILER_LAUNCHER=$ccache
  step "$1 build" build "$1" && step "$1 tests" native_tests "$1"
}

web() {
  # shellcheck disable=SC1091
  command -v emcc >/dev/null || source "${EMSDK_DIR:-$HOME/emsdk}/emsdk_env.sh" >/dev/null 2>&1
  if ! command -v emcc >/dev/null; then
    echo "FAIL  there is no emcc: run tools/setup_emsdk.sh"
    failed=1
    return
  fi
  local -x EM_COMPILER_WRAPPER=$ccache
  step "wasm build" build wasm-release || return
  show=1 step "size budget" uv run --locked tools/size_budget.py \
    --profile wasm-release --build-dir build/wasm-release/bridge
  step "browser ports" node bridge/test/ports.mjs build/wasm-release --gtest_brief=1
  show=1 step "wasm accuracy" tools/wasm_accuracy.sh
  show=1 step "cost of a sphere" node tools/sphere_cost.mjs build/wasm-release/bridge
  step "bundle" npm run build && step "browser tests" npx playwright test
}

[ $# -gt 0 ] || set -- rules native asan web
for part in "$@"; do
  case $part in
    rules) rules ;;
    native) native native-debug ;;
    asan) native native-asan ;;
    web) web ;;
    *) sed -n '2,/^set/{/^#/p}' "$0"; exit 2 ;;
  esac
done
[ $failed = 0 ] && echo "GREEN" || echo "RED"
exit $failed
