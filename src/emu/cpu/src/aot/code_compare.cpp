#include <cpu/aot/code_cache.h>
#include <cpu/aot/exit_census.h>
#include <cpu/aot/byte_compare.h>

namespace eka2l1::arm::aot {

    validated_code_cache::block *validated_code_cache::find_original(std::uint32_t pc_mode, core &cpu) {
        return find_original_impl<false>(pc_mode, cpu);
    }
    validated_code_cache::block *validated_code_cache::find_trusted_original(std::uint32_t pc_mode, core &cpu) {
        return find_original_impl<true>(pc_mode, cpu);
    }
    aot_func validated_code_cache::lookup_trusted_uncached(std::uint32_t pc_mode, core &cpu) {
        auto *entry = find_trusted_original(pc_mode, cpu);
        if (!entry) return nullptr;
        if (entry->function && entry->mapping_generation)
            dispatch_[recent_index(entry->key)] = {entry->key, entry->mapping_generation,
                entry->mapping_source, entry->function};
        return entry->function;
    }
    template<bool TrustBytes>
    validated_code_cache::block *validated_code_cache::find_original_impl(std::uint32_t pc_mode, core &cpu) {
        const auto generation = cpu.code_mapping_generation
            ? cpu.code_mapping_generation->load(std::memory_order_acquire) : 0;
        const auto k = key(cpu.code_address_space, pc_mode);
        // Any general validation supersedes a cached dispatch identity, even
        // when refresh fails or the generation source temporarily reports zero.
        forget_dispatch(k);
        auto &recent = recent_[recent_index(k)];
        // A recent-slot collision does not invalidate an entry's mapping.
        // Recover the stable version first, then use the same generation
        // guard as a recent hit. Exact bytes are still checked below.
        if (!recent || !recent->live || recent->key != k) {
            auto it = current_.find(k);
            if (it == current_.end()) return nullptr;
            recent = it->second;
        }
        if (generation && recent->mapping_source == cpu.code_mapping_generation
            && recent->mapping_generation == generation) {
            if (TrustBytes || bytes_match(*recent)) return recent;
            retire(*recent);
            ++invalidations;
            if(exit_census::counting())++exit_census::invalidations["exact_bytes"];
            return nullptr;
        }
        core::code_mapping view;
        if (!cpu.resolve_code || !cpu.resolve_code(pc_mode & ~1u, view)) {
            // A failed refresh can be transient, but no cached pointer may be used meanwhile.
            if (recent && recent->key == k) recent->mapping_generation = 0;
            return nullptr;
        }
        auto *entry = find_mapped<TrustBytes>(pc_mode, view, &cpu);
        if (entry) {
            entry->mapping_generation = generation;
            entry->mapping_source = cpu.code_mapping_generation;
        }
        return entry;
    }

    bool equal_code_bytes(const std::uint8_t *a, const std::uint8_t *b, std::size_t size) {
        return same_bytes(a, b, size);
    }
}
