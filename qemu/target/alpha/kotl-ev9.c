/* Experimental Kotl EV9 native privilege/MMU draft 0.1.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "exec/cpu-interrupt.h"
#include "cpu.h"
#include "kotl-ev9.h"
#include "exec/helper-proto.h"
#include "exec/cputlb.h"
#include "exec/page-protection.h"
#include "exec/cpu-common.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "qemu/timer.h"
#include "qemu/log.h"

static void ev9_flags(CPUAlphaState *env)
{
    env->flags = ENV_FLAG_FEN;
    if (EV9_LEVEL(env->ev9_csr[EV9_CSR_STATUS]) == 0) {
        env->flags |= ENV_FLAG_PS_USER;
    }
}
void ev9_reset_cpu(AlphaCPU *cpu, uint64_t entry, uint64_t dtb)
{
    CPUState *cs = CPU(cpu);
    CPUAlphaState *env = &cpu->env;
    memset(env->ir, 0, sizeof(env->ir));
    memset(env->fir, 0, sizeof(env->fir));
    memset(env->ev9_csr, 0, sizeof(env->ev9_csr));
    env->ev9_csr[EV9_CSR_STATUS] = 3 << 8;
    env->pc = entry;
    env->ir[16] = cs->cpu_index;
    env->ir[17] = dtb;
    env->lock_addr = -1;
    env->unique = 0;
    env->error_code = 0;
    cs->exception_index = -1;
    cpu_alpha_store_fpcr(env, 0);
    env->trap_arg0 = env->trap_arg1 = env->trap_arg2 = 0;
    cs->halted = cs->cpu_index != 0;
    ev9_flags(env);
    tlb_flush(cs);
}
uint64_t HELPER(ev9_read)(CPUAlphaState *env, uint32_t csr)
{
    if (csr > EV9_CSR_FTVEC || (EV9_LEVEL(env->ev9_csr[0]) == 0 && csr != EV9_CSR_TIME)) {
        dynamic_excp(env, GETPC(), EXCP_OPCDEC, 0);
    }
    switch (csr) {
    case EV9_CSR_HARTID:
        return env_cpu(env)->cpu_index;
    case EV9_CSR_TIME:
        return muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), EV9_TIMER_HZ,
                        NANOSECONDS_PER_SECOND);
    case EV9_CSR_FREQUENCY:
        return EV9_TIMER_HZ;
    case EV9_CSR_TLBI:
        return 0;
    default:
        return env->ev9_csr[csr];
    }
}
void HELPER(ev9_write)(CPUAlphaState *env, uint32_t csr, uint64_t value)
{
    unsigned level = EV9_LEVEL(env->ev9_csr[0]);
    if (!level || csr > EV9_CSR_FTVEC || (csr >= EV9_CSR_HARTID && csr <= EV9_CSR_FREQUENCY) ||
        (csr == EV9_CSR_FTVEC && level != 3)) {
        dynamic_excp(env, GETPC(), EXCP_OPCDEC, 0);
    }
    switch (csr) {
    case EV9_CSR_STATUS:
        if ((value & ~0x307ULL) || EV9_LEVEL(value) > level || EV9_LEVEL(value) == 2) {
            dynamic_excp(env, GETPC(), EXCP_OPCDEC, 0);
        }
        env->ev9_csr[csr] = value;
        ev9_flags(env);
        tlb_flush(env_cpu(env));
        break;
    case EV9_CSR_PTBR:
        if (value & ~0x0000fffffffff001ULL || (!(value & 1) && (value & 0x3000))) {
            dynamic_excp(env, GETPC(), EXCP_OPCDEC, 0);
        }
        env->ev9_csr[csr] = value;
        tlb_flush(env_cpu(env));
        break;
    case EV9_CSR_ASN:
        env->ev9_csr[csr] = value & 0xffff;
        tlb_flush(env_cpu(env));
        break;
    case EV9_CSR_TLBI:
        tlb_flush(env_cpu(env));
        break;
    default:
        env->ev9_csr[csr] = value;
        break;
    }
}
void HELPER(ev9_eret)(CPUAlphaState *env)
{
    uint64_t saved = env->ev9_csr[EV9_CSR_SAVED_STATUS];
    unsigned level = EV9_LEVEL(env->ev9_csr[0]);
    if (!level || EV9_LEVEL(saved) > level || EV9_LEVEL(saved) == 2 || (saved & ~0x307ULL)) {
        dynamic_excp(env, GETPC(), EXCP_OPCDEC, 0);
    }
    env->pc = env->ev9_csr[EV9_CSR_EPC] & ~3ULL;
    env->ev9_csr[0] = saved;
    ev9_flags(env);
    env->lock_addr = -1;
    tlb_flush(env_cpu(env));
}
void HELPER(ev9_wfi)(CPUAlphaState *env)
{
    CPUState *cs = env_cpu(env);
    if (!EV9_LEVEL(env->ev9_csr[0])) {
        dynamic_excp(env, GETPC(), EXCP_OPCDEC, 0);
    }
    cs->halted = 1;
    cs->exception_index = EXCP_HLT;
    cpu_loop_exit(cs);
}
void ev9_interrupt(CPUState *cs)
{
    CPUAlphaState *env = cpu_env(cs);
    int cause = cs->exception_index;
    uint64_t status = env->ev9_csr[0];
    uint64_t vector = env->ev9_csr[EV9_CSR_TVEC];
    if (cause != EXCP_CALL_PAL) qemu_log_mask(CPU_LOG_INT, "EV9 trap cause=%d pc=%016" PRIx64 " status=%" PRIx64 "\n", cause, env->pc, status);
    bool ksi = cause == EXCP_CALL_PAL && env->error_code == 0x100;
    unsigned level = EV9_LEVEL(status);
    cs->exception_index = -1;
    env->ev9_csr[EV9_CSR_EPC] = env->pc;
    env->ev9_csr[EV9_CSR_SAVED_STATUS] = status;
    env->ev9_csr[EV9_CSR_CAUSE] = cause;
    env->ev9_csr[EV9_CSR_TVAL] = cause == EXCP_MMFAULT ? env->trap_arg0 : env->error_code;
    if (cause == EXCP_OPCDEC) {
        env->ev9_csr[EV9_CSR_EPC] -= 4;
    }
    if (cause == EXCP_DEV_INTERRUPT) {
        env->ev9_csr[EV9_CSR_CAUSE] |= 1ULL << 63;
    }
    if (ksi && level == 1) {
        vector = env->ev9_csr[EV9_CSR_FTVEC];
        level = 3;
    } else {
        level = level == 3 ? 3 : 1;
    }
    env->ev9_csr[0] = (status & (EV9_STATUS_MMU | EV9_STATUS_SUM)) | (level << 8);
    env->pc = vector & ~3ULL;
    ev9_flags(env);
    tlb_flush(cs);
}
int ev9_translate(CPUAlphaState *env, uint64_t va, int need, uint64_t *pa, int *prot)
{
    CPUState *cs = env_cpu(env);
    uint64_t status = env->ev9_csr[0];
    uint64_t ptbr = env->ev9_csr[EV9_CSR_PTBR];
    bool granule_4k = ptbr & 1;
    uint64_t table = ptbr & (granule_4k ? 0x0000fffffffff000ULL : 0x0000ffffffffc000ULL);
    if (!(status & EV9_STATUS_MMU)) {
        if (va >> 48) {
            return MM_K_ACV;
        }
        *pa = va;
        *prot = PAGE_READ | PAGE_WRITE | PAGE_EXEC;
        return -1;
    }
    if ((int64_t)va >> 47 != (int64_t)va >> 63) {
        return MM_K_ACV;
    }
    for (int level = 3; level >= 0; level--) {
        unsigned shift = granule_4k ? 12 + level * 9 : 14 + level * 11;
        uint64_t index = granule_4k ? (va >> shift) & 511 :
                         level == 3 ? (va >> 47) & 1 : (va >> shift) & 2047;
        hwaddr address = table + index * 8;
        MemTxResult result;
        uint64_t pte = address_space_ldq(cs->as, address, MEMTXATTRS_UNSPECIFIED, &result);
        uint64_t address_mask = granule_4k ? 0x0000fffffffff000ULL :
                                           0x0000ffffffffc000ULL;
        if (result != MEMTX_OK || !(pte & 1) || (pte & ~(address_mask | 0x3ffULL))) {
            return MM_K_TNV;
        }
        uint64_t target = pte & address_mask;
        if (pte & 14) {
            if ((!granule_4k && level == 3) || (target & ((1ULL << shift) - 1))) {
                return MM_K_ACV;
            }
            int permissions = ((pte & 2) ? PAGE_READ : 0) | ((pte & 4) ? PAGE_WRITE : 0) |
                              ((pte & 8) ? PAGE_EXEC : 0);
            if ((pte & 4) && !(pte & 2)) {
                return MM_K_ACV;
            }
            if (EV9_LEVEL(status) == 0 && !(pte & 16)) {
                return MM_K_ACV;
            }
            if (EV9_LEVEL(status) == 1 && (pte & 16)) {
                permissions &= ~PAGE_EXEC;
                if (!(status & EV9_STATUS_SUM)) {
                    permissions &= ~(PAGE_READ | PAGE_WRITE);
                }
            }
            if (need && (permissions & need) != need) {
                return MM_K_ACV;
            }
            uint64_t updated = pte | 32 | ((need & PAGE_WRITE) ? 64 : 0);
            if (updated != pte) {
                address_space_stq(cs->as, address, updated, MEMTXATTRS_UNSPECIFIED, &result);
                if (result != MEMTX_OK) {
                    return MM_K_ACV;
                }
            }
            *pa = target | (va & ((1ULL << shift) - 1));
            *prot = permissions;
            /* Force a fresh walk for write accesses until Dirty has been set. */
            if (!(updated & 64)) {
                *prot &= ~PAGE_WRITE;
            }
            return -1;
        }
        if (!level) {
            return MM_K_TNV;
        }
        table = target;
    }
    return MM_K_TNV;
}
