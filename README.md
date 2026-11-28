# Kotl QEMU

An experimental Alpha AXP emulator for the Kotl EV9 platform, implemented as
source overlays and a reproducible patch on QEMU 10.1.3.

This checkout implements the revised PAL hardware foundation: physical F-mode
reset, F-only privileged instructions, boot-fixed PAL/full-PAL selection,
PAL exception vectors, native 4/8/16 KiB and legacy 8 KiB hardware walkers,
KAIA/KTIMER, PCIe, requester-isolated DMA and MSI/MSI-X remapping. It includes
an unsigned PAL image developer loader and executable architectural tests.
It does not yet boot Linux on Kotl or supply an OSF/1 PAL personality.

## Build and run

The current scripts target Apple Silicon macOS with Xcode command line tools,
Python 3, Ninja, pkg-config and Homebrew GLib, pixman and dtc. Building the
Alpha cross-compiler also requires GMP, MPFR and MPC. Dependencies are expected
under `/opt/homebrew`; other hosts need build-script adjustments.

```sh
make toolchain       # only needed if the local Alpha toolchain is absent
make qemu-kotl
make run-kotl        # architectural payload on eight Z1-lite threads
make test-architecture
make test-pal-image
make test-kotl
```

Builds reuse unchanged outputs. Downloads, generated source, test images and
binaries stay in ignored local directories; nothing is installed system-wide.
The emulator is `build/qemu-kotl/qemu-system-alpha`. The architectural payload
prints `KOTL EV9 ARCHITECTURE TEST COMPLETE` and powers off. The hardware tests
use local Unix sockets for QMP/qtest.

`part=21564` is the default (four cores, one thread each). `part=z1` supports up
to sixteen cores; `part=z1-lite` supports four cores and two threads each.
`model=pal|full-pal` selects the requested boot model. Hardware still resets
with FMODEL=0; firmware must activate a protected PAL image.

## Boot a PAL image

For a raw, PPI-compatible PAL payload:

```sh
python3 scripts/make-pal-image.py pal.bin pal.kpal
build/qemu-kotl/qemu-system-alpha \
  -M kotl-ev9,model=full-pal,pal-image=pal.kpal \
  -m 128M -smp 4,sockets=1,cores=4,threads=1 \
  -display none -serial stdio -monitor none -nic none
```

This is a Permissive developer boot agent. It checks canonical SHA-384,
header/range/feature/model constraints and installs protected code, scratch
memory and PAL information before executing the firmware-to-PAL transition.
Signature authentication, persistent SVN policy, TPM measurement and production
UEFI staging are pending. A raw Linux or GRUB binary is not a PAL image.
`make test-pal-image` creates small working images under `build/pal-image/`.

## Companion firmware

The sibling `kotl-firmware` repository now runs UEFI physically at F level and
provides a QEMU-derived resident Kotl PAL with retained UEFI handoff tests. The
`kotl-edk2` repository also runs upstream DXE physically at F, with cooperative
timers, identity runtime services and the same resident PAL handoff.
The original workspace emulator/firmware baseline is separate and unchanged.
The legacy QEMU `clipper` machine remains available for existing Alpha firmware.

See [implementation status](qemu/IMPLEMENTATION.md) and
[provisional bindings](docs/kotl-ev9-qemu-bindings.md) for the tested scope,
remaining work and encodings still left open by the supplied specifications.
This is a functional emulator, with no cycle-accuracy or full platform
conformance claim. Migration is explicitly blocked until a state ABI exists.

## Development with Codex

OpenAI Codex was used extensively for the Kotl-specific implementation and
porting work, debugging, integration tests and documentation. Upstream QEMU,
EDK II and other dependencies retain their original authorship and licenses.

## License

QEMU changes retain their GPL notices; the upstream GPL license is included in
`LICENSE`. Original test/build helpers retain their own notices. Preserve all
file-level licenses when redistributing or modifying the code.
