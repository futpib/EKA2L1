#include <cpu/aot/semantic_js.h>
#include <cpu/aot/byte_compare.h>
#if defined(EKA2L1_DIRECT_SEMANTICS)
#include <cpu/aot/semantic_window.h>
#include <mbedtls/sha256.h>
#endif
#include <cpu/arm_interface.h>
#include <cpu/dyncom/armstate.h>
#include <common/code_tracking.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace eka2l1::arm::semantic_js {
    struct source_record {
        std::uint32_t pc;
        std::vector<std::uint32_t> words;
    };
    struct program_index;
    struct record {
        std::uint32_t asid, pc, function;
        std::vector<source_record> sources;
        executor invoke;
        bool diagnostics;
        bool original_fallback;
        bool thumb;
        std::array<std::uint32_t, exit_limit> exits;
        std::size_t exit_count;
#if defined(EKA2L1_DIRECT_SEMANTICS)
        const program_index *program = nullptr;
        std::vector<mapped_span> mapped;
        std::array<std::uint8_t, 32> sha256{};
#endif

        bool has_exit(std::uint32_t address) const {
            const auto end = exits.begin() + exit_count;
            return std::find(exits.begin(), end, address) != end;
        }
    };
    struct physical_span { std::uintptr_t begin; std::size_t bytes; };
    struct proof {
        ARMul_State *cpu = nullptr;
        std::size_t record_index = 0;
        std::uint32_t generation = 0;
        std::uint64_t mapping = 0;
        bool valid = false;
        std::vector<physical_span> code;
#if defined(EKA2L1_DIRECT_SEMANTICS)
        std::vector<std::uint8_t> snapshot;
#endif
    };
    static std::vector<record> records;
    static std::array<proof, entry_limit> proofs;
    static std::vector<physical_span> protected_spans;
    static bool protected_spans_dirty = true;
    static std::uint64_t authentication_count = 0, resolution_count = 0, resolved_page_count = 0;
    static ARMul_State *active = nullptr;
    static proof *active_proof = nullptr;
#if defined(EKA2L1_DIRECT_SEMANTICS)
    struct program_index {
        std::uint32_t pc = 0, asid = 0, function = function_bit;
        std::vector<std::uint8_t> starts, thumb_starts;

        bool contains(std::uint32_t space, std::uint32_t address, bool thumb) const {
            if (space != asid || (address & (thumb ? 1u : 3u))) return false;
            const auto offset = (address - pc) >> (thumb ? 1 : 2);
            const auto &index = thumb ? thumb_starts : starts;
            return offset < index.size() && index[offset];
        }
    };
    // The application and a service can share an address space when
    // their mixed-mode code ranges are disjoint. Authenticate each
    // source separately, including after a mode switch.
    static std::array<program_index, 2> programs;
    static std::uint32_t indexed_function(std::uint32_t space, std::uint32_t pc, bool thumb) {
        for (const auto &program : programs)
            if (program.contains(space, pc, thumb)) return program.function;
        return function_bit;
    }
    static std::array<std::uint8_t, 64> entries{};
    static std::array<std::uint8_t, 4096> text_page{};
    static_assert(entry_limit < entries.size(), "Linear probing needs a free slot");
    static std::uint32_t epoch = 0, active_budget = 0, active_limit = 0;
    std::uint32_t cache_epoch() { return epoch; }

    static unsigned clock_end = 0;
    static bool sampled = false;
    static poll_clock clock_data{};
    static quantum_window *poll_window(ARMul_State *cpu) {
        if (!cpu || active != cpu || !active_proof || active_limit
            || active_budget != quantum_window::quantum || cpu->NumInstrsToExecute != quantum_window::quantum
            || records[active_proof->record_index].mapped.empty()) return nullptr;
        return sampled ? nullptr : quantum_window::active;
    }
    const poll_clock *probe_clock(ARMul_State *cpu, std::uint32_t library) {
        auto *window = poll_window(cpu);
        return window && window->probe(cpu->Reg[15], library, clock_data) ? &clock_data : nullptr;
    }
    std::uint32_t reserve_poll(ARMul_State *cpu, std::uint32_t period, std::uint32_t iterations) {
        auto *window = poll_window(cpu);
        if (!window) return 0;
        active_limit = window->reserve(cpu->Reg[15], period, iterations);
        return active_limit;
    }
    std::uint32_t available(ARMul_State *cpu) {
        auto *window = quantum_window::active;
        if (!window || sampled || cpu != active || !active_proof || cpu->NumInstrsToExecute != quantum_window::quantum) return 0;
        active_limit = window->available(active_budget);
        return active_limit;
    }
    std::uint32_t repeat(ARMul_State *cpu, std::uint32_t pc, std::uint32_t period,
            std::uint32_t iterations, std::uint32_t scheduler, std::uint32_t tick) {
        auto *window = quantum_window::active;
        // An SVC subtracts the retired prefix from DynCom's budget. A poll
        // includes these calls, so its final period can fit a shortened slice.
        // The scheduler verifies both the period and PC again on return.
        if (!window || sampled || cpu != active || !active_proof || active_limit
            || cpu->NumInstrsToExecute > quantum_window::quantum || cpu->NumInstrsToExecute < period) return 0;
        return window->repeat(pc, period, iterations, scheduler, tick);
    }
