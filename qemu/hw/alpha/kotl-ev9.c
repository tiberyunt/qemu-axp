/*
 * Kotl EV9 experimental reference machine, draft register ABI 0.1.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/host-utils.h"
#include "exec/cpu-interrupt.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "qemu/timer.h"
#include "qemu/main-loop.h"
#include "cpu.h"
#include "kotl-ev9.h"
#include "hw/boards.h"
#include "hw/loader.h"
#include "hw/irq.h"
#include "hw/char/serial-mm.h"
#include "system/system.h"
#include "ui/input.h"
#include "hw/pci-host/gpex.h"
#include "hw/pci/pci.h"
#include "hw/pci/pci_bus.h"
#include "hw/core/cpu.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "system/runstate.h"
#include "system/device_tree.h"
#include "migration/blocker.h"
#include "elf.h"
#include <libfdt.h>

#define TYPE_KOTL_MACHINE MACHINE_TYPE_NAME("kotl-ev9")
OBJECT_DECLARE_SIMPLE_TYPE(KotlState, KOTL_MACHINE)
#define MAX_HARTS 8
#define SOURCES 1024
#define WORDS (SOURCES / 64)
#define FLASH_BASE 0
#define FLASH_SIZE (16 * MiB)
#define SRAM_BASE 0x01000000ULL
#define SRAM_SIZE (2 * MiB)
#define SYS_BASE 0x02000000ULL
#define KAIA_BASE 0x03000000ULL
#define TIMER_BASE 0x04000000ULL
#define UART_BASE 0x10000000ULL
#define IOMMU_BASE 0x30000000ULL
#define ECAM_BASE 0x40000000ULL
#define PIO_BASE 0x50000000ULL
#define MMIO32_BASE 0x80000000ULL
#define DRAM_BASE 0x100000000ULL
#define MMIO64_BASE 0x10000000000ULL
#define DTB_BASE 0x01100000ULL

typedef struct KotlHart {
    KotlState *machine;
    AlphaCPU *cpu;
    unsigned id;
    bool started;
    QEMUTimer *timer;
    uint64_t compare;
    uint64_t pending[WORDS], enabled[WORDS];
    uint64_t start, argument;
} KotlHart;
struct KotlState {
    MachineState parent;
    char *firmware_args;
    char *settings_file;
    char *variables_file;
    uint8_t variables[65536], variables_staging[65536];
    uint64_t variables_status;
    int64_t rtc_offset;
    uint64_t rtc_status;
    uint8_t settings[64], settings_staging[64];
    uint64_t settings_status;
    uint32_t keys[64];
    unsigned key_head, key_tail;
    bool shift_left, shift_right;
    MemoryRegion flash, sram, sys, kaia, ktimer, iommu_regs;
    MemoryRegion ecam, mmio32, mmio64;
    KotlHart harts[MAX_HARTS];
    uint32_t routes[SOURCES], priorities[SOURCES];
    bool levels[SOURCES], edge[SOURCES];
    uint64_t entry;
    uint64_t iommu_control, context_base, fault_address, fault_info;
    uint64_t fault_count;
    PCIBus *pci;
    GHashTable *dma_spaces;
    Error *migration_blocker;
};
static uint64_t ticks(void)
{
    return muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), EV9_TIMER_HZ, NANOSECONDS_PER_SECOND);
}
static unsigned claim(KotlHart *h)
{
    KotlState *s = h->machine;
    unsigned best = 0;
    for (unsigned i = 1; i < SOURCES; i++) {
        if ((h->pending[i / 64] & h->enabled[i / 64] & (1ULL << (i % 64))) &&
            s->priorities[i] > s->priorities[best]) {
            best = i;
        }
    }
    return best;
}
static void update(KotlHart *h)
{
    if (claim(h)) {
        cpu_interrupt(CPU(h->cpu), CPU_INTERRUPT_HARD);
    } else {
        cpu_reset_interrupt(CPU(h->cpu), CPU_INTERRUPT_HARD);
    }
}
static void pending(KotlHart *h, unsigned source, bool level)
{
    if (!source || source >= SOURCES) {
        return;
    }
    if (level) {
        h->pending[source / 64] |= 1ULL << (source % 64);
    } else {
        h->pending[source / 64] &= ~(1ULL << (source % 64));
    }
    update(h);
}
static void wired_irq(void *opaque, int source, int level)
{
    KotlState *s = opaque;
    unsigned hart = s->routes[source];
    if (hart < MACHINE(s)->smp.cpus && (!s->edge[source] || (!s->levels[source] && level))) {
        pending(&s->harts[hart], source, level);
    }
    s->levels[source] = level;
}
/* Draft polled firmware keyboard mailbox. QEMU UI and QMP key events share it. */
static void firmware_key(DeviceState *dev, QemuConsole *src, InputEvent *event)
{
    KotlState *s = KOTL_MACHINE(qdev_get_machine());
    InputKeyEvent *key = event->u.key.data;
    int code = qemu_input_key_value_to_qcode(key->key);
    if (code == Q_KEY_CODE_SHIFT) {
        s->shift_left = key->down;
        return;
    }
    if (code == Q_KEY_CODE_SHIFT_R) {
        s->shift_right = key->down;
        return;
    }
    if (!key->down) {
        return;
    }
    static const char letters[] = "abcdefghijklmnopqrstuvwxyz";
    static const int codes[] = {
        Q_KEY_CODE_A, Q_KEY_CODE_B, Q_KEY_CODE_C, Q_KEY_CODE_D, Q_KEY_CODE_E, Q_KEY_CODE_F,
        Q_KEY_CODE_G, Q_KEY_CODE_H, Q_KEY_CODE_I, Q_KEY_CODE_J, Q_KEY_CODE_K, Q_KEY_CODE_L,
        Q_KEY_CODE_M, Q_KEY_CODE_N, Q_KEY_CODE_O, Q_KEY_CODE_P, Q_KEY_CODE_Q, Q_KEY_CODE_R,
        Q_KEY_CODE_S, Q_KEY_CODE_T, Q_KEY_CODE_U, Q_KEY_CODE_V, Q_KEY_CODE_W, Q_KEY_CODE_X,
        Q_KEY_CODE_Y, Q_KEY_CODE_Z};
    uint32_t value = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(codes); i++) {
        if (code == codes[i]) {
            value = letters[i];
        }
    }
    if (value && (s->shift_left || s->shift_right)) {
        value -= 'a' - 'A';
    }
    if (code >= Q_KEY_CODE_1 && code <= Q_KEY_CODE_9) {
        value = '1' + code - Q_KEY_CODE_1;
    }
    switch (code) {
    case Q_KEY_CODE_0:
        value = '0';
        break;
    case Q_KEY_CODE_SPC:
        value = ' ';
        break;
    case Q_KEY_CODE_RET:
        value = 13;
        break;
    case Q_KEY_CODE_BACKSPACE:
        value = 8;
        break;
    case Q_KEY_CODE_TAB:
        value = 9;
        break;
    case Q_KEY_CODE_MINUS:
        value = '-';
        break;
    case Q_KEY_CODE_DOT:
        value = '.';
        break;
    case Q_KEY_CODE_SLASH:
        value = '/';
        break;
    case Q_KEY_CODE_F1:
        value = 0x0bU << 16;
        break;
    case Q_KEY_CODE_F9:
        value = 0x13U << 16;
        break;
    case Q_KEY_CODE_F10:
        value = 0x14U << 16;
        break;
    case Q_KEY_CODE_LEFT:
        value = 4U << 16;
        break;
    case Q_KEY_CODE_RIGHT:
        value = 3U << 16;
        break;
    case Q_KEY_CODE_UP:
        value = 1U << 16;
        break;
    case Q_KEY_CODE_DOWN:
        value = 2U << 16;
        break;
    case Q_KEY_CODE_ESC:
        value = 0x17U << 16;
        break;
    case Q_KEY_CODE_F12:
        value = 0x16U << 16;
        break;
    default:
        break;
    }
    unsigned next = (s->key_tail + 1) % ARRAY_SIZE(s->keys);
    if (value && next != s->key_head) {
        s->keys[s->key_tail] = value;
        s->key_tail = next;
    }
}
static const QemuInputHandler firmware_keyboard = {
    .name = "Kotl firmware keyboard",
    .mask = INPUT_EVENT_MASK_KEY,
    .event = firmware_key,
};
static uint64_t sys_read(void *opaque, hwaddr a, unsigned size)
{
    KotlState *s = opaque;
    if (a >= 0x1000 && a < 0x1000 + MAX_HARTS * 32) {
        unsigned id = (a - 0x1000) / 32;
        if (id >= MACHINE(s)->smp.cpus) {
            return 0;
        }
        KotlHart *h = &s->harts[id];
        switch (a % 32) {
        case 0:
            return h->start;
        case 8:
            return h->argument;
        case 16:
            return h->started ? 1 : 0;
        }
    }
    if (a == 0x5000) {
        return qemu_clock_get_ns(QEMU_CLOCK_HOST) / NANOSECONDS_PER_SECOND + s->rtc_offset;
    }
    if (a == 0x5008) {
        return qemu_clock_get_ns(QEMU_CLOCK_HOST) % NANOSECONDS_PER_SECOND;
    }
    if (a == 0x5010) {
        return 1;
    }
    if (a == 0x5018) {
        return s->rtc_status;
    }
    if (a == 0x4000) {
        return s->variables_file ? 2 : 0;
    }
    if (a == 0x4008) {
        return s->variables_status;
    }
    if (a >= 0x10000 && a < 0x20000 && size == 8 && !(a & 7)) {
        return ldq_le_p(s->variables + a - 0x10000);
    }
    if (a == 0x3000) {
        return s->settings_file ? 2 : 1;
    }
    if (a == 0x3008) {
        return s->settings_status;
    }
    if (a >= 0x3100 && a < 0x3140 && size == 8 && !(a & 7)) {
        return ldq_le_p(s->settings + a - 0x3100);
    }
    if (a == 0x2000) {
        return (s->key_tail + 64 - s->key_head) % 64;
    }
    if (a == 0x2008) {
        if (s->key_head == s->key_tail) {
            return 0;
        }
        uint32_t key = s->keys[s->key_head];
        s->key_head = (s->key_head + 1) % 64;
        return (1ULL << 63) | key;
    }
    switch (a) {
    case 0:
        return 0x4b4f544c455639ULL;
    case 8:
        return 0x00010000;
    case 16:
        return MACHINE(s)->smp.cpus;
    case 24:
        return s->entry;
    case 32:
        return DTB_BASE;
    case 40:
        return DRAM_BASE;
    case 48:
        return MACHINE(s)->ram_size;
    case 56:
        return 0x1f; /* native, KAIA, KTIMER, PCIe, translating IOMMU */
    default:
        return 0;
    }
}
static void sys_write(void *opaque, hwaddr a, uint64_t v, unsigned size)
{
    KotlState *s = opaque;
    if (a == 0x5000 && size == 8) {
        int64_t seconds = (int64_t)v;
        s->rtc_status = seconds < -2208988800LL || seconds > 253402300799LL;
        if (!s->rtc_status) {
            s->rtc_offset = seconds - qemu_clock_get_ns(QEMU_CLOCK_HOST) / NANOSECONDS_PER_SECOND;
        }
        return;
    }
    if (a >= 0x10000 && a < 0x20000 && size == 8 && !(a & 7)) {
        stq_le_p(s->variables_staging + a - 0x10000, v);
        return;
    }
    if (a == 0x4008 && size == 8 && v == 0x4b4f544c56415253ULL) {
        GError *error = NULL;
        s->variables_status = 1;
        if (s->variables_file &&
            g_file_set_contents_full(
                s->variables_file, (const char *)s->variables_staging, sizeof(s->variables),
                G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE, 0600, &error)) {
            memcpy(s->variables, s->variables_staging, sizeof(s->variables));
            s->variables_status = 0;
        } else if (error) {
            error_report("kotl EFI variable commit failed: %s", error->message);
            g_error_free(error);
        }
        return;
    }
    if (a >= 0x3100 && a < 0x3140 && size == 8 && !(a & 7)) {
        stq_le_p(s->settings_staging + a - 0x3100, v);
        return;
    }
    if (a == 0x3008 && size == 8 && v == 0x4b4f544c53415645ULL) {
        GError *error = NULL;
        s->settings_status = 0;
        if (s->settings_file &&
            !g_file_set_contents_full(s->settings_file, (const char *)s->settings_staging, 64,
                                      G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE,
                                      0600, &error)) {
            s->settings_status = 1;
            error_report("kotl firmware settings save failed: %s", error->message);
            g_error_free(error);
        } else {
            memcpy(s->settings, s->settings_staging, 64);
        }
        return;
    }
    if (a == 0x100) {
        if (v == 1) {
            qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN);
        } else if (v == 2) {
            qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        } else if (v == 0x3333) {
            qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_GUEST_SHUTDOWN, 1);
        }
        return;
    }
    if (a >= 0x1000 && a < 0x1000 + MAX_HARTS * 32) {
        unsigned id = (a - 0x1000) / 32;
        if (id >= MACHINE(s)->smp.cpus) {
            return;
        }
        KotlHart *h = &s->harts[id];
        if (a % 32 == 0) {
            h->start = v;
        } else if (a % 32 == 8) {
            h->argument = v;
        } else if (a % 32 == 24 && v == 1 && !h->started &&
                   ((h->start < FLASH_SIZE) ||
                    (h->start >= DRAM_BASE && h->start < DRAM_BASE + MACHINE(s)->ram_size)) &&
                   !(h->start & 3)) {
            ev9_reset_cpu(h->cpu, h->start, DTB_BASE);
            h->cpu->env.ir[18] = h->argument;
            h->started = true;
            CPU(h->cpu)->halted = false;
            qemu_cpu_kick(CPU(h->cpu));
        }
    }
}
static uint64_t kaia_read(void *opaque, hwaddr a, unsigned size)
{
    KotlState *s = opaque;
    if (a >= 0x10000) {
        unsigned id = (a - 0x10000) / 0x1000;
        unsigned off = a % 0x1000;
        if (id >= MACHINE(s)->smp.cpus) {
            return 0;
        }
        KotlHart *h = &s->harts[id];
        if ((off >= 0x100 && off < 0x280) && (size != 8 || (off & 7))) {
            return 0;
        }
        if (off == 0 && size == 4) {
            unsigned irq = claim(h);
            if (irq && (s->edge[irq] || !s->levels[irq])) {
                pending(h, irq, false);
            }
            return irq;
        }
        if (off >= 0x100 && off < 0x180) {
            return h->pending[(off - 0x100) / 8];
        }
        if (off >= 0x200 && off < 0x280) {
            return h->enabled[(off - 0x200) / 8];
        }
    } else {
        if (size != 4) {
            return 0;
        }
        if (a < 0x1000) {
            return s->routes[a / 4];
        }
        if (a < 0x2000) {
            return s->priorities[(a - 0x1000) / 4];
        }
        if (a < 0x3000) {
            return s->edge[(a - 0x2000) / 4];
        }
    }
    return 0;
}
static void kaia_write(void *opaque, hwaddr a, uint64_t v, unsigned size)
{
    KotlState *s = opaque;
    if (a >= 0x10000) {
        unsigned id = (a - 0x10000) / 0x1000;
        unsigned off = a % 0x1000;
        if (id >= MACHINE(s)->smp.cpus) {
            return;
        }
        KotlHart *h = &s->harts[id];
        if ((off >= 0x100 && off < 0x280) && (size != 8 || (off & 7))) {
            return;
        }
        if ((off == 0x40 || off == 0x48) && size != 4) {
            return;
        }
        if (off == 0x40 && v > 0 && v < SOURCES) {
            pending(h, v, true);
        } else if (off == 0x48 && v > 0 && v < SOURCES) {
            pending(h, v, false);
        } else if (off >= 0x200 && off < 0x280) {
            h->enabled[(off - 0x200) / 8] = v;
            h->enabled[0] &= ~1ULL;
            update(h);
        }
    } else if (a < 0x3000) {
        if (size != 4) {
            return;
        }
        unsigned irq = (a % 0x1000) / 4;
        if (!irq) {
            return;
        }
        if (a < 0x1000) {
            if (v >= MACHINE(s)->smp.cpus) {
                return;
            }
            unsigned old = s->routes[irq];
            bool was = s->harts[old].pending[irq / 64] & (1ULL << (irq % 64));
            pending(&s->harts[old], irq, false);
            s->routes[irq] = v;
            if (was) {
                pending(&s->harts[v], irq, true);
            }
        } else if (a < 0x2000) {
            s->priorities[irq] = v & 255;
            for (unsigned i = 0; i < MACHINE(s)->smp.cpus; i++) {
                update(&s->harts[i]);
            }
        } else {
            s->edge[irq] = v & 1;
        }
    }
}
static void kotl_timer_expired(void *opaque)
{
    KotlHart *h = opaque;
    pending(h, 2, true);
}
static void set_compare(KotlHart *h, uint64_t value)
{
    h->compare = value;
    timer_del(h->timer);
    pending(h, 2, false);
    if (value == UINT64_MAX) {
        return;
    }
    uint64_t now = ticks();
    if (value <= now) {
        pending(h, 2, true);
        return;
    }
    uint64_t delay = muldiv64(value - now, NANOSECONDS_PER_SECOND, EV9_TIMER_HZ);
    int64_t ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    if (delay > INT64_MAX - ns) {
        return;
    }
    timer_mod(h->timer, ns + delay);
}
static uint64_t timer_read(void *opaque, hwaddr a, unsigned size)
{
    KotlState *s = opaque;
    if (a == 0) {
        return ticks();
    }
    if (a == 8) {
        return EV9_TIMER_HZ;
    }
    if (a >= 0x100 && a < 0x100 + MACHINE(s)->smp.cpus * 8) {
        return s->harts[(a - 0x100) / 8].compare;
    }
    return 0;
}
static void timer_write(void *opaque, hwaddr a, uint64_t v, unsigned size)
{
    KotlState *s = opaque;
    if (a >= 0x100 && a < 0x100 + MACHINE(s)->smp.cpus * 8) {
        set_compare(&s->harts[(a - 0x100) / 8], v);
    }
    if (a >= 0x1000 && a < 0x1000 + MACHINE(s)->smp.cpus * 8) {
        pending(&s->harts[(a - 0x1000) / 8], 3, v & 1);
    }
}

