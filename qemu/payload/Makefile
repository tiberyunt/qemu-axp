ROOT := ../..
CROSS ?= $(abspath $(ROOT)/toolchain/bin/alpha-linux-gnu-)
OUT ?= $(ROOT)/build/kotl-payload
CFLAGS = -DTEST_GRANULE=$(or $(GRANULE),14) -DTEST_FULL=$(or $(FULL),0) -std=gnu11 -O2 -g -Wall -Wextra -Werror -ffreestanding -fno-delete-null-pointer-checks -fno-builtin -fno-stack-protector -fno-pic -fno-pie -fno-asynchronous-unwind-tables -mno-fp-regs -mcpu=ev67 -mlarge-data -G0
all: $(OUT)/native-test.bin
$(OUT):
	mkdir -p $@
$(OUT)/start.o: start.S Makefile | $(OUT)
	$(CROSS)gcc $(CFLAGS) -c $< -o $@
$(OUT)/test.o: test.c Makefile | $(OUT)
	$(CROSS)gcc $(CFLAGS) -c $< -o $@
$(OUT)/native-test.elf: $(OUT)/start.o $(OUT)/test.o link.ld
	$(CROSS)ld -T link.ld -o $@ $(OUT)/start.o $(OUT)/test.o
$(OUT)/native-test.bin: $(OUT)/native-test.elf
	$(CROSS)objcopy -O binary -j .text -j .rodata -j .data -j .got -j .palvectors $< $@
