# Kotl EV9 QEMU sources

See the [repository README](../README.md) for build and PAL boot commands,
[implementation status](IMPLEMENTATION.md) for validation and remaining work,
and [hardware bindings](../docs/kotl-ev9-qemu-bindings.md) for provisional ABI
encodings. The normative architecture/platform/part specifications are in
[`docs/`](../docs/).

`target/alpha/` and `hw/alpha/` are copied over pinned upstream QEMU by
`../scripts/prepare-qemu.py`. `patches/` integrates the CPU translator and board
with the upstream tree. `payload/` contains real F/PAL/K/U architectural tests.
The generated PAL test ROM is checked in so building the emulator alone does
not require the Alpha cross-compiler.

OpenAI Codex assisted the implementation, debugging, tests and documentation.
Upstream authorship and licenses remain unchanged.
