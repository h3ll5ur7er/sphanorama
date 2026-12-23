#!/usr/bin/env bash
# Installs the Emscripten SDK that builds the WASM core. CI runs this too, so the version is written
# only here. It is pinned because a toolchain that moves turns somebody else's release into a red
# build on a day nobody touched this repository.
#
# Usage:  tools/setup_emsdk.sh
#         source ~/emsdk/emsdk_env.sh     # puts emcc on PATH
set -euo pipefail

EMSDK_VERSION=6.0.9
EMSDK_DIR="${EMSDK_DIR:-$HOME/emsdk}"

# An emsdk checkout can only install the releases it knows, so an older one has to move first.
git init --quiet "$EMSDK_DIR"
cd "$EMSDK_DIR"
git fetch --quiet --depth 1 https://github.com/emscripten-core/emsdk.git "refs/tags/$EMSDK_VERSION"
git checkout --quiet --detach FETCH_HEAD

./emsdk install "$EMSDK_VERSION"
./emsdk activate "$EMSDK_VERSION"
