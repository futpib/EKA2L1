/*
 * Copyright (c) 2018 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project 
 * (see bentokun.github.com/EKA2L1).
 * 
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 * 
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <common/algorithm.h>
#include <common/deterministic.h>
#include <common/chunkyseri.h>
#include <common/log.h>
#include <common/platform.h>
#include <common/thread.h>

#include <kernel/timing.h>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

namespace eka2l1 {
    ntimer::ntimer(const std::uint32_t cpu_hz) {
        deterministic_ = common::benchmark::enabled();
        CPU_HZ_ = cpu_hz;
        should_stop_ = false;
        should_paused_ = false;
        acc_level_ = realtime_level_low;

        teletimer_ = common::make_teletimer(cpu_hz);
        set_realtime_level(realtime_level_mid);
    }

    ntimer::~ntimer() {
        wipeout();
    }

    void ntimer::wipeout() {
        should_stop_ = true;
        should_paused_ = false;

        new_event_evt_.set();
        pause_evt_.set();

        if (timer_thread_) {
            if (timer_thread_->joinable()) {
                timer_thread_->join();
            }

            timer_thread_.reset();
        }

        events_.clear();
        teletimer_->stop();
    }

    void ntimer::stop() {
        wipeout();
    }

    void ntimer::reset() {
        wipeout();

        should_stop_ = false;

        new_event_evt_.reset();
        pause_evt_.reset();

        if (deterministic_) {
            common::benchmark::virtual_us = 0;
            common::benchmark::instructions = 0;
            cycle_remainder_ = 0;
            host_clock_us_ = 0;
            timer_thread_.reset();
            return;
        }
        // Start the teletimer before the thread that reads it. The loop calls
        // advance() -> microseconds() straight away, so starting it afterwards
        // races the timestamp initialisation and can hand the loop a stale
        // start_ from the previous run.
        teletimer_->start();

        timer_thread_ = std::make_unique<std::thread>([this]() {
            loop();
        });
    }

    void ntimer::set_realtime_level(const realtime_level lvl) {
        std::unique_lock<std::mutex> unq(lock_);

        if (acc_level_ == lvl) {
            return;
        }

        if (acc_level_ == realtime_level_low) {
            res_guard_.toogle();
        }

        switch (lvl) {
        case realtime_level_low:
            res_guard_.toogle();
            break;

        default:
            break;
        }

        acc_level_ = lvl;
    }

    void ntimer::loop() {
        static const char *TIMING_THREAD_NAME = "Timing thread";

        common::set_thread_name(TIMING_THREAD_NAME);
        common::set_thread_priority(common::thread_priority_very_high);

        while (!should_stop_) {
            while (!should_stop_ && !should_paused_) {
                const std::optional<std::uint64_t> next_microseconds = advance();

                if ((next_microseconds.has_value()) && (acc_level_ < realtime_level_high)) {
#if EKA2L1_PLATFORM(ANDROID)
                    // Snail speed, let it sleep more.
                    constexpr std::uint64_t IGNORE_AND_GO_PASS_MICROSECS = 16;
#else
                    constexpr std::uint64_t IGNORE_AND_GO_PASS_MICROSECS = 32;
#endif

                    if (next_microseconds > IGNORE_AND_GO_PASS_MICROSECS) {
                        new_event_evt_.wait_for(next_microseconds.value());
                    }
                } else {
                    new_event_evt_.wait();
                }
            }

            if (should_paused_) {
                pause_evt_.wait();
            }
        }
    }

    const std::uint64_t ntimer::ticks() {
        if (deterministic_) return microseconds() * (CPU_HZ_ / 1000000);
        return teletimer_->ticks();
    }

    const std::uint64_t ntimer::microseconds() {
        if (deterministic_) return common::benchmark::virtual_us.load();
        return teletimer_->microseconds();
    }

    std::uint32_t ntimer::instructions_before_event(std::uint32_t cap) {
        if (!deterministic_ || should_paused_) return 0;
        const std::lock_guard<std::mutex> guard(lock_);
        if (events_.empty()) return cap;
        const auto now = microseconds(), next = events_.back().event_time;
        const auto cycles_per_us = CPU_HZ_ / 1000000;
        if (next <= now || !cycles_per_us || cycle_remainder_ >= cycles_per_us) return 0;
        // Compare in microseconds first. Far-future deadlines can overflow
        // when converted to cycles even though the requested cap is small.
        if (next - now > (cycle_remainder_ + cap) / cycles_per_us) return cap;
        return static_cast<std::uint32_t>((next - now) * cycles_per_us - cycle_remainder_ - 1);
    }

    void ntimer::advance_instructions(std::uint64_t instructions) {
        common::benchmark::instructions += instructions;
        cycle_remainder_ += instructions;
        const auto cycles_per_us = CPU_HZ_ / 1000000;
        common::benchmark::virtual_us += cycle_remainder_ / cycles_per_us;
        cycle_remainder_ %= cycles_per_us;
        advance();
    }

    bool ntimer::advance_to_next_event(std::uint64_t maximum_delta) {
        {
            const std::lock_guard<std::mutex> guard(lock_);
            if (events_.empty() && maximum_delta == UINT64_MAX) return false;
            const auto now = microseconds();
            const auto deadline = events_.empty() ? now + maximum_delta
                : std::max(now, events_.back().event_time);
            common::benchmark::virtual_us = now + std::min(deadline - now, maximum_delta);
            cycle_remainder_ = 0;
        }
        advance();
        return true;
    }

    static std::uint64_t host_microseconds() {
        return std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void ntimer::start_host_clock() {
        if (!host_clock_us_) host_clock_us_ = host_microseconds();
    }

    void ntimer::advance_host_clock() {
        advance_host_clock(host_microseconds());
    }

    static std::uint64_t paced_elapsed_us(std::uint64_t previous, std::uint64_t now) {
        const auto elapsed = previous && now >= previous ? now - previous : 0;
        // Live play drops long host stalls instead of replaying a backlog of
        // game timers. Explicit pauses reset the origin even for short gaps.
        return elapsed <= 100000 ? elapsed : 0;
    }

    void ntimer::advance_host_clock(std::uint64_t host_us) {
        if (should_paused_) {
            host_clock_us_ = 0;
            return;
        }
        const auto elapsed = paced_elapsed_us(host_clock_us_, host_us);
        host_clock_us_ = host_us;
        common::benchmark::virtual_us += elapsed;
        cycle_remainder_ = 0;
        advance();
    }

    std::optional<std::uint64_t> ntimer::next_host_event_delay() {
        return next_host_event_delay(host_microseconds());
    }

    std::optional<std::uint64_t> ntimer::next_host_event_delay(std::uint64_t host_us) {
        const std::lock_guard<std::mutex> guard(lock_);
        if (should_paused_ || events_.empty()) return std::nullopt;
        const auto now = microseconds();
        const auto remaining = events_.back().event_time > now
            ? events_.back().event_time - now : 0;
        const auto elapsed = paced_elapsed_us(host_clock_us_, host_us);
        return remaining > elapsed ? remaining - elapsed : 0;
    }

    std::optional<std::uint64_t> ntimer::advance() {
        std::unique_lock<std::mutex> unq(lock_);
        std::uint64_t global_timer = microseconds();

        while (!events_.empty() && events_.back().event_time <= global_timer) {
            event evt = std::move(events_.back());
            events_.pop_back();

            unq.unlock();

            if (event_types_[evt.event_type].callback) {
                event_types_[evt.event_type]
                    .callback(evt.event_user_data, static_cast<int>(global_timer - evt.event_time));
            }

            unq.lock();
        }

        if (!events_.empty()) {
            return static_cast<std::uint64_t>(events_.back().event_time - global_timer);
        }

        return std::nullopt;
    }

    void ntimer::schedule_event(int64_t us_into_future, int event_type, std::uint64_t userdata) {
        schedule_event_at(microseconds() + us_into_future, event_type, userdata);
    }

    void ntimer::schedule_event_at(std::uint64_t deadline, int event_type, std::uint64_t userdata) {
        const std::lock_guard<std::mutex> guard(lock_);

        event evt;

        evt.event_time = deadline;
        evt.event_type = event_type;
        evt.event_user_data = userdata;

        // The earliest event is at the back. Insert after existing equal
        // deadlines to keep the original newest-first order, even when a
        // callback schedules a new event for the current virtual time.
        const bool earlier = events_.empty() || events_.back().event_time > deadline;
        if (events_.empty() || events_.back().event_time >= deadline) {
            events_.push_back(evt);
        } else {
            const auto position = std::upper_bound(events_.begin(), events_.end(), deadline,
                [](std::uint64_t time, const event &queued) { return time > queued.event_time; });
            events_.insert(position, evt);
        }

        if (earlier) {
            new_event_evt_.set();
        }
    }

    bool ntimer::unschedule_event(int event_type, uint64_t userdata) {
        const std::lock_guard<std::mutex> guard(lock_);

        auto res = std::find_if(events_.begin(), events_.end(),
            [&](auto evt) { return (evt.event_type == event_type) && (evt.event_user_data == userdata); });

        if (res != events_.end()) {
            events_.erase(res);
            return true;
        }

        return false;
    }

    bool ntimer::set_clock_frequency_mhz(const std::uint32_t cpu_mhz) {
        if (teletimer_->set_target_frequency(cpu_mhz * 10000000)) {
            CPU_HZ_ = cpu_mhz * 10000000;
            return true;
        }

        return false;
    }

    std::uint32_t ntimer::get_clock_frequency_mhz() {
        return static_cast<std::uint32_t>(CPU_HZ_ / 1000000);
    }

    int ntimer::register_event(const std::string &name, timed_callback callback) {
        const std::lock_guard<std::mutex> guard(lock_);

        event_type evtype;

        evtype.name = name;
        evtype.callback = callback;

        for (std::size_t i = 0; i < event_types_.size(); i++) {
            if (event_types_[i].callback == nullptr) {
                event_types_[i] = evtype;
                return static_cast<int>(i);
            }
        }

        event_types_.push_back(evtype);
        return static_cast<int>(event_types_.size() - 1);
    }

    void ntimer::remove_event(int event_type) {
        const std::lock_guard<std::mutex> guard(lock_);
        if (event_types_.size() <= event_type) {
            return;
        }

        event_types_[event_type].callback = nullptr;
    }

    int ntimer::get_register_event(const std::string &name) {
        const std::lock_guard<std::mutex> guard(lock_);

        for (uint32_t i = 0; i < event_types_.size(); i++) {
            if ((event_types_[i].name == name) && (event_types_[i].callback != nullptr)) {
                return i;
            }
        }

        return -1;
    }

    void ntimer::unregister_all_events() {
        event_types_.clear();
    }

    bool ntimer::is_paused() const {
        return should_paused_.load();
    }

    void ntimer::set_paused(const bool should_pause) {
        bool last_state = should_paused_;
        should_paused_ = should_pause;

        if (last_state != should_pause) {
            host_clock_us_ = 0;
            if (should_pause == false) {
                pause_evt_.set();
            }
        }
    }

    realtime_level get_realtime_level_from_string(const char *c) {
        const std::string str = common::lowercase_string(std::string(c));

        if (str == "low") {
            return realtime_level_low;
        }

        if (str == "mid") {
            return realtime_level_mid;
        }

        if (str == "high") {
            return realtime_level_high;
        }

        return realtime_level_mid;
    }

    const char *get_string_of_realtime_level(const realtime_level lvl) {
        switch (lvl) {
        case realtime_level_low:
            return "low";

        case realtime_level_high:
            return "high";

        case realtime_level_mid:
            return "mid";

        default:
            break;
        }

        return nullptr;
    }
}
