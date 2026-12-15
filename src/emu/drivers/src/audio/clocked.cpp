#include <common/platform.h>
#if !EKA2L1_PLATFORM(IOS)
#include <algorithm>
#include <array>
#include <cubeb_resampler.h>
#include <drivers/audio/clocked.h>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace eka2l1::drivers {
    namespace {
        // All stream lifecycle and render operations belong to the guest thread.
        // Only the bounded sink crosses to the browser/UI thread. A render
        // callback may queue guest notifications, but cannot destroy its stream.
        constexpr unsigned rate = 48000, quantum = 480, capacity = rate / 2;
        std::mutex sink_mutex;
        std::array<std::int16_t, 2 * capacity> sink;
        std::size_t sink_head = 0, sink_frames = 0;
        std::uint64_t sink_dropped = 0, sink_read = 0;
        // A quantum fits in the ring. A full sink drops the oldest frames,
        // independent of how many frames the browser reads per task.
        void enqueue(const std::int16_t *data, std::size_t n) {
            static_assert(quantum <= capacity);
            std::lock_guard<std::mutex> lock(sink_mutex);
            const auto tail = (sink_head + sink_frames) % capacity;
            const auto first = std::min(n, capacity - tail);
            std::copy_n(data, first * 2, sink.data() + tail * 2);
            std::copy_n(data + first * 2, (n - first) * 2, sink.data());
            sink_frames += n;
            if (sink_frames > capacity) {
                sink_dropped += sink_frames - capacity;
                sink_head = (tail + n) % capacity;
                sink_frames = capacity;
            }
        }

        class clock_driver;
        clock_driver *active = nullptr;
        class clock_stream final : public audio_output_stream {
        public:
            clock_driver &owner;
            data_callback callback;
            cubeb_resampler *resampler = nullptr;
            bool playing = false, paused = false;
            float volume = 1;
            std::uint64_t position = 0;
            unsigned id;
            clock_stream(clock_driver &, unsigned, unsigned, data_callback);
            ~clock_stream() override;
            bool start() override {
                playing = true;
                paused = false;
                return true;
            }
            bool stop() override {
                playing = false;
                return true;
            }
            void pause() override { paused = true; }
            bool is_playing() override { return playing; }
            bool is_pausing() override { return paused; }
            bool set_volume(float v) override {
                volume = std::clamp(v, 0.0f, 1.0f);
                return true;
            }
            float get_volume() const override { return volume; }
            bool current_frame_position(std::uint64_t *p) override {
                if (!p)
                    return false;
                *p = position;
                return true;
            }
            void drained() {
                if (!playing)
                    return;
                playing = false;
                if (drained_callback_)
                    drained_callback_();
            }
        };
        class clock_driver final : public audio_driver {
        public:
            bool retain, playback;
            unsigned next_id = 0;
            std::uint64_t frames = 0;
            std::vector<clock_stream *> streams;
            std::vector<std::int16_t> pcm;
            std::ostringstream events;
            clock_driver(bool r, bool p)
                : retain(r)
                , playback(p) {
                if (active)
                    throw std::runtime_error("Only one clocked audio device is supported");
                active = this;
                std::lock_guard<std::mutex> lock(sink_mutex);
                sink_head = sink_frames = 0;
                sink_dropped = sink_read = 0;
            }
            ~clock_driver() override { active = nullptr; }
            std::unique_ptr<audio_output_stream> new_output_stream(std::uint32_t r, std::uint8_t c, data_callback cb) override {
                if (!r || r > 192000 || (c != 1 && c != 2))
                    return nullptr;
                return std::make_unique<clock_stream>(*this, r, c, std::move(cb));
            }
            std::unique_ptr<audio_input_stream> new_input_stream(std::uint32_t, std::uint8_t, data_callback) override { return nullptr; }
            std::uint32_t native_sample_rate() override { return rate; }
            void pump(std::uint64_t us) {
                auto target = us * rate / 1000000;
                if (target < frames || (retain && us > clocked_replay_limit_us))
                    throw std::runtime_error("Invalid clocked audio time");
                while (frames < target) {
                    const auto n = static_cast<unsigned>(std::min<std::uint64_t>(quantum, target - frames));
                    std::array<float, quantum * 2> sum{};
                    std::array<std::int16_t, quantum * 2> packet;
                    bool passthrough = false, accumulated = false;
                    const auto current = streams;
                    std::vector<clock_stream *> drained;
                    for (auto *stream : current) {
                        if (std::find(streams.begin(), streams.end(), stream) == streams.end() || !stream->playing || stream->paused || suspending())
                            continue;
                        std::array<std::int16_t, quantum * 2> output{};
                        auto got = cubeb_resampler_fill(stream->resampler, nullptr, nullptr, output.data(), n);
                        if (got < 0 || got > n)
                            throw std::runtime_error("Clocked audio resampler failed");
                        const auto channels = stream->get_channels();
                        const float gain = stream->volume * master_volume() / 100.0f;
                        // Earlier streams may all be idle. Wait until the last
                        // callback before deciding that no other data can mix.
                        const bool single = !accumulated && stream == current.back();
                        if (single && channels == 2 && gain == 1.0f && got == n) {
                            // The full stereo packet is already clipped, signed PCM.
                            std::copy_n(output.data(), n * 2, packet.data());
                            passthrough = true;
                        } else if (single && channels == 1 && got == n && gain >= 0.0f && gain <= 1.0f) {
                            // A single attenuated mono stream cannot clip. Scale
                            // once and duplicate the signed sample for both ears.
                            for (unsigned i = 0; i < n; ++i) {
                                const auto sample = static_cast<std::int16_t>(output[i] * gain);
                                packet[2 * i] = packet[2 * i + 1] = sample;
                            }
                            passthrough = true;
                        } else {
                            accumulated = true;
                            for (long i = 0; i < got; ++i)
                                for (unsigned ch = 0; ch < 2; ++ch)
                                    sum[i * 2 + ch] += output[i * channels + (channels == 1 ? 0 : ch)] * gain;
                        }
                        if (retain)
                            events << "{\"virtual_us\":" << us << ",\"stream\":" << stream->id << ",\"event\":\"render\",\"value\":" << got << ",\"rate\":" << stream->get_sample_rate() << ",\"channels\":" << unsigned(channels) << ",\"gain\":" << gain << "}\n";
                        if (got < n)
                            drained.push_back(stream);
                    }
                    if (!passthrough) {
                        for (unsigned i = 0; i < n * 2; ++i)
                            packet[i] = static_cast<std::int16_t>(std::clamp(sum[i], -32768.0f, 32767.0f));
                    }
                    if (retain)
                        pcm.insert(pcm.end(), packet.begin(), packet.begin() + n * 2);
                    if (playback)
                        enqueue(packet.data(), n);
                    frames += n;
                    // The final samples belong to this guest-clock interval.
                    // Publish them before delivering completion to the guest.
                    for (auto *stream : drained)
                        if (std::find(streams.begin(), streams.end(), stream) != streams.end())
                            stream->drained();
                }
            }
        };
        clock_stream::clock_stream(clock_driver &d, unsigned r, unsigned c, data_callback cb)
            : audio_output_stream(&d, r, c)
            , owner(d)
            , callback(std::move(cb))
            , id(d.next_id++) {
            cubeb_stream_params params{};
            params.format = CUBEB_SAMPLE_S16LE;
            params.rate = rate;
            params.channels = c;
            params.layout = c == 1 ? CUBEB_LAYOUT_MONO : CUBEB_LAYOUT_STEREO;
            resampler = cubeb_resampler_create(nullptr, nullptr, &params, r, [](cubeb_stream *, void *user, const void *, void *out, long count) -> long {
                auto &self = *static_cast<clock_stream *>(user);
                const auto got = self.callback(static_cast<std::int16_t *>(out), count);
                self.position += got;
                return got;
            }, this, CUBEB_RESAMPLER_QUALITY_DESKTOP);
            if (!resampler)
                throw std::runtime_error("Unable to create clocked audio resampler");
            d.streams.push_back(this);
        }
        clock_stream::~clock_stream() {
            owner.streams.erase(std::find(owner.streams.begin(), owner.streams.end(), this));
            cubeb_resampler_destroy(resampler);
        }
    }
    audio_driver_instance make_clocked_audio_driver(bool retain, bool playback) { return std::make_unique<clock_driver>(retain, playback); }
    bool clocked_audio_active() { return active != nullptr; }
    void pump_clocked_audio(std::uint64_t us) {
        if (active)
            active->pump(us);
    }
    std::size_t read_clocked_audio(std::int16_t *out, std::size_t frames) {
        std::lock_guard<std::mutex> lock(sink_mutex);
        const auto n = std::min(frames, sink_frames);
        if (!n)
            return 0;
        const auto first = std::min(n, capacity - sink_head);
        std::copy_n(sink.data() + sink_head * 2, first * 2, out);
        std::copy_n(sink.data(), (n - first) * 2, out + first * 2);
        sink_head = (sink_head + n) % capacity;
        sink_frames -= n;
        sink_read += n;
        return n;
    }
    clocked_audio_counters clocked_audio_snapshot() {
        std::lock_guard<std::mutex> lock(sink_mutex);
        return { sink_frames, sink_dropped, sink_read };
    }
    std::string clocked_audio_stats() {
        const auto counts = clocked_audio_snapshot();
        return "{\"queued\":" + std::to_string(counts.queued) + ",\"dropped\":" + std::to_string(counts.dropped) + ",\"read\":" + std::to_string(counts.read) + "}";
    }
    void export_clocked_audio(const std::string &dir, std::uint64_t us) {
        if (!active || !active->retain)
            return;
        // Export must never deliver new guest callbacks after the final captured
        // instruction. Pad the unserviced partial 10 ms quantum with silence.
        const auto target = us * rate / 1000000;
        if (target < active->frames || us > clocked_replay_limit_us)
            throw std::runtime_error("Invalid audio export time");
        active->pcm.resize(target * 2, 0);
        std::ofstream wav(dir + "/audio.wav", std::ios::binary);
        auto le = [&](std::uint32_t value, int bytes) {
            for (int i = 0; i < bytes; ++i) wav.put(char(value >> (i * 8)));
        };
        auto bytes = active->pcm.size() * 2;
        wav.write("RIFF", 4);
        le(36 + bytes, 4);
        wav.write("WAVEfmt ", 8);
        le(16, 4);
        le(1, 2);
        le(2, 2);
        le(rate, 4);
        le(rate * 4, 4);
        le(4, 2);
        le(16, 2);
        wav.write("data", 4);
        le(bytes, 4);
        for (auto value : active->pcm)
            le(std::uint16_t(value), 2);
        std::ofstream events(dir + "/audio.jsonl");
        events << active->events.str();
        std::ofstream meta(dir + "/audio-backend.json");
        meta << "{\"backend\":\"shared-dsp-cubeb-resampler\",\"rate\":48000,\"quantum\":480,\"quality\":\"desktop\"}\n";
        if (!wav || !events || !meta)
            throw std::runtime_error("Audio export failed");
    }
}

#else
#include <drivers/audio/clocked.h>
namespace eka2l1::drivers {
    audio_driver_instance make_clocked_audio_driver(bool, bool) { return nullptr; }
    bool clocked_audio_active() { return false; }
    void pump_clocked_audio(std::uint64_t) {}
    void export_clocked_audio(const std::string &, std::uint64_t) {}
    std::size_t read_clocked_audio(std::int16_t *, std::size_t) { return 0; }
    clocked_audio_counters clocked_audio_snapshot() { return {}; }
    std::string clocked_audio_stats() { return "{}"; }
}
#endif
