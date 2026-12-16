#include <cpu/aot/semantic_js.h>
#include <cpu/arm_interface.h>
#if !defined(EKA2L1_DIRECT_SEMANTICS)
#include <cpu/aot/counted_js.h>
#include <cpu/aot/loop_js.h>
#endif
#include <cpu/dyncom/armstate.h>
#include <emscripten/emscripten.h>
#include <atomic>
#include <cstddef>

#if defined(EKA2L1_DIRECT_SEMANTICS)
#include <cpu/aot/semantic_window.h>
#include "semantic_audio.h"
#include "semantic_mesh.h"
#include "semantic_pixels.h"
#include "semantic_transform.h"

// Bounded workspace for one synchronous direct call. Values are
// copied in or produced afresh before each use. No guest page maps
// to this buffer and no state is retained across CPU slices.
static unsigned numeric_work[16384];

extern "C" EMSCRIPTEN_KEEPALIVE unsigned *semantic_numeric_work() {
    return numeric_work;
}

// Revalidate the exact word/value pairs recorded by a previous
// traversal. The JavaScript caller checks the mapping generation.
extern "C" EMSCRIPTEN_KEEPALIVE unsigned unchanged_words(unsigned count) {
    if (!count || (count & 1) || count > 16384) return 0;
    const unsigned limit = __builtin_wasm_memory_size(0) << 14;
    const unsigned *p = numeric_work;
    auto match = [limit](const unsigned *pair) {
        const unsigned index = pair[0];
        return index && index < limit && *reinterpret_cast<const unsigned *>(index * 4) == pair[1];
    };
    // The bitwise OR bounds every unsigned (index - 1) in the
    // group. Word zero underflows. Fall back to individual checks
    // when the bound alone cannot prove the entire group is in RAM.
    for (; count >= 48; count -= 48, p += 48) {
        unsigned seen = 0;
#pragma clang loop unroll(full)
        for (unsigned k = 0; k < 48; k += 2)
            seen |= p[k] - 1;
        if (seen >= limit - 1) break;
#pragma clang loop unroll(full)
        for (unsigned k = 0; k < 48; k += 2)
            if (*reinterpret_cast<const unsigned *>(p[k] * 4) != p[k + 1]) return 0;
    }
    for (; count >= 8; count -= 8, p += 8)
        if (!match(p) || !match(p + 2) || !match(p + 4) || !match(p + 6)) return 0;
    for (; count; count -= 2, p += 2)
        if (!match(p)) return 0;
    return 1;
}
#endif

