#pragma once

#include <algorithm>
#include <cstdint>

namespace eka2l1::arm::semantic_js {
    // Values observed by the read-only EKA2 DLL TLS and time calls.
    // Keep the time split into words so JavaScript never rounds the epoch.
    struct poll_clock {
        std::uint32_t low, high, offset, tls, frequency, remainder, limit;
    };

    // One deterministic CPU slice. The scheduler owns the deadline, the thread
    // and all clock updates. A JS routine can ask how much of its original work
    // fits before the next event, but cannot move the clock itself.
    struct quantum_window {
        static constexpr std::uint32_t quantum = 4840;
        // A layer or resource decode can fill several hundred quanta.
        // Still stop before the scheduler's next timer or thread deadline.
        static constexpr std::uint32_t cap = 1u << 22;
        // The final argument reserves a fresh slice on the current thread.
        // A timer only has to stay clear of the work actually admitted.
        using bound = std::uint32_t (*)(void *, std::uint32_t, std::uint32_t, std::uint32_t);
        using charge = void (*)(void *, std::uint32_t);
        using read_clock = bool (*)(void *, std::uint32_t, poll_clock &);

        static inline quantum_window *active = nullptr;
        void *owner;
        std::uint32_t start_pc;
        bound limit;
        charge advance;
        quantum_window *previous;
        read_clock clock = nullptr;
        double (*position)(void *, std::uint32_t, bool) = nullptr;
        std::uint32_t offer = 0, pending = 0;
        std::uint32_t period = 0, repeated = 0, settled = 0;

        quantum_window(void *object, std::uint32_t pc, bound deadline, charge update)
            : owner(object), start_pc(pc), limit(deadline), advance(update), previous(active) {
            active = this;
        }
        ~quantum_window() { active = previous; }
        quantum_window(const quantum_window &) = delete;
        quantum_window &operator=(const quantum_window &) = delete;

        // One complete polling period may cross several short SVC slices.
        // Require a fresh dispatch and reserve an ordinary slice at the end
        // so even a thread deadline cannot shorten the resumed CPU budget.
        bool probe(std::uint32_t pc, std::uint32_t library, poll_clock &out) {
            if (!clock || !library || start_pc != pc || pending || settled || repeated) return false;
            offer = 0;
            const auto bound = std::min(cap - quantum, limit(owner, 0, 0, quantum));
            if (!bound || !clock(owner, library, out)) return false;
            out.limit = offer = bound;
            return true;
        }

        std::uint32_t reserve(std::uint32_t pc, std::uint32_t length, std::uint32_t iterations) {
            if (!offer || !length || !iterations || start_pc != pc || settled || repeated || pending) return 0;
            pending = std::min(offer / length, iterations) * length;
            offer = 0;
            return pending;
        }

        std::uint32_t available(std::uint32_t remaining) const {
            if (!remaining || remaining > quantum || pending || repeated || settled >= cap) return 0;
            const auto whole = std::min(limit(owner, 0, 0, 0), cap - settled) / quantum;
            return whole < 2 ? 0 : (whole - 1) * quantum + remaining;
        }

        // Charge only whole slices here. DynCom resumes in the final slice
        // with the correct prefix, including when the routine ends exactly
        // on a boundary and the original target still needs to be prefetched.
        std::uint32_t retire(std::uint32_t remaining, std::uint32_t count) {
            const auto extra = count - remaining;
            const auto paid = ((extra - 1) / quantum + 1) * quantum;
            settled += paid;
            advance(owner, paid);
            return quantum - (paid - extra);
        }

        // Repeated polls stop at the same PC after the same short CPU run.
        // Their effects and instruction counts are committed at that boundary.
        std::uint32_t repeat(std::uint32_t pc, std::uint32_t length, std::uint32_t iterations,
                std::uint32_t scheduler, std::uint32_t tick) {
            if (!scheduler || start_pc != pc || pending || settled || repeated || !length || length > quantum || !iterations) return 0;
            const auto maximum = std::min(cap, limit(owner, scheduler, tick, 0)) / length;
            if (maximum <= 1) return 0;
            const auto extra = std::min(maximum - 1, iterations);
            period = length;
            repeated = extra * length;
            return extra;
        }
    };
}
