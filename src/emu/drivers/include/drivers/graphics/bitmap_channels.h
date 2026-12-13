// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>
#if defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

namespace eka2l1::drivers {
    // WebGL unpacks four-byte aligned rows. The guest may supply a wider
    // row length for a subrectangle and omit padding after the last pixel.
    template <std::size_t Channels>
    bool swap_bitmap_channels(std::vector<std::uint8_t> &out, const std::uint8_t *src,
        std::size_t size, std::size_t width, std::size_t height, std::size_t pixels_per_line) {
        static_assert(Channels == 3 || Channels == 4);
        constexpr auto max_size = std::numeric_limits<std::size_t>::max();
        const auto row = pixels_per_line ? pixels_per_line : width;
        if (!src || !width || !height || row < width || row > (max_size - 3) / Channels) {
            return false;
        }
        const auto stride = (row * Channels + 3) & ~std::size_t(3);
        if (stride > max_size / height || (size && (height - 1) * stride + width * Channels > size)) {
            return false;
        }
        out.assign(stride * height, 0);
        if (stride == width * Channels) {
            width *= height;
            height = 1;
        }
        for (std::size_t y = 0; y < height; ++y) {
            const auto *in = src + y * stride;
            auto *dest = out.data() + y * stride;
            std::size_t x = 0;
#if defined(__wasm_simd128__)
            if constexpr (Channels == 4) {
                const auto swap = [&](std::size_t pos) {
                    const auto v = wasm_v128_load(in + pos);
                    wasm_v128_store(dest + pos,
                        wasm_i8x16_shuffle(v, v, 2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15));
                };
                for (; x + 16 <= width; x += 16) {
                    swap(x * 4);
                    swap(x * 4 + 16);
                    swap(x * 4 + 32);
                    swap(x * 4 + 48);
                }
            }
#endif
            for (; x < width; ++x) {
                const auto offset = x * Channels;
                dest[offset] = in[offset + 2];
                dest[offset + 1] = in[offset + 1];
                dest[offset + 2] = in[offset];
                if constexpr (Channels == 4) {
                    dest[offset + 3] = in[offset + 3];
                }
            }
        }
        return true;
    }
}
