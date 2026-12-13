#pragma once

#include <algorithm>
#include <cstdint>

namespace eka2l1::arm::semantic_js {
    // One deterministic CPU slice. The scheduler owns the deadline, the thread
    // and all clock updates. A JS routine can ask how much of its original work
    // fits before the next event, but cannot move the clock itself.
    struct quantum_window {
        static constexpr std::uint32_t quantum = 4840;
        // A layer or resource decode can fill several hundred quanta.
        // Still stop before the scheduler's next timer or thread deadline.
        static constexpr std::uint32_t cap = 1u << 22;
        using bound = std::uint32_t (*)(void *, std::uint32_t, std::uint32_t);
        using charge = void (*)(void *, std::uint32_t);

        static inline quantum_window *active = nullptr;
        void *owner;
        std::uint32_t start_pc;
        bound limit;
        charge advance;
        quantum_window *previous;
        std::uint32_t period = 0, repeated = 0, settled = 0;

        quantum_window(void *object, std::uint32_t pc, bound deadline, charge update)
            : owner(object), start_pc(pc), limit(deadline), advance(update), previous(active) {
            active = this;
        }
        ~quantum_window() { active = previous; }
        quantum_window(const quantum_window &) = delete;
        quantum_window &operator=(const quantum_window &) = delete;

        std::uint32_t available(std::uint32_t remaining) const {
            if (!remaining || remaining > quantum || repeated || settled >= cap) return 0;
            const auto whole = std::min(limit(owner, 0, 0), cap - settled) / quantum;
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
            if (!scheduler || start_pc != pc || settled || repeated || !length || length > quantum || !iterations) return 0;
            const auto maximum = std::min(cap, limit(owner, scheduler, tick)) / length;
            if (maximum <= 1) return 0;
            const auto extra = std::min(maximum - 1, iterations);
            period = length;
            repeated = extra * length;
            return extra;
        }
    };
}
