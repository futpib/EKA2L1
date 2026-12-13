#pragma once

#include <wasm_simd128.h>

// The caller admits a monotone source span and disjoint signed PCM.
// Select eight bytes at fixed-point offsets, multiply by the voice
// gain and count positive clamps for the caller's instruction budget.
// Negative means the caller must use its scalar loop for the entire run.
extern "C" EMSCRIPTEN_KEEPALIVE int mix_s8(const signed char *src, unsigned length, short *dest,
    unsigned fraction, unsigned step, unsigned gain, unsigned count) {
    if (count < 8 || count > 2048 || (count & 7) || length < 16 || gain > 256 ||
        fraction > 65535 || step > 131072 || ((fraction + (count - 1) * step) >> 16) >= length)
        return -1;
    const auto volume = wasm_i16x8_splat(gain);
    const auto lo = wasm_i32x4_mul(wasm_i32x4_make(0, 1, 2, 3), wasm_i32x4_splat(step));
    const auto hi = wasm_i32x4_add(lo, wasm_i32x4_splat(4 * step));
    unsigned clips = 0;
    while (count >= 8) {
        // Keep all 16 bytes of the load in the admitted range, including
        // the final group. A step of at most two spans at most 15 bytes.
        const unsigned start = (fraction >> 16) < length - 16 ? fraction >> 16 : length - 16;
        const auto phase = wasm_i32x4_splat(fraction - (start << 16));
        const auto a = wasm_i32x4_add(lo, phase);
        const auto b = wasm_i32x4_add(hi, phase);
        const auto offsets = wasm_i8x16_shuffle(a, b, 2, 6, 10, 14, 18, 22, 26, 30, 2, 6, 10, 14, 18, 22, 26, 30);
        const auto bytes = wasm_i8x16_swizzle(wasm_v128_load(src + start), offsets);
        // Gains through 256 fit exactly after sign extension. Only positive
        // overflow puts the saturated sum above the signed wrapping sum.
        const auto scaled = wasm_i16x8_mul(volume, wasm_i16x8_extend_low_i8x16(bytes));
        const auto old = wasm_v128_load(dest);
        const auto output = wasm_i16x8_add_sat(old, scaled);
        const auto overflow = wasm_i16x8_gt(output, wasm_i16x8_add(old, scaled));
        clips += __builtin_popcount(wasm_i16x8_bitmask(overflow));
        wasm_v128_store(dest, output);
        dest += 8;
        fraction += step * 8;
        count -= 8;
    }
    return clips;
}
