#!/usr/bin/env bash
# Measures registration in the WebAssembly build, under node (ADR 0069).
#
# The program knows which ring it measures, so this asks it, renders that ring and hands it over.
#
# Usage:  tools/wasm_accuracy.sh [build/wasm-release]
set -euo pipefail

runner=$(realpath "${1:-build/wasm-release}/bin/sphanorama_wasm_accuracy.cjs")
cd "$(dirname "${BASH_SOURCE[0]}")/.."
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT

detectors=$(node "$runner" --detectors)
ring=$(node "$runner" --ring)
read -r frames width height panorama <<<"$ring"
uv run --locked --group datasets tools/synth_dataset.py --out "$scratch/ring" \
  --frames "$frames" --width "$width" --height "$height" --panorama "$panorama" >/dev/null

node "$runner" "$scratch/ring" | tee "$scratch/log"

# The exit status covers a detector that missed its bound. This covers one that never ran.
measured=$(grep -c '^\[wasm-solved\]' "$scratch/log" || true)
if [ "$measured" != "$detectors" ]; then
  echo "measured $measured of $detectors detectors" >&2
  exit 1
fi
