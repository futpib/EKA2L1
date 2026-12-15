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
// admits disjoint spans and handles source exhaustion and voice changes.
// Account for the longer paths through the two saturation branches before
// committing each sample. Use exact integer fields in the double result
// so even a 4096-frame run needs only one crossing of the JS boundary.
extern "C" EMSCRIPTEN_KEEPALIVE double mix_linear_s8(const signed char *src, unsigned length,
    short *dest, unsigned count, unsigned remaining, unsigned phase, unsigned step, unsigned gain,
    unsigned mix, unsigned budget) {
    if (count > 4096 || length < 2 || phase >= 4096 || step > 61440) return 0;
    unsigned clips = 0, spent = 0, j = 0;
    // A silent additive voice cannot clip or change the destination.
    // Require a complete admitted run before skipping any source reads.
    if (mix && !gain && count && budget >= count * 46
        && ((phase + count * step) >> 12) < remaining
        && ((phase + (count - 1) * step) >> 12) + 1 < length)
        return static_cast<double>(count * 46) * 67108864 + count;

    if (gain <= 256 && step <= 4096 && length >= 16 && count >= 8) {
        // Eight cursors cover at most nine input bytes. Select adjacent
        // signed pairs with one load, including at the end of the span.
        const auto increments = wasm_i16x8_mul(wasm_i16x8_make(0, 1, 2, 3, 4, 5, 6, 7), wasm_i16x8_splat(step));
        const auto volume = wasm_i16x8_splat(gain);
        const auto next = wasm_i8x16_make(0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1);
        const auto interpolate = [&](v128_t source, v128_t cursor) {
            const auto offsets = wasm_u16x8_shr(cursor, 12);
            const auto indices = wasm_i8x16_shuffle(offsets, offsets, 0, 2, 4, 6, 8, 10, 12, 14, 0, 2, 4, 6, 8, 10, 12, 14);
            const auto bytes = wasm_i8x16_swizzle(source, wasm_i8x16_add(indices, next));
            const auto a = wasm_i16x8_extend_low_i8x16(bytes);
            const auto delta = wasm_i16x8_sub(wasm_i16x8_extend_high_i8x16(bytes), a);
            const auto fraction = wasm_v128_and(cursor, wasm_i16x8_splat(4095));
            const auto lo = wasm_i32x4_shr(wasm_i32x4_extmul_low_i16x8(delta, fraction), 12);
            const auto hi = wasm_i32x4_shr(wasm_i32x4_extmul_high_i16x8(delta, fraction), 12);
            const auto sample = wasm_i16x8_add(a, wasm_i16x8_narrow_i32x4(lo, hi));
            return wasm_i16x8_mul(sample, volume);
        };
        // With 31 advances of at most 1849, even phase 4095 stays
        // below sample 15. The interpolation pair fits in one load.
        // Reserve the maximum price for a wholly admitted prefix.
        const unsigned span = count & ~31u;
        if (mix && step <= 1849 && span && budget >= span * 53
            && ((phase + span * step) >> 12) < remaining && ((phase + (span - 1) * step) >> 12) + 1 < length) {
            const auto advance = wasm_i16x8_splat(8 * step);
            for (; j < span; j += 32, phase += 32 * step) {
                const unsigned start = (phase >> 12) < length - 16 ? phase >> 12 : length - 16;
                auto cursor = wasm_i16x8_add(increments, wasm_i16x8_splat(phase - (start << 12)));
                const auto source = wasm_v128_load(src + start);
                #pragma clang loop unroll(full)
                for (unsigned k = 0; k < 32; k += 8) {
                    const auto value = interpolate(source, cursor);
                    const auto old = wasm_v128_load(dest + j + k);
                    const auto wrapped = wasm_i16x8_add(old, value);
                    const auto output = wasm_i16x8_add_sat(old, value);
                    if (wasm_v128_any_true(wasm_v128_xor(wrapped, output))) {
                        const unsigned positive = __builtin_popcount(wasm_i16x8_bitmask(wasm_i16x8_gt(output, wrapped)));
                        const unsigned negative = __builtin_popcount(wasm_i16x8_bitmask(wasm_i16x8_lt(output, wrapped)));
                        clips += positive + negative;
                        spent += 4 * positive + 7 * negative;
                    }
                    wasm_v128_store(dest + j + k, output);
                    cursor = wasm_i16x8_add(cursor, advance);
                }
            }
            spent += span * 46;
        }
        for (; j + 8 <= count; j += 8, phase += 8 * step) {
            if (((phase + 8 * step) >> 12) >= remaining || ((phase + 7 * step) >> 12) + 1 >= length)
                break;
            const unsigned first = phase >> 12;
            const unsigned start = first < length - 16 ? first : length - 16;
            const auto cursor = wasm_i16x8_add(increments, wasm_i16x8_splat(phase - (start << 12)));
            auto output = interpolate(wasm_v128_load(src + start), cursor);
            unsigned price = 8 * 37, clipped = 0;
            if (mix) {
                // The interpolated byte times this gain fits signed 16 bits.
                // Positive clipping produces a negative wrapping sum.
                const auto old = wasm_v128_load(dest + j);
                const auto wrapped = wasm_i16x8_add(old, output);
                output = wasm_i16x8_add_sat(old, output);
                const unsigned positive = __builtin_popcount(wasm_i16x8_bitmask(wasm_i16x8_gt(output, wrapped)));
                const unsigned negative = __builtin_popcount(wasm_i16x8_bitmask(wasm_i16x8_lt(output, wrapped)));
                clipped = positive + negative;
                price = 8 * 46 + 4 * positive + 7 * negative;
            }
            // The scalar tail handles partial groups and exact clip costs.
            if (spent + price > budget) break;
            spent += price;
            clips += clipped;
            wasm_v128_store(dest + j, output);
        }
    }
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

// Decode complete, low-nibble-first ADPCM pairs. The caller supplies
// the eight index changes and 89 rows of eight nonnegative deltas. A
// worst-case cost check keeps interpolation and mixing within the slice.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned decode_adpcm_pairs(unsigned *result,
    const unsigned char *input, short *output, const unsigned *table, unsigned pairs,
    unsigned mix, unsigned step, unsigned phase, unsigned gain, unsigned index,
    int level, unsigned budget, unsigned capacity) {
    if (!step || step > 4096 || phase >= step || index > 88 || level < -32768 || level > 32767
        || pairs > 32768 || capacity > 65536 || mix > 1) return 0;
    unsigned cost = 0, frames = 0, i = 0, code = 0, change = 0, overflow = 0;
    int prior = 0, sample = 0;
    for (; i < pairs; ++i) {
        const unsigned count = (phase + 8192) / step;
        if (count > capacity - frames || cost + (mix ? 79 + 21 * count : 72 + 10 * count) > budget) break;
        const unsigned byte = input[i];
        cost += mix ? 65 + 15 * count : 58 + 10 * count;
        for (unsigned k = 0; k < 2; ++k) {
            code = k ? byte >> 4 : byte & 15;
            const unsigned magnitude = code & 7;
            change = table[magnitude];
            const unsigned delta = table[16 + index * 8 + magnitude];
            index += change;
            if (static_cast<int>(index) < 0) {
                index = 0;
                cost -= 2;
            } else if (index > 88) index = 88;
            prior = level;
            level = static_cast<int>(static_cast<unsigned>(level) + ((code & 8) ? 0u - delta : delta));
            if (level > 32767) {
                level = 32767;
                cost += 4;
            } else if (level < -32768) {
                level = -32768;
                cost += 7;
            }
            phase += 4096;
            while (phase >= step) {
                phase -= step;
                const int offset = ((prior - level) * static_cast<int>(phase)) >> 12;
                sample = static_cast<int>(gain * (level + offset)) >> 8;
                if (mix) {
                    sample += output[frames];
                    overflow = static_cast<unsigned>(sample + 32768) >> 16;
                    if (sample > 32767) {
                        sample = 32767;
                        cost += 3;
                    } else if (sample < -32768) {
                        sample = -32768;
                        cost += k ? 5 : 6;
                    }
                }
                output[frames++] = static_cast<short>(sample);
            }
        }
    }
    if (i) {
        result[0] = i;
        result[1] = frames;
        result[2] = prior;
        result[3] = level;
        result[4] = index;
        result[5] = phase;
        result[6] = overflow;
        result[7] = sample;
        result[8] = change;
        result[9] = code;
    }
    return cost;
}