/* Each requester has an IOMMU address space, with native 16 KiB page tables.
 * Interrupt remapping is not implemented; DMA into MMIO (including MSI files)
 * is denied rather than exposing unrestricted interrupt injection.
 */
#define TYPE_KOTL_IOMMU "kotl-ev9-iommu"
typedef struct KotlDMA {
    IOMMUMemoryRegion iommu;
    AddressSpace as;
    KotlState *machine;
    uint16_t rid;
} KotlDMA;
static bool in_ram(KotlState *s, uint64_t a, uint64_t len)
{
    return a >= DRAM_BASE && len <= MACHINE(s)->ram_size &&
           a - DRAM_BASE <= MACHINE(s)->ram_size - len;
}
static IOMMUTLBEntry dma_translate(IOMMUMemoryRegion *mr, hwaddr address, IOMMUAccessFlags flag,
                                   int idx)
{
    KotlDMA *d = container_of(mr, KotlDMA, iommu);
    KotlState *s = d->machine;
    IOMMUTLBEntry entry = {.target_as = &address_space_memory,
                           .iova = address & ~0x3fffULL,
                           .addr_mask = 0x3fff,
                           .perm = IOMMU_NONE};
    MemTxResult result;
    uint64_t context = s->context_base + (uint64_t)d->rid * 16;
    if (!(s->iommu_control & 1) || !in_ram(s, context, 16) || (address >> 48)) {
        goto fault;
    }
    uint64_t root =
        address_space_ldq(&address_space_memory, context, MEMTXATTRS_UNSPECIFIED, &result);
    if (result != MEMTX_OK || !(root & 1) || (root & ~0x0000ffffffffc001ULL)) {
        goto fault;
    }
    uint64_t table = root & 0x0000ffffffffc000ULL;
    for (int level = 3; level >= 0; level--) {
        unsigned shift = 14 + level * 11;
        uint64_t p = table + ((address >> shift) & (level == 3 ? 1 : 2047)) * 8;
        if (!in_ram(s, p, 8)) {
            goto fault;
        }
        uint64_t pte = address_space_ldq(&address_space_memory, p, MEMTXATTRS_UNSPECIFIED, &result);
        if (result != MEMTX_OK || !(pte & 1) || (pte & ~0x0000ffffffffc3ffULL)) {
            goto fault;
        }
        table = pte & 0x0000ffffffffc000ULL;
        if (pte & 14) {
            if (level == 3 || (table & ((1ULL << shift) - 1))) {
                goto fault;
            }
            IOMMUAccessFlags perm = ((pte & 2) ? IOMMU_RO : 0) | ((pte & 4) ? IOMMU_WO : 0);
            uint64_t physical = table | (address & ((1ULL << shift) - 1));
            if ((perm & flag) != flag || !in_ram(s, physical & ~0x3fffULL, 0x4000)) {
                goto fault;
            }
            uint64_t updated = pte | 32 | ((flag & IOMMU_WO) ? 64 : 0);
            if (updated != pte) {
                address_space_stq(&address_space_memory, p, updated, MEMTXATTRS_UNSPECIFIED,
                                  &result);
                if (result != MEMTX_OK) {
                    goto fault;
                }
            }
            entry.translated_addr = physical & ~0x3fffULL;
            entry.perm = perm;
            return entry;
        }
    }
fault:
    s->fault_address = address;
    s->fault_info = ((uint64_t)d->rid << 16) | flag;
    s->fault_count++;
    pending(&s->harts[0], 4, true);
    return entry;
}
static AddressSpace *dma_address_space(PCIBus *bus, void *opaque, int devfn)
{
    KotlState *s = opaque;
    unsigned rid = (pci_bus_num(bus) << 8) | devfn;
    gpointer key = GUINT_TO_POINTER(rid + 1);
    KotlDMA *d = g_hash_table_lookup(s->dma_spaces, key);
    if (!d) {
        d = g_new0(KotlDMA, 1);
        memory_region_init_iommu(&d->iommu, sizeof(*d), TYPE_KOTL_IOMMU, OBJECT(s), "kotl-dma",
                                 UINT64_MAX);
        d->machine = s;
        d->rid = rid;
        address_space_init(&d->as, MEMORY_REGION(&d->iommu), "kotl-dma");
        g_hash_table_insert(s->dma_spaces, key, d);
    }
    return &d->as;
}
static const PCIIOMMUOps dma_ops = {.get_address_space = dma_address_space};
static void iommu_invalidate(KotlState *s)
{
    GHashTableIter iter;
    gpointer key, value;
    g_hash_table_iter_init(&iter, s->dma_spaces);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
        KotlDMA *d = value;
        IOMMUTLBEvent event = {
            .type = IOMMU_NOTIFIER_UNMAP,
            .entry = {
                .iova = 0, .translated_addr = 0, .addr_mask = UINT64_MAX, .perm = IOMMU_NONE}};
        memory_region_notify_iommu(&d->iommu, 0, event);
    }
}
static uint64_t iommu_read(void *opaque, hwaddr a, unsigned size)
{
    KotlState *s = opaque;
    switch (a) {
    case 0:
        return s->iommu_control;
    case 8:
        return s->context_base;
    case 0x18:
        return s->fault_count;
    case 0x20:
        return s->fault_address;
    case 0x28:
        return s->fault_info;
    default:
        return 0;
    }
}
static void iommu_write(void *opaque, hwaddr a, uint64_t v, unsigned size)
{
    KotlState *s = opaque;
    switch (a) {
    case 0:
        s->iommu_control = v & 1;
        iommu_invalidate(s);
        break;
    case 8:
        s->context_base = v & 0x0000ffffffffc000ULL;
        iommu_invalidate(s);
        break;
    case 0x10:
        iommu_invalidate(s);
        break;
    case 0x18:
        s->fault_count = 0;
        pending(&s->harts[0], 4, false);
        break;
    }
}
#define IO_OPS(name, lo, hi)                                                                       \
    static const MemoryRegionOps name##_ops = {                                                    \
        .read = name##_read,                                                                       \
        .write = name##_write,                                                                     \
        .endianness = DEVICE_LITTLE_ENDIAN,                                                        \
        .valid = {.min_access_size = lo, .max_access_size = hi},                                   \
        .impl = {.min_access_size = lo, .max_access_size = hi}}
