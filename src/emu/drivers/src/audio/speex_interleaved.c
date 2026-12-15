// Keep the bundled Speex filter, signed PCM and channel histories.
// Separate channels must remain usable after an identical-channel call.
#include <speex_resampler.h>
#include <stdint.h>
#include <string.h>
#pragma push_macro("speex_resampler_process_interleaved_int")
#undef speex_resampler_process_interleaved_int
#define speex_resampler_process_interleaved_int process_stereo
#include <resample.c>
#pragma pop_macro("speex_resampler_process_interleaved_int")

// For integer output only. The 147/160 rate conversion used
// by the sound driver revisits the same fractional offsets every 160
// samples. For each phase, fold the four cubic weights into an 80-tap
// filter. Only use its result if it rounds to the same signed PCM value
// as the original four sums. Recompute ambiguous samples in original order.
struct pcm_phase {
    float taps[80], interp[4], error;
    unsigned offset;
};

// The cooperative interpreter is single-threaded. Compare the complete
// table even if the stream address or the nominal rate did not change.
static struct {
    struct pcm_phase phases[160];
    float sinc[80 * 16 + 8];
    // Every fourth output starts at one of 40 aligned phases. A lane
    // may need one zero tap before or after the 80 coefficients.
    float bank[40][81][4], max_error[40][4];
    int valid;
} pcm_filter;

// Speex can replace the coefficients in place. Check every bit before
// reusing the folded filter, including the eight samples of padding.
static int same_sinc(const float *sinc) {
    v128_t diff = wasm_i32x4_splat(0);
#pragma clang loop unroll_count(4)
    for (unsigned i = 0; i < 80 * 16 + 8; i += 4) {
        v128_t bits = wasm_v128_xor(wasm_v128_load(sinc + i), wasm_v128_load(pcm_filter.sinc + i));
        diff = wasm_v128_or(diff, bits);
    }
    return !wasm_v128_any_true(diff);
}

static int prepare_pcm_filter(const SpeexResamplerState *st) {
    if (!st->sinc_table || st->resampler_ptr != resampler_basic_interpolate_single
        || st->filt_len != 80 || st->oversample != 16
        || st->den_rate != 160 || st->int_advance != 0 || st->frac_advance != 147 || st->magic_samples[0]
        || st->samp_frac_num[0] >= 160 || st->last_sample[0] < 0
        || st->sinc_table_length < 80 * 16 + 8)
        return 0;
    if (pcm_filter.valid && same_sinc(st->sinc_table))
        return 1;
    for (unsigned i = 0; i < 80 * 16 + 8; ++i)
        if (!(fabsf(st->sinc_table[i]) <= 2.0f))
            return 0;
    memcpy(pcm_filter.sinc, st->sinc_table, sizeof(pcm_filter.sinc));
    for (unsigned i = 0; i < 160; ++i) {
        struct pcm_phase *p = &pcm_filter.phases[i];
        p->offset = 18 - i * 16 / 160;
        cubic_coef((float)(i * 16 % 160) / 160, p->interp);
        double norm = 0;
        for (unsigned k = 0; k < 80; ++k) {
            const float *sinc = pcm_filter.sinc + p->offset + k * 16;
            float tap = 0;
            for (unsigned j = 0; j < 4; ++j) {
                tap += sinc[j] * p->interp[j];
                norm += (115 - k - k / 4) * fabs((double)sinc[j] * p->interp[j]);
            }
            p->taps[k] = tap;
        }
        // Expand both computations into the same terms x[k] * sinc[j] *
        // interp[j]. In Speex each term passes through at most 85-k roundings
        // (1 + (80-k) + 1 + 3). Folding gives 29-k/4 (1 + 4 + 1 +
        // (20-k/4) + 3). A padded four-output group can add one
        // rounding. Their sum bounds the difference, using
        // u/(1-85*u) < 6.25e-8 with u = 2^-24. The extra margin covers
        // rounding the bound. Multiply by max |x| for the absolute error.
        p->error = (float)(6.25e-8 * norm);
    }
    // For lane j the input cursor advances floor((phase + 147*j)/160)
    // samples, either j or j-1. Start the four-wide load a sample
    // earlier when phase < 39, then align each lane with one zero tap.
    for (unsigned phase = 0; phase < 160; phase += 4) {
        for (unsigned lane = 0; lane < 4; ++lane) {
            unsigned pos = phase + lane * 147;
            const unsigned lead = (phase < 39) + pos / 160 - lane;
            pcm_filter.max_error[phase / 4][lane] = pcm_filter.phases[pos % 160].error;
            const float *taps = pcm_filter.phases[pos % 160].taps;
            pcm_filter.bank[phase / 4][80 * (1 - lead)][lane] = 0;
            for (unsigned k = 0; k < 80; ++k)
                pcm_filter.bank[phase / 4][k + lead][lane] = taps[k];
        }
    }
    pcm_filter.valid = 1;
    return 1;
}

