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

// Interpolate signed bytes at 12-bit fractional positions. The JS caller
// admits both spans and retains the final sample and any change of voice.
// Account for the longer paths through the two saturation branches before
// committing each sample. Use exact integer fields in the double result
// so even a 4096-frame run needs only one crossing of the JS boundary.
extern "C" EMSCRIPTEN_KEEPALIVE double mix_linear_s8(const signed char *src, unsigned length,
    short *dest, unsigned count, unsigned remaining, unsigned phase, unsigned step, unsigned gain,
    unsigned mix, unsigned budget) {
    if (count > 4096 || length < 2 || phase >= 4096 || step > 61440) return 0;
    unsigned clips = 0, spent = 0, j = 0;
    for (; j < count; ++j, phase += step) {
        const unsigned index = phase >> 12;
        if (index + 1 >= length || (phase + step) >> 12 >= remaining) break;
        const int a = src[index], b = src[index + 1];
        const int value = a + (((b - a) * static_cast<int>(phase & 4095)) >> 12);
        // ARM multiplication and addition both wrap before the signed clamp.
        unsigned sample = static_cast<unsigned>(value) * gain;
        unsigned price = mix ? 46 : 37;
        if (mix) {
            sample += static_cast<unsigned>(dest[j]);
            if (static_cast<int>(sample) > 32767) {
                sample = 32767;
                price += 4;
            } else if (static_cast<int>(sample) < -32768) {
                sample = static_cast<unsigned>(-32768);
                price += 7;
            }
        }
        if (spent + price > budget) break;
        clips += price > 46;
        spent += price;
        dest[j] = static_cast<short>(sample);
    }
    return (static_cast<double>(spent) * 8192 + clips) * 8192 + j;
}
