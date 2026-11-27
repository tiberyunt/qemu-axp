# Kotl EV9 QEMU prototype

A separately implemented `kotl-ev9` machine and `ev9` CPU model on pinned QEMU
10.1.3. This follows the platform document's first emulator milestone and adds
native CPU/MMU, interrupt, PCIe and IOMMU experiments. It is not a complete
implementation of the platform specification. The companion EDK II firmware
boots on this machine; native EV9 Linux remains unfinished.

## Build and run

On the current Apple Silicon macOS host, QEMU and cross-compiler builds are local
to the workspace. Requirements: Xcode command line tools, Python 3, Ninja,
pkg-config, Homebrew glib, pixman and dtc (libfdt). libslirp is used for the
existing Clipper regression's NIC test. The Alpha cross-compiler is the same
one used by the existing firmware.

```sh
./scripts/fetch-qemu.sh       # download exact upstream sources/dependencies
make qemu-kotl                # prepare, patch and build the Alpha emulator
make kotl-payload             # build the native flash test image
make run-kotl                 # four cores / two threads each, native bring-up test
make test-kotl                # CPU, MMIO, PCIe, DMA and QMP integration checks
make run-kotl-efi             # native EFI flash firmware, NVMe application boot
make test-kotl-efi            # native EFI integration tests
make run-kotl-efi-display     # graphical EFI, F10 setup and F12 boot menu
make test-kotl-ui             # GOP, keyboard, automatic ESP discovery
make test-kotl-setup          # BIOS setup and persistent configuration tests
make test-events              # shared EFI event and keyboard tests
make test-variables           # EFI variable persistence/runtime tests
make test-relocations         # rebased/nested EFI applications and malformed tables
```

The native payload prints `KOTL EV9 NATIVE TEST COMPLETE` and powers off on
success. `make test-kotl` uses local Unix sockets for qtest/QMP. The harness
requires permission to create local sockets when executed in a restricted
sandbox. No remote service is contacted by the tests.

Example with standard NVMe and USB devices:

```sh
build/qemu-kotl/qemu-system-alpha -M kotl-ev9 -cpu ev9 -m 512M \
  -smp 8,sockets=1,cores=4,threads=2 -nographic -nic none \
  -bios build/kotl-payload/native-test.bin \
  -drive if=none,id=boot,format=raw,file=build/alpha-esp.img,snapshot=on \
  -device nvme,drive=boot,serial=KOTLBOOT \
  -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0
```

This example uses the hardware test payload and proves device discovery. The bring-up payload is not an NVMe UEFI
boot manager. The integration harness separately programs NVMe admin queues,
executes Identify through the real DMA path, and verifies IOMMU isolation.

The machine starts at flash address zero in native F level, with translation
and interrupts off. `a0` is the hart ID and `a1` is the physical DTB address.
Secondary harts are stopped until released by the draft mailbox interface.
`-kernel` is a debugging convenience for a native Alpha ELF loaded entirely in
DRAM; it bypasses the flash reset entry. The `firmware-args` machine property populates `/chosen/bootargs` in the DTB;
`-M kotl-ev9,firmware-args=selftest` selects the EFI embedded test, and `shell`
selects its serial monitor. Default EFI boot reads NVMe. This property permits
flash-only boots without the `-kernel` requirement imposed by `-append`.
`-initrd` is rejected because the old
Clipper boot parameter convention does not apply to this platform.

## Implemented

- A separate machine with 16 MiB read-only boot flash at zero, 2 MiB SRAM at
  0x01000000, and 64 MiB to 128 GiB RAM starting at 4 GiB.
- Four MMIO 16550 UARTs starting at 0x10000000; no ISA bridge or legacy chipset.
- Native privilege status, trap vectors, EPC/cause/value, trap return, WFI,
  K-to-F service trap transport, and user CSR access checks.
- A draft four-level 48-bit VA/PA MMU: 16 KiB, 32 MiB and 64 GiB leaves,
  permission checks, accessed/dirty updates, TLB invalidation, supervisor
  access/execute restrictions, and selectable 4 KiB/16 KiB granules. QEMU's
  internal TLB caches 4 KiB pieces.
- Mandatory baseline Alpha BWX/MVI/FIX/CIX inherited from the CPU model;
  VAX FP arithmetic, memory operations and VAX-only FIX conversions/sqrt trap.
- Draft 32/64-bit atomic add, swap, AND, OR, XOR and CAS, plus paired-register
  128-bit CAS, using TCG atomics. Requested acquire/release bits currently
  receive stronger sequentially consistent barriers.
- KAIA: 1023 sources, per-hart pending/enabled files, software injection,
  priority/route/edge configuration, and PCI INTx/UART interrupt routing.
- A 24 MHz KTIMER, per-hart compare events, IPIs, reset/power-off and hart start.
- GPEX PCIe ECAM at 0x40000000, a PIO aperture at 0x50000000, 32-bit MMIO at
  0x80000000 and a 64-bit MMIO window starting at 1 TiB.
- Per-requester, default-deny IOMMU address spaces with permission-checked
  native-format page tables, invalidation, and fault registers/interrupt.
- A generated DTB describing RAM, CPU topology, UARTs, controller blocks,
  PCIe ranges, interrupt maps and IOMMU requester mapping.
- Explicit migration blocking while native CPU/device state lacks a migration ABI.

## Validation

