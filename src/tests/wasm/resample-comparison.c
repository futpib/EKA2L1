// Link an unmodified copy of the Cubeb resampler with RANDOM_PREFIX=original
// and the cooperative copy with RANDOM_PREFIX=speex. Compare the caller's
// entire buffer, including unused capacity, on every call.
#include <assert.h>
#include <speex_resampler.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

SpeexResamplerState *original_resampler_init(unsigned, unsigned, unsigned, int, int *);
int original_resampler_process_interleaved_int(SpeexResamplerState *, const short *, unsigned *, short *, unsigned *);
int original_resampler_set_rate(SpeexResamplerState *, unsigned, unsigned);
void original_resampler_destroy(SpeexResamplerState *);

static unsigned total_calls;
static uint32_t seed = 37;

static uint32_t sample(void) {
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

static void compare(unsigned channels, unsigned hz, unsigned quality) {
    int error = 0;
    SpeexResamplerState *expected = original_resampler_init(channels, hz, 48000, quality, &error);
    assert(!error && expected);
    SpeexResamplerState *actual = speex_resampler_init(channels, hz, 48000, quality, &error);
    assert(!error && actual);
    short input[1024], a[2048], b[2048];
    for (unsigned i = 0; i < 80; ++i) {
        if (i == 40) {
            assert(!original_resampler_set_rate(expected, 32000, 44100));
            assert(!speex_resampler_set_rate(actual, 32000, 44100));
        }
        unsigned n = sample() % 513, len = sample() % 1025, n2 = n, len2 = len;
        for (unsigned j = 0; j < n; ++j) {
            input[channels * j] = (short)sample();
            if (channels == 2) input[2 * j + 1] = (i % 19 == 7) ? (short)sample() : input[2 * j];
        }
        memset(a, 0xa5, sizeof(a));
        memset(b, 0xa5, sizeof(b));
        const short *src = i % 13 == 8 ? NULL : input;
        int first = original_resampler_process_interleaved_int(expected, src, &n, a, &len);
        int second = speex_resampler_process_interleaved_int(actual, src, &n2, b, &len2);
        assert(first == second && n == n2 && len == len2 && memcmp(a, b, sizeof(a)) == 0);
        ++total_calls;
    }
    original_resampler_destroy(expected);
    speex_resampler_destroy(actual);
}

int main(void) {
    const unsigned rates[] = {8000, 11025, 16000, 22050, 44100, 48000};
    for (unsigned j = 0; j < 6; ++j) {
        compare(2, rates[j], 5);
        compare(2, rates[j], 3);
        compare(1, rates[j], 5);
    }
    printf("Matched %u interleaved resampler calls\n", total_calls);
    return 0;
}