#endif

    static std::uint64_t mapping(ARMul_State *cpu) {
        const auto *generation = cpu->parent()->code_mapping_generation;
        return generation ? generation->load(std::memory_order_acquire) : 0;
    }
    static bool overlaps(std::uintptr_t a, std::size_t an, std::uintptr_t b, std::size_t bn) {
        return an && bn && a <= std::numeric_limits<std::uintptr_t>::max() - an
            && b <= std::numeric_limits<std::uintptr_t>::max() - bn && a < b + bn && b < a + an;
    }
    // These allocations change only with installation, authentication or CPU
    // retirement. Keep their exact union rather than scanning each source on
    // every resolved page. Guest mappings and the active CPU remain live checks.
    static void refresh_protected_spans() {
        if (!protected_spans_dirty) return;
        std::vector<physical_span> next;
        const auto add = [&](std::uintptr_t begin, std::size_t bytes) {
            if (bytes && begin <= std::numeric_limits<std::uintptr_t>::max() - bytes)
                next.push_back({begin, bytes});
        };
#if defined(EKA2L1_DIRECT_SEMANTICS)
        add(reinterpret_cast<std::uintptr_t>(programs.data()), sizeof(programs));
        for (const auto &program : programs) {
            add(reinterpret_cast<std::uintptr_t>(program.starts.data()), program.starts.capacity());
            add(reinterpret_cast<std::uintptr_t>(program.thumb_starts.data()), program.thumb_starts.capacity());
        }
        add(reinterpret_cast<std::uintptr_t>(entries.data()), sizeof(entries));
        add(reinterpret_cast<std::uintptr_t>(dispatch_pages), sizeof(dispatch_pages));
        add(reinterpret_cast<std::uintptr_t>(text_page.data()), text_page.size());
        add(reinterpret_cast<std::uintptr_t>(&clock_data), sizeof(clock_data));
#endif
        add(reinterpret_cast<std::uintptr_t>(records.data()), records.capacity() * sizeof(record));
        add(reinterpret_cast<std::uintptr_t>(proofs.data()), sizeof(proofs));
        for (const auto &item : records) {
#if defined(EKA2L1_DIRECT_SEMANTICS)
            add(reinterpret_cast<std::uintptr_t>(item.mapped.data()), item.mapped.capacity() * sizeof(mapped_span));
#endif
            add(reinterpret_cast<std::uintptr_t>(item.sources.data()), item.sources.capacity() * sizeof(source_record));
            for (const auto &source : item.sources)
                add(reinterpret_cast<std::uintptr_t>(source.words.data()), source.words.capacity() * 4);
        }
        for (const auto &item : proofs) {
#if defined(EKA2L1_DIRECT_SEMANTICS)
            add(reinterpret_cast<std::uintptr_t>(item.snapshot.data()), item.snapshot.capacity());
#endif
            add(reinterpret_cast<std::uintptr_t>(item.code.data()), item.code.capacity() * sizeof(physical_span));
            for (const auto &source : item.code) add(source.begin, source.bytes);
        }
        add(reinterpret_cast<std::uintptr_t>(&protected_spans), sizeof(protected_spans));
        add(reinterpret_cast<std::uintptr_t>(&protected_spans_dirty), sizeof(protected_spans_dirty));
        // Reserve before recording this table's allocation, so appending its
        // own protected span cannot invalidate the recorded address.
        next.reserve(next.size() + 1);
        add(reinterpret_cast<std::uintptr_t>(next.data()), next.capacity() * sizeof(physical_span));
        std::sort(next.begin(), next.end(), [](const auto &a, const auto &b) { return a.begin < b.begin; });
        std::size_t used = 0;
        for (const auto area : next) {
            if (used && area.begin <= next[used - 1].begin + next[used - 1].bytes) {
                auto &last = next[used - 1];
                last.bytes = std::max(last.begin + last.bytes, area.begin + area.bytes) - last.begin;
            } else next[used++] = area;
        }
        next.resize(used);
        protected_spans.swap(next);
        protected_spans_dirty = false;
    }
    static bool protected_overlap(std::uintptr_t host, std::size_t bytes) {
        refresh_protected_spans();
        const auto found = std::lower_bound(protected_spans.begin(), protected_spans.end(), host,
            [](const auto &area, std::uintptr_t begin) { return area.begin + area.bytes <= begin; });
        return found != protected_spans.end() && overlaps(host, bytes, found->begin, found->bytes);
    }
    bool original_fallback(std::uint32_t function) {
        for (const auto &item : records) if (item.function == function) return item.original_fallback;
        return false;
    }
    void reset() {
        if (active) throw std::runtime_error("Semantic installation during execution");
        protected_spans_dirty = true;
#if defined(EKA2L1_DIRECT_SEMANTICS)
        programs = {};
        entries.fill(0);
        std::memset(dispatch_pages, 0, sizeof(dispatch_pages));
        ++epoch;
#endif
        records.clear();
        authentication_count = resolution_count = resolved_page_count = 0;
        for (auto &item : proofs) item = {};
    }
    static bool can_install(std::uint32_t asid, std::uint32_t pc, std::uint32_t function, executor invoke, bool thumb) {
        if (active || std::any_of(proofs.begin(), proofs.end(), [](const auto &item) { return item.cpu != nullptr; })
            || !invoke || records.size() >= entry_limit || (pc & (thumb ? 1u : 3u)) || function >= function_bit) return false;
        for (const auto &item : records) if (item.function == function || (item.asid == asid && item.pc == pc)) return false;
        return true;
    }
    static bool install_record(std::size_t word_limit, std::uint32_t asid, std::uint32_t pc, std::uint32_t function,
            const source_span *sources, std::size_t count, executor invoke, bool diagnostics, bool original_fallback,
            const std::uint32_t *exits, std::size_t exit_count, bool thumb) {
        if (!can_install(asid, pc, function, invoke, thumb) || !sources || !count || count > 64
            || exit_count > exit_limit || (exit_count && !exits)) return false;
        record item{asid, pc, function, {}, invoke, diagnostics, original_fallback, thumb, {}, 0};
        std::size_t words = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto &source = sources[i];
            if (!source.words || !source.count || source.count > 4096 || (source.pc & 3u)
                || source.count > (std::uint64_t(0x100000000ull) - source.pc) / 4
                || (words += source.count) > word_limit) return false;
            item.sources.push_back({source.pc, {source.words, source.words + source.count}});
        }
        for (std::size_t i = 0; i < exit_count; ++i) {
            const auto exit = exits[i];
            if ((exit & 3u) || exit == pc || item.has_exit(exit)
                || std::none_of(item.sources.begin(), item.sources.end(), [exit](const auto &source) {
                    return exit >= source.pc && std::uint64_t(exit) < std::uint64_t(source.pc) + source.words.size() * 4;
                })) return false;
            item.exits[item.exit_count++] = exit;
        }
        protected_spans_dirty = true;
        records.push_back(std::move(item));
        return true;
    }
    bool install(std::uint32_t asid, std::uint32_t pc, std::uint32_t function,
            const source_span *sources, std::size_t count, executor invoke, bool diagnostics, bool original_fallback,
            const std::uint32_t *exits, std::size_t exit_count, bool thumb) {
        return install_record(16384, asid, pc, function, sources, count, invoke, diagnostics, original_fallback,
            exits, exit_count, thumb);
    }

