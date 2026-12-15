// Identical fixtures exercise Qt's FFmpeg/shared DSP and WASM's PCM/shared DSP.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <drivers/audio/audio.h>
#include <drivers/audio/clocked.h>
#include <drivers/audio/dsp.h>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace eka2l1::drivers;
void require(bool ok) {
    if (!ok)
        throw std::runtime_error("audio fixture assertion");
}
int main(int argc, char **argv) {
#ifndef __EMSCRIPTEN__
    if (argc == 2) {
        // Play an exported 48 kHz stereo WAV through the ordinary Qt Cubeb driver.
        // Used with an isolated recording sink, never changes the desktop default.
        std::ifstream file(argv[1], std::ios::binary);
        std::vector<char> wav((std::istreambuf_iterator<char>(file)), {});
        require(wav.size() > 44 && (wav.size() - 44) % 4 == 0);
        std::atomic<std::size_t> cursor{ 0 };
        const std::size_t frames = (wav.size() - 44) / 4;
        auto driver = make_audio_driver(audio_driver_backend::cubeb, 100);
        auto stream = driver->new_output_stream(48000, 2, [&](std::int16_t *out, std::size_t n) {
            auto start = cursor.load();
            for (std::size_t i = 0; i < n * 2; ++i) {
                const auto at = start * 4 + i * 2 + 44;
                out[i] = at + 1 < wav.size() ? std::int16_t(std::uint8_t(wav[at]) | (std::uint8_t(wav[at + 1]) << 8)) : 0;
            }
            cursor += n;
            return n;
        });
        require(stream && stream->set_volume(1) && stream->start());
        while (cursor < frames)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        stream->stop();
        stream.reset();
        std::puts("PASS: native Cubeb device playback");
        return 0;
    }
#endif
    // A single mono stream must get the same attenuation and truncation
    // as the general mixer, including negative values and short packets.
    for (unsigned level : { 0, 30, 70, 100 }) {
        auto driver = make_clocked_audio_driver(false, true);
        driver->master_volume(level);
        auto other = driver->new_output_stream(48000, 1, [](std::int16_t *out, std::size_t n) {
            std::fill_n(out, n, -1);
            return n;
        });
        std::size_t cursor = 0;
        constexpr std::array<std::int16_t, 7> input{ -32768, 32767, 0, -3, 3, -4097, 4097 };
        auto stream = driver->new_output_stream(48000, 1, [&](std::int16_t *out, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i)
                out[i] = input[cursor++ % input.size()];
            return n;
        });
        require(stream && stream->start());
        pump_clocked_audio(10250);
        std::array<std::int16_t, 984> samples;
        require(read_clocked_audio(samples.data(), 492) == 492);
        const float gain = level / 100.0f;
        for (std::size_t i = 0; i < 492; ++i) {
            const auto expected = static_cast<std::int16_t>(input[i % input.size()] * gain);
            require(samples[i * 2] == expected && samples[i * 2 + 1] == expected);
        }
        require(other && other->start());
        pump_clocked_audio(20250);
        require(read_clocked_audio(samples.data(), 480) == 480);
        for (std::size_t i = 0; i < 480; ++i) {
            const float sum = input[(492 + i) % input.size()] * gain - gain;
            const auto expected = static_cast<std::int16_t>(std::max(-32768.0f, sum));
            require(samples[i * 2] == expected && samples[i * 2 + 1] == expected);
        }
    }
    // Read across the end of the bounded sink after two partial overflows.
    // Every retained frame must still have its original position and channels.
    {
        auto driver = make_clocked_audio_driver(false, true);
        std::size_t cursor = 0;
        auto stream = driver->new_output_stream(48000, 2, [&](std::int16_t *out, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i, ++cursor) {
                out[2 * i] = static_cast<std::int16_t>(cursor % 32000);
                out[2 * i + 1] = -out[2 * i];
            }
            return n;
        });
        require(stream && stream->start());
        std::array<std::int16_t, 4096> data;
        auto read = [&](std::size_t start, std::size_t n) {
            require(read_clocked_audio(data.data(), n) == n);
            for (std::size_t i = 0; i < n; ++i) {
                const auto expected = static_cast<std::int16_t>((start + i) % 32000);
                require(data[2 * i] == expected && data[2 * i + 1] == -expected);
            }
        };
        pump_clocked_audio(505000);
        read(240, 137);
        pump_clocked_audio(752500);
        for (std::size_t offset = 0; offset < 24000; offset += 1133)
            read(12120 + offset, std::min<std::size_t>(1133, 24000 - offset));
        require(read_clocked_audio(data.data(), 1) == 0);
        require(clocked_audio_stats() == "{\"queued\":0,\"dropped\":11983,\"read\":24137}");
    }
    // Clip completion follows the resampler's final output, once only. Explicit
    // stops cancel completion, including for streams that require resampling.
    for (unsigned rate : { 44100, 48000 })
        for (unsigned channels : { 1, 2 }) {
            auto driver = make_clocked_audio_driver(false, true);
            std::size_t remaining = 600, calls = 0, completions = 0, pumping_frames = 0;
            auto stream = driver->new_output_stream(rate, channels, [&](std::int16_t *out, std::size_t n) {
                ++calls;
                const auto got = std::min(n, remaining);
                std::fill_n(out, got * channels, 12000);
                remaining -= got;
                return got;
            });
            stream->set_drained_callback([&] {
                ++completions;
                require(!stream->is_playing() && remaining == 0);
                std::array<std::int16_t, 19200> output{};
                const auto got = read_clocked_audio(output.data(), output.size() / 2);
                require(got == pumping_frames && std::any_of(output.begin(), output.begin() + got * 2,
                    [](auto sample) { return sample != 0; }));
            });
            require(stream->start());
            for (unsigned step = 1; step <= 10; ++step) {
                pumping_frames = step * 480;
                pump_clocked_audio(step * 10000);
            }
            require(completions == 1 && !stream->is_playing());
            const auto completed_calls = calls;
            pump_clocked_audio(200000);
            require(completions == 1 && calls == completed_calls);
            stream.reset();

            stream = driver->new_output_stream(rate, channels, [&](std::int16_t *out, std::size_t n) {
                std::fill_n(out, n * channels, 12000);
                return n;
            });
            stream->set_drained_callback([&] { ++completions; });
            require(stream->start());
            pump_clocked_audio(210000);
            require(stream->stop());
            pump_clocked_audio(300000);
            require(completions == 1);
        }
    std::puts("PASS: clocked clip drain, resampling and stop cancellation");
    for (unsigned rate : { 8000, 11025, 22050, 44100, 48000 })
        for (unsigned channels : { 1, 2 })
            for (unsigned bits : { 8, 16 }) {
                auto driver = make_clocked_audio_driver(false, true);
                auto base = new_dsp_out_stream(driver.get(), dsp_stream_backend_ffmpeg);
                auto &dsp = *static_cast<dsp_output_stream *>(base.get());
                require(dsp.format(bits == 8 ? PCM8_FOUR_CC_CODE : PCM16_FOUR_CC_CODE));
                require(dsp.set_properties(rate, channels));
                unsigned callbacks = 0, done = 0;
                dsp.register_callback(dsp_stream_notification_more_buffer, [&](void *) { ++callbacks; return callbacks != 1; }, nullptr);
                dsp.register_callback(dsp_stream_notification_done, [&](void *) { ++done; return true; }, nullptr);
                std::vector<std::uint8_t> input((rate / 20) * channels * (bits / 8));
                for (unsigned i = 0; i < input.size(); ++i)
                    input[i] = (i * 73 + i / 17) & 255;
                dsp.volume(5);
                require(dsp.write(input.data(), input.size()));
                require(dsp.start());
                std::array<std::int16_t, 960> pcm{};
                std::uint64_t hash = 1469598103934665603ULL;
                unsigned nonzero = 0;
                for (unsigned step = 1; step <= 100; ++step) {
                    if (step == 20) {
                        require(dsp.stop());
                        dsp.reset_stat();
                        require(dsp.write(input.data(), input.size()));
                        require(dsp.start());
                    }
                    if (step % 4 == 0 && step < 70)
                        require(dsp.write(input.data(), input.size()));
                    if (step == 35)
                        dsp.volume(0);
                    if (step == 40)
                        dsp.volume(10);
                    if (step == 50)
                        driver->master_volume(25);
                    pump_clocked_audio(step * 10000);
                    require(read_clocked_audio(pcm.data(), 480) == 480);
                    for (auto value : pcm) {
                        hash = (hash ^ std::uint16_t(value)) * 1099511628211ULL;
                        nonzero += value != 0;
                    }
                    if (step >= 35 && step < 40)
                        for (auto value : pcm)
                            require(value == 0);
                    if (channels == 1)
                        for (unsigned i = 0; i < 480; ++i)
                            require(pcm[i * 2] == pcm[i * 2 + 1]);
                }
                require(callbacks > 2 && done == 1 && nonzero > 0);
                const auto position = dsp.position();
                require(position == dsp.real_time_position());
                dsp.stop();
                base.reset();
                // A deleted stream is never called again. Silent sink remains clocked.
                pump_clocked_audio(1010000);
                require(read_clocked_audio(pcm.data(), 480) == 480);
                for (auto value : pcm)
                    require(value == 0);
                // Slow browser consumer: bounded queue, with explicit dropped-frame count.
                pump_clocked_audio(2010000);
                auto stats = clocked_audio_stats();
                require(stats.find("\"queued\":24000") != std::string::npos);
                require(stats.find("\"dropped\":24000") != std::string::npos);
                std::printf("%u/%u/%u %016llx callbacks=%u done=%u position=%llu nonzero=%u\n", rate, channels, bits,
                    (unsigned long long)hash, callbacks, done, (unsigned long long)position, nonzero);
            }
    // Independent known-value oracle for signed PCM8, not merely two builds
    // executing the same implementation and agreeing on the same mistake.
    {
        auto driver = make_clocked_audio_driver(false, true);
        auto base = new_dsp_out_stream(driver.get(), dsp_stream_backend_ffmpeg);
        auto &dsp = *static_cast<dsp_output_stream *>(base.get());
        require(dsp.format(PCM8_FOUR_CC_CODE) && dsp.set_properties(48000, 1));
        std::array<std::uint8_t, 480> input{};
        const std::array<int, 8> values{-128, -64, -1, 0, 1, 63, 64, 127};
        for (unsigned i = 0; i < input.size(); ++i) input[i] = values[i % 8];
        dsp.volume(10);
        require(dsp.write(input.data(), input.size()) && dsp.start());
        pump_clocked_audio(10000);
        std::array<std::int16_t, 960> output{};
        require(read_clocked_audio(output.data(), 480) == 480);
        for (unsigned i = 0; i < 480; ++i)
            require(output[i*2] == values[i%8]*256 && output[i*2+1] == values[i%8]*256);
    }
    // Two simultaneous loud streams saturate rather than wrap; removing one
    // stream cannot unregister the other or destroy its resampler.
    auto driver = make_clocked_audio_driver(false, true);
    auto tone = [](std::int16_t *out, std::size_t n) { for (std::size_t i=0;i<n*2;++i) out[i]=30000; return n; };
    auto a = driver->new_output_stream(48000, 2, tone), b = driver->new_output_stream(48000, 2, tone);
    require(a->start() && b->start());
    pump_clocked_audio(10000);
    std::array<std::int16_t, 960> pcm{};
    require(read_clocked_audio(pcm.data(), 480) == 480);
    for (auto value : pcm)
        require(value == 32767);
    a.reset();
    pump_clocked_audio(20000);
    read_clocked_audio(pcm.data(), 480);
    for (auto value : pcm)
        require(value == 30000);
    b->pause();
    pump_clocked_audio(30000);
    read_clocked_audio(pcm.data(), 480);
    for (auto value : pcm)
        require(value == 0);
    b.reset();
    std::puts("PASS: shared DSP rates/channels/PCM/volume/retry/stop/reset/mixing/queue");
}