static_assert(sizeof(eka2l1::arm::semantic_js::source_span) == 12);
extern "C" {
EMSCRIPTEN_KEEPALIVE unsigned eka2l1_semantic_resolve(ARMul_State *cpu, unsigned address, unsigned bytes, int write) {
    return static_cast<unsigned>(eka2l1::arm::semantic_js::resolve(cpu, address, bytes, write != 0));
}
}
EM_JS(unsigned, semantic_call, (ARMul_State *cpu, unsigned function_index, unsigned budget,
        unsigned generation, unsigned asid, unsigned mapping_low, unsigned mapping_high, unsigned epoch, unsigned max_count), {
    try {
        var result = Module['__semanticFunctions'][function_index](cpu, budget, generation, asid, mapping_low, mapping_high, epoch);
        if (!Number.isInteger(result) || result < 0 || result > max_count) throw Error('Invalid original semantic count');
        return result >>> 0;
    } catch (error) { Module['__semanticError'] = String(error); return 0xffffffff; }
});
static unsigned execute_semantic(ARMul_State *cpu, unsigned function, unsigned budget) {
    const auto mapping = cpu->parent()->code_mapping_generation->load(std::memory_order_acquire);
#if defined(EKA2L1_DIRECT_SEMANTICS)
    const auto epoch = eka2l1::arm::semantic_js::cache_epoch();
    constexpr unsigned max_count = eka2l1::arm::semantic_js::quantum_window::cap;
#else
    const unsigned epoch = 0;
    constexpr unsigned max_count = 1u << 20;
#endif
    return semantic_call(cpu, function, budget, cpu->trans_gen, cpu->instruction_cache_asid,
        static_cast<unsigned>(mapping), static_cast<unsigned>(mapping >> 32), epoch, max_count);
}
extern "C" {
#if defined(EKA2L1_DIRECT_SEMANTICS)
EMSCRIPTEN_KEEPALIVE const eka2l1::arm::semantic_js::poll_clock *eka2l1_semantic_clock(
        ARMul_State *cpu, unsigned library) {
    static_assert(sizeof(eka2l1::arm::semantic_js::poll_clock) == 28);
    return eka2l1::arm::semantic_js::probe_clock(cpu, library);
}
EMSCRIPTEN_KEEPALIVE double eka2l1_semantic_position(ARMul_State *cpu, unsigned spent, unsigned time) {
    return eka2l1::arm::semantic_js::position(cpu, spent, time != 0);
}
EMSCRIPTEN_KEEPALIVE const eka2l1::arm::semantic_js::poll_clock *eka2l1_semantic_sample_time(
        ARMul_State *cpu, unsigned helper, unsigned library) {
    return eka2l1::arm::semantic_js::sample_time(cpu, helper, library);
}
EMSCRIPTEN_KEEPALIVE unsigned eka2l1_semantic_charge_time(ARMul_State *cpu, unsigned first, unsigned second, unsigned end) {
    return eka2l1::arm::semantic_js::charge_time(cpu, first, second, end);
}
EMSCRIPTEN_KEEPALIVE unsigned eka2l1_semantic_poll(ARMul_State *cpu, unsigned period, unsigned iterations) {
    return eka2l1::arm::semantic_js::reserve_poll(cpu, period, iterations);
}
EMSCRIPTEN_KEEPALIVE const std::uint8_t *eka2l1_semantic_copy_text(ARMul_State *cpu, unsigned page) {
    return eka2l1::arm::semantic_js::copy_text(cpu, page);
}
EMSCRIPTEN_KEEPALIVE unsigned eka2l1_semantic_limit(ARMul_State *cpu) {
    return eka2l1::arm::semantic_js::available(cpu);
}
EMSCRIPTEN_KEEPALIVE unsigned eka2l1_semantic_repeat(ARMul_State *cpu, unsigned pc, unsigned period,
        unsigned iterations, unsigned scheduler, unsigned tick) {
    return eka2l1::arm::semantic_js::repeat(cpu, pc, period, iterations, scheduler, tick);
}
EMSCRIPTEN_KEEPALIVE int eka2l1_semantic_bind_mapped(unsigned asid, unsigned pc, unsigned bytes,
        const std::uint8_t *sha256, unsigned function, int diagnostics,
        const eka2l1::arm::semantic_js::mapped_span *extra, unsigned extra_count,
        const unsigned *exits, unsigned exit_count, int thumb) {
    if (thumb != 0 && thumb != 1) return 0;
    static_assert(sizeof(eka2l1::arm::semantic_js::mapped_span) == 8);
    return eka2l1::arm::semantic_js::bind_mapped(asid, pc, bytes, sha256, function,
        execute_semantic, diagnostics != 0, extra, extra_count, exits, exit_count, thumb != 0);
}
EMSCRIPTEN_KEEPALIVE int eka2l1_semantic_bind(unsigned asid, unsigned pc, const unsigned *words, unsigned count,
        unsigned function, const eka2l1::arm::semantic_js::source_span *sources, unsigned source_count, int diagnostics,
        const unsigned *exits, unsigned exit_count, int thumb, const std::uint8_t *starts, unsigned extent,
        const std::uint8_t *thumb_starts) {
    if (thumb != 0 && thumb != 1) return 0;
    return eka2l1::arm::semantic_js::bind(asid, pc, words, count, function, sources, source_count,
        execute_semantic, diagnostics != 0, exits, exit_count, thumb != 0, starts, extent, thumb_starts);
}
#else
EMSCRIPTEN_KEEPALIVE int eka2l1_semantic_register(unsigned asid, unsigned pc, const unsigned *words, unsigned count,
        unsigned function, const eka2l1::arm::semantic_js::source_span *sources, unsigned source_count, int diagnostics, int original_fallback,
        const unsigned *exits, unsigned exit_count, int thumb) {
    if (!eka2l1::arm::loop_js::enabled || (thumb != 0 && thumb != 1)) return 0;
    if (!eka2l1::arm::semantic_js::install(asid, pc, function, sources, source_count,
            execute_semantic, diagnostics != 0, original_fallback != 0, exits, exit_count, thumb != 0)) return 0;
    return eka2l1::arm::counted_js::bind_semantic(asid, pc, words, count, function, thumb != 0);
}
#endif
}
EM_JS(int, semantic_setup, (const unsigned *layout, unsigned count, int diagnostics, unsigned shifter,
        unsigned max_entries, unsigned max_exits, int direct), {
    try {
        const factory = Module['semanticFactory'];
        delete Module['__semanticFunctions'];
        Module['__semanticError'] = Module['__semanticBindings'] = null;
        Module['__semanticCalls'] = Module['__semanticInstructions'] = null;
        if (typeof factory !== 'function') return 0;
        if (count !== 8 || layout & 3 || layout + count * 4 > HEAPU8.length) throw Error('Invalid semantic CPU layout');
        const geometry = Array.from(HEAPU32.subarray(layout >>> 2, (layout >>> 2) + count));
        const environment = {geometry, shifterCarry: shifter, diagnostics: diagnostics !== 0, memory: {buffer: HEAPU8.buffer},
            heap: () => HEAPU8, resolve: Module['_eka2l1_semantic_resolve']};
        if (direct) Object.assign(environment, {
            copyText: Module['_eka2l1_semantic_copy_text'],
            continuous: true, window: Module['_eka2l1_semantic_limit'], repeat: Module['_eka2l1_semantic_repeat'],
            position: Module['_eka2l1_semantic_position'],
            sampleTime: Module['_eka2l1_semantic_sample_time'], chargeTime: Module['_eka2l1_semantic_charge_time'],
            clock: Module['_eka2l1_semantic_clock'], poll: Module['_eka2l1_semantic_poll'],
            expand: Module['_expand_555'], expandRows: Module['_expand_555_rows'],
            mixS8: Module['_mix_s8'], mixLinearS8: Module['_mix_linear_s8'],
            indexedFacePrefix: Module['_indexed_face_prefix'], indexedFaceBounds: Module['_indexed_face_bounds'],
            expandIndexedFaces: Module['_expand_indexed_faces'],
            projectAffineQ12: Module['_project_affine_q12'],
            multiplyAffineQ12: Module['_multiply_affine_q12'], composePoseQ12: Module['_compose_pose_q12'],
            skinPositionsQ12: Module['_skin_positions_q12'], skinThreeQ12: Module['_skin_three_q12'],
            decodeAdpcmPairs: Module['_decode_adpcm_pairs'],
            numericWork: Module['_semantic_numeric_work'](), unchangedWords: Module['_unchanged_words'],
            strip: Module['_get_blend_strip'](), blend: Module['_mix555'], weighted: true
        });
        const product = factory(environment);
        const thumbEntries = product?.abi === 'original-thumb-entry-boundary-symbol-v1';
        const boundaries = thumbEntries || product?.abi === 'original-boundary-symbol-v1';
        if (!product || (!boundaries && product.abi !== 'original-resource-symbol-v1')
            || !Array.isArray(product.entries) || !product.entries.length || product.entries.length > max_entries)
            throw Error('Invalid semantic factory');
        const functions = [], allocations = [];
        const integer = value => Number.isInteger(value) && value >= 0 && value <= 0xffffffff;
        const put = words => {
            if (!Array.isArray(words) || !words.length || words.length > 16384 || words.some(w => !integer(w))) throw Error('Invalid semantic original words');
            const pointer = Module['_malloc'](words.length * 4);
            if (!pointer) throw Error('Semantic source allocation');
            allocations.push(pointer); HEAPU32.set(words, pointer >>> 2); return pointer;
        };
        try {
            for (const [index, row] of product.entries.entries()) {
                if (!row || (row.thumb !== undefined && typeof row.thumb !== 'boolean')
                    || (row.thumb === true && !thumbEntries)
                    || !integer(row.asid) || !integer(row.pc) || row.pc & (row.thumb === true ? 1 : 3) || typeof row.execute !== 'function'
                    || (row.originalFallback !== undefined && typeof row.originalFallback !== 'boolean')) throw Error('Invalid semantic entry');
                if (diagnostics) functions.push((...args) => {
                    const result = row.execute(...args);
                    if (result) { Module['__semanticCalls']++; Module['__semanticInstructions'] += result; }
                    return result;
                });
                else functions.push(row.execute);
                const exits = row.exits === undefined ? [] : row.exits;
                if (!Array.isArray(exits) || exits.length > max_exits || exits.some(x => !integer(x) || (x & 3))
                    || (exits.length && !boundaries)) throw Error('Invalid semantic exits');
                const exitPointer = exits.length ? put(exits) : 0;
                const mixed = row.thumbStarts !== undefined;
                if (mixed && (!direct || !thumbEntries || row.mappedCode !== undefined || row.thumb
                    || !(row.starts instanceof Uint8Array) || !(row.thumbStarts instanceof Uint8Array)
                    || row.thumbStarts.length !== 2 * row.starts.length)) throw Error('Invalid static Thumb index');
                if (row.mappedCode !== undefined) {
                    const code = row.mappedCode;
                    if (!direct || !boundaries || row.words !== undefined || row.sources !== undefined
                        || (row.exits !== undefined && !exits.length) || row.starts !== undefined || !code || !integer(code.bytes)
                        || typeof code.sha256 !== 'string' || !/^[a-f0-9]{64}$/.test(code.sha256))
                        throw Error('Invalid mapped ARM loop');
                    const extra = code.extra === undefined ? [] : code.extra, spans = [];
                    if (!Array.isArray(extra) || extra.length > 31) throw Error('Invalid mapped dependencies');
                    for (const span of extra) {
                        if (!span || !integer(span.pc) || !integer(span.bytes)) throw Error('Invalid mapped span');
                        spans.push(span.pc, span.bytes);
                    }
                    const digest = Uint8Array.from(code.sha256.match(/../g), pair => parseInt(pair, 16));
                    if (!Module['_eka2l1_semantic_bind_mapped'](row.asid, row.pc, code.bytes,
                        put(Array.from(new Uint32Array(digest.buffer))), index, diagnostics, spans.length ? put(spans) : 0, extra.length,
                        exitPointer, exits.length, row.thumb ? 1 : 0))
                        throw Error('Mapped ARM registration refused');
                    continue;
                }
                if (!Array.isArray(row.sources) || !row.sources.length || row.sources.length > 64) throw Error('Invalid semantic entry');
                const words = put(row.words), spans = [];
                for (const source of row.sources) {
                    if (!source || !integer(source.pc) || source.pc & 3 || !Array.isArray(source.words) || source.words.length > 4096)
                        throw Error('Invalid semantic source span');
                    spans.push(source.pc, put(source.words), source.words.length);
                }
                const sources = put(spans);
                if (direct) {
                    let pointer = 0, extent = 0;
                    if (row.starts !== undefined) {
                        if (!(row.starts instanceof Uint8Array) || !row.starts.length || row.starts.length > (mixed ? 262144 : 131072))
                            throw Error('Invalid static ARM index');
                        extent = row.starts.length;
                        pointer = Module['_malloc'](mixed ? extent * 3 : extent);
                        if (!pointer) throw Error('Static ARM index allocation');
                        allocations.push(pointer);
                        HEAPU8.set(row.starts, pointer);
                        if (mixed) HEAPU8.set(row.thumbStarts, pointer + extent);
                    }
                    if (!Module['_eka2l1_semantic_bind'](row.asid, row.pc, words, row.words.length, index,
                        sources, row.sources.length, diagnostics, exitPointer, exits.length,
                        row.thumb === true ? 1 : 0, pointer, extent, mixed ? pointer + extent : 0)) throw Error('Direct semantic registration refused');
                } else if (row.starts !== undefined || !Module['_eka2l1_semantic_register'](row.asid, row.pc, words, row.words.length, index,
                    sources, row.sources.length, diagnostics, row.originalFallback === true ? 1 : 0,
                    exitPointer, exits.length, row.thumb === true ? 1 : 0))
                    throw Error('Original semantic registration refused');
            }
            Module['__semanticCalls'] = diagnostics ? 0 : null;
            Module['__semanticInstructions'] = diagnostics ? 0 : null;
            Module['__semanticFunctions'] = Object.freeze(functions);
            Module['__semanticBindings'] = diagnostics ? product.stats : null;
            Module['__semanticError'] = null;
            return functions.length;
        } finally { for (const pointer of allocations) Module['_free'](pointer); }
    } catch (error) { delete Module['__semanticFunctions']; Module['__semanticBindings'] = null; Module['__semanticCalls'] = Module['__semanticInstructions'] = null; Module['__semanticError'] = String(error); return -1; }
});
extern "C" {
EMSCRIPTEN_KEEPALIVE double eka2l1_semantic_authentications() { return eka2l1::arm::semantic_js::authentications(); }
EMSCRIPTEN_KEEPALIVE double eka2l1_semantic_resolutions() { return eka2l1::arm::semantic_js::resolutions(); }
EMSCRIPTEN_KEEPALIVE double eka2l1_semantic_resolved_pages() { return eka2l1::arm::semantic_js::resolved_pages(); }
#if defined(EKA2L1_DIRECT_SEMANTICS)
int eka2l1_semantic_configure(int diagnostics) {
    constexpr int direct = 1;
#else
EMSCRIPTEN_KEEPALIVE int eka2l1_semantic_configure(int diagnostics) {
    constexpr int direct = 0;
#endif
    eka2l1::arm::semantic_js::reset();
#if !defined(EKA2L1_DIRECT_SEMANTICS)
    eka2l1::arm::counted_js::clear_semantics();
#endif
    const unsigned layout[]{sizeof(ARMul_State), offsetof(ARMul_State, Reg), offsetof(ARMul_State, Cpsr),
        offsetof(ARMul_State, NFlag), offsetof(ARMul_State, ZFlag), offsetof(ARMul_State, CFlag),
        offsetof(ARMul_State, VFlag), offsetof(ARMul_State, TFlag)};
    const auto result = semantic_setup(layout, 8, diagnostics, offsetof(ARMul_State, shifter_carry_out),
        eka2l1::arm::semantic_js::entry_limit, eka2l1::arm::semantic_js::exit_limit, direct);
    if (result <= 0) {
        eka2l1::arm::semantic_js::reset();
#if !defined(EKA2L1_DIRECT_SEMANTICS)
        eka2l1::arm::counted_js::clear_semantics();
#endif
    }
    return result;
}
}