static int interpolate_pcm(SpeexResamplerState *st, spx_uint32_t ch, const float *in, spx_uint32_t *in_len,
    float *out, spx_uint32_t *out_len) {
    int last = st->last_sample[ch];
    unsigned phase = st->samp_frac_num[ch];
    float peak = 0;
    unsigned j = 0;
    v128_t max4 = wasm_f32x4_splat(0);
    for (; j + 4 <= *in_len + 79; j += 4) {
        max4 = wasm_f32x4_max(max4, wasm_f32x4_abs(wasm_v128_load(in + j)));
    }
    max4 = wasm_f32x4_max(max4, wasm_i32x4_shuffle(max4, max4, 2, 3, 0, 1));
    max4 = wasm_f32x4_max(max4, wasm_i32x4_shuffle(max4, max4, 1, 0, 3, 2));
    peak = wasm_f32x4_extract_lane(max4, 0);
    if (!(peak <= 16384.f))
        return resampler_basic_interpolate_single(st, ch, in, in_len, out, out_len);
    for (; j < *in_len + 79; ++j) {
        const float x = fabsf(in[j]);
        // Loud blocks would require too many second evaluations.
        if (!(x <= 16384.f))
            return resampler_basic_interpolate_single(st, ch, in, in_len, out, out_len);
        if (x > peak)
            peak = x;
    }
    unsigned count = 0;
    while (last < (int)*in_len && count < *out_len) {
        // Preserve the history bounds even in the unused edge lanes.
        // A short prefix reaches a phase divisible by four.
        if (!(phase & 3) && last > 0 && (unsigned)last + 4 < *in_len && count + 4 <= *out_len) {
            const float (*bank)[4] = pcm_filter.bank[phase / 4];
            const float *input = in + last - (phase < 39);
            v128_t sums[4] = {0};
#pragma clang loop unroll(full)
            for (unsigned i = 0; i < 81; ++i) {
                const v128_t prod = wasm_f32x4_mul(wasm_v128_load(input + i), wasm_v128_load(bank[i]));
                sums[i % 4] = wasm_f32x4_add(sums[i % 4], prod);
            }
            const v128_t samples = wasm_f32x4_add(wasm_f32x4_add(
                wasm_f32x4_add(sums[0], sums[1]), sums[2]), sums[3]);
            const v128_t distance = wasm_f32x4_abs(wasm_f32x4_sub(samples, wasm_f32x4_nearest(samples)));
            const v128_t error = wasm_f32x4_mul(wasm_f32x4_splat(peak),
                wasm_v128_load(pcm_filter.max_error[phase / 4]));
            if (st->out_stride == 1 && wasm_i32x4_all_true(
                    wasm_f32x4_lt(wasm_f32x4_add(distance, error), wasm_f32x4_splat(.499f)))) {
                // Four advances of 147/160 consume three or four inputs.
                wasm_v128_store(out + count, samples);
                count += 4;
                last += 3 + (phase >= 52);
                phase = phase >= 52 ? phase - 52 : phase + 108;
                continue;
            }
            float batch[4];
            wasm_v128_store(batch, samples);
#pragma clang loop unroll(full)
            for (unsigned j = 0; j < 4; ++j) {
                const struct pcm_phase *r = &pcm_filter.phases[phase];
                float f = batch[j];
                if (!(fabsf(f - nearbyintf(f)) + peak * r->error < .499f))
                    f = interpolate_product_single(in + last, st->sinc_table + r->offset, 80, 16,
                        pcm_filter.phases[phase].interp);
                out[count++ * st->out_stride] = f;
                phase += 147;
                if (phase >= 160) {
                    phase -= 160;
                    ++last;
                }
            }
            continue;
        }
        const struct pcm_phase *p = &pcm_filter.phases[phase];
        const float *input = in + last;
        v128_t sum = wasm_f32x4_splat(0);
#pragma clang loop unroll(full)
        for (unsigned i = 0; i < 80; i += 4) {
            sum = wasm_f32x4_add(sum, wasm_f32x4_mul(wasm_v128_load(input + i), wasm_v128_load(p->taps + i)));
        }
        float sample = ((wasm_f32x4_extract_lane(sum, 0) + wasm_f32x4_extract_lane(sum, 1))
            + wasm_f32x4_extract_lane(sum, 2)) + wasm_f32x4_extract_lane(sum, 3);
        // Leave 0.001 sample units at both rounding boundaries, also
        // covering subnormal terms. Histories contain input samples only.
        if (!(fabsf(sample - nearbyintf(sample)) + peak * p->error < .499f)) {
            sample = interpolate_product_single(input, st->sinc_table + p->offset, 80, 16,
                pcm_filter.phases[phase].interp);
        }
        out[count++ * st->out_stride] = sample;
        phase += 147;
        if (phase >= 160) {
            phase -= 160;
            ++last;
        }
    }
    st->last_sample[ch] = last;
    st->samp_frac_num[ch] = phase;
    return (int)count;
}

