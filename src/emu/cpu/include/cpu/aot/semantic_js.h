#pragma once
#include <cstddef>
#include <cstdint>

struct ARMul_State;
namespace eka2l1::arm::semantic_js {
    inline constexpr std::uint32_t function_bit = 0x40000000u;
#if defined(EKA2L1_DIRECT_SEMANTICS)
    // A negative lookup skips the dispatcher on unrelated code pages.
    // A collision always falls through to the exact ASID, mode, entry
    // and source checks. Eight address spaces share each byte.
    // Include address bit 25 so application pages at 0x021xxxxx
    // do not admit the corresponding ROM pages at 0x801xxxxx.
    inline std::uint8_t dispatch_pages[16384]{};
    inline std::uint8_t &page_mask(std::uint32_t pc) {
        return dispatch_pages[(pc >> 12) & (sizeof(dispatch_pages) - 1)];
    }
    inline bool may_dispatch(std::uint32_t asid, std::uint32_t pc) {
        return page_mask(pc) & (1u << (asid & 7));
    }

    // Allow the standalone registry to cover both phone services and
    // application code. Counted registries keep their original bound.
    inline constexpr std::size_t entry_limit = 32;
    // A complete row conversion can stop at any of its original tails.
    inline constexpr std::size_t exit_limit = 24;
#else
    inline constexpr std::size_t entry_limit = 16;
    inline constexpr std::size_t exit_limit = 8;
#endif
    struct source_span {
        std::uint32_t pc;
        const std::uint32_t *words;
        std::size_t count;
    };
    using executor = std::uint32_t (*)(ARMul_State *, std::uint32_t, std::uint32_t);
    // Installation copies immutable original source words. Native/reference
    // execution remains unchanged unless a selected entry is explicitly bound.
    // A helper may stay at its original ARM or Thumb entry, or continue at
    // one of its authenticated ARM exits after charging the original work.
    bool install(std::uint32_t asid, std::uint32_t pc, std::uint32_t function,
                 const source_span *sources, std::size_t count, executor invoke, bool diagnostics = false, bool original_fallback = false,
                 const std::uint32_t *exits = nullptr, std::size_t exit_count = 0, bool thumb = false);
    // Complete-loop helpers can decline without running an ordinary AOT block.
    bool original_fallback(std::uint32_t function);
#if defined(EKA2L1_DIRECT_SEMANTICS)
    // The standalone path authenticates the entry as part of its source
    // spans. The ARM index counts words and the optional Thumb index counts
    // halfwords in the same authenticated instruction stream.
    bool bind(std::uint32_t asid, std::uint32_t pc, const std::uint32_t *words, std::size_t length,
              std::uint32_t function, const source_span *sources, std::size_t count, executor invoke, bool diagnostics,
              const std::uint32_t *exits, std::size_t exit_count, bool thumb, const std::uint8_t *starts, std::size_t extent,
              const std::uint8_t *thumb_starts = nullptr);
    // A service may map the loop, its callees and literals at runtime.
    // Pin their concatenated bytes by SHA-256 and recheck every span on use.
    struct mapped_span {
        std::uint32_t pc, bytes;
    };
    bool bind_mapped(std::uint32_t asid, std::uint32_t pc, std::uint32_t bytes, const std::uint8_t *sha256,
                     std::uint32_t function, executor invoke, bool diagnostics,
                     const mapped_span *extra, std::size_t extra_count,
                     const std::uint32_t *exits, std::size_t exit_count, bool thumb);
    bool dispatch(ARMul_State *cpu, std::uint32_t &prefix);
    // An isolated copy of a readable executable page for literal loads.
    // The next request reuses this buffer. Writable admission stays separate.
    const std::uint8_t *copy_text(ARMul_State *cpu, std::uint32_t page);
    std::uint32_t cache_epoch();
    std::uint32_t available(ARMul_State *cpu);
    struct poll_clock;
    double position(ARMul_State *cpu, unsigned spent, bool time);
    // Sample only an authenticated, read-only time routine. Charge SVC
    // positions relative to the current dispatch including each SVC itself.
    // A set high bit means resume after the second SVC in a fresh slice.
    const poll_clock *sample_time(ARMul_State *cpu, unsigned helper, unsigned library);
    unsigned charge_time(ARMul_State *cpu, unsigned first, unsigned second, unsigned end);
    const poll_clock *probe_clock(ARMul_State *cpu, std::uint32_t library);
    std::uint32_t reserve_poll(ARMul_State *cpu, std::uint32_t period, std::uint32_t iterations);
    std::uint32_t repeat(ARMul_State *cpu, std::uint32_t pc, std::uint32_t period,
                         std::uint32_t iterations, std::uint32_t scheduler, std::uint32_t tick);
#endif
    void reset();
    std::uint32_t execute(ARMul_State *cpu, std::uint32_t budget, std::uint32_t function);
    // Exact contiguous callback-free RAM; zero declines before guest effects.
    std::uintptr_t resolve(ARMul_State *cpu, std::uint32_t address,
                           std::uint32_t bytes, bool write);
    void forget(ARMul_State *cpu);
    std::uint64_t authentications();
    std::uint64_t resolutions();
    std::uint64_t resolved_pages();
}
