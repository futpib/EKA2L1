#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
"${EMXX:-em++}" -O3 -std=c++17 -UNDEBUG -sASSERTIONS=1 -sENVIRONMENT=node \
    tests/wasm/memfs-case.cpp -o "$build/compare.cjs"
node "$build/compare.cjs"
