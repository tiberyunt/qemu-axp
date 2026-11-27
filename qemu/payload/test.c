/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <stddef.h>
#define RAM 0x100000000ULL
#define SYS 0x02000000ULL
#define KAIA 0x03000000ULL
#define TIMER 0x04000000ULL
#define UART 0x10000000ULL
#define MMIO64(a) (*(volatile uint64_t *)(a))
#define READ_CSR(csr)                                                                              \
    ({                                                                                             \
        register uint64_t value __asm__("$1");                                                     \
        __asm__ volatile(".long 0x64200000 | %1" : "=r"(value) : "i"(csr) : "memory");             \
        value;                                                                                     \
    })
#define WRITE_CSR(csr, v)                                                                          \
    do {                                                                                           \
        register uint64_t value __asm__("$1") = (v);                                               \
        __asm__ volatile(".long 0x74010000 | %1" ::"r"(value), "i"(csr) : "memory");               \
    } while (0)
extern void trap_entry(void), _start(void), try_execute(uint64_t), execute_recovery(void);
static volatile uint64_t secondary_seen[8], ipi_seen[8], timer_seen;
static volatile uint64_t expected_fault, faults, ksi_seen, recovery;
static void barrier(void)
{
    __asm__ volatile("mb" ::: "memory");
}
static void putc(char c)
{
    while (!(*(volatile uint8_t *)(UART + 5) & 32)) {
    }
    *(volatile uint8_t *)UART = c;
    barrier();
}
static void text(const char *s)
{
    while (*s) {
        if (*s == '\n')
            putc('\r');
        putc(*s++);
    }
}
static void fail(const char *message)
{
    text("FAIL: ");
    text(message);
    text("\n");
    MMIO64(SYS + 0x100) = 0x3333;
    for (;;) {
        __asm__ volatile(".long 0x04000001");
    }
}
static void check(int condition, const char *message)
{
    if (!condition)
        fail(message);
    text("PASS: ");
    text(message);
    text("\n");
}
void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}
void *memset(void *dst, int value, size_t n)
{
    uint8_t *d = dst;
    while (n--)
        *d++ = value;
    return dst;
}
static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static uint64_t be64(const uint8_t *p)
{
    return ((uint64_t)be32(p) << 32) | be32(p + 4);
}
static int equal(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}
static unsigned length(const char *s)
{
    unsigned n = 0;
    while (s[n])
        n++;
    return n;
}
static void test_fdt(const uint8_t *fdt)
{
    check(be32(fdt) == 0xd00dfeed, "firmware receives a valid FDT");
    const uint8_t *p = fdt + be32(fdt + 8), *end = fdt + be32(fdt), *strings = fdt + be32(fdt + 12);
    int memory = 0, uart = 0, pcie = 0, cpus = 0, is_memory = 0;
    while (p + 4 <= end) {
        uint32_t token = be32(p);
        p += 4;
        if (token == 1) {
            const char *name = (const char *)p;
            is_memory = equal(name, "memory@100000000");
            if (name[0] == 'c' && name[1] == 'p' && name[2] == 'u' && name[3] == '@')
                cpus++;
            if (equal(name, "serial@10000000"))
                uart = 1;
            if (equal(name, "pcie@40000000"))
                pcie = 1;
            p += (length(name) + 4) & ~3U;
        } else if (token == 2)
            is_memory = 0;
        else if (token == 3) {
            uint32_t n = be32(p), off = be32(p + 4);
            p += 8;
            if (is_memory && equal((const char *)(strings + off), "reg") && n == 16 &&
                be64(p) == RAM && be64(p + 8) == MMIO64(SYS + 48))
                memory = 1;
            p += (n + 3) & ~3U;
        } else if (token == 9)
            break;
        else if (token != 4)
            fail("FDT structure tokens");
    }
    check(memory && uart && pcie && cpus == (int)MMIO64(SYS + 16),
          "FDT describes DRAM, UART, PCIe and hart topology");
}
void kotl_trap(void)
{
    uint64_t cause = READ_CSR(3), hart = READ_CSR(8);
    if (cause >> 63) {
        uint64_t irq = *(volatile uint32_t *)(KAIA + 0x10000 + hart * 0x1000);
        if (irq == 2) {
            MMIO64(TIMER + 0x100 + hart * 8) = UINT64_MAX;
            timer_seen++;
        } else if (irq == 3) {
            MMIO64(TIMER + 0x1000 + hart * 8) = 0;
            ipi_seen[hart]++;
        } else
            fail("unexpected native interrupt");
        return;
    }
    if (expected_fault) {
        if (cause != expected_fault)
            fail("wrong native trap cause");
        faults++;
        expected_fault = 0;
        if (recovery) {
            WRITE_CSR(2, recovery);
            recovery = 0;
        } else
            WRITE_CSR(2, READ_CSR(2) + 4);
        /* A rejected U-level CSR access resumes in K for this test. */
        if (!(READ_CSR(12) & 0x300))
            WRITE_CSR(12, 0x100);
        return;
    }
    if (READ_CSR(4) == 0x100) {
        ksi_seen++;
        WRITE_CSR(12, 0x100);
        return;
    }
    fail("unexpected native exception");
}
static void test_atomics(void)
{
    volatile uint64_t *address = (void *)(RAM + 0x90000);
    *address = 40;
    register uint64_t value __asm__("$2") = 2;
    register uint64_t addr __asm__("$3") = (uint64_t)address;
    register uint64_t result __asm__("$4");
    /* OPC02, Ra=2, Rb=3, Rc=4, ADD64 fn=0. */
    __asm__ volatile(".long 0x08430004" : "=r"(result) : "r"(value), "r"(addr) : "memory");
    check(result == 40 && *address == 42, "EV9 atomic add 64");
    result = 42;
    value = 99;
    addr = (uint64_t)address;
    __asm__ volatile(".long 0x084300a4" : "+r"(result) : "r"(value), "r"(addr) : "memory");
    check(result == 42 && *address == 99, "EV9 compare-and-swap 64 success");
    result = 42;
    value = 7;
    addr = (uint64_t)address;
    __asm__ volatile(".long 0x084300a4" : "+r"(result) : "r"(value), "r"(addr) : "memory");
    check(result == 99 && *address == 99, "EV9 compare-and-swap 64 mismatch");
    *address = 0x80000001U;
    value = 1;
    addr = (uint64_t)address;
    __asm__ volatile(".long 0x08430204" : "=r"(result) : "r"(value), "r"(addr) : "memory");
    check(result == 0xffffffff80000001ULL && *address == 0x80000002U,
          "EV9 atomic add 32 sign extension");
    address[0] = 1;
    address[1] = 2;
    register uint64_t desired_lo __asm__("$2") = 3, desired_hi __asm__("$3") = 4;
    register uint64_t ptr __asm__("$6") = (uint64_t)address;
    register uint64_t expected_lo __asm__("$4") = 1, expected_hi __asm__("$5") = 2;
    __asm__ volatile(".long 0x08460404"
                     : "+r"(expected_lo), "+r"(expected_hi)
                     : "r"(desired_lo), "r"(desired_hi), "r"(ptr)
                     : "memory");
    check(expected_lo == 1 && expected_hi == 2 && address[0] == 3 && address[1] == 4,
          "EV9 compare-and-swap 128");
}
static void test_mmu(void)
{
    uint64_t *root = (void *)(RAM + 0x20000), *l2 = (void *)(RAM + 0x24000),
             *l1 = (void *)(RAM + 0x28000), *l0 = (void *)(RAM + 0x2c000);
    memset(root, 0, 0x10000);
    root[0] = (RAM + 0x24000) | 1;
    l2[0] = (RAM + 0x28000) | 1;
    l1[0] = 15;             /* flash, SRAM */
    l1[1] = 0x02000000 | 7; /* system controller, KAIA */
    l1[2] = 0x04000000 | 7;
    l1[8] = 0x10000000 | 7;
    l1[128] = RAM | 15; /* 32 MiB identity map for page tables and test data */
    l1[48] = (RAM + 0x2c000) | 1;
    l0[0] = (RAM + 0x80000) | 3; /* Read-only, non-executable 16 KiB page. */
    barrier();
    WRITE_CSR(5, RAM + 0x20000);
    WRITE_CSR(0, 0x102);
    MMIO64(RAM + 0x80000) = 0xfeedc0de;
    check(MMIO64(0x60000000) == 0xfeedc0de, "native 16 KiB page-table translation");
    check((l0[0] & 32) != 0 && (l1[128] & 96) == 96, "hardware accessed and dirty bits");
    expected_fault = 5;
    barrier();
    MMIO64(0x60000000) = 0xbad;
    check(faults == 2 && !expected_fault && MMIO64(RAM + 0x80000) == 0xfeedc0de,
          "read-only page fault and native ERET");
    l0[0] = (RAM + 0x84000) | 7;
    MMIO64(RAM + 0x84000) = 0xcafebabe;
    barrier();
    WRITE_CSR(11, 0);
    check(MMIO64(0x60000000) == 0xcafebabe, "native TLB invalidation");
    expected_fault = 5;
    recovery = (uint64_t)execute_recovery;
    barrier();
    try_execute(0x60000000ULL);
    check(faults == 3 && !expected_fault, "non-executable page fault");
    l0[1] = (RAM + 0x84000) | 0x1f;
    *(volatile uint32_t *)(RAM + 0x84000) = 0x6bfa8001;
    barrier();
    WRITE_CSR(11, 0);
    WRITE_CSR(0, 0x106);
    (void)MMIO64(0x60004000);
    expected_fault = 5;
    recovery = (uint64_t)execute_recovery;
    barrier();
    try_execute(0x60004000ULL);
    check(faults == 4 && !expected_fault, "supervisor execute prevention after a data TLB fill");
    WRITE_CSR(0, 0x102);
    expected_fault = 5;
    barrier();
    (void)MMIO64(0x60004000);
    check(faults == 5 && !expected_fault, "supervisor access prevention");
    l2[1] = 3;
    barrier();
    WRITE_CSR(11, 0);
    check(*(volatile uint32_t *)0x1000000000ULL == *(volatile uint32_t *)0,
          "native 64 GiB large-page translation");
    WRITE_CSR(0, 0x100);
}
void kotl_main(uint64_t hart, const uint8_t *fdt, uint64_t argument)
{
    WRITE_CSR(1, (uint64_t)trap_entry);
    if (hart) {
        secondary_seen[hart] = argument;
        barrier();
        MMIO64(KAIA + 0x10000 + hart * 0x1000 + 0x200) = 1ULL << 3;
        WRITE_CSR(0, 0x301);
        for (;;)
            __asm__ volatile(".long 0x04000001");
    }
    text("Kotl EV9 native QEMU bring-up\n");
    check(READ_CSR(0) == 0x300 && READ_CSR(8) == 0, "F-level reset and native CSR instructions");
    check(MMIO64(SYS) == 0x4b4f544c455639ULL, "EV9 system controller identity");
    MMIO64(RAM + 0x1000) = 0x123456789abcdef0ULL;
    check(MMIO64(RAM + 0x1000) == 0x123456789abcdef0ULL, "DRAM above 4 GiB");
    volatile uint64_t *unaligned = (void *)(RAM + 0x1013);
    *unaligned = 0xabcdef0123456789ULL;
    check(*unaligned == 0xabcdef0123456789ULL, "native unaligned access within a cache line");
    test_fdt(fdt);
    uint64_t t = MMIO64(TIMER);
    while (MMIO64(TIMER) == t) {
    }
    check(READ_CSR(10) == 24000000 && MMIO64(TIMER + 8) == 24000000,
          "24 MHz KTIMER and native time CSR");
    check(MMIO64(0x30000000) == 0, "IOMMU resets to default deny");
    uint32_t id = *(volatile uint32_t *)0x40000000;
    check(id != 0 && id != UINT32_MAX, "PCIe ECAM host bridge");
    int device = 0;
    for (unsigned slot = 1; slot < 32; slot++) {
        uint32_t class = *(volatile uint32_t *)(0x40000000ULL + (slot << 15) + 8);
        if ((class >> 8) == 0x010802 || (class >> 8) == 0x0c0330)
            device++;
    }
    if (device)
        text("PASS: PCIe NVMe/xHCI endpoints discoverable\n");
    WRITE_CSR(13, (uint64_t)trap_entry);
    WRITE_CSR(0, 0x100);
    __asm__ volatile(".long 0x04000002" ::: "memory");
    check(ksi_seen == 1 && READ_CSR(0) == 0x100, "K-to-F service trap and return");
    expected_fault = 7;
    barrier();
    WRITE_CSR(0, 0);
    (void)READ_CSR(0);
    check(faults == 1 && !expected_fault && READ_CSR(0) == 0x100,
          "U-level privileged CSR access rejected");
    test_atomics();
    test_mmu();
    expected_fault = 7;
    barrier();
    __asm__ volatile(".long 0x83ff0000" ::: "memory");
    check(faults == 6 && !expected_fault, "legacy VAX floating-point load rejected");
    expected_fault = 7;
    barrier();
    __asm__ volatile(".long 0x53ff0540" ::: "memory");
    check(faults == 7 && !expected_fault, "legacy VAX floating-point sqrt rejected");
    MMIO64(KAIA + 0x10000 + 0x200) = (1ULL << 2) | (1ULL << 3);
    MMIO64(TIMER + 0x100) = MMIO64(TIMER) + 24000;
    WRITE_CSR(0, 0x101);
    while (!timer_seen)
        __asm__ volatile(".long 0x04000001");
    check(timer_seen == 1, "KAIA timer interrupt, WFI and ERET");
    uint64_t count = MMIO64(SYS + 16);
    for (unsigned i = 1; i < count; i++) {
        MMIO64(SYS + 0x1000 + i * 32) = (uint64_t)_start;
        MMIO64(SYS + 0x1008 + i * 32) = 0x9000 + i;
        MMIO64(SYS + 0x1018 + i * 32) = 1;
        uint64_t deadline = MMIO64(TIMER) + 24000000;
        while (secondary_seen[i] != 0x9000 + i) {
            if (MMIO64(TIMER) > deadline)
                fail("secondary hart startup timeout");
            barrier();
        }
        MMIO64(TIMER + 0x1000 + i * 8) = 1;
        while (!ipi_seen[i]) {
            if (MMIO64(TIMER) > deadline)
                fail("IPI timeout");
            barrier();
        }
    }
    check(count == 1 || secondary_seen[count - 1] == 0x9000 + count - 1,
          "secondary hart startup and per-hart IPI");
    text("KOTL EV9 NATIVE TEST COMPLETE\n");
    MMIO64(SYS + 0x100) = 1;
    for (;;)
        __asm__ volatile(".long 0x04000001");
}
