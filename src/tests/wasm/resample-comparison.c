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

// Drive all 160 phases over silence, impulses, clipped peaks and quiet
// and loud signals. Unequal channels and changing rates interrupt the
// identical-channel path and carry the histories through both filters.
static void check_pcm(unsigned channels) {
    int error = 0;
    SpeexResamplerState *a = original_resampler_init(channels, 44100, 48000, 5, &error);
    assert(a && !error);
    SpeexResamplerState *b = speex_resampler_init(channels, 44100, 48000, 5, &error);
    assert(b && !error);
    short input[1024], left[2048], right[2048];
    for (unsigned i = 0; i < 1200; ++i) {
        if (i >= 200 && i % 200 < 2) {
            unsigned rate = i % 2 ? 44100 : 22050;
            assert(!original_resampler_set_rate(a, rate, 48000));
            assert(!speex_resampler_set_rate(b, rate, 48000));
        }
        unsigned n = i % 11 ? 441 : sample() % 513, m = n;
        unsigned want = i % 11 ? 480 : sample() % 1025, got = want;
        for (unsigned j = 0; j < n; ++j) {
            const short x = (short)(sample() >> 16);
            short v = x / (1 << (i / 20 % 12));
            if (i % 53 == 0) v = j % 2 ? -32768 : 32767;
            if (i % 53 == 1) v = 0;
            if (i % 53 == 2) v = j == 220 ? x : 0;
            if (i % 53 == 3) v = (short)i;
            if (i % 53 == 4) v = j % 2 ? -16384 : 16384;
            if (i % 53 == 5) v = j % 2 ? -16385 : 16385;
            input[channels * j] = v;
            if (channels == 2) input[2 * j + 1] = i % 61 ? v : x;
        }
        memset(left, 0xff, sizeof(left));
        memset(right, 0xff, sizeof(right));
        assert(!original_resampler_process_interleaved_int(a, input, &n, left, &want));
        assert(!speex_resampler_process_interleaved_int(b, input, &m, right, &got));
        assert(n == m && want == got && !memcmp(left, right, sizeof(left)));
        ++total_calls;
    }
    original_resampler_destroy(a);
    speex_resampler_destroy(b);
}

// Split the 147/160 cycle across short buffers. Include the shortest
// vector windows, padded lanes, phase wrap and a partial final group.
static void check_fragments(void) {
    int error = 0;
    SpeexResamplerState *a = original_resampler_init(1, 44100, 48000, 5, &error);
    assert(a && !error);
    SpeexResamplerState *b = speex_resampler_init(1, 44100, 48000, 5, &error);
    assert(b && !error);
    short input[147], left[164], right[164];
    for (unsigned i = 0; i < 1600; ++i) {
        for (unsigned k = 0; k < 147; ++k)
            input[k] = (short)(sample() >> 16) / 8;
        unsigned n = i % 2 ? 147 : 1 + i % 17, m = n;
        unsigned want = 1 + i % 160, got = want;
        memset(left, 0xa5, sizeof(left));
        memset(right, 0xa5, sizeof(right));
        assert(!original_resampler_process_interleaved_int(a, input, &n, left, &want));
        assert(!speex_resampler_process_interleaved_int(b, input, &m, right, &got));
        assert(n == m && want == got && !memcmp(left, right, sizeof(left)));
        ++total_calls;
    }
    original_resampler_destroy(a);
    speex_resampler_destroy(b);
}

int main(void) {
    const unsigned rates[] = {8000, 11025, 16000, 22050, 44100, 48000};
    for (unsigned j = 0; j < 6; ++j) {
        compare(2, rates[j], 5);
        compare(2, rates[j], 3);
        compare(1, rates[j], 5);
    }
    check_pcm(1);
    check_pcm(2);
    check_fragments();
    printf("Matched %u interleaved resampler calls\n", total_calls);
    return 0;
}
