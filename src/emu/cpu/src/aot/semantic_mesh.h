#pragma once

#include <wasm_simd128.h>

// A face contains a flags word, four packed 16-bit corner indices,
// and four UV words. Read the halves without aliasing the word array.
static inline unsigned face_index(const unsigned *face, unsigned corner) {
    return (face[1 + (corner >> 1)] >> (16 * (corner & 1))) & 0xffff;
}

// Select a complete prefix of triangles and quads. The caller owns the
// guest mappings and does not write anything until it can admit every
// input and output span. The packed sizes fit 16, 9 and 7 bits.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned indexed_face_prefix(const unsigned *face,
    unsigned cap, unsigned count, unsigned budget) {
    if (cap > 64 || cap > count) return 0;
    unsigned spent = 0, vertices = 0, i = 0;
    v128_t maxima = wasm_i16x8_splat(0);
    for (; i < cap; ++i, face += 7) {
        if ((face[0] & 9) != 8) break;
        const bool quad = face[0] & 2;
        const unsigned price = (quad ? 338 : 181) - (i + 1 == count);
        if (spent + price > budget) break;
        spent += price;
        vertices += quad ? 6 : 3;
        // Only the first three indices are live for a triangle.
        v128_t corners = wasm_v128_load64_zero(face + 1);
        if (!quad) corners = wasm_i16x8_replace_lane(corners, 3, 0);
        maxima = wasm_u16x8_max(maxima, corners);
    }
    maxima = wasm_u16x8_max(maxima, wasm_i32x4_shuffle(maxima, maxima, 1, 0, 3, 2));
    maxima = wasm_u16x8_max(maxima, wasm_i16x8_shuffle(maxima, maxima, 1, 0, 3, 2, 5, 4, 7, 6));
    const unsigned highest = wasm_u16x8_extract_lane(maxima, 0);
    return highest | (vertices << 16) | (i << 25);
}

// Each corner selects independent position and color indices. Find both
// maxima before the caller resolves the two source arrays.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned indexed_face_bounds(const unsigned *face,
    unsigned count, const unsigned short *pairs) {
    // Reduce packed position/color pairs independently. Pairs only
    // require halfword alignment and may end at a page boundary.
    v128_t maxima = wasm_i16x8_splat(0);
    for (; count; --count, face += 7) {
        auto include = [&](unsigned i) {
            const auto *pair = pairs + 2 * face_index(face, i);
            maxima = wasm_u16x8_max(maxima, wasm_v128_load32_zero(pair));
        };
        include(0);
        include(1);
        include(2);
        if (face[0] & 2) include(3);
    }
    return wasm_i32x4_extract_lane(maxima, 0);
}

// Expand into three disjoint output streams. Preserve the original
// winding, including the repeated corners on the quad diagonal.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned expand_indexed_faces(const unsigned *face,
    unsigned count, const unsigned short *pairs, const unsigned short *xyz, const unsigned *colors,
    unsigned short *positions, unsigned *rgba, unsigned *uv) {
    unsigned tri = 0, quad = 0, written = 0;
    for (unsigned i = 0; i < count; ++i, face += 7) {
        auto emit = [&](unsigned corner) {
            const auto *pair = pairs + 2 * face_index(face, corner);
            __builtin_memcpy(positions, xyz + 3 * pair[0], 6);
            positions += 3;
            *rgba++ = colors[pair[1]];
        };
        emit(0);
        emit(2);
        __builtin_memcpy(uv, face + 4, 8);
        if (face[0] & 2) {
            // The second triangle repeats two emitted vertices.
            emit(3);
            __builtin_memcpy(positions, positions - 3, 6);
            rgba[0] = rgba[-1];
            positions += 3;
            ++rgba;
            emit(1);
            __builtin_memcpy(positions, positions - 15, 6);
            rgba[0] = rgba[-5];
            positions += 3;
            ++rgba;
            quad = written + 1;
            written += 6;
            uv[2] = uv[3] = face[6];
            __builtin_memcpy(uv + 4, face + 3, 8);
            uv += 6;
        } else {
            emit(1);
            tri = i + 1;
            written += 3;
            uv[2] = face[3];
            uv += 3;
        }
    }
    // Return one-based indices for the last triangle and the first
    // vertex of the last quad so JS can reconstruct both CPU cursors.
    return tri | (quad << 8);
}
