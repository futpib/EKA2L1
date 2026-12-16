// Optional DynCom benchmark hook for a verified S3E import table.
// Account for the guest LDR into the service and return through LR.
#include "s3e_layout.h"
#include <common/deterministic.h>
namespace {
    using GlWord = std::uint32_t;
    extern "C" unsigned fixed_command(GlWord, GlWord *, void *, void (*)(void *, GlWord, void *, GlWord),
        void (*)(void *, GlWord, GlWord), GlWord, uint64_t);
    static void gl_get_data(void *p, GlWord addr, void *out, GlWord length) {
        auto *cpu = static_cast<ARMul_State *>(p);
        auto *dst = static_cast<std::uint8_t *>(out);
        while (length && ((addr & 3) || length < 4)) {
            *dst++ = cpu->ReadMemory8(addr++);
            --length;
        }
        while (length >= 4) {
            auto x = cpu->ReadMemory32(addr);
            std::memcpy(dst, &x, 4);
            addr += 4;
            dst += 4;
            length -= 4;
        }
        while (length--)
            *dst++ = cpu->ReadMemory8(addr++);
    }
    static void gl_set_data(void *p, GlWord a, GlWord v) {
        auto *cpu = static_cast<ARMul_State *>(p);
        if (a & 3) {
            for (int i = 0; i < 4; i++)
                cpu->WriteMemory8(a + i, v >> (8 * i));
        } else
            cpu->WriteMemory32(a, v);
    }
    static inline GlWord call_gx(ARMul_State *cpu, uint64_t count) {
        const auto pc = cpu->Reg[15];
        if (cpu->TFlag || cpu->instruction_cache_asid != s3e::asid || count >= cpu->NumInstrsToExecute)
            return 0;
        auto *r = cpu->Reg.data();
        if (pc < s3e::first || pc > s3e::last || ((pc - s3e::first) & 7) || cpu->ReadMemory32(pc) != 0xe51ff004)
            return 0;
        const auto us = eka2l1::common::benchmark::virtual_us.load();
        const auto slots = eka2l1::common::benchmark::instructions.load();
        if (!fixed_command(pc, r, cpu, gl_get_data, gl_set_data, us, slots + count))
            return 0;
        cpu->TFlag = r[14] & 1;
        r[15] = r[14] & ~1u;
        return 1;
    }
}
