#pragma once

#include <wasm_simd128.h>
static inline void expand8(const unsigned short *from, unsigned *to) {
    const auto v = wasm_v128_load(from);
    const auto r = wasm_i16x8_shl(wasm_v128_and(v, wasm_i16x8_splat(31)), 3);
    const auto g = wasm_i16x8_shl(wasm_v128_and(v, wasm_i16x8_splat(0x7c0)), 5);
    const auto b = wasm_u16x8_shr(wasm_v128_and(v, wasm_i16x8_splat(0xf800)), 8);
    const auto rg = wasm_v128_or(r, g);
    wasm_v128_store(to, wasm_i16x8_shuffle(rg, b, 0, 8, 1, 9, 2, 10, 3, 11));
    wasm_v128_store(to + 4, wasm_i16x8_shuffle(rg, b, 4, 12, 5, 13, 6, 14, 7, 15));
}
extern "C" EMSCRIPTEN_KEEPALIVE void expand_555(const unsigned short *from, unsigned *to, unsigned count) {
    for (; count >= 32; count -= 32, from += 32, to += 32) {
        expand8(from, to);
        expand8(from + 8, to + 8);
        expand8(from + 16, to + 16);
        expand8(from + 24, to + 24);
    }
    for (; count >= 8; count -= 8, from += 8, to += 8)
        expand8(from, to);
    for (; count; --count, ++from, ++to) {
        unsigned x = *from;
        *to = ((x & 31) << 3) | ((x & 0x7c0) << 5) | ((x & 0xf800) << 8);
    }
}
// Convert complete rows within an already admitted pair of rectangles.
extern "C" EMSCRIPTEN_KEEPALIVE void expand_555_rows(const unsigned short *from, unsigned *to,
    unsigned width, unsigned height, unsigned stride_in, unsigned stride_out) {
    for (unsigned i = 0; i < height; ++i)
        expand_555(from + i * stride_in, to + i * stride_out, width);
}
// Packed strips contain eight rows of eight-pixel blocks. 0x20 is not
// representable in the five-bit source channels so it denotes a skipped pixel.
alignas(16) static unsigned short input_strip[256 * 8];
extern "C" EMSCRIPTEN_KEEPALIVE unsigned short *get_blend_strip() { return input_strip; }
template <unsigned op>
static inline v128_t combine(v128_t x, v128_t y) {
    auto c = [](unsigned v) { return wasm_i16x8_splat(v); };
    const auto different = wasm_v128_xor(x, y);
    v128_t result;
    if constexpr (op == 2) {
        const auto common = wasm_v128_and(x, y);
        result = wasm_i16x8_add(common, wasm_u16x8_shr(wasm_v128_and(different, c(0xf79e)), 1));
    } else if constexpr (op == 4) {
        const auto sum = wasm_i16x8_add(wasm_v128_and(x, c(0x7bcf)), wasm_v128_and(y, c(0x7bcf)));
        const auto high = wasm_i16x8_splat(0x8410);
        const auto carry = wasm_v128_and(high, wasm_v128_or(wasm_v128_and(x, y), wasm_v128_and(different, sum)));
        const auto mixed = wasm_v128_xor(sum, wasm_v128_and(different, high));
        result = wasm_v128_or(wasm_v128_or(mixed, carry), wasm_i16x8_sub(carry, wasm_u16x8_shr(carry, 4)));
    } else {
        const auto high = c(0x8410), same = wasm_v128_not(different);
        const auto diff = wasm_i16x8_sub(wasm_v128_or(wasm_v128_and(x, c(0x7bcf)), high), wasm_v128_and(y, c(0x7bcf)));
        const auto carry = wasm_v128_and(high, wasm_v128_or(wasm_v128_andnot(x, y), wasm_v128_and(same, diff)));
        const auto mixed = wasm_v128_xor(diff, wasm_v128_and(same, high));
        result = wasm_v128_and(mixed, wasm_v128_or(carry, wasm_i16x8_sub(carry, wasm_u16x8_shr(carry, 4))));
    }
    return wasm_v128_bitselect(x, result, wasm_i16x8_eq(y, c(0x20)));
}
template <unsigned op>
static void mix_strip(unsigned short *dest, unsigned blocks) {
    auto *src = input_strip;
    while (blocks) {
        auto *dst = dest + __builtin_ctz(blocks) * 8;
#pragma clang loop unroll(full)
        for (int y = 0; y < 8; y++) {
            const auto x = wasm_v128_load(dst + y * 256), v = wasm_v128_load(src + 8 * y);
            wasm_v128_store(dst + y * 256, combine<op>(x, v));
        }
        src += 64;
        blocks &= blocks - 1;
    }
}
extern "C" EMSCRIPTEN_KEEPALIVE void mix555(unsigned short *dest, unsigned blocks, unsigned mode) {
    if (mode == 4)
        mix_strip<4>(dest, blocks);
    else if (mode == 5)
        mix_strip<5>(dest, blocks);
    else if (mode == 2)
        mix_strip<2>(dest, blocks);
}
