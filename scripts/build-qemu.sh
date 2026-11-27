#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
python3 scripts/prepare-qemu.py
mkdir -p build/qemu-kotl
cd build/qemu-kotl
if [ ! -f build.ninja ] || [ ! -f kotl-ui-config-v1 ]; then
  COCOA_FLAG=--disable-cocoa
  if [ "$(uname -s)" = Darwin ]; then COCOA_FLAG=--enable-cocoa; fi
  # System libfdt from Homebrew dtc; no system files are installed by this build.
  "$ROOT/third_party/qemu-10.1.3/configure" --target-list=alpha-softmmu \
    --disable-docs --disable-werror "$COCOA_FLAG" --disable-gtk --disable-sdl \
    --enable-vnc --disable-tools --disable-guest-agent --disable-capstone \
    --disable-fuse --disable-fuse-lseek --enable-fdt \
    --extra-cflags=-I/opt/homebrew/opt/dtc/include \
    --extra-ldflags=-L/opt/homebrew/opt/dtc/lib > configure-output.log 2>&1
  touch kotl-ui-config-v1
fi
# Meson's cached configure_file result can retain the old device selection
# after a Kconfig patch. Regenerate that result when our board Kconfig changes.
KOTL_DEVICES_HASH=$(python3 -c 'import hashlib, pathlib; print(hashlib.sha256(pathlib.Path("../../third_party/qemu-10.1.3/hw/alpha/Kconfig").read_bytes()).hexdigest())')
if [ ! -f kotl-device-config.sha256 ] || [ "$(cat kotl-device-config.sha256)" != "$KOTL_DEVICES_HASH" ]; then
  rm -f alpha-softmmu-config-devices.mak
  ./pyvenv/bin/meson setup --reconfigure . "$ROOT/third_party/qemu-10.1.3" > reconfigure-output.log 2>&1
  printf '%s' "$KOTL_DEVICES_HASH" > kotl-device-config.sha256
fi
ninja -j"${JOBS:-8}" qemu-system-alpha > build-output.log 2>&1
./qemu-system-alpha --version
