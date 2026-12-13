/*
 * Copyright (c) 2021 EKA2L1 Team
 * 
 * This file is part of EKA2L1 project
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

#if defined(EKA2L1_DIRECT_SEMANTICS)
#include <cpu/aot/semantic_js.h>
#endif
#include <cpu/dyncom/arm_dyncom.h>
#include <cpu/dyncom/arm_dyncom_interpreter.h>
#include <cpu/dyncom/arm_dyncom_trans.h>

#include <common/log.h>
#include <common/performance.h>
#include <cpu/aot/aot_runtime.h>
#include <cpu/aot/watchdog.h>
#if defined(EKA2L1_COOPERATIVE_JS) && defined(EKA2L1_COUNTED_JS)
#include <cpu/aot/counted_js.h>
#endif


#if defined(EKA2L1_COOPERATIVE_JS) && defined(EKA2L1_WORD_INCREMENT_JS)
#include <cpu/aot/word_increment.h>
#endif

namespace eka2l1::arm {
    dyncom_core::dyncom_core(arm::exclusive_monitor *monitor, const std::size_t page_bits)
        : monitor_(monitor)
        , state_(nullptr)
        , ticks_executed_(0)
        , mem_cache_(page_bits) {
        state_ = std::make_unique<ARMul_State>(this, USER32MODE);
        // Cache the data TLB on the state so the inline memory accessors can hit
        // it without needing the full dyncom_core definition in armstate.h.
        state_->mem_cache_ = &mem_cache_;
    }

    dyncom_core::~dyncom_core() {
#if defined(EKA2L1_DIRECT_SEMANTICS)
        semantic_js::forget(state_.get());
#endif
#if defined(EKA2L1_COOPERATIVE_JS) && defined(EKA2L1_WORD_INCREMENT_JS)
        word_increment::forget(state_.get());
#endif
#if defined(EKA2L1_COOPERATIVE_JS) && defined(EKA2L1_COUNTED_JS)
        counted_js::forget(state_.get());
#endif
    }

#if defined(EKA2L1_COOPERATIVE_JS)
    dyncom_core::interpreter_cache_info dyncom_core::interpreter_cache_stats() const {
        return { state_->trans_cache_buf ? std::size_t(TRANS_CACHE_SIZE) : 0, state_->trans_cache_buf_top,
            state_->instruction_cache.size(), state_->instruction_cache.bucket_count() };
    }
#endif

    void dyncom_core::run(const std::uint32_t instruction_count) {
#ifdef __EMSCRIPTEN__
        guest_code_dispatched = false;
#endif
#if !defined(EKA2L1_COOPERATIVE_JS)
        aot::prepare_compiled_code(*this);
#endif
        publish_memory_view();
        ticks_executed_ = 0;
#if defined(__EMSCRIPTEN__) && !defined(EKA2L1_COOPERATIVE_JS)
        state_->NumInstrsToExecute = UINT32_MAX;
#else
        state_->NumInstrsToExecute = instruction_count;
#endif

#if defined(__EMSCRIPTEN__) && !defined(EKA2L1_COOPERATIVE_JS)
        guest_code_dispatched = aot::run_compiled_cpu(state_.get());
#else
        InterpreterMainLoop(state_.get(), ticks_executed_);
#ifdef __EMSCRIPTEN__
        guest_code_dispatched = ticks_executed_ != 0;
#endif
#endif
    }

    void dyncom_core::stop() {
        state_->NumInstrsToExecute = 0;
    }

    void dyncom_core::step() {
        publish_memory_view();
        ticks_executed_ = 0;
        state_->NumInstrsToExecute = 1;
#if defined(__EMSCRIPTEN__) && !defined(EKA2L1_COOPERATIVE_JS)
        aot::run_compiled_step(state_.get());
        guest_code_dispatched = true;
#else
        InterpreterMainLoop(state_.get(), ticks_executed_);
#endif
    }

#ifndef __EMSCRIPTEN__
    void dyncom_core::interpret_step_for_test() {
        publish_memory_view();
        ticks_executed_ = 0;
        state_->NumInstrsToExecute = 1;
        InterpreterMainLoop(state_.get(), ticks_executed_);
    }
#endif

    std::uint32_t dyncom_core::get_reg(size_t idx) {
        return state_->Reg[idx];
    }

    std::uint32_t dyncom_core::get_sp() {
        return state_->Reg[13];
    }

    uint32_t dyncom_core::get_pc() {
        return state_->Reg[15];
    }

    uint32_t dyncom_core::get_vfp(size_t idx) {
        return state_->ExtReg[idx];
    }

    void dyncom_core::set_reg(size_t idx, uint32_t val) {
        state_->Reg[idx] = val;
    }

    void dyncom_core::set_pc(uint32_t val) {
        state_->Reg[15] = val;
    }

    void dyncom_core::set_sp(uint32_t val) {
        state_->Reg[13] = val;
    }

    void dyncom_core::set_lr(uint32_t val) {
        state_->Reg[14] = val;
    }

    void dyncom_core::set_vfp(size_t idx, uint32_t val) {
        state_->ExtReg[idx] = val;
    }

    uint32_t dyncom_core::get_cpsr() {
        return state_->Cpsr;
    }

    uint32_t dyncom_core::get_fpscr() {
        return state_->VFP[1];
    }

    uint32_t dyncom_core::get_lr() {
        return state_->Reg[14];
    }

    void dyncom_core::set_cpsr(uint32_t val) {
        state_->Cpsr = val;
    }

    void dyncom_core::set_fpscr(uint32_t val) {
        state_->VFP[1] = val;
    }

    bool dyncom_core::is_thumb_mode() {
        return get_cpsr() & 0x20;
    }

    void dyncom_core::save_context(thread_context &ctx) {
        ctx.cpsr = state_->Cpsr;

        ctx.cpu_registers = state_->Reg;
        ctx.fpu_registers = state_->ExtReg;

        ctx.fpscr = state_->VFP[1];
        ctx.uprw = state_->CP15[CP15_THREAD_UPRW];
    }

    void dyncom_core::load_context(const thread_context &ctx) {
        if (common::performance::counting()) ++common::performance::context_loads;
        // When the scheduler drives asids (primary core), translated blocks are
        // tagged per address space and stay valid across thread/process switches,
        // so there is no need to wipe the cache here. Only the fallback-embedded
        // interpreter, which never receives an asid, still clears eagerly.
        if (!asid_instruction_cache_) {
            clear_instruction_cache();
        }

        state_->Reg = ctx.cpu_registers;
        state_->ExtReg = ctx.fpu_registers;

        set_cpsr(ctx.cpsr);
        state_->CP15[CP15_THREAD_UPRW] = ctx.uprw;

        state_->VFP[1] = ctx.fpscr;
    }

    void dyncom_core::reuse_context(const thread_context &saved) {
        // Embedded interpreters still require load_context's cache invalidation.
        if (!asid_instruction_cache_) load_context(saved);
    }

    void dyncom_core::set_tlb_page(address vaddr, std::uint8_t *ptr, prot protection) {
        mem_cache_.add(vaddr, ptr, protection);
    }

    void dyncom_core::dirty_tlb_page(address addr) {
        mem_cache_.make_dirty(addr);
        aot::invalidate_ram_code(addr & ~mem_cache_.page_mask, mem_cache_.page_mask + 1);
    }

    void dyncom_core::flush_tlb() {
        mem_cache_.flush();
    }

    void dyncom_core::clear_instruction_cache() {
        if (common::performance::counting()) ++common::performance::cache_clears;
        state_->instruction_cache.clear();
        state_->trans_cache_buf_top = 0;
        state_->flush_block_l1_cache();
    }

    void dyncom_core::imb_range(address addr, std::size_t size) {
        if (common::performance::counting()) ++common::performance::imb_calls;
        aot::invalidate_ram_code(addr, size);
        clear_instruction_cache();
    }

    void dyncom_core::set_asid(const std::uint32_t asid) {
        state_->instruction_cache_asid = asid;
#ifdef EKA2L1_MEMORY_ACCESS_PROFILE
        aot::memory_access_profile::active_row = reinterpret_cast<std::uintptr_t>(
            aot::memory_access_profile::counters[asid < aot::memory_access_profile::spaces ? asid : 0]);
#endif
        asid_instruction_cache_ = true;
    }

    std::uint32_t dyncom_core::get_num_instruction_executed() {
        return ticks_executed_;
    }
}
