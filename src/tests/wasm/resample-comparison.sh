#!/bin/bash
set -eu
cd "$(dirname "$0")/../.."
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
flags=(-O3 -DOUTSIDE_SPEEX -DFLOATING_POINT -DEXPORT= -Iexternal/cubeb/src/speex)
"${EMCC:-emcc}" "${flags[@]}" -DRANDOM_PREFIX=original -c external/cubeb/src/speex/resample.c -o "$build/reference.o"
"${EMCC:-emcc}" "${flags[@]}" -DRANDOM_PREFIX=speex -msimd128 -include emu/drivers/include/drivers/audio/speex_wasm_simd.h \
    -c emu/drivers/src/audio/speex_interleaved.c -o "$build/fast.o"
"${EMCC:-emcc}" "${flags[@]}" -DRANDOM_PREFIX=speex -UNDEBUG -sASSERTIONS=1 -sENVIRONMENT=node \
    tests/wasm/resample-comparison.c "$build/reference.o" "$build/fast.o" -o "$build/compare.cjs"
node "$build/compare.cjs"