#if defined(EKA2L1_DIRECT_SEMANTICS)
    // The direct path has no decoded block catalogue. Require a complete
    // matching entry within one of the authenticated original spans.
    static bool covers(const source_span &source, std::uint32_t pc, const std::uint32_t *words,
            std::size_t length, bool thumb) {
        const auto width = thumb ? 2u : 4u;
        if (!source.words || source.count > 4096 || pc < source.pc || (source.pc & 3u)
            || std::uint64_t(pc - source.pc) + length * width > source.count * 4) return false;
        for (std::size_t i = 0; i < length; ++i) {
            const auto offset = pc - source.pc + i * width;
            const auto word = source.words[offset / 4];
            if (words[i] != (thumb ? (word >> ((offset & 2) * 8)) & 0xffffu : word)) return false;
        }
        return true;
    }
    static std::size_t slot(std::uint32_t pc) {
        return ((pc >> 1) ^ (pc >> 9)) % entries.size();
    }
    static bool matches_snapshot(const proof &item) {
        const auto *expected = item.snapshot.data();
        for (const auto &span : item.code) {
            if (!aot::same_bytes(reinterpret_cast<const std::uint8_t *>(span.begin), expected, span.bytes)) return false;
            expected += span.bytes;
        }
        return true;
    }

    // A presentation may occur inside a helper spanning multiple scheduler
    // quanta. Report the position of this instruction without advancing time.
    double position(ARMul_State *cpu, unsigned spent, bool time) {
        const auto *window = quantum_window::active;
        if (!cpu || active != cpu || !active_proof || !window || !window->position
            || cpu->NumInstrsToExecute < active_budget || spent > std::max(active_budget, active_limit)) return 0;
        return window->position(window->owner, cpu->NumInstrsToExecute - active_budget + spent, time);
    }

    // Either the active routine itself was authenticated, or an indexed
    // caller needs an independent mapped helper covering the DLL and ROM.
    static bool clock_mapped(ARMul_State *cpu, unsigned helper) {
        const auto &current = records[active_proof->record_index];
        if (!current.program)
            return !current.mapped.empty() && current.pc == helper && cpu->Reg[15] == helper;
        auto i = slot(helper);
        while (entries[i]) {
            const auto index = entries[i] - 1;
            const auto &candidate = records[index];
            if (candidate.pc == helper && candidate.asid == cpu->instruction_cache_asid && !candidate.mapped.empty()) {
                const auto &item = proofs[index];
                return item.valid && item.cpu == cpu && item.generation == cpu->trans_gen
                    && item.mapping == mapping(cpu) && matches_snapshot(item);
            }
            i = (i + 1) % entries.size();
        }
        return false;
    }

    // Read-only services see the same clock throughout a DynCom slice.
    // Once sampled, a dispatch cannot also reserve or repeat whole slices.
    const poll_clock *sample_time(ARMul_State *cpu, unsigned helper, unsigned library) {
        const auto *window = quantum_window::active;
        if (!window || !cpu || active != cpu || !active_proof || !helper || !library || !window->clock
            || window->pending || window->repeated || cpu->NumInstrsToExecute > quantum_window::quantum
            || cpu->NumInstrsToExecute < active_budget || !clock_mapped(cpu, helper)
            || !window->clock(window->owner, library, clock_data)) return nullptr;
        sampled = true;
        clock_data.limit = active_budget;
        return &clock_data;
    }

    // DynCom debits the entire retired prefix at *each* SVC. Both must
    // fit, and the second can itself end the slice. A zero result leaves
    // the CPU unchanged so that the original instructions can still run.
    unsigned charge_time(ARMul_State *cpu, unsigned first, unsigned second, unsigned end) {
        if (!sampled || !cpu || active != cpu || cpu->NumInstrsToExecute < active_budget
            || first <= clock_end || first >= second || second >= end
            || second > active_budget || end > quantum_window::quantum) return 0;
        const auto prefix = cpu->NumInstrsToExecute - active_budget;
        const auto debit = 2 * prefix + first + second;
        if (prefix + first > active_budget - second) return 0;
        const bool stop = debit >= active_budget - second;
        if (!stop && end > active_budget - debit) return 0;

        cpu->NumInstrsToExecute -= std::min<unsigned>(debit, cpu->NumInstrsToExecute);
        cpu->exmonitor()->clear_exclusive();
        active_limit = 0;
        if (stop) {
            // Resume at the return instruction with a fresh CPU budget.
            sampled = false;
            clock_end = active_budget = second;
            return 0x80000000u | second;
        }
        clock_end = end;
        active_budget -= debit;
        return active_budget;
    }

    static void index_entry(std::uint32_t pc, std::uint32_t function) {
        auto i = slot(pc);
        while (entries[i]) i = (i + 1) % entries.size();
        entries[i] = static_cast<std::uint8_t>(function + 1);
        page_mask(pc) |= 1u << (records[function].asid & 7);
    }
    bool bind_mapped(std::uint32_t asid, std::uint32_t pc, std::uint32_t bytes, const std::uint8_t *sha256,
            std::uint32_t function, executor invoke, bool diagnostics, const mapped_span *extra, std::size_t extra_count,
            const std::uint32_t *exits, std::size_t exit_count, bool thumb) {
        if (!sha256 || extra_count > 31 || (extra_count && !extra)
            || exit_count > exit_limit || (exit_count && (!exits || thumb))
            || function != records.size() || indexed_function(asid, pc, thumb) != function_bit
            || !can_install(asid, pc, function, invoke, thumb)) return false;
        record item{asid, pc, function, {}, invoke, diagnostics, true, thumb, {}, 0};
        const auto mask = thumb ? 1u : 3u;
        for (std::size_t i = 0; i <= extra_count; ++i) {
            const auto span = i ? extra[i - 1] : mapped_span{pc, bytes};
            if (!span.bytes || ((span.pc | span.bytes) & mask) || span.bytes > 4096 - (span.pc & 4095u)) return false;
            for (const auto &prior : item.mapped) {
                if (std::uint64_t(span.pc) + span.bytes > prior.pc && std::uint64_t(prior.pc) + prior.bytes > span.pc) return false;
            }
            item.mapped.push_back(span);
        }
        // A mapped routine can retire at a fixed continuation only when
        // that instruction is part of the same live authentication.
        for (std::size_t i = 0; i < exit_count; ++i) {
            const auto exit = exits[i];
            if ((exit & 3u) || exit == pc || item.has_exit(exit)
                || std::none_of(item.mapped.begin(), item.mapped.end(), [exit](const auto &span) {
                    return exit >= span.pc && exit - span.pc < span.bytes;
                })) return false;
            item.exits[item.exit_count++] = exit;
        }
        std::copy_n(sha256, item.sha256.size(), item.sha256.begin());
        protected_spans_dirty = true;
        records.push_back(std::move(item));
        index_entry(pc, function);
        return true;
    }
    bool bind(std::uint32_t asid, std::uint32_t pc, const std::uint32_t *words, std::size_t length,
            std::uint32_t function, const source_span *sources, std::size_t count, executor invoke, bool diagnostics,
            const std::uint32_t *exits, std::size_t exit_count, bool thumb, const std::uint8_t *starts, std::size_t extent,
            const std::uint8_t *thumb_starts) {
        if (function != records.size() || !words || !length || length > 4096 || !sources || !count || count > 64
            || !std::any_of(sources, sources + count, [&](const auto &span) { return covers(span, pc, words, length, thumb); }))
            return false;
        if (starts || extent || thumb_starts) {
            if (!starts || !extent || extent > (thumb_starts ? 262144u : 131072u) || thumb || exit_count) return false;
            auto available = programs.end();
            for (auto it = programs.begin(); it != programs.end(); ++it) {
                if (it->starts.empty()) { available = it; break; }
                if (it->asid == asid && (!thumb_starts || it->thumb_starts.empty()
                    || (it->pc < std::uint64_t(pc) + extent * 4
                        && pc < std::uint64_t(it->pc) + it->starts.size() * 4))) return false;
            }
            if (available == programs.end()) return false;
            // The dense index covers only a contiguous prefix. Extra spans
            // authenticate any out-of-line functions used inside these blocks.
            std::size_t end = 0;
            for (std::size_t i = 0; i < count && end < extent; ++i) {
                if (sources[i].pc != pc + std::uint64_t(end) * 4 || sources[i].count > 4096) return false;
                end += sources[i].count;
            }
            if (end != extent) return false;
            for (std::size_t i = 0; i < extent; ++i) if (starts[i] > extent - i) return false;
            program_index index{pc, asid, function, {starts, starts + extent}, {}};
            if (thumb_starts) {
                for (std::size_t i = 0; i < 2 * extent; ++i)
                    if (thumb_starts[i] > 2 * extent - i) return false;
                index.thumb_starts.assign(thumb_starts, thumb_starts + 2 * extent);
            }
            for (const auto &item : records) if (index.contains(item.asid, item.pc, item.thumb)) return false;
            if (!install_record(thumb_starts ? 262144u : 131072u, asid, pc, function, sources, count, invoke, diagnostics, true, nullptr, 0, false)) return false;
            *available = std::move(index);
            records.back().program = &*available;
            // Both ARM and Thumb indices cover the same byte range.
            // Use a wide end point for a program reaching the last page.
            const auto end_pc = std::uint64_t(pc) + extent * 4;
            for (std::uint64_t page = pc & ~4095u; page < end_pc; page += 4096)
                page_mask(static_cast<std::uint32_t>(page)) |= 1u << (asid & 7);
        } else {
            if (indexed_function(asid, pc, thumb) != function_bit || !install(asid, pc, function, sources, count, invoke, diagnostics, true,
                    exits, exit_count, thumb)) return false;
            index_entry(pc, function);
        }
        return true;
    }

    const std::uint8_t *copy_text(ARMul_State *cpu, std::uint32_t page) {
        if (!cpu || active != cpu || !active_proof || (page & (text_page.size() - 1))
            || !cpu->parent()->resolve_code || mapping(cpu) != active_proof->mapping
            || cpu->trans_gen != active_proof->generation) return nullptr;
        const auto &item = records[active_proof->record_index];
        // A checked routine with fixed exits may also read literals from
        // a loaded module, for example while computing its checksum.
        const bool mixed = item.program && !item.program->thumb_starts.empty();
        const bool bounded = !item.mapped.empty() && item.exit_count;
        if ((!mixed && !bounded) || cpu->instruction_cache_asid != item.asid) return nullptr;
        core::code_mapping view;
        if (!cpu->parent()->resolve_code(page, view) || view.address_space != item.asid
            || !view.readable || !view.bytes || view.size < text_page.size()) return nullptr;
        // Never return an alias to the executable mapping, including when
        // reading from a different module in the same process.
        std::memcpy(text_page.data(), view.bytes, text_page.size());
        if (mapping(cpu) != active_proof->mapping || cpu->trans_gen != active_proof->generation) return nullptr;
        return text_page.data();
    }

    static void publish(ARMul_State *cpu) {
        cpu->Cpsr = (cpu->Cpsr & 0x0fffffdfu) | (cpu->NFlag << 31) | (cpu->ZFlag << 30)
            | (cpu->CFlag << 29) | (cpu->VFlag << 28) | (cpu->TFlag << 5);
    }
    bool dispatch(ARMul_State *cpu, std::uint32_t &prefix) {
        if (prefix >= cpu->NumInstrsToExecute || cpu->NumInstrsToExecute > quantum_window::quantum || records.empty()) return false;
        const auto pc = cpu->Reg[15], space = cpu->instruction_cache_asid;
        auto function = indexed_function(space, pc, cpu->TFlag);
        if (function == function_bit) {
            auto i = slot(pc);
            for (;;) {
                const auto key = entries[i];
                if (!key) return false;
                const auto &item = records[key - 1];
                if (item.pc == pc && item.asid == space && item.thumb == bool(cpu->TFlag)) {
                    function = item.function;
                    break;
                }
                i = (i + 1) % entries.size();
            }
        }
        const std::uint32_t remaining = cpu->NumInstrsToExecute - prefix;
        publish(cpu);
        const auto count = execute(cpu, remaining, function);
        auto *window = quantum_window::active;
        if (window) {
            window->offer = 0;
            if (window->pending) {
                if (prefix || count != window->pending || cpu->Reg[15] != window->start_pc
                    || cpu->NumInstrsToExecute != quantum_window::quantum)
                    throw std::runtime_error("Invalid clock poll boundary");
                // A completed time poll includes SVC returns. Mirror the
                // exclusive monitor reset in DynCom's SWI handler.
                cpu->exmonitor()->clear_exclusive();
                window->pending = 0;
                window->settled += count;
                window->advance(window->owner, count);
                publish(cpu);
                return true;
            }
        }
        if (!count) return false;
        publish(cpu);
        prefix = count <= remaining ? prefix + count : quantum_window::active->retire(remaining, count);
        return true;
    }
