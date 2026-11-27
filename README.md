# Kotl QEMU

An experimental Alpha AXP emulator for the Kotl EV9 platform, built as overlays
and a reproducible patch set on QEMU 10.1.3.

The `kotl-ev9` machine provides the native direct-CSR privilege and exception
model, selectable 4 KiB/16 KiB CPU paging, KAIA interrupts, KTIMER, PCIe ECAM,
NVMe/xHCI connectivity, and a requester-isolated IOMMU. It supports the companion
standalone EFI and EDK II firmware. It does not yet boot native EV9 Linux.
The legacy Clipper machine remains available for Alpha PAL compatibility tests.
This snapshot uses the pre-PAL Kotl implementation; the later PAL-centric
platform specification is not fully implemented.

## Build

The current build scripts target Apple Silicon macOS with Xcode command line
tools, Python 3, Ninja, pkg-config, and Homebrew GLib, pixman and dtc. Building
the Alpha cross-compiler additionally requires GMP, MPFR and MPC. Dependencies
are expected under `/opt/homebrew`; other hosts need build-script adjustments.

```sh
./scripts/fetch-sources.sh
make toolchain
make qemu-kotl
make kotl-payload
make run-kotl
make test-kotl
```

The emulator is `build/qemu-kotl/qemu-system-alpha`. The native payload reports
`KOTL EV9 NATIVE TEST COMPLETE` and powers off. Integration tests exercise real
NVMe DMA, permission faults, eight-hart startup, interrupts and device reset;
qtest/QMP checks need local Unix sockets. Builds and upstream downloads remain
inside ignored local directories. No system-wide installation is required.

## Use with firmware

Keep the three companion checkouts beside one another:

```text
kotl-qemu/
kotl-firmware/
kotl-edk2/
```

Build QEMU here, then follow the firmware or EDK II repository's README. Those
repositories use this emulator through `KOTL_QEMU`; their graphical run targets
attach Bochs display and NVMe devices. The emulator's Cocoa window supports
firmware keyboard input; VNC is also enabled. Exit a serial `-nographic` session
with Ctrl-a x.

## Sources and limits

`qemu/` contains the board/CPU overlays, pinned source checksums, core patch and
native test payload. `scripts/` prepares and builds the upstream tree; `tests/`
contains the hardware regression. See [implementation details](qemu/IMPLEMENTATION.md)
and [the provisional hardware bindings](docs/kotl-ev9-qemu-bindings.md).

This is a functional prototype, not a cycle-accurate EV9 model or a platform
conformance claim. Full PAL mode, MSI remapping, IOMMU queues, Secure Boot,
complete peripheral coverage and migration support are not implemented in
this snapshot. Upstream sources are fetched separately and verified against
committed checksums; generated trees and binaries are not committed.

## Development with Codex

OpenAI Codex was used extensively for the Kotl-specific implementation and
porting work, debugging, integration tests and documentation. Upstream QEMU,
EDK II and other dependencies retain their original authorship and licenses.

## License

QEMU changes retain their GPL notices; the upstream GPL license is included in
`LICENSE`. Original test/build helpers retain their own notices. Preserve all
file-level licenses when redistributing or modifying the project.
