#pragma once

#include <wasm_simd128.h>

// Affine matrices have four columns of three words each. ARM keeps
// the low 32 bits of the dot product before shifting the signed result.
namespace {
    struct affine_q12 {
        v128_t x, y, z, offset;

        explicit affine_q12(const unsigned *a)
            : x(wasm_v128_load(a))
            , y(wasm_v128_load(a + 3))
            , z(wasm_v128_load(a + 6))
            , offset(wasm_i32x4_make(a[9], a[10], a[11], 0)) {
        }

        v128_t direction(unsigned u, unsigned v, unsigned w) const {
            auto a = wasm_i32x4_mul(x, wasm_i32x4_splat(u));
            auto b = wasm_i32x4_mul(y, wasm_i32x4_splat(v));
            auto c = wasm_i32x4_mul(z, wasm_i32x4_splat(w));
            return wasm_i32x4_shr(wasm_i32x4_add(wasm_i32x4_add(a, b), c), 12);
        }

        v128_t point(const std::int16_t *p) const {
            return wasm_i32x4_add(direction(p[0], p[1], p[2]), offset);
        }

        static void store(unsigned *row, v128_t value) {
            wasm_v128_store64_lane(row, value, 0);
            wasm_v128_store32_lane(row + 2, value, 2);
        }

        void multiply(unsigned *result, const unsigned *b) const {
            #pragma clang loop unroll(full)
            for (unsigned i = 0; i < 9; i += 3)
                store(result + i, direction(b[i], b[i + 1], b[i + 2]));
            store(result + 9, wasm_i32x4_add(direction(b[9], b[10], b[11]), offset));
        }
    };
}

// The caller supplies non-overlapping scratch space so the destination
// in guest memory may subsequently overwrite either input.
extern "C" EMSCRIPTEN_KEEPALIVE void multiply_affine_q12(unsigned *result,
    const unsigned *left, const unsigned *right) {
    affine_q12(left).multiply(result, right);
}

// Build a scalar-first quaternion's rotation, compose with its parent,
// and transform the local translation. Both intermediate matrices are
// live, including the parent's original translation.
extern "C" EMSCRIPTEN_KEEPALIVE void compose_pose_q12(unsigned *rotation, unsigned *matrix,
    unsigned *translation, const unsigned *parent, const std::int16_t *q, const std::int16_t *p) {
    const int w = q[0], x = q[1], y = q[2], z = q[3];
    const auto twice = [](int product) { return (product >> 12) * 2; };
    const int xx = twice(x * x), yy = twice(y * y), zz = twice(z * z);
    const int xy = twice(x * y), xz = twice(x * z), yz = twice(y * z);
    const int wx = twice(w * x), wy = twice(w * y), wz = twice(w * z);
    rotation[0] = 4096 - yy - zz;
    rotation[1] = xy + wz;
    rotation[2] = xz - wy;
    rotation[3] = xy - wz;
    rotation[4] = 4096 - xx - zz;
    rotation[5] = yz + wx;
    rotation[6] = xz + wy;
    rotation[7] = yz - wx;
    rotation[8] = 4096 - xx - yy;
    rotation[9] = rotation[10] = rotation[11] = 0;
    const affine_q12 transform(parent);
    #pragma clang loop unroll(full)
    for (unsigned i = 0; i < 9; i += 3)
        transform.store(matrix + i, transform.direction(rotation[i], rotation[i + 1], rotation[i + 2]));
    transform.store(matrix + 9, transform.offset);
    transform.store(translation, transform.point(p));
}