IO_OPS(sys, 8, 8);
IO_OPS(kaia, 4, 8);
IO_OPS(timer, 8, 8);
IO_OPS(iommu, 8, 8);
static void add_io(KotlState *s, MemoryRegion *mr, const MemoryRegionOps *ops, const char *name,
                   uint64_t base, uint64_t size)
{
    memory_region_init_io(mr, OBJECT(s), ops, s, name, size);
    memory_region_add_subregion(get_system_memory(), base, mr);
}
static void fdt_reg(void *fdt, const char *name, uint64_t base, uint64_t size,
                    const char *compatible)
{
    qemu_fdt_add_subnode(fdt, name);
    qemu_fdt_setprop_string(fdt, name, "compatible", compatible);
    qemu_fdt_setprop_sized_cells(fdt, name, "reg", 2, base, 2, size);
}
static void build_fdt(KotlState *s)
{
    MachineState *ms = MACHINE(s);
    int fdt_size;
    ms->fdt = create_device_tree(&fdt_size);
    void *fdt = ms->fdt;
    qemu_fdt_setprop_cell(fdt, "/", "#address-cells", 2);
    qemu_fdt_setprop_cell(fdt, "/", "#size-cells", 2);
    qemu_fdt_setprop_string(fdt, "/", "compatible", "kotl,ev9-qemu-draft01");
    qemu_fdt_setprop_string(fdt, "/", "model", "Kotl EV9 experimental reference machine");
    qemu_fdt_add_subnode(fdt, "/chosen");
    qemu_fdt_setprop_string(fdt, "/chosen", "stdout-path", "/soc/serial@10000000:115200n8");
    if (s->firmware_args || ms->kernel_cmdline) {
        qemu_fdt_setprop_string(fdt, "/chosen", "bootargs",
                                s->firmware_args ? s->firmware_args : ms->kernel_cmdline);
    }
    qemu_fdt_add_subnode(fdt, "/memory@100000000");
    qemu_fdt_setprop_string(fdt, "/memory@100000000", "device_type", "memory");
    qemu_fdt_setprop_sized_cells(fdt, "/memory@100000000", "reg", 2, DRAM_BASE, 2, ms->ram_size);
    qemu_fdt_add_subnode(fdt, "/cpus");
    qemu_fdt_setprop_cell(fdt, "/cpus", "#address-cells", 1);
    qemu_fdt_setprop_cell(fdt, "/cpus", "#size-cells", 0);
    qemu_fdt_setprop_cell(fdt, "/cpus", "timebase-frequency", EV9_TIMER_HZ);
    qemu_fdt_add_subnode(fdt, "/cpus/cpu-map");
    qemu_fdt_add_subnode(fdt, "/cpus/cpu-map/cluster0");
    for (int i = ms->smp.cpus - 1; i >= 0; i--) {
        g_autofree char *cpu = g_strdup_printf("/cpus/cpu@%x", i);
        qemu_fdt_add_subnode(fdt, cpu);
        qemu_fdt_setprop_string(fdt, cpu, "device_type", "cpu");
        qemu_fdt_setprop_string(fdt, cpu, "compatible", "kotl,ev9-draft01");
        qemu_fdt_setprop_string(fdt, cpu, "kotl,isa", "alpha64+bwx+mvi+fix+cix+kotl-amo-draft01");
        qemu_fdt_setprop_cells(fdt, cpu, "kotl,native-mmu", 48, 48, 16384, 4);
        qemu_fdt_setprop_cell(fdt, cpu, "reg", i);
        qemu_fdt_setprop_cell(fdt, cpu, "phandle", 0x100 + i);
        qemu_fdt_setprop_string(fdt, cpu, "status", "okay");
        qemu_fdt_setprop_string(fdt, cpu, "enable-method", "kotl,mailbox-draft01");
        g_autofree char *core =
            g_strdup_printf("/cpus/cpu-map/cluster0/core%d", i / ms->smp.threads);
        if (i % ms->smp.threads == ms->smp.threads - 1 || i == ms->smp.cpus - 1) {
            qemu_fdt_add_subnode(fdt, core);
        }
        if (ms->smp.threads > 1) {
            g_autofree char *thread = g_strdup_printf("%s/thread%d", core, i % ms->smp.threads);
            qemu_fdt_add_subnode(fdt, thread);
            qemu_fdt_setprop_cell(fdt, thread, "cpu", 0x100 + i);
        } else {
            qemu_fdt_setprop_cell(fdt, core, "cpu", 0x100 + i);
        }
    }
    qemu_fdt_add_subnode(fdt, "/soc");
    qemu_fdt_setprop_string(fdt, "/soc", "compatible", "simple-bus");
    qemu_fdt_setprop_cell(fdt, "/soc", "#address-cells", 2);
    qemu_fdt_setprop_cell(fdt, "/soc", "#size-cells", 2);
    qemu_fdt_setprop(fdt, "/soc", "ranges", NULL, 0);
    fdt_reg(fdt, "/soc/flash@0", FLASH_BASE, FLASH_SIZE, "mtd-rom");
    fdt_reg(fdt, "/soc/sram@1000000", SRAM_BASE, SRAM_SIZE, "mmio-sram");
    fdt_reg(fdt, "/soc/system-controller@2000000", SYS_BASE, 16 * MiB, "kotl,syscon-draft01");
    qemu_fdt_setprop_cell(fdt, "/soc/system-controller@2000000", "kotl,keyboard-mailbox", 0x2000);
    qemu_fdt_setprop_cell(fdt, "/soc/system-controller@2000000", "kotl,settings-store", 0x3000);
    qemu_fdt_setprop_cell(fdt, "/soc/system-controller@2000000", "kotl,variable-store", 0x4000);
    fdt_reg(fdt, "/soc/interrupt-controller@3000000", KAIA_BASE, 16 * MiB, "kotl,kaia-draft01");
    qemu_fdt_setprop(fdt, "/soc/interrupt-controller@3000000", "interrupt-controller", NULL, 0);
    qemu_fdt_setprop_cell(fdt, "/soc/interrupt-controller@3000000", "#interrupt-cells", 2);
    qemu_fdt_setprop_cell(fdt, "/soc/interrupt-controller@3000000", "#address-cells", 0);
    qemu_fdt_setprop_cell(fdt, "/soc/interrupt-controller@3000000", "phandle", 1);
    fdt_reg(fdt, "/soc/timer@4000000", TIMER_BASE, 16 * MiB, "kotl,ktimer-draft01");
    qemu_fdt_setprop_cell(fdt, "/soc/timer@4000000", "clock-frequency", EV9_TIMER_HZ);
    qemu_fdt_setprop_cells(fdt, "/soc/timer@4000000", "interrupts", 2, 4);
    qemu_fdt_setprop_cell(fdt, "/soc/timer@4000000", "interrupt-parent", 1);
    for (unsigned i = 0; i < 4; i++) {
        g_autofree char *name = g_strdup_printf("/soc/serial@%" PRIx64, UART_BASE + i * 0x10000);
        fdt_reg(fdt, name, UART_BASE + i * 0x10000, 0x10000, "ns16550a");
        qemu_fdt_setprop_cell(fdt, name, "clock-frequency", 1843200);
        qemu_fdt_setprop_cells(fdt, name, "interrupts", 1 + i * 8, 4);
        qemu_fdt_setprop_cell(fdt, name, "interrupt-parent", 1);
    }
    fdt_reg(fdt, "/soc/iommu@30000000", IOMMU_BASE, 16 * MiB, "kotl,iommu-draft01");
    qemu_fdt_setprop_cell(fdt, "/soc/iommu@30000000", "#iommu-cells", 1);
    qemu_fdt_setprop_cell(fdt, "/soc/iommu@30000000", "phandle", 2);
    fdt_reg(fdt, "/soc/pcie@40000000", ECAM_BASE, 256 * MiB, "pci-host-ecam-generic");
    const char *pci = "/soc/pcie@40000000";
    qemu_fdt_setprop_string(fdt, pci, "device_type", "pci");
    qemu_fdt_setprop_cell(fdt, pci, "#address-cells", 3);
    qemu_fdt_setprop_cell(fdt, pci, "#size-cells", 2);
    qemu_fdt_setprop_cell(fdt, pci, "#interrupt-cells", 1);
    qemu_fdt_setprop_cells(fdt, pci, "bus-range", 0, 255);
    qemu_fdt_setprop(fdt, pci, "dma-coherent", NULL, 0);
    qemu_fdt_setprop_cells(fdt, pci, "iommu-map", 0, 2, 0, 65536);
    qemu_fdt_setprop_sized_cells(fdt, pci, "ranges", 1, 0x01000000, 2, 0, 2, PIO_BASE, 2, 65536, 1,
                                 0x02000000, 2, MMIO32_BASE, 2, MMIO32_BASE, 2, 2 * GiB, 1,
                                 0x03000000, 2, MMIO64_BASE, 2, MMIO64_BASE, 2, 1 * TiB);
    uint32_t map[32 * 4 * 7];
    unsigned at = 0;
    for (unsigned slot = 0; slot < 32; slot++) {
        for (unsigned pin = 0; pin < 4; pin++) {
            map[at++] = cpu_to_be32(slot << 11);
            map[at++] = 0;
            map[at++] = 0;
            map[at++] = cpu_to_be32(pin + 1);
            map[at++] = cpu_to_be32(1);
            map[at++] = cpu_to_be32(32 + (slot + pin) % 4);
            map[at++] = cpu_to_be32(4);
        }
    }
    qemu_fdt_setprop(fdt, pci, "interrupt-map", map, sizeof(map));
    qemu_fdt_setprop_cells(fdt, pci, "interrupt-map-mask", 0xf800, 0, 0, 7);
    qemu_fdt_add_subnode(fdt, "/reserved-memory");
    qemu_fdt_setprop_cell(fdt, "/reserved-memory", "#address-cells", 2);
    qemu_fdt_setprop_cell(fdt, "/reserved-memory", "#size-cells", 2);
    qemu_fdt_setprop(fdt, "/reserved-memory", "ranges", NULL, 0);
    qemu_fdt_add_subnode(fdt, "/reserved-memory/firmware-dtb@1100000");
    qemu_fdt_setprop_sized_cells(fdt, "/reserved-memory/firmware-dtb@1100000", "reg", 2, DTB_BASE,
                                 2, MiB);
    fdt_pack(fdt);
    rom_add_blob_fixed("kotl-ev9.dtb", fdt, fdt_totalsize(fdt), DTB_BASE);
}
static void reset_machine(void *opaque)
{
    KotlState *s = opaque;
    s->variables_status = 0;
    memset(s->variables_staging, 0, sizeof(s->variables_staging));
    s->settings_status = 0;
    memset(s->settings_staging, 0, sizeof(s->settings_staging));
    s->key_head = s->key_tail = 0;
    s->shift_left = s->shift_right = false;
    memset(s->levels, 0, sizeof(s->levels));
    memset(s->routes, 0, sizeof(s->routes));
    memset(s->edge, 0, sizeof(s->edge));
    for (unsigned i = 0; i < SOURCES; i++) {
        s->priorities[i] = i ? 1 : 0;
    }
    s->iommu_control = s->context_base = s->fault_address = s->fault_info = s->fault_count = 0;
    iommu_invalidate(s);
    for (unsigned i = 0; i < MACHINE(s)->smp.cpus; i++) {
        KotlHart *h = &s->harts[i];
        memset(h->pending, 0, sizeof(h->pending));
        memset(h->enabled, 0, sizeof(h->enabled));
        h->start = h->argument = 0;
        timer_del(h->timer);
        h->compare = UINT64_MAX;
        h->started = i == 0;
        ev9_reset_cpu(h->cpu, s->entry, DTB_BASE);
        update(h);
    }
}
static void machine_init(MachineState *machine)
{
    KotlState *s = KOTL_MACHINE(machine);
    if (machine->ram_size < 64 * MiB || machine->ram_size > 128 * GiB) {
        error_report("kotl-ev9 RAM must be 64 MiB through 128 GiB");
        exit(1);
    }
    for (unsigned i = 0; i < machine->smp.cpus; i++) {
        KotlHart *h = &s->harts[i];
        h->machine = s;
        h->id = i;
        h->cpu = ALPHA_CPU(cpu_create(machine->cpu_type));
        if (!h->cpu->env.ev9) {
            error_report("kotl-ev9 requires the experimental ev9 CPU");
            exit(1);
        }
        h->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, kotl_timer_expired, h);
    }
    memory_region_add_subregion(get_system_memory(), DRAM_BASE, machine->ram);
    memory_region_init_rom(&s->flash, NULL, "kotl.flash", FLASH_SIZE, &error_fatal);
    memory_region_add_subregion(get_system_memory(), FLASH_BASE, &s->flash);
    memory_region_init_ram(&s->sram, NULL, "kotl.sram", SRAM_SIZE, &error_fatal);
    memory_region_add_subregion(get_system_memory(), SRAM_BASE, &s->sram);
    add_io(s, &s->sys, &sys_ops, "kotl.syscon", SYS_BASE, 16 * MiB);
    add_io(s, &s->kaia, &kaia_ops, "kotl.kaia", KAIA_BASE, 16 * MiB);
    add_io(s, &s->ktimer, &timer_ops, "kotl.ktimer", TIMER_BASE, 16 * MiB);
    add_io(s, &s->iommu_regs, &iommu_ops, "kotl.iommu", IOMMU_BASE, 16 * MiB);
    for (unsigned i = 0; i < 4; i++) {
        serial_mm_init(get_system_memory(), UART_BASE + i * 0x10000, 0,
                       qemu_allocate_irq(wired_irq, s, 1 + i * 8), 115200, serial_hd(i),
                       DEVICE_LITTLE_ENDIAN);
    }
    DeviceState *dev = qdev_new(TYPE_GPEX_HOST);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    MemoryRegion *ecam = sysbus_mmio_get_region(SYS_BUS_DEVICE(dev), 0);
    MemoryRegion *mmio = sysbus_mmio_get_region(SYS_BUS_DEVICE(dev), 1);
    memory_region_init_alias(&s->ecam, OBJECT(s), "kotl.pcie-ecam", ecam, 0, 256 * MiB);
    memory_region_add_subregion(get_system_memory(), ECAM_BASE, &s->ecam);
    memory_region_init_alias(&s->mmio32, OBJECT(s), "kotl.pcie-mmio32", mmio, MMIO32_BASE, 2 * GiB);
    memory_region_add_subregion(get_system_memory(), MMIO32_BASE, &s->mmio32);
    memory_region_init_alias(&s->mmio64, OBJECT(s), "kotl.pcie-mmio64", mmio, MMIO64_BASE, TiB);
    memory_region_add_subregion(get_system_memory(), MMIO64_BASE, &s->mmio64);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 2, PIO_BASE);
    for (unsigned i = 0; i < PCI_NUM_PINS; i++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), i, qemu_allocate_irq(wired_irq, s, 32 + i));
        gpex_set_irq_num(GPEX_HOST(dev), i, 32 + i);
    }
    s->pci = PCI_HOST_BRIDGE(dev)->bus;
    s->dma_spaces = g_hash_table_new(g_direct_hash, g_direct_equal);
    pci_setup_iommu(s->pci, &dma_ops, s);
    s->entry = 0;
    if (machine->firmware) {
        ssize_t size = load_image_targphys(machine->firmware, FLASH_BASE, FLASH_SIZE);
        if (size <= 0) {
            error_report("cannot load kotl-ev9 flash image");
            exit(1);
        }
    }
    if (machine->kernel_filename) {
        uint64_t low, high;
        if (load_elf(machine->kernel_filename, NULL, NULL, NULL, &s->entry, &low, &high, NULL,
                     ELFDATA2LSB, EM_ALPHA, 0, 0) <= 0 ||
            low < DRAM_BASE || high > DRAM_BASE + machine->ram_size || s->entry < low ||
            s->entry >= high) {
            error_report("kotl-ev9 -kernel requires an Alpha ELF entirely in DRAM");
            exit(1);
        }
    }
    if (machine->initrd_filename) {
        error_report("kotl-ev9 has no legacy Alpha -initrd handoff; use PCIe storage");
        exit(1);
    }
    if (s->settings_file) {
        char *contents = NULL;
        gsize length = 0;
        GError *error = NULL;
        if (g_file_get_contents(s->settings_file, &contents, &length, &error)) {
            if (length == sizeof(s->settings)) {
                memcpy(s->settings, contents, length);
            } else {
                warn_report("kotl settings file has invalid size; firmware will use defaults");
            }
            g_free(contents);
        } else if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            error_report("cannot read kotl settings: %s", error->message);
            exit(1);
        }
        g_clear_error(&error);
    }
    if (s->variables_file) {
        char *contents = NULL;
        gsize length = 0;
        GError *error = NULL;
        if (g_file_get_contents(s->variables_file, &contents, &length, &error)) {
            if (length == sizeof(s->variables)) {
                memcpy(s->variables, contents, length);
            } else {
                warn_report(
                    "kotl variable file has invalid size; firmware will use an empty store");
            }
            g_free(contents);
        } else if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
            error_report("cannot read kotl EFI variable file: %s", error->message);
            exit(1);
        }
        g_clear_error(&error);
    }
    build_fdt(s);
    qemu_register_reset(reset_machine, s);
    qemu_input_handler_activate(qemu_input_handler_register(NULL, &firmware_keyboard));
    error_setg(&s->migration_blocker,
               "kotl-ev9 draft device and native CPU state is not migration compatible");
    migrate_add_blocker(&s->migration_blocker, &error_fatal);
}
static void iommu_class_init(ObjectClass *klass, const void *data)
{
    IOMMU_MEMORY_REGION_CLASS(klass)->translate = dma_translate;
}
static char *get_firmware_args(Object *object, Error **errp)
{
    return g_strdup(KOTL_MACHINE(object)->firmware_args);
}
static void set_firmware_args(Object *object, const char *value, Error **errp)
{
    if (strlen(value) > 1024) {
        error_setg(errp, "kotl-ev9 firmware arguments are limited to 1024 bytes");
        return;
    }
    KotlState *s = KOTL_MACHINE(object);
    g_free(s->firmware_args);
    s->firmware_args = g_strdup(value);
}
static char *get_settings_file(Object *object, Error **errp)
{
    return g_strdup(KOTL_MACHINE(object)->settings_file);
}
static void set_settings_file(Object *object, const char *value, Error **errp)
{
    KotlState *s = KOTL_MACHINE(object);
    g_free(s->settings_file);
    s->settings_file = value && value[0] ? g_strdup(value) : NULL;
}
static char *get_variables_file(Object *object, Error **errp)
{
    return g_strdup(KOTL_MACHINE(object)->variables_file);
}
static void set_variables_file(Object *object, const char *value, Error **errp)
{
    KotlState *s = KOTL_MACHINE(object);
    g_free(s->variables_file);
    s->variables_file = value && value[0] ? g_strdup(value) : NULL;
}
static void machine_class_init(ObjectClass *klass, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(klass);
    mc->desc = "Kotl EV9 experimental native Alpha reference platform (draft 0.1)";
    mc->init = machine_init;
    mc->default_cpu_type = ALPHA_CPU_TYPE_NAME("ev9");
    mc->default_ram_size = 512 * MiB;
    mc->default_ram_id = "kotl.dram";
    mc->min_cpus = 1;
    mc->max_cpus = MAX_HARTS;
    mc->default_cpus = 1;
    mc->no_cdrom = true;
    mc->no_floppy = true;
    mc->no_parallel = true;
    object_class_property_add_str(klass, "variables-file", get_variables_file, set_variables_file);
    object_class_property_set_description(klass, "variables-file",
                                          "Optional 64-KiB EFI variable backing file");
    object_class_property_add_str(klass, "settings-file", get_settings_file, set_settings_file);
    object_class_property_set_description(klass, "settings-file",
                                          "Optional 64-byte firmware settings backing file");
    object_class_property_add_str(klass, "firmware-args", get_firmware_args, set_firmware_args);
    object_class_property_set_description(
        klass, "firmware-args",
        "Firmware boot arguments placed in /chosen/bootargs for flash boot");
}
static const TypeInfo types[] = {
    {.name = TYPE_KOTL_MACHINE,
     .parent = TYPE_MACHINE,
     .instance_size = sizeof(KotlState),
     .class_init = machine_class_init},
    {.name = TYPE_KOTL_IOMMU,
     .parent = TYPE_IOMMU_MEMORY_REGION,
     .instance_size = sizeof(KotlDMA),
     .class_init = iommu_class_init},
};
DEFINE_TYPES(types)
