/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ALPHA_KOTL_EV9_H
#define ALPHA_KOTL_EV9_H
#define EV9_CSR_STATUS 0
#define EV9_CSR_TVEC 1
#define EV9_CSR_EPC 2
#define EV9_CSR_CAUSE 3
#define EV9_CSR_TVAL 4
#define EV9_CSR_PTBR 5
#define EV9_CSR_ASN 6
#define EV9_CSR_SCRATCH 7
#define EV9_CSR_HARTID 8
#define EV9_CSR_TIME 9
#define EV9_CSR_FREQUENCY 10
#define EV9_CSR_TLBI 11
#define EV9_CSR_SAVED_STATUS 12
#define EV9_CSR_FTVEC 13
#define EV9_STATUS_IE 1
#define EV9_STATUS_MMU 2
#define EV9_STATUS_SUM 4
#define EV9_LEVEL(s) (((s) >> 8) & 3)
#define EV9_TIMER_HZ 24000000ULL
#ifndef CONFIG_USER_ONLY
int ev9_translate(CPUAlphaState *, uint64_t, int, uint64_t *, int *);
void ev9_interrupt(CPUState *);
void ev9_reset_cpu(AlphaCPU *, uint64_t, uint64_t);
#endif
#endif