#endif
    static bool authenticate(ARMul_State *cpu, const record &item, proof &accepted) {
        protected_spans_dirty = true;
#if defined(EKA2L1_DIRECT_SEMANTICS)
        // A previously usable RAM page may now hold authenticated code.
        ++epoch;
#endif
        accepted.valid = false; accepted.code.clear();
        if (item.diagnostics) ++authentication_count;
        const auto before_mapping = mapping(cpu), before_generation = std::uint64_t(cpu->trans_gen);
        const auto before_asid = cpu->instruction_cache_asid;
        auto *core = cpu->parent();
        if (!core->resolve_code || !core->resolve_data) return false;
#if defined(EKA2L1_DIRECT_SEMANTICS)
        if (!item.mapped.empty()) {
            accepted.snapshot.clear();
            for (const auto &span : item.mapped) {
                core::code_mapping view;
                if (!core->resolve_code(span.pc, view) || view.address_space != item.asid
                    || !view.bytes || view.size < span.bytes) return false;
                accepted.snapshot.insert(accepted.snapshot.end(), view.bytes, view.bytes + span.bytes);
                accepted.code.push_back({reinterpret_cast<std::uintptr_t>(view.bytes), span.bytes});
            }
            std::array<std::uint8_t, 32> digest;
            if (mbedtls_sha256(accepted.snapshot.data(), accepted.snapshot.size(), digest.data(), 0)
                || digest != item.sha256) return false;
        }
#endif
        for (const auto &source : item.sources) {
            auto pc = source.pc;
            std::size_t offset = 0, bytes = source.words.size() * 4;
            while (offset < bytes) {
                core::code_mapping view;
                if (!core->resolve_code(pc, view) || view.address_space != item.asid
                    || !view.bytes || !view.size) return false;
                const auto take = std::min(view.size, bytes - offset);
                if (!aot::same_bytes(view.bytes, reinterpret_cast<const std::uint8_t *>(source.words.data()) + offset, take)) return false;
                accepted.code.push_back({reinterpret_cast<std::uintptr_t>(view.bytes), take});
                offset += take; pc += static_cast<std::uint32_t>(take);
            }
        }
        if (before_mapping != mapping(cpu) || before_generation != cpu->trans_gen
            || before_asid != cpu->instruction_cache_asid) return false;
        accepted.mapping = before_mapping; accepted.generation = static_cast<std::uint32_t>(before_generation); accepted.valid = true;
        return true;
    }
    std::uint32_t execute(ARMul_State *cpu, std::uint32_t budget, std::uint32_t function) {
#ifdef EKA2L1_MEMORY_ACCESS_PROFILE
        return 0;
#endif
        if (active || !budget || cpu->InBigEndianMode()
            || (!cpu->NirqSig && !(cpu->Cpsr & 0x80))
            || !common::code_tracking::skip_code_scans() || !mapping(cpu)) return 0;
#if defined(EKA2L1_DIRECT_SEMANTICS)
        if (function >= records.size()) return 0;
        const auto index = function;
        const auto *found = &records[index];
        const auto pc = cpu->Reg[15];
        const bool indexed = found->program != nullptr;
        if (found->function != function || found->asid != cpu->instruction_cache_asid
            || (indexed ? !found->program->contains(found->asid, pc, cpu->TFlag)
                        : found->pc != pc || found->thumb != bool(cpu->TFlag))) return 0;
        auto *accepted = &proofs[index];
        if (accepted->cpu != cpu) {
            *accepted = {};
            accepted->cpu = cpu;
            accepted->record_index = index;
        }
#else
        const auto found = std::find_if(records.begin(), records.end(), [&](const auto &item) {
            return item.function == function && item.asid == cpu->instruction_cache_asid
                && item.pc == cpu->Reg[15] && item.thumb == bool(cpu->TFlag);
        });
        if (found == records.end()) return 0;
        const auto index = static_cast<std::size_t>(found - records.begin());
        auto accepted = std::find_if(proofs.begin(), proofs.end(), [&](const auto &item) { return item.cpu == cpu && item.record_index == index; });
        if (accepted == proofs.end()) {
            accepted = std::find_if(proofs.begin(), proofs.end(), [](const auto &item) { return !item.cpu; });
            if (accepted == proofs.end()) return 0;
            accepted->cpu = cpu; accepted->record_index = index;
        }
#endif
        if ((!accepted->valid || accepted->mapping != mapping(cpu) || accepted->generation != cpu->trans_gen)
            && !authenticate(cpu, *found, *accepted)) return 0;
#if defined(EKA2L1_DIRECT_SEMANTICS)
        // A service can rewrite this page in place without changing its
        // mapping. The snapshot is valid only while every byte still matches.
        if (!found->mapped.empty() && !matches_snapshot(*accepted)) return 0;
#endif
        struct scope {
            scope(ARMul_State *cpu, proof *item) { active = cpu; active_proof = item; }
            ~scope() { active = nullptr; active_proof = nullptr; }
        } executing(cpu, &*accepted);
#if defined(EKA2L1_DIRECT_SEMANTICS)
        clock_end = 0;
        sampled = false;
        active_budget = budget;
        active_limit = 0;
#else
        constexpr bool indexed = false;
        constexpr unsigned active_limit = 0;
        const auto pc = found->pc;
#endif
        const auto entry_mode = cpu->TFlag;
        const auto count = found->invoke(cpu, function, budget);
#if defined(EKA2L1_DIRECT_SEMANTICS)
        if (clock_end && (count < clock_end || count > active_budget))
            throw std::runtime_error("Invalid clock service boundary");
#endif
        const bool at_entry = cpu->Reg[15] == pc;
        // Indexed code can branch indirectly. Only a retired instruction can
        // exchange modes, and the next dispatch checks the new target afresh.
        const bool invalid_target = indexed
            ? ((!count && (!at_entry || cpu->TFlag != entry_mode)) || (cpu->Reg[15] & (cpu->TFlag ? 1u : 3u)))
            : ((!at_entry && (!count || !found->has_exit(cpu->Reg[15]))) || cpu->TFlag != unsigned(at_entry && found->thumb));
        if ((count > budget && count > active_limit) || invalid_target || cpu->TFlag > 1
            || cpu->instruction_cache_asid != found->asid
            || cpu->trans_gen != accepted->generation || mapping(cpu) != accepted->mapping)
            throw std::runtime_error("Invalid semantic original boundary");
        return count;
    }
    std::uintptr_t resolve(ARMul_State *cpu, std::uint32_t address, std::uint32_t bytes, bool write) {
        if (active != cpu || !active_proof || !bytes || std::uint64_t(address) + bytes > 0x100000000ull
            || !cpu->parent()->resolve_data || mapping(cpu) != active_proof->mapping) return 0;
        const auto diagnostics = records[active_proof->record_index].diagnostics;
        if (diagnostics) ++resolution_count;
        std::uintptr_t first = 0;
        std::size_t offset = 0;
        while (offset < bytes) {
            if (diagnostics) ++resolved_page_count;
            core::data_mapping view;
            if (!cpu->parent()->resolve_data(address + static_cast<std::uint32_t>(offset), write, view)
                || view.address_space != cpu->instruction_cache_asid || !view.bytes || !view.size) return 0;
            const auto host = reinterpret_cast<std::uintptr_t>(view.bytes), take = std::min(view.size, bytes - offset);
            if (!offset) {
                if (host > std::numeric_limits<std::uintptr_t>::max() - bytes) return 0;
                first = host;
            }
            if (host != first + offset || overlaps(host, take, reinterpret_cast<std::uintptr_t>(cpu), sizeof(*cpu))
                || overlaps(host, take, reinterpret_cast<std::uintptr_t>(cpu->parent()), sizeof(core))
                || protected_overlap(host, take)) return 0;
            offset += take;
        }
        if (mapping(cpu) != active_proof->mapping || cpu->trans_gen != active_proof->generation) return 0;
        return first;
    }
    std::uint64_t authentications() { return authentication_count; }
    std::uint64_t resolutions() { return resolution_count; }
    std::uint64_t resolved_pages() { return resolved_page_count; }
    void forget(ARMul_State *cpu) {
        if (active == cpu) throw std::runtime_error("Retiring active semantic CPU");
        protected_spans_dirty = true;
#if defined(EKA2L1_DIRECT_SEMANTICS)
        ++epoch;
#endif
        for (auto &item : proofs) if (item.cpu == cpu) item = {};
    }
}
