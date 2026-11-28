/* Kotl EV9 architecture, revision 2026-11-28.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include "cpu.h"
#include "kotl-ev9.h"
#include "exec/cpu-common.h"
#include "exec/cpu-interrupt.h"
#include "exec/cputlb.h"
#include "exec/tb-flush.h"
#include "exec/helper-proto.h"
#include "exec/page-protection.h"
#include "exec/target_page.h"
#include "qemu/host-utils.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/atomic.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "accel/tcg/cpu-ldst.h"

static void ev9_flags(CPUAlphaState *env)
{
    env->flags = (env->ev9_pr[EV9_PSTATUS] & 0x18) ? ENV_FLAG_FEN : 0;
    if (env->ev9_level == 0) env->flags |= ENV_FLAG_PS_USER;
    if (env->ev9_level == 3) env->flags |= ENV_FLAG_PAL_MODE;
}
static uint64_t ticks(void)
{
    return muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), EV9_TIMER_HZ, NANOSECONDS_PER_SECOND);
}
static int fault(int need, bool access)
{
    return (need & PAGE_EXEC) ? (access ? 2 : 3) :
           (need & PAGE_WRITE) ? (access ? 6 : 7) : (access ? 4 : 5);
}
/* Every matching PMA is restrictive. Check whole spans, not just the first byte. */
static int pma(CPUAlphaState *env, uint64_t pa, uint64_t size, unsigned level,
               int *prot, bool *atomic)
{
    bool match = false;
    uint64_t end;
    int allow = PAGE_READ | PAGE_WRITE | PAGE_EXEC;
    bool atom = true;
    if (!size || pa > EV9_PA_MASK || size - 1 > EV9_PA_MASK - pa) return 0;
    end = pa + size;
    for (unsigned i = EV9_FPMA0; i <= EV9_FPMA15; i++) {
        uint64_t d = env->ev9_pr[i], base = d & EV9_PMA_BASE;
        unsigned shift = d & 63;
        if (!(d & EV9_PMA_VALID)) continue;
        uint64_t limit = base + (1ULL << shift);
        if (pa >= limit || end <= base) continue;
        /* Crossing an attribute boundary is re-evaluated by the caller/page split. */
        if (pa < base || end > limit) return 0;
        match = true;
        if (!(d & (level == 3 ? EV9_PMA_F : level == 1 ? EV9_PMA_K : EV9_PMA_U))) allow = 0;
        if (!(d & EV9_PMA_R)) allow &= ~PAGE_READ;
        if (!(d & EV9_PMA_W)) allow &= ~PAGE_WRITE;
        if (!(d & EV9_PMA_X)) allow &= ~PAGE_EXEC;
        atom &= (d & (EV9_PMA_CACHE | EV9_PMA_ATOMIC | EV9_PMA_DEVICE)) ==
                (EV9_PMA_CACHE | EV9_PMA_ATOMIC);
    }
    *prot &= allow;
    if (atomic) *atomic = atom && match;
    return match;
}
static uint64_t descriptor(uint64_t base, unsigned shift, uint64_t flags)
{
    return base | shift | flags | EV9_PMA_VALID;
}
void ev9_init_pma(AlphaCPU *cpu, uint64_t ram_size)
{
    CPUAlphaState *env = &cpu->env;
    uint64_t rw = EV9_PMA_F | EV9_PMA_R | EV9_PMA_W;
    uint64_t ram = rw | EV9_PMA_X | EV9_PMA_CACHE | EV9_PMA_ATOMIC;
    env->ev9_pr[EV9_FPMA0 + 0] = descriptor(0, 24, EV9_PMA_F | EV9_PMA_R | EV9_PMA_X | EV9_PMA_CACHE);
    env->ev9_pr[EV9_FPMA0 + 1] = descriptor(0x01000000, 21, ram);
    env->ev9_pr[EV9_FPMA0 + 2] = descriptor(0x02000000, 24, rw | EV9_PMA_DEVICE);
    env->ev9_pr[EV9_FPMA0 + 3] = descriptor(0x03000000, 24, rw | EV9_PMA_DEVICE);
    env->ev9_pr[EV9_FPMA0 + 4] = descriptor(0x04000000, 24, rw | EV9_PMA_DEVICE);
    for (unsigned i = 0; i < 5; i++)
        env->ev9_pr[EV9_FPMA0 + 5 + i] = descriptor(0x10000000ULL * (i + 1), 28, rw | EV9_PMA_DEVICE);
    env->ev9_pr[EV9_FPMA0 + 10] = descriptor(0x80000000, 31, rw | EV9_PMA_DEVICE);
    env->ev9_pr[EV9_FPMA0 + 11] = descriptor(0x100000000ULL, 64 - clz64(ram_size - 1), ram);
    env->ev9_pr[EV9_FPMA0 + 12] = descriptor(0x10000000000ULL, 40, rw | EV9_PMA_DEVICE);
}
void ev9_reset_cpu(AlphaCPU *cpu, uint64_t entry, uint64_t dtb)
{
    CPUState *cs = CPU(cpu);
    CPUAlphaState *env = &cpu->env;
    memset(env->ir, 0, sizeof(env->ir));
    memset(env->fir, 0, sizeof(env->fir));
    memset(env->ev9_pr, 0, sizeof(env->ev9_pr));
    env->ev9_level = 3;
    env->ev9_priv_fault = false;
    env->ev9_instret = 0;
    env->ev9_pr[EV9_FCAP] = EV9_NATIVE_FEATURES | (1ULL << 33);
    env->ev9_pr[EV9_FPARTID] = env->ev9_part;
    env->ev9_pr[EV9_FWALK] = 1;
    env->pc = entry;
    /* Provisional firmware reset binding; PAL reset uses the separate PPI ABI. */
    env->ir[16] = cs->cpu_index;
    env->ir[17] = dtb;
    env->lock_addr = -1;
    env->unique = 0;
    env->pcc_ofs = 0;
    env->error_code = 0;
    cs->exception_index = -1;
    cpu_alpha_store_fpcr(env, 0);
    env->trap_arg0 = env->trap_arg1 = env->trap_arg2 = 0;
    cs->halted = cs->cpu_index != 0;
    ev9_flags(env);
    tlb_flush(cs);
    tb_flush(cs);
}
void ev9_start_hart(AlphaCPU *cpu, CPUAlphaState *caller)
{
    CPUAlphaState *env = &cpu->env;
    if (!caller->ev9_pr[EV9_FMODEL]) return;
    for (unsigned i = EV9_FPMA0; i <= EV9_FPMA15; i++) env->ev9_pr[i] = caller->ev9_pr[i];
    for (unsigned i = EV9_FMODEL; i <= EV9_FFASTPAL; i++) env->ev9_pr[i] = caller->ev9_pr[i];
    env->ev9_pr[EV9_FWALK] = caller->ev9_pr[EV9_FWALK];
    memset(env->ir, 0, sizeof(env->ir));
    env->ir[16] = env->ev9_pr[EV9_FPALINFO];
    env->ir[17] = env_cpu(env)->cpu_index;
    env->ir[18] = 1;
    env->pc = env->ev9_pr[EV9_FPALBASE];
}
static G_NORETURN void raise_illegal(CPUAlphaState *env, uintptr_t retaddr)
{
    env->ev9_priv_fault = true;
    dynamic_excp(env, retaddr, EXCP_OPCDEC, 0);
}
#define illegal(env) raise_illegal(env, GETPC())
static bool implemented(unsigned reg)
{
    return reg <= EV9_PCOUNTEREN || (reg >= EV9_PTIME && reg <= EV9_PINSTRET) ||
           (reg >= EV9_PTLBIVA && reg <= EV9_PTLBIALL) ||
           (reg >= EV9_FSTATUS && reg <= EV9_FPMA15) || reg == EV9_FWALK ||
           (reg >= EV9_FSCRATCH0 && reg <= EV9_FSCRATCH7);
}
uint64_t HELPER(ev9_read)(CPUAlphaState *env, uint32_t reg)
{
    if (env->ev9_level != 3 || !implemented(reg)) illegal(env);
    switch (reg) {
    case EV9_PHARTID: return env_cpu(env)->cpu_index;
    case EV9_PUNIQUE: return env->unique;
    case EV9_PTIME: return ticks();
    case EV9_PCYCLE: return muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), env->ev9_part == 1 ? 100000000 : 2500000000ULL, NANOSECONDS_PER_SECOND);
    case EV9_PINSTRET: return env->ev9_instret;
    case EV9_FEDELEG: case EV9_FIDELEG: return 0;
    case EV9_FSCRATCH: return env->ev9_pr[EV9_FSCRATCH0];
    case EV9_PTLBIVA: case EV9_PTLBIASN: case EV9_PTLBIALL: return 0;
    default: return env->ev9_pr[reg];
    }
}
/* Active PAL code must stay F-only, RX and not W even if a PMA is reprogrammed. */
static bool pal_protected(CPUAlphaState *env)
{
    uint64_t base = env->ev9_pr[EV9_FPALBASE], size = env->ev9_pr[EV9_FPALSIZE];
    if (!size || size > 4 * 1024 * 1024 || (base & 0xffff) || (size & 0xffff) ||
        base > EV9_PA_MASK || size - 1 > EV9_PA_MASK - base) return false;
    for (uint64_t off = 0; off < size; off += 65536) {
        int f = 7, k = 7, u = 7;
        if (!pma(env, base + off, 65536, 3, &f, NULL) || (f & 7) != 5) return false;
        pma(env, base + off, 65536, 1, &k, NULL);
        pma(env, base + off, 65536, 0, &u, NULL);
        if (k || u) return false;
    }
    return true;
}
void HELPER(ev9_write)(CPUAlphaState *env, uint32_t reg, uint64_t value)
{
    if (env->ev9_level != 3 || !implemented(reg)) illegal(env);
    switch (reg) {
    case EV9_PHARTID: case EV9_PTIME: case EV9_PCYCLE: case EV9_PINSTRET:
    case EV9_FCAP: case EV9_FPARTID: case EV9_FPALID: case EV9_FPALSIZE: illegal(env);
    case EV9_FEDELEG: case EV9_FIDELEG:
        if (value) illegal(env);
        return;
    case EV9_FSCRATCH: reg = EV9_FSCRATCH0; break;
    case EV9_PSTATUS:
        if (value & ~0x7fULL) illegal(env);
        break;
    case EV9_FSTATUS:
        if ((value & ~0x301ULL) || EV9_RETURN_LEVEL(value) == 2) illegal(env);
        break;
    case EV9_PIE:
        if (value & ~31ULL) illegal(env);
        break;
    case EV9_PIP: {
        BQL_LOCK_GUARD();
        /* Wired pending bits are read-only; software pending is writable. */
        env->ev9_pr[reg] = (env->ev9_pr[reg] & ~1ULL) | (value & 1);
        if (value & 1) cpu_interrupt(env_cpu(env), CPU_INTERRUPT_SMP);
        else cpu_reset_interrupt(env_cpu(env), CPU_INTERRUPT_SMP);
        return;
    }
    case EV9_PCOUNTEREN:
        if (value & ~7ULL) illegal(env);
        break;
    case EV9_PPTBRU: case EV9_PPTBRK: {
        unsigned g = value & 3;
        uint64_t mask = (g == 1 || (g == 2 && (value & 4))) ? 4095 : g == 2 ? 8191 : 16383;
        if ((value & ~((EV9_PA_MASK & ~4095ULL) | 7ULL)) || g == 3 ||
            ((value & 4) && g != 2) || (value & mask & ~7ULL)) illegal(env);
        break;
    }
    case EV9_PASN:
        if (value > 65535) illegal(env);
        break;
    case EV9_FFASTPAL:
        if (value & ~1ULL) illegal(env);
        break;
    case EV9_FWALK:
        /* Software refill is deliberately not advertised by this implementation. */
        if (value != 1) illegal(env);
        break;
    case EV9_FPALBASE:
        if (env->ev9_pr[EV9_FMODEL] || value > EV9_PA_MASK || (value & 0xffff)) illegal(env);
        /* Derive the read-only size from the explicit F-only RX PAL PMA. */
        env->ev9_pr[EV9_FPALSIZE] = 0;
        for (unsigned i=EV9_FPMA0;i<=EV9_FPMA15;i++) {
            uint64_t d=env->ev9_pr[i];unsigned shift=d&63;
            if ((d&EV9_PMA_BASE)==value && (d&(EV9_PMA_VALID|EV9_PMA_F|EV9_PMA_R|EV9_PMA_X|EV9_PMA_W|EV9_PMA_K|EV9_PMA_U))==
                (EV9_PMA_VALID|EV9_PMA_F|EV9_PMA_R|EV9_PMA_X) && shift>=16 && shift<=22)
                env->ev9_pr[EV9_FPALSIZE]=1ULL<<shift;
        }
        break;
    case EV9_FPALINFO:
        if (env->ev9_pr[EV9_FMODEL] || value > EV9_PA_MASK || (value & 63)) illegal(env);
        break;
    case EV9_FMODEL:
        if (env->ev9_pr[reg] || (value != 1 && value != 2) || !pal_protected(env)) illegal(env);
        break;
    case EV9_FVEC:
        if ((value & 3) || value > EV9_PA_MASK) illegal(env);
        break;
    case EV9_PTLBIVA:
        /* QEMU caches 4 KB pieces; invalidate every piece of the selected granule. */
        for (unsigned i = 0; i < 4; i++) tlb_flush_page(env_cpu(env), (value & ~16383ULL) + i * 4096);
        return;
    case EV9_PTLBIASN: case EV9_PTLBIALL:
        tlb_flush(env_cpu(env));
        return;
    default:
        if (reg >= EV9_FPMA0 && reg <= EV9_FPMA15) {
            unsigned shift = value & 63;
            if ((value & ~0x00000fffffffffffULL) ||
                ((value & EV9_PMA_VALID) && (shift < 16 || shift > 44 ||
                 (value & EV9_PMA_BASE) + (1ULL << shift) - 1 > EV9_PA_MASK))) illegal(env);
            /* Validate a snapshot before publishing, including on MTTCG.
             * No exception may escape while this helper holds the BQL. */
            if (env->ev9_pr[EV9_FMODEL]) {
                CPUAlphaState trial = *env;
                trial.ev9_pr[reg] = value;
                if (!pal_protected(&trial)) illegal(env);
            }
            {
                BQL_LOCK_GUARD();
                env->ev9_pr[reg] = value;
                if (env->ev9_pma_changed) env->ev9_pma_changed(env->ev9_pma_opaque);
            }
            tlb_flush(env_cpu(env));
            return;
        }
        break;
    }
    env->ev9_pr[reg] = value;
    if (reg == EV9_FMODEL) env->ev9_pr[EV9_FPALID] = env->ev9_pr[EV9_FPALINFO] ? env->ev9_pr[EV9_FPALINFO] + 0x180 : 0;
    if (reg == EV9_FMODEL && value == 2) env->ev9_pr[EV9_FFASTPAL] = 1;
    if (reg == EV9_PUNIQUE) env->unique = value;
    ev9_flags(env);
    tlb_flush(env_cpu(env));
    if (reg == EV9_FFASTPAL || reg == EV9_FMODEL) tb_flush(env_cpu(env));
}
void HELPER(ev9_eret)(CPUAlphaState *env)
{
    uint64_t saved = env->ev9_pr[EV9_FSTATUS], pc = env->ev9_pr[EV9_FEPC];
    unsigned level = EV9_RETURN_LEVEL(saved);
    bool legacy = env->ev9_pr[EV9_FMODEL] == 2;
    unsigned sign = legacy ? 42 : 47;
    if (env->ev9_level != 3 || level == 2 || (saved & ~0x301ULL) || (pc & 3) ||
        (level == 3 ? pc > EV9_PA_MASK : (int64_t)pc >> sign != (int64_t)pc >> 63)) illegal(env);
    env->ev9_level = level;
    env->pc = pc;
    if (level == 1) env->ev9_pr[EV9_PSTATUS] = (env->ev9_pr[EV9_PSTATUS] & ~1ULL) | (saved & 1);
    env->lock_addr = -1;
    ev9_flags(env);
    tlb_flush(env_cpu(env));
}
void ev9_interrupt(CPUState *cs)
{
    CPUAlphaState *env = cpu_env(cs);
    int exception = cs->exception_index;
    uint64_t cause, value = env->error_code, vector = 0x300;
    bool priv = env->ev9_priv_fault;
    env->ev9_priv_fault = false;
    qemu_log_mask(CPU_LOG_INT,"EV9 exception=%d pc=%" PRIx64 " error=%" PRIx64 " level=%u\n",exception,env->pc,(uint64_t)env->error_code,env->ev9_level);
    switch (exception) {
    case EXCP_CALL_PAL:
        env->ev9_instret++;
        cause = 11;
        vector = value < 0x40 ? 0x2000 + 64 * value : 0x3000 + 64 * (value - 0x80);
        break;
    case EXCP_MMFAULT: cause = env->trap_arg1; value = env->trap_arg0; break;
    case EXCP_UNALIGN: cause = 8; value = env->trap_arg0; break;
    case EXCP_FEN: cause = 1; break;
    case EXCP_ARITH: cause = 9; value = env->trap_arg0; break;
    case EXCP_DEV_INTERRUPT:
        cause = (1ULL << 63) | env->error_code; vector = 0x200; break;
    case EXCP_MCHK:
        cause = (1ULL << 63) | 5; vector = 0x100; break;
    default:
        cause = 0;
        if (!priv) vector = 0x400;
        break;
    }
    if (!value && (cause == 0 || cause == 1)) {
        uint64_t pa; int prot;
        if (ev9_translate(env, env->pc, PAGE_EXEC, &pa, &prot) < 0)
            value = address_space_ldl(cs->as, pa, MEMTXATTRS_UNSPECIFIED, NULL);
    }
    env->ev9_pr[EV9_FEPC] = env->pc;
    env->ev9_pr[EV9_FCAUSE] = cause;
    env->ev9_pr[EV9_FTVAL] = value;
    env->ev9_pr[EV9_FSTATUS] = (uint64_t)env->ev9_level << 8 |
        (env->ev9_level == 1 ? env->ev9_pr[EV9_PSTATUS] & 1 : 0);
    env->ev9_level = 3;
    env->pc = env->ev9_pr[EV9_FMODEL] ? env->ev9_pr[EV9_FPALBASE] + vector : env->ev9_pr[EV9_FVEC];
    env->lock_addr = -1;
    cs->exception_index = -1;
    ev9_flags(env);
    tlb_flush(cs);
}
bool ev9_exec_interrupt(CPUState *cs, int request)
{
    CPUAlphaState *env = cpu_env(cs);
    uint64_t pending = env->ev9_pr[EV9_PIP];
    if (request & CPU_INTERRUPT_HARD) pending |= 4;
    else pending &= ~4ULL;
    if(request&CPU_INTERRUPT_TIMER)pending|=2;else pending&=~2ULL;
    if(request&CPU_INTERRUPT_SMP)pending|=1;else pending&=~1ULL;
    env->ev9_pr[EV9_PIP]=pending;
    if (env->ev9_level == 3 || (env->ev9_level == 1 && !(env->ev9_pr[EV9_PSTATUS] & 1))) return false;
    pending &= env->ev9_pr[EV9_PIE];
    if (!pending) return false;
    cs->exception_index = EXCP_DEV_INTERRUPT;
    env->error_code = ctz64(pending);
    ev9_interrupt(cs);
    return true;
}
/* PTE A/D updates are atomic and reject device/ROM page tables. A changed PTE
 * restarts the walk instead of overwriting concurrent software edits. */
