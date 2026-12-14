#pragma once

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
    unsigned spent = 0, vertices = 0, highest = 0, i = 0;
    for (; i < cap; ++i, face += 7) {
        if ((face[0] & 9) != 8) break;
        const bool quad = face[0] & 2;
        const unsigned price = (quad ? 338 : 181) - (i + 1 == count);
        if (spent + price > budget) break;
        spent += price;
        vertices += quad ? 6 : 3;
        for (unsigned j = 0; j < (quad ? 4u : 3u); ++j) {
            const unsigned n = face_index(face, j);
            if (n > highest) highest = n;
        }
    }
    return highest | (vertices << 16) | (i << 25);
}

// Each corner selects independent position and color indices. Find both
// maxima before the caller resolves the two source arrays.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned indexed_face_bounds(const unsigned *face,
    unsigned count, const unsigned short *pairs) {
    unsigned position = 0, color = 0;
    for (; count; --count, face += 7) {
        for (unsigned j = 0; j < ((face[0] & 2) ? 4u : 3u); ++j) {
            const auto *pair = pairs + 2 * face_index(face, j);
            if (pair[0] > position) position = pair[0];
            if (pair[1] > color) color = pair[1];
        }
    }
    return position | (color << 16);
}

// Expand into three disjoint output streams. Preserve the original
// winding, including the repeated corners on the quad diagonal.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned expand_indexed_faces(const unsigned *face,
    unsigned count, const unsigned short *pairs, const unsigned short *xyz, const unsigned *colors,
    unsigned short *positions, unsigned *rgba, unsigned *uv) {
    unsigned tri = 0, quad = 0, written = 0;
    for (unsigned i = 0; i < count; ++i, face += 7) {
        auto emit = [&](unsigned corner, unsigned coord) {
            const auto *pair = pairs + 2 * face_index(face, corner);
            __builtin_memcpy(positions, xyz + 3 * pair[0], 6);
            positions += 3;
            *rgba++ = colors[pair[1]];
            *uv++ = face[3 + coord];
        };
        emit(0, 1);
        emit(2, 2);
        if (face[0] & 2) {
            emit(3, 3);
            emit(3, 3);
            emit(1, 0);
            emit(0, 1);
            quad = written + 1;
            written += 6;
        } else {
            emit(1, 0);
            tri = i + 1;
            written += 3;
        }
    }
    // Return one-based indices for the last triangle and the first
    // vertex of the last quad so JS can reconstruct both CPU cursors.
    return tri | (quad << 8);
}
