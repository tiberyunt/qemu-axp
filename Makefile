CROSS ?= $(CURDIR)/toolchain/bin/alpha-linux-gnu-
PYTHON ?= python3
.DEFAULT_GOAL := qemu-kotl
.PHONY: all qemu-kotl qemu-sources toolchain kotl-payload run-kotl test-kotl
all: qemu-kotl
qemu-sources:
	./scripts/fetch-qemu.sh
qemu-kotl: qemu-sources
	$(PYTHON) scripts/build-if-changed.py --output build/qemu-kotl/qemu-system-alpha --input qemu --input scripts/prepare-qemu.py --input scripts/build-qemu.sh -- ./scripts/build-qemu.sh
toolchain:
	./scripts/fetch-sources.sh
	./scripts/build-toolchain.sh
kotl-payload:
	$(MAKE) -C qemu/payload CROSS="$(CROSS)"
run-kotl: qemu-kotl kotl-payload
	build/qemu-kotl/qemu-system-alpha -M kotl-ev9,part=z1-lite -m 128M -smp 8,sockets=1,cores=4,threads=2 -nographic -nic none -bios build/kotl-payload/native-test.bin
test-kotl: qemu-kotl kotl-payload
	$(PYTHON) -u tests/kotl.py

.PHONY: test-architecture
test-architecture: qemu-kotl
	$(PYTHON) -u tests/architecture.py

.PHONY: test-pal-image
test-pal-image: qemu-kotl
	$(PYTHON) -u tests/pal-image.py
