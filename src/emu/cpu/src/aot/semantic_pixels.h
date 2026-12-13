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
    v128_t result;
    if constexpr (op <= 3) {
        // floor((3*x + y) / 4) is the average of x and the
        // downward-rounded average of x and y, rounded down again.
        // Clear the low bit of each channel before the logical shift.
        auto average = [&](v128_t a, v128_t b) {
            const auto different = wasm_v128_xor(a, b);
            const auto common = wasm_v128_and(a, b);
            return wasm_i16x8_add(common, wasm_u16x8_shr(wasm_v128_and(different, c(0xf79e)), 1));
        };
        result = average(x, y);
        if constexpr (op != 2)
            result = average(result, op == 1 ? y : x);
    } else {
        // Red and blue occupy different bytes. Sum them in independent
        // byte lanes and clamp the high byte to the last multiple of 8.
        // Green crosses the byte boundary and needs halfword lanes.
        const auto rb = c(0xf81f), green = c(0x07c0);
        const auto xrb = wasm_v128_and(x, rb), yrb = wasm_v128_and(y, rb);
        const auto xg = wasm_v128_and(x, green), yg = wasm_v128_and(y, green);
        if constexpr (op == 4) {
            result = wasm_v128_or(wasm_u8x16_min(wasm_u8x16_add_sat(xrb, yrb), rb),
                wasm_u16x8_min(wasm_i16x8_add(xg, yg), green));
        } else {
            result = wasm_v128_or(wasm_u8x16_sub_sat(xrb, yrb), wasm_u16x8_sub_sat(xg, yg));
        }
    }
    return wasm_v128_bitselect(x, result, wasm_i16x8_eq(y, c(0x20)));
}
template <unsigned op>
static void mix_strip(unsigned short *dest, unsigned blocks, unsigned black) {
    auto *src = input_strip;
    while (blocks) {
        const unsigned bit = __builtin_ctz(blocks);
        auto *dst = dest + bit * 8;
        blocks &= blocks - 1;
        // Adding or subtracting black only clears bit 5. A transparent
        // entry keeps that bit as well, regardless of the underlying color.
        if constexpr (op >= 4) {
            if (black & (1u << bit)) {
#pragma clang loop unroll(full)
                for (int y = 0; y < 8; y++) {
                    const auto x = wasm_v128_load(dst + y * 256), v = wasm_v128_load(src + 8 * y);
                    const auto mask = wasm_v128_or(v, wasm_i16x8_splat(0xffdf));
                    wasm_v128_store(dst + y * 256, wasm_v128_and(x, mask));
                }
                src += 64;
                continue;
            }
        }
#pragma clang loop unroll(full)
        for (int y = 0; y < 8; y++) {
            const auto x = wasm_v128_load(dst + y * 256), v = wasm_v128_load(src + 8 * y);
            wasm_v128_store(dst + y * 256, combine<op>(x, v));
        }
        src += 64;
    }
}
extern "C" EMSCRIPTEN_KEEPALIVE void mix555(unsigned short *dest, unsigned blocks, unsigned mode, unsigned black) {
    if (mode == 4)
        mix_strip<4>(dest, blocks, black);
    else if (mode == 5)
        mix_strip<5>(dest, blocks, black);
    else if (mode == 2)
        mix_strip<2>(dest, blocks, black);
    else if (mode == 1)
        mix_strip<1>(dest, blocks, black);
    else if (mode == 3)
        mix_strip<3>(dest, blocks, black);
}
