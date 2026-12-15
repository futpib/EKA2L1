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
    int valid;
} pcm_filter;

static int prepare_pcm_filter(const SpeexResamplerState *st) {
    if (!st->sinc_table || st->resampler_ptr != resampler_basic_interpolate_single
        || st->filt_len != 80 || st->oversample != 16
        || st->den_rate != 160 || st->int_advance != 0 || st->frac_advance != 147 || st->magic_samples[0]
        || st->samp_frac_num[0] >= 160 || st->last_sample[0] < 0
        || st->sinc_table_length < 80 * 16 + 8)
        return 0;
    if (pcm_filter.valid && !memcmp(st->sinc_table, pcm_filter.sinc, sizeof(pcm_filter.sinc)))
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
                norm += (114 - k - k / 4) * fabs((double)sinc[j] * p->interp[j]);
            }
            p->taps[k] = tap;
        }
        // Expand both computations into the same terms x[k] * sinc[j] *
        // interp[j]. In Speex each term passes through at most 85-k roundings
        // (1 + (80-k) + 1 + 3). Folding gives 29-k/4 (1 + 4 + 1 +
        // (20-k/4) + 3). Their sum bounds the difference, using
        // u/(1-85*u) < 6.25e-8 with u = 2^-24. The extra margin covers
        // rounding the bound. Multiply by max |x| for the absolute error.
        p->error = (float)(6.25e-8 * norm);
    }
    pcm_filter.valid = 1;
    return 1;
}

static int interpolate_pcm(SpeexResamplerState *st, spx_uint32_t ch, const float *in, spx_uint32_t *in_len,
    float *out, spx_uint32_t *out_len) {
    int last = st->last_sample[ch];
    unsigned phase = st->samp_frac_num[ch];
    float peak = 0;
    for (unsigned i = 0; i < *in_len + 79; ++i) {
        const float x = fabsf(in[i]);
        // Loud blocks would require too many second evaluations.
        if (!(x <= 16384.f))
            return resampler_basic_interpolate_single(st, ch, in, in_len, out, out_len);
        if (x > peak)
            peak = x;
    }
    unsigned count = 0;
    while (last < (int)*in_len && count < *out_len) {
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