// Multiply four packed XYZ columns by a camera basis. The caller keeps
// the translated input and both precisions of the eye and clip matrices.
// All output spans are disjoint. Reject wide products before any write.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned project_affine_q12(const unsigned *source,
    const unsigned *basis, const unsigned *scale, unsigned *local, unsigned *eye,
    unsigned *clip, unsigned *view_q12, unsigned *clip_q12) {
    const auto load3 = [](const unsigned *p) {
        return wasm_v128_load32_lane(p + 2, wasm_v128_load64_zero(p), 2);
    };
    const auto outside = [](v128_t v, unsigned limit) {
        return wasm_v128_any_true(wasm_u32x4_ge(wasm_i32x4_add(v, wasm_i32x4_splat(limit)),
            wasm_i32x4_splat(2 * limit)));
    };
    const auto a = wasm_v128_load(source);
    const auto b = wasm_v128_load(source + 4);
    const auto c = wasm_v128_load(source + 8);
    const auto relative = wasm_i32x4_sub(c, wasm_v128_load(basis + 8));
    const auto d = wasm_i32x4_shuffle(c, relative, 0, 5, 6, 7);
    const auto row0 = wasm_v128_load(basis);
    const auto row1 = wasm_v128_load(basis + 3);
    const auto row2 = load3(basis + 6);
    const auto factors = load3(scale);
    // Three signed 16 by 14 bit products fit in one signed word.
    if (outside(wasm_i32x4_min(a, wasm_i32x4_min(b, d)), 32768)
        || outside(wasm_i32x4_max(a, wasm_i32x4_max(b, d)), 32768)
        || outside(wasm_i32x4_min(row0, wasm_i32x4_min(row1, row2)), 8192)
        || outside(wasm_i32x4_max(row0, wasm_i32x4_max(row1, row2)), 8192)
        || outside(factors, 1048576)) return 0;

    wasm_v128_store(local, a);
    wasm_v128_store(local + 4, b);
    wasm_v128_store(local + 8, d);
    const auto xy = wasm_i32x4_shuffle(row0, row1, 0, 4, 1, 5);
    const auto zz = wasm_i32x4_shuffle(row0, row1, 2, 6, 2, 6);
    const auto x = wasm_i32x4_shuffle(xy, row2, 0, 1, 4, 7);
    const auto y = wasm_i32x4_shuffle(xy, row2, 2, 3, 5, 7);
    const auto z = wasm_i32x4_shuffle(zz, row2, 0, 1, 6, 7);
    // The focal factors arrive in Z, X, Y order.
    const auto focal = wasm_i32x4_shuffle(factors, factors, 1, 2, 0, 3);
    const bool unit = wasm_i32x4_all_true(wasm_i32x4_eq(a, wasm_i32x4_make(4096, 0, 0, 0)))
        && wasm_i32x4_all_true(wasm_i32x4_eq(b, wasm_i32x4_make(4096, 0, 0, 0))) && source[8] == 4096;
    #pragma clang loop unroll(full)
    for (unsigned i = 0; i < 12; i += 3) {
        const bool point = i == 9;
        v128_t value;
        if (!point && unit) {
            value = wasm_i32x4_shl(i == 0 ? x : i == 3 ? y : z, 10);
        } else {
            const auto u = wasm_i32x4_mul(x, wasm_v128_load32_splat(local + i));
            const auto v = wasm_i32x4_mul(y, wasm_v128_load32_splat(local + i + 1));
            const auto w = wasm_i32x4_mul(z, wasm_v128_load32_splat(local + i + 2));
            value = wasm_i32x4_shr(wasm_i32x4_add(u, wasm_i32x4_add(v, w)), point ? 4 : 2);
        }
        // Split before the multiply so that the six fractional bits
        // contribute the exact carry, even for a negative coefficient.
        const auto whole = wasm_i32x4_mul(wasm_i32x4_shr(value, 6), focal);
        const auto part = wasm_i32x4_mul(wasm_v128_and(value, wasm_i32x4_splat(63)), focal);
        const auto projected = wasm_i32x4_add(whole, wasm_i32x4_shr(part, 6));
        const auto store = [i, point](unsigned *out, v128_t v) {
            // The following column overwrites lane four except at the end.
            if (point) affine_q12::store(out + i, v);
            else wasm_v128_store(out + i, v);
        };
        store(eye, value);
        store(clip, projected);
        store(view_q12, wasm_i32x4_shr(value, point ? 8 : 10));
        store(clip_q12, wasm_i32x4_shr(projected, point ? 8 : 10));
    }
    return 1;
}

namespace {
    v128_t scale_position(v128_t v, unsigned weight) {
        const auto low = wasm_i32x4_shr(wasm_i32x4_shl(v, 16), 16);
        return wasm_i32x4_shr(wasm_i32x4_mul(low, wasm_i32x4_splat(weight)), 7);
    }