bool ev9_update_pte(CPUAlphaState *env, uint64_t addr, uint64_t old, uint64_t next)
{
    hwaddr len = 8, off = addr;
    int prot = 7; bool atomic;
    if (!pma(env, addr, 8, 3, &prot, &atomic) || !atomic || !(prot & PAGE_WRITE)) return false;
    MemoryRegion *mr = address_space_translate(env_cpu(env)->as, addr, &off, &len, true, MEMTXATTRS_UNSPECIFIED);
    if (!memory_region_is_ram(mr) || memory_region_is_rom(mr) || len < 8) return false;
    uint64_t *host = (void *)((uint8_t *)memory_region_get_ram_ptr(mr) + off);
    return qatomic_cmpxchg(host, cpu_to_le64(old), cpu_to_le64(next)) == cpu_to_le64(old);
}
static int translate_attributes(CPUAlphaState *env, uint64_t va, int need, unsigned level, uint64_t *pa, int *prot, bool *cacheable)
{
    if (cacheable) *cacheable = true;
    int pf = fault(need, false), af = fault(need, true);
    uint64_t status = env->ev9_pr[EV9_PSTATUS];
    *prot = 7;
    if (level == 3) {
        *pa = va;
        if (!pma(env, va, 1, level, prot, NULL) || (*prot & need) != need) return af;
        return -1;
    }
    uint64_t root = env->ev9_pr[(va & (1ULL << 47)) ? EV9_PPTBRK : EV9_PPTBRU];
    bool legacy = env->ev9_pr[EV9_FMODEL] == 2 || (root & 4);
    unsigned granule = legacy ? 13 : (root & 3) == 1 ? 12 : (root & 3) == 2 ? 13 : 14;
    unsigned bits = legacy || granule == 13 ? 10 : granule == 12 ? 9 : 11;
    unsigned levels = legacy || granule == 14 ? 3 : 4;
    unsigned sign = legacy ? 42 : 47;
    if ((int64_t)va >> sign != (int64_t)va >> 63) return need & PAGE_EXEC ? af : pf;
    uint64_t table = root & EV9_PA_MASK & ~4095ULL;
    for (unsigned retry = 0; retry < 32; retry++) {
        uint64_t current = table;
        bool again = false;
        for (int l = levels - 1; l >= 0; l--) {
            unsigned shift = granule + l * bits;
            unsigned width = l == levels - 1 ? (legacy ? 9 : 47 - shift) : bits;
            uint64_t slot = current + ((va >> shift) & ((1ULL << width) - 1)) * 8;
            int p = 7; MemTxResult result;
            if (!pma(env, slot, 8, 3, &p, NULL) || !(p & PAGE_READ)) return pf;
            uint64_t entry = address_space_ldq(env_cpu(env)->as, slot, MEMTXATTRS_UNSPECIFIED, &result);
            if (result != MEMTX_OK || !(entry & 1)) return pf;
            uint64_t target;
            if (legacy) {
                if (entry & 0x80) return pf;
                target = (entry >> 32) << 13;
                if (target > EV9_PA_MASK) return pf;
                unsigned read = l || level ? 8 : 9, write = level ? 12 : 13;
                if (!(entry & (1ULL << read))) return pf;
                if (l) { current = target; continue; }
                *prot = PAGE_READ | PAGE_EXEC;
                if (entry & (1ULL << write)) *prot |= PAGE_WRITE;
                if (entry & 2) *prot &= ~PAGE_READ;
                if (entry & 4) *prot &= ~PAGE_WRITE;
                if (entry & 8) *prot &= ~PAGE_EXEC;
            } else {
                if ((entry & ~((EV9_PA_MASK & ~4095ULL) | 0xfffULL | (1ULL << 63))) ||
                    ((entry & 4) && !(entry & 2))) return pf;
                target = entry & EV9_PA_MASK & ~4095ULL;
                if (target & ((1ULL << granule) - 1)) return pf;
                if (!(entry & 14)) { if (!l) return pf; current = target; continue; }
                if (target & ((1ULL << shift) - 1)) return pf;
                if (cacheable) *cacheable = !(entry & 0x300);
                *prot = ((entry & 2) ? PAGE_READ : 0) | ((entry & 4) ? PAGE_WRITE : 0) | ((entry & 8) ? PAGE_EXEC : 0);
                if ((status & 64) && (entry & 8)) *prot |= PAGE_READ;
                if (!level && !(entry & 16)) return pf;
                if (level == 1 && (entry & 16)) {
                    *prot &= ~PAGE_EXEC;
                    if (!(status & 32)) *prot &= ~(PAGE_READ | PAGE_WRITE);
                }
                if ((*prot & need) != need) return pf;
                uint64_t next = entry | 64 | ((need & PAGE_WRITE) ? 128 : 0);
                if (next != entry && !ev9_update_pte(env, slot, entry, next)) { again = true; break; }
                if (!(next & 128)) *prot &= ~PAGE_WRITE;
            }
            if ((*prot & need) != need) return pf;
            *pa = target | (va & ((1ULL << shift) - 1));
            if (!pma(env, *pa, 1, level, prot, NULL) || (*prot & need) != need) return af;
            return -1;
        }
        if (!again) return pf;
    }
    return pf;
}
int ev9_translate_level(CPUAlphaState *env, uint64_t va, int need, unsigned level, uint64_t *pa, int *prot)
{
    return translate_attributes(env, va, need, level, pa, prot, NULL);
}
int ev9_translate(CPUAlphaState *env, uint64_t va, int need, uint64_t *pa, int *prot)
{
    return ev9_translate_level(env, va, need, env->ev9_level, pa, prot);
}
void HELPER(ev9_amo_check)(CPUAlphaState *env, uint64_t va, uint32_t size)
{
    uint64_t pa; int prot; bool atomic = false, cacheable;
    if (va & (size - 1)) {
        env->trap_arg0 = va;
        dynamic_excp(env, GETPC(), EXCP_UNALIGN, 0);
    }
    int fail = translate_attributes(env, va, PAGE_READ | PAGE_WRITE, env->ev9_level, &pa, &prot, &cacheable);
    if (fail < 0) {
        prot = 7;
        pma(env, pa, size, env->ev9_level, &prot, &atomic);
        hwaddr off = pa, len = size;
        MemoryRegion *mr = address_space_translate(env_cpu(env)->as, pa, &off, &len, true, MEMTXATTRS_UNSPECIFIED);
        if (!cacheable || !atomic || !memory_region_is_ram(mr) || memory_region_is_rom(mr) || len < size) fail = 6;
    }
    if (fail >= 0) {
        env->trap_arg0 = va; env->trap_arg1 = fail;
        dynamic_excp(env, GETPC(), EXCP_MMFAULT, 0);
    }
}
void HELPER(ev9_cache)(CPUAlphaState *env, uint64_t va, uint32_t op)
{
    uint64_t pa; int prot;
    int fail = ev9_translate(env, va, PAGE_WRITE, &pa, &prot);
    if (fail >= 0) {
        env->trap_arg0 = va; env->trap_arg1 = fail;
        dynamic_excp(env, GETPC(), EXCP_MMFAULT, 0);
    }
    if (op == 0x6c00) {
        va &= ~63ULL;
        for (unsigned i = 0; i < 64; i += 8) cpu_stq_data_ra(env, va + i, 0, GETPC());
    }
}
uint64_t HELPER(ev9_bitrev)(uint64_t value) { return revbit64(value); }
void HELPER(ev9_privilege)(CPUAlphaState *env, uint32_t insn)
{
    env->ev9_priv_fault = true;
    dynamic_excp(env, GETPC(), EXCP_OPCDEC, insn);
}
static bool pal_address(CPUAlphaState *env, uint64_t va, uint32_t mode, bool write, uint64_t *pa, uintptr_t retaddr)
{
    unsigned level = (mode & 8) ? EV9_RETURN_LEVEL(env->ev9_pr[EV9_FSTATUS]) : 3;
    int prot, fail = ev9_translate_level(env, va, write ? PAGE_WRITE : PAGE_READ, level, pa, &prot);
    if (fail >= 0) {
        env->trap_arg0 = va; env->trap_arg1 = fail;
        dynamic_excp(env, retaddr, EXCP_MMFAULT, 0);
    }
    return true;
}
uint64_t HELPER(ev9_pld)(CPUAlphaState *env, uint64_t va, uint32_t mode)
{
    if (env->ev9_level != 3) illegal(env);
    unsigned size = (mode & 1) ? 8 : 4;
    uint64_t pa[8], value = 0; MemTxResult result;
    bool contiguous = true;
    for (unsigned i = 0; i < size; i++) {
        pal_address(env, va + i, mode, false, &pa[i], GETPC());
        if (i && pa[i] != pa[0] + i) contiguous = false;
    }
    if (contiguous) {
        value = size == 8 ? address_space_ldq(env_cpu(env)->as,pa[0],MEMTXATTRS_UNSPECIFIED,&result) :
                            address_space_ldl(env_cpu(env)->as,pa[0],MEMTXATTRS_UNSPECIFIED,&result);
    } else for (unsigned i = 0; i < size; i++) {
        value |= (uint64_t)address_space_ldub(env_cpu(env)->as,pa[i],MEMTXATTRS_UNSPECIFIED,&result) << (8*i);
        if (result != MEMTX_OK) break;
    }
    if (result != MEMTX_OK) {
        env->trap_arg0=va;env->trap_arg1=4;
        dynamic_excp(env,GETPC(),EXCP_MMFAULT,0);
    }
    return size == 4 ? (int64_t)(int32_t)value : value;
}
void HELPER(ev9_pst)(CPUAlphaState *env, uint64_t va, uint64_t value, uint32_t mode)
{
    if (env->ev9_level != 3) illegal(env);
    unsigned size = (mode & 1) ? 8 : 4;
    uint64_t pa[8];MemTxResult result=MEMTX_OK;
    bool contiguous=true;
    for (unsigned i=0;i<size;i++) {
        pal_address(env,va+i,mode,true,&pa[i],GETPC());
        if(i && pa[i]!=pa[0]+i)contiguous=false;
    }
    if(contiguous) {
        if(size==8)address_space_stq(env_cpu(env)->as,pa[0],value,MEMTXATTRS_UNSPECIFIED,&result);
        else address_space_stl(env_cpu(env)->as,pa[0],value,MEMTXATTRS_UNSPECIFIED,&result);
    } else for(unsigned i=0;i<size;i++) {
        address_space_stb(env_cpu(env)->as,pa[i],value>>(8*i),MEMTXATTRS_UNSPECIFIED,&result);
        if(result!=MEMTX_OK)break;
    }
    if(result!=MEMTX_OK){env->trap_arg0=va;env->trap_arg1=6;dynamic_excp(env,GETPC(),EXCP_MMFAULT,0);}
}
