/* Kotl EV9 architectural registers. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ALPHA_KOTL_EV9_H
#define ALPHA_KOTL_EV9_H
#define EV9_PHARTID 0x000
#define EV9_PSTATUS 0x001
#define EV9_PEPC 0x002
#define EV9_PCAUSE 0x003
#define EV9_PTVAL 0x004
#define EV9_PVEC 0x005
#define EV9_PSCRATCH0 0x006
#define EV9_PSCRATCH1 0x007
#define EV9_PIE 0x008
#define EV9_PIP 0x009
#define EV9_PPTBRU 0x00a
#define EV9_PPTBRK 0x00b
#define EV9_PASN 0x00c
#define EV9_PUNIQUE 0x00d
#define EV9_PCOUNTEREN 0x00e
#define EV9_PTIME 0x010
#define EV9_PCYCLE 0x011
#define EV9_PINSTRET 0x012
#define EV9_PTLBIVA 0x018
#define EV9_PTLBIASN 0x019
#define EV9_PTLBIALL 0x01a
#define EV9_FSTATUS 0x100
#define EV9_FEPC 0x101
#define EV9_FCAUSE 0x102
#define EV9_FTVAL 0x103
#define EV9_FVEC 0x104
#define EV9_FSCRATCH 0x105
#define EV9_FEDELEG 0x106
#define EV9_FIDELEG 0x107
#define EV9_FMODEL 0x108
#define EV9_FPALBASE 0x109
#define EV9_FCAP 0x10a
#define EV9_FPARTID 0x10b
#define EV9_FPALID 0x10c
#define EV9_FPALSIZE 0x10d
#define EV9_FPALINFO 0x10e
#define EV9_FFASTPAL 0x10f
#define EV9_FPMA0 0x110
#define EV9_FPMA15 0x11f
#define EV9_FTLBW 0x120
#define EV9_FTLBVA 0x121
#define EV9_FWALK 0x122
#define EV9_FSCRATCH0 0x140
#define EV9_FSCRATCH7 0x147
#define EV9_TIMER_HZ 24000000ULL
#define EV9_PA_MASK ((1ULL << 44) - 1)
#define EV9_NATIVE_FEATURES 0x003f0307ULL
#define EV9_LEGACY_FEATURES 0x107ULL
/* FSTATUS packing is a provisional binding: saved IE bit 0, level bits 9:8. */
#define EV9_RETURN_LEVEL(s) (((s) >> 8) & 3)
/* FPMA packing is provisional until the spec's generated descriptor map exists. */
#define EV9_PMA_R (1ULL << 6)
#define EV9_PMA_W (1ULL << 7)
#define EV9_PMA_X (1ULL << 8)
#define EV9_PMA_U (1ULL << 9)
#define EV9_PMA_K (1ULL << 10)
#define EV9_PMA_F (1ULL << 11)
#define EV9_PMA_CACHE (1ULL << 12)
#define EV9_PMA_ATOMIC (1ULL << 13)
#define EV9_PMA_DEVICE (1ULL << 14)
#define EV9_PMA_VALID (1ULL << 15)
#define EV9_PMA_BASE 0x00000fffffff0000ULL
#ifndef CONFIG_USER_ONLY
int ev9_translate(CPUAlphaState *, uint64_t, int, uint64_t *, int *);
int ev9_translate_level(CPUAlphaState *, uint64_t, int, unsigned, uint64_t *, int *);
void ev9_interrupt(CPUState *);
bool ev9_update_pte(CPUAlphaState *, uint64_t, uint64_t, uint64_t);
bool ev9_exec_interrupt(CPUState *, int);
void ev9_reset_cpu(AlphaCPU *, uint64_t, uint64_t);
void ev9_init_pma(AlphaCPU *, uint64_t);
void ev9_start_hart(AlphaCPU *, CPUAlphaState *);
#endif
#endif