    // A page miss ends the batch before that vertex is written.
    unsigned position_address(const unsigned *pages, unsigned offset, unsigned vertex,
        unsigned stack, unsigned stack_size) {
        const unsigned position = offset + vertex * 6;
        const unsigned page = pages[position >> 12];
        if (!page || (position & 4095) > 4090) return 0;
        const unsigned address = page + (position & 4095);
        if (address < stack + stack_size && stack < address + 6) return 0;
        return address;
    }

    void store_position(unsigned address, v128_t output) {
        auto *out = reinterpret_cast<std::uint16_t *>(address);
        wasm_v128_store16_lane(out, output, 0);
        wasm_v128_store16_lane(out + 1, output, 2);
        wasm_v128_store16_lane(out + 2, output, 4);
    }
}

// Scatter a prefix of rigid or two-influence positions to 16-bit XYZ
// triples. The caller maps the streams, places the admitted destination
// pages at word 20, and identifies the stack range that cannot alias an
// output. Both scatter routines use this layout.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned skin_positions_q12(unsigned *result,
    const std::int16_t *input, const unsigned *a, const unsigned *b, unsigned offset,
    unsigned stride, unsigned count, unsigned stack, unsigned stack_size) {
    if ((stride != 10 && stride != 16) || offset >= 4096 || count > 16384) return 0;
    unsigned i = 0, index = 0, weight = 0, weighted = 0;
    int component = 0;
    auto left = wasm_i32x4_splat(0), right = left, point = left, output = left;
    for (; i < count; ++i, input += stride / 2) {
        const unsigned vertex = input[0] & 16383;
        const unsigned address = position_address(result + 20, offset, vertex, stack, stack_size);
        if (!address) break;
        index = vertex;
        point = affine_q12(a).point(input + 1);
        if (stride == 16) {
            const auto *bytes = reinterpret_cast<const std::uint8_t *>(input);
            weight = bytes[14];
            left = scale_position(point, weight);
            point = affine_q12(b).point(input + 4);
            right = scale_position(point, weight == 64 ? 64 : bytes[15]);
            output = wasm_i32x4_add(left, right);
            if (weight != 64) {
                result[10] = wasm_i32x4_extract_lane(left, 1);
                ++weighted;
            }
        } else {
            output = point;
        }
        store_position(address, output);
        component = input[2];
    }
    if (i) {
        result[1] = index;
        affine_q12::store(result + 2, output);
        affine_q12::store(result + 5, point);
        result[8] = weight;
        result[9] = component;
        affine_q12::store(result + 11, left);
        affine_q12::store(result + 14, right);
        result[17] = weighted;
    }
    return i;
}

// Three independent signed vectors, followed by three byte weights.
// Preserve each narrowed contribution and the last two full transforms
// for the caller's fixed-point intermediate values.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned skin_three_q12(unsigned *result,
    const std::int16_t *input, const unsigned *a, const unsigned *b, const unsigned *c,
    unsigned offset, unsigned count, unsigned stack, unsigned stack_size) {
    if (offset >= 4096 || count > 16384) return 0;
    unsigned i = 0, index = 0;
    auto left = wasm_i32x4_splat(0), mid = left, right = left, second = left, third = left, output = left;
    for (; i < count; ++i, input += 12) {
        const unsigned vertex = input[0] & 16383;
        const unsigned address = position_address(result + 20, offset, vertex, stack, stack_size);
        if (!address) break;
        index = vertex;
        const auto *bytes = reinterpret_cast<const std::uint8_t *>(input);
        left = scale_position(affine_q12(a).point(input + 1), bytes[20]);
        second = affine_q12(b).point(input + 4);
        mid = scale_position(second, bytes[21]);
        third = affine_q12(c).point(input + 7);
        right = scale_position(third, bytes[22]);
        output = wasm_i32x4_add(wasm_i32x4_add(left, mid), right);
        store_position(address, output);
    }
    if (i) {
        result[0] = index;
        affine_q12::store(result + 1, left);
        affine_q12::store(result + 4, mid);
        affine_q12::store(result + 7, right);
        affine_q12::store(result + 10, second);
        affine_q12::store(result + 13, third);
        affine_q12::store(result + 16, output);
    }
    return i;
}
