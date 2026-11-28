# Kotl EV9 implementation status

This revision follows the supplied Markdown Platform, Architecture/RTL and
21564/Z1 specifications after their consistency corrections. The emulator
implements the PAL hardware foundation and developer test boot path; a
production firmware stack and OS PAL personality remain separate work.

## Implemented

- Physical F-mode reset, FMODEL=0, no banked/shadow integer register file.
  Privileged register operations, PLD/PST and XRET are F-only. V is rejected.
- Boot-fixed FMODEL=1/2 activation, immutable F-only RX PAL code, PAL vectors
  for synchronous traps, privileged/unprivileged calls and interrupts. Full-PAL
  hides EV9 additions from K/U and exposes legacy IMPLVER/AMASK values there.
  IMB/RDUNIQUE/WRUNIQUE have selectable fast paths; all other calls enter F.
- Hardware walkers for native 4/8/16 KiB and legacy 8 KiB formats, correct
  split roots, canonical addresses, native A/D bits 6/7, original legacy
  permissions and software bits, superpages, atomic native PTE updates,
  SUM/MXR and PMA permission intersections. F remains untranslated.
- Revised AMO and BITM encodings, 32/64-bit signed/unsigned min/max, CAS and
  paired CAS128 operand semantics, RMB/SPECB/ICSYNC and cache-line operations.
  AMOs reject device/noncacheable PTE attributes or non-atomic physical memory.
  RPCC uses the selected part's virtual cycle frequency and Alpha offset.
- Direct local timer and software IPI causes, KAIA external interrupts,
  secondary PAL reset, part identification and legal topology limits.
- GPEX PCIe, real NVMe/xHCI/Bochs endpoints, four UARTs, device-tree discovery.
  IOMMU default-deny RID contexts, all native granularities and explicit legacy
  domains, protected PAL-region DMA exclusion, requester-specific MSI/MSI-X
  remapping, fault rings and synchronous invalidation queues.
- `pal-image=FILE`: bounded canonical KPAL/SHA-384 verification under Permissive
  policy; protected loaded code, per-hart scratch and read-only PAL information;
  a real F-mode ROM sets the hardware registers and enters PAL reset via XRET.
  It supplies a small discoverable direct F-level KSI subset.
- Existing keyboard, configuration, variable and RTC MMIO backends retained.
  Their presence does not constitute UEFI driver or runtime-service support.

The binding document identifies provisional fields where the specifications
have not assigned binary encodings. Software must not assume those fields are
an approved platform ABI.

## Validation

Run from the repository root:

```sh
make test-architecture  # real F/PAL/K/U execution, each CPU page-table format
make test-pal-image    # PAL reset ABI, KSI and malformed-image rejection
make test-kotl         # real device DMA/MSI plus QMP/qtest controller checks
```

The architecture matrix tests native 4/8/16 KiB and legacy full-PAL, including
precise fault PCs, timer/IPI delivery, K/U privilege restrictions, PAL calls,
read-only pages, immutable active code and secondary PAL entry, including a sixteen-core Z1 configuration and rejection
of unsupported core/SMT combinations. It also checks
that AMOs cannot bypass a device-attributed mapping of RAM.

Device tests issue actual NVMe Identify DMA in each IOMMU format, use real
NVMe MSI-X and EDU MSI, and check requester isolation, bad remap targets,
fault queue overflow, level interrupt acknowledgement, ordered invalidations,
error repair, reset, topology discovery and migration rejection. A real EDU
MSI also checks that both queues honor retained-PMA restrictions added after
the queues were configured, then retry correctly after those restrictions
are removed. PMA changes invalidate existing IOMMU mappings. The PAL loader
tests both modes and initial fast-path states, reset registers and retained KSI
calls, plus invalid ranges, flags, features, digests and reserved fields.

The existing workspace Clipper EFI/storage smoke suite is also run against
this emulator to guard the unchanged legacy Alpha path. These checks establish
specific functional behavior, rather than full ISA/platform conformance.

## Remaining work

- The companion standalone firmware now uses physical F-mode UEFI, v2 IOMMU
  contexts and resident PAL selection/ExitBootServices/Enter. Its QEMU-derived
  personality boots a small K payload; complete OSF/1 and Linux/GRUB support,
  external image staging and the full KSI lifecycle remain work. The EDK II
  checkout now runs upstream DXE at F with cooperative timers and identity
  runtime services; non-identity OS runtime calls still need a PAL broker.
- Enforced signature/Db/Dbx verification, protected persistent minimum SVNs,
  authenticated update/rollback handling, TPM measurement and production PAL
  install/confirm lifecycle. The test loader's minimum SVN is zero for all
  personalities and it intentionally skips signature authentication.
- Full PCH/on-SoC peripheral set, 64 MiB flash backing/update engine, reset-stage
  DDR training state, platform power/security/RAS and debug interfaces.
- Programmable PMU selectors/counters and overflow handling, trigger registers,
  optional software TLB refill (not advertised), complete architecture audit.
- Strict reservation-granule invalidation for LL/SC, including same-value writes
  and DMA; weak-memory/FP conformance tests. QEMU's inherited value-based LL/SC
  does not establish the specification's stronger reservation contract.
- Cache hierarchy/timing and noncoherent instruction-cache behavior. Cache and
  speculation operations have functional effects/barriers; no timing/security
  model or cache-policy simulation is claimed. SMT is functional scheduling.
- Frozen controller schemas, migration state ABI, comprehensive negative and
  multicore architectural conformance testing.

## Source and reproducibility

`hw/alpha/kotl-ev9.c` models the board/controllers. `target/alpha/kotl-ev9.[ch]`
implements privileged helpers, traps, PMAs and walkers. `hw/alpha/kotl-pal-*`
is the developer boot agent/ROM. `patches/0001-kotl-ev9-core.patch` holds upstream
translator, CPU and build integration; `patches/manifest.json` records original
and patched SHA-256 hashes.

`prepare-qemu.py` verifies pinned archives, applies the patch and copies overlays;
it refuses to overwrite unknown local edits. Use `--source-dir PATH` for a
fresh extraction. After intentional upstream integration edits, run
`python3 scripts/update-qemu-patch.py` to refresh the patch/manifest, then verify
preparation from a fresh source directory. The helper reads only the recorded
upstream files; overlays are tracked directly.

Regenerate the checked-in PAL ROM after changing its assembly with
`python3 scripts/generate-pal-rom.py`. Ordinary QEMU builds use the generated
header and need no Alpha toolchain. Test payloads do require that toolchain.
Generated trees, binaries and downloaded dependencies remain untracked.

OpenAI Codex assisted this work. Preserve the upstream and file-level licenses.