The packaged build passes three native guest scenarios (one hart, eight harts,
and PCIe NVMe/xHCI), totaling 85 guest assertions, plus 21 qtest/QMP checks.
Those include CPU permission faults and CAS128, actual NVMe Identify DMA,
default-deny/read-only IOMMU enforcement, device-tree export, reset and migration
blocking. All 39 existing Clipper EFI/storage scenarios also pass using the
modified emulator. The patch applies cleanly to original upstream files and
matches the recorded output hashes. These are integration checks, not a full
EV9 or UEFI conformance suite.

## Draft ABI and limits

The platform document does not assign instruction encodings, CSR/PTE bit
layouts, or controller register maps. This implementation uses explicitly
provisional definitions documented in
[the draft bindings](../docs/kotl-ev9-qemu-bindings.md). It does not silently
freeze or modify the supplied platform specification.

Not implemented: the legacy 8 KiB PAL compatibility model and transition,
complete firmware KSI services, native OS handoff,
RMB/cache-management/speculation-barrier additions, zero-extension additions,
MSI/MSI-X interrupt remapping, IOMMU fault queues, 8 KiB DMA domains, complete EFI runtime
services, devicetree schema conformance, SMBIOS/ACPI, secure/measured boot,
flash updates, or the full on-SoC peripherals. DMA into MMIO, including MSI
files, is denied; IRQ injection is available to the CPU through KAIA. Standard
PCI endpoints may use INTx or polling during this phase.

The model is functional and does not simulate cache hierarchy, SMT contention,
DDR training, weak-memory axioms or microarchitectural security guarantees.
Full IEEE 754-2008 conformance has not been established. No platform conformance
claim follows from the bring-up tests.

## Source layout and reproducibility

- `hw/alpha/kotl-ev9.c`: board, interrupt/timer/controller and IOMMU model.
- `target/alpha/kotl-ev9.c` and `.h`: native CPU helpers and draft CSR definitions.
- `patches/0001-kotl-ev9-core.patch`: CPU/translator/build integration against
  upstream QEMU 10.1.3, including the EV9 atomic decoder.
- `patches/manifest.json`: original and patched hashes for each upstream file.
- `sources.sha256`: pinned archive hashes, including the three QEMU build dependencies.
- `payload/`: independent bare-metal Alpha tests, built with the local cross-compiler.

`prepare-qemu.py` verifies downloads, applies the patch, copies the overlay and
prepares pinned subprojects. Repeating it is safe; it refuses to replace source
files with unrecognized edits. All generated source/build trees are ignored
under `third_party/` and `build/`. The tracked overlay and patch are the reviewable
implementation. No installed QEMU binary is modified.

Preparation was also tested against a fresh extraction, independent of the
working source tree. The modified emulator is checked with the existing
Clipper/EFI smoke suite as well as the new native tests.

The QEMU extension sources and integration patch are GPL-2.0-or-later, alongside
upstream QEMU's applicable licenses. The standalone payload and helper scripts
are covered by the repository's MIT license.

## Native EFI firmware

The standalone [native firmware](../firmware/kotl/README.md) boots from flash,
installs native identity page tables and enters K privilege. Its resident F-level
service layer supplies version/probe, serial, virtual time, native-model selection,
reset and shutdown. A polled NVMe driver reads a GPT/FAT32 ESP through six private
IOMMU-mapped DMA pages. ExitBootServices disables NVMe bus mastering and restores
default-deny DMA. The EFI app independently checks the published DTB, allocation
addresses and retained runtime services. EDK II, PAL compatibility and complete
platform KSI coverage remain pending.

The native EFI display path uses QEMU's existing `bochs-display` PCI endpoint,
1024×768 GOP, and an antialiased Noto Sans Mono console. The F12 menu inventories
valid Alpha EFI images across GPT ESPs, NVMe namespaces and controllers. QEMU UI
key events are delivered through the draft syscon keyboard mailbox; serial
terminals can send F12 as an escape sequence. Cocoa (on macOS) and VNC are built
in; virtio-gpu and USB keyboard firmware drivers remain pending.

F10 opens the BIOS-style Main/Boot/Console/Exit setup. The optional machine
property `settings-file` backs its 64-byte configuration record; without a file,
the record survives guest reset but not process exit. Writes stage separately
and commit only on an explicit Save command. A failed host-file save reports an
error without replacing the committed record. This is a draft configuration
backend; standard boot-variable integration and flash journaling remain pending. Tests use
isolated files and do not touch the run target's configuration.

The optional `variables-file=PATH` machine property provides a separate 64 KiB
EFI-variable backend. It is not a boot-disk write path: guest NVMe remains
read-only and disabled after ExitBootServices. The firmware supports general
volatile/nonvolatile variable APIs, access attributes, enumeration and runtime
visibility; authenticated writes and standard boot-variable interpretation are
pending. Both configuration backends request consistent, durable host-file
replacement and expose commit failures to firmware.

The EFI core also has cooperative events, timers, TPL dispatch and WaitForKey.
Hardware timer/event preemption remains pending; the emulator's KTIMER primitive
is unchanged. See the native firmware README for execution limits and tests.

The shared EFI loader now supports HIGHLOW/DIR64 base relocation and 16 nested/
simultaneous application images. The converter emits checked Alpha GOT and
absolute fixups from retained static ELF relocations; it does not require QEMU
CPU changes. The relocation suite runs on both machine types, including an
additional check on the installed unmodified QEMU Clipper binary. Device-path
loading, complete EFI image lifecycle and OS handoff remain pending.
