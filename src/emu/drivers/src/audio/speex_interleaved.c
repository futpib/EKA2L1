// Specialize the bundled Speex implementation without changing its filter,
// channel histories or floating-point reduction order. Separate channels
// must also remain usable after an interleaved identical-channel call.
#include <speex_resampler.h>
#include <stdint.h>
#include <string.h>
#pragma push_macro("speex_resampler_process_interleaved_int")
#undef speex_resampler_process_interleaved_int
#define speex_resampler_process_interleaved_int process_stereo
#include <resample.c>
#pragma pop_macro("speex_resampler_process_interleaved_int")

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
    if (st->nb_channels != 2 || !in || !out
        || ((uintptr_t)in < (uintptr_t)out + 4ull * *out_len && (uintptr_t)out < (uintptr_t)in + 4ull * *in_len)
        || st->last_sample[0] != st->last_sample[1] || st->samp_frac_num[0] != st->samp_frac_num[1]
        || st->magic_samples[0] != st->magic_samples[1] || !same_stereo(in, *in_len)
        || memcmp(st->mem, st->mem + st->mem_alloc_size, st->mem_alloc_size * sizeof(*st->mem))) {
        return process_stereo(st, in, in_len, out, out_len);
    }
    const int saved_in = st->in_stride, saved_out = st->out_stride;
    st->in_stride = st->out_stride = 2;
    int result = speex_resampler_process_int(st, 0, in, in_len, out, out_len);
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
