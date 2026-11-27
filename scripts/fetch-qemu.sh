#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
mkdir -p downloads
fetch() { [ -f "downloads/$1" ] || curl --fail --location --retry 3 "$2" -o "downloads/$1"; }
fetch qemu-10.1.3.tar.gz https://codeload.github.com/qemu/qemu/tar.gz/refs/tags/v10.1.3
fetch keycodemapdb-f5772a6.tar.gz https://codeload.github.com/qemu/keycodemapdb/tar.gz/f5772a62ec52591ff6870b7e8ef32482371f22c6
fetch softfloat-b64af41.tar.gz https://codeload.github.com/qemu/berkeley-softfloat-3/tar.gz/b64af41c3276f97f0e181920400ee056b9c88037
fetch testfloat-e7af975.tar.gz https://codeload.github.com/qemu/berkeley-testfloat-3/tar.gz/e7af9751d9f9fd3b47911f51a5cfd08af256a9ab
shasum -a 256 -c qemu/sources.sha256
