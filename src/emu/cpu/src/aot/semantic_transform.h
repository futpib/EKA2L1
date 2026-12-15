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

// Scatter a prefix of rigid or two-influence positions to 16-bit XYZ
// triples. The caller maps the streams, places the admitted destination
// pages at word 20, and identifies the stack range that cannot alias an
// output. A page miss ends the batch before that vertex is written.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned skin_positions_q12(unsigned *result,
    const std::int16_t *input, const unsigned *a, const unsigned *b, unsigned offset,
    unsigned stride, unsigned count, unsigned stack, unsigned stack_size) {
    if ((stride != 10 && stride != 16) || offset >= 4096 || count > 16384) return 0;
    const auto scale = [](v128_t v, unsigned weight) {
        auto low = wasm_i32x4_shr(wasm_i32x4_shl(v, 16), 16);
        return wasm_i32x4_shr(wasm_i32x4_mul(low, wasm_i32x4_splat(weight)), 7);
    };
    unsigned i = 0, index = 0, weight = 0, weighted = 0;
    int component = 0;
    auto left = wasm_i32x4_splat(0), right = left, point = left, output = left;
    for (; i < count; ++i, input += stride / 2) {
        const unsigned vertex = input[0] & 16383;
        const unsigned position = offset + vertex * 6;
        const unsigned page = result[20 + (position >> 12)];
        if (!page || (position & 4095) > 4090) break;
        const unsigned address = page + (position & 4095);
        if (address < stack + stack_size && stack < address + 6) break;
        index = vertex;
        point = affine_q12(a).point(input + 1);
        if (stride == 16) {
            const auto *bytes = reinterpret_cast<const std::uint8_t *>(input);
            weight = bytes[14];
            left = scale(point, weight);
            point = affine_q12(b).point(input + 4);
            right = scale(point, weight == 64 ? 64 : bytes[15]);
            output = wasm_i32x4_add(left, right);
            if (weight != 64) {
                result[10] = wasm_i32x4_extract_lane(left, 1);
                ++weighted;
            }
        } else {
            output = point;
        }
        auto *out = reinterpret_cast<std::uint16_t *>(address);
        wasm_v128_store16_lane(out, output, 0);
        wasm_v128_store16_lane(out + 1, output, 2);
        wasm_v128_store16_lane(out + 2, output, 4);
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