static int same_stereo(const spx_int16_t *in, spx_uint32_t frames) {
    for (; frames >= 4; frames -= 4, in += 8) {
        v128_t frame = wasm_v128_load(in);
        v128_t mono = wasm_i16x8_shuffle(frame, frame, 0, 0, 2, 2, 4, 4, 6, 6);
        if (wasm_v128_any_true(wasm_v128_xor(frame, mono)))
            return 0;
    }
    for (; frames; frames--, in += 2)
        if (in[0] != in[1])
            return 0;
    return 1;
}

EXPORT int speex_resampler_process_interleaved_int(SpeexResamplerState *st,
    const spx_int16_t *in, spx_uint32_t *in_len, spx_int16_t *out, spx_uint32_t *out_len) {
    // A mono stream has one history and one fractional phase. Keep
    // Speex's stride and length handling, including rate transitions.
    if (st->nb_channels == 1 && in && out && prepare_pcm_filter(st)) {
        const resampler_basic_func saved = st->resampler_ptr;
        st->resampler_ptr = interpolate_pcm;
        const int result = process_stereo(st, in, in_len, out, out_len);
        st->resampler_ptr = saved;
        return result;
    }
    if (st->nb_channels != 2 || !in || !out
        || ((uintptr_t)in < (uintptr_t)out + 4ull * *out_len && (uintptr_t)out < (uintptr_t)in + 4ull * *in_len)
        || st->last_sample[0] != st->last_sample[1] || st->samp_frac_num[0] != st->samp_frac_num[1]
        || st->magic_samples[0] != st->magic_samples[1] || !same_stereo(in, *in_len)
        || memcmp(st->mem, st->mem + st->mem_alloc_size, st->mem_alloc_size * sizeof(*st->mem))) {
        return process_stereo(st, in, in_len, out, out_len);
    }
    const int saved_in = st->in_stride, saved_out = st->out_stride;
    st->in_stride = st->out_stride = 2;
    // The folded path can change intermediate floats. Only install it
    // around the integer conversion. Speex retains no filtered samples.
    const resampler_basic_func saved = st->resampler_ptr;
    if (prepare_pcm_filter(st))
        st->resampler_ptr = interpolate_pcm;
    int result = speex_resampler_process_int(st, 0, in, in_len, out, out_len);
    st->resampler_ptr = saved;
    st->in_stride = saved_in;
    st->out_stride = saved_out;
    st->last_sample[1] = st->last_sample[0];
    st->samp_frac_num[1] = st->samp_frac_num[0];
    st->magic_samples[1] = st->magic_samples[0];
    memcpy(st->mem + st->mem_alloc_size, st->mem, st->mem_alloc_size * sizeof(*st->mem));
    unsigned n = *out_len;
    for (; n >= 4; n -= 4, out += 8) {
        v128_t v = wasm_v128_load(out);
        wasm_v128_store(out, wasm_i16x8_shuffle(v, v, 0, 0, 2, 2, 4, 4, 6, 6));
    }
    for (; n; n--, out += 2)
        out[1] = out[0];
    return result;
}
