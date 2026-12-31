# SPDX-License-Identifier: BSD-2-Clause-Patent
CC ?= cc
AARCH64_CC ?= aarch64-linux-gnu-gcc
AARCH64_LD ?= aarch64-linux-gnu-ld
AARCH64_OBJCOPY ?= aarch64-linux-gnu-objcopy
AARCH64_OBJDUMP ?= aarch64-linux-gnu-objdump

HOST_CFLAGS := -std=c99 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -I.
TARGET_CFLAGS := -std=c11 -O2 -ffreestanding -fno-builtin -fno-stack-protector \
	-fno-unwind-tables -fno-asynchronous-unwind-tables -fno-pic -fno-pie \
	-fno-jump-tables -mgeneral-regs-only -mstrict-align -mcmodel=tiny \
	-mbranch-protection=none -fno-zero-initialized-in-bss -Wall -Wextra -Werror -c

BUILD := build

.PHONY: all clean test check-relocs

all: $(BUILD)/selector.bin

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/selector.o: selector.c bootflag.h selector_fdt.h | $(BUILD)
	$(AARCH64_CC) $(TARGET_CFLAGS) selector.c -o $@

check-relocs: $(BUILD)/selector.o
	@relocs=$$($(AARCH64_OBJDUMP) -r $< | grep 'R_AARCH64' | grep -v 'R_AARCH64_CALL26\|R_AARCH64_JUMP26' || true); \
	if [ -n "$$(echo "$$relocs" | tr -d '[:space:]')" ]; then \
		echo "Unexpected relocations in selector.o:"; \
		echo "$$relocs"; \
		exit 1; \
	fi
	@$(AARCH64_OBJDUMP) -h $< | awk '/ALLOC/{if (sz !~ /^0+$$/ && sec != ".text" && sec !~ /^\.note\./) {print "Unexpected non-empty ALLOC section:", sec, "size=" sz; bad=1}} {sec=$$2; sz=$$3} END{exit bad}'

$(BUILD)/selector.elf: $(BUILD)/selector.o check-relocs
	$(AARCH64_LD) -nostdlib -static -Ttext=0x0 -e 0x0 $< -o $@
	@if $(AARCH64_OBJDUMP) -r $@ | grep -q 'R_AARCH64'; then $(AARCH64_OBJDUMP) -r $@; echo "Unexpected relocations in $@" >&2; exit 1; fi
	@if $(AARCH64_OBJDUMP) -d $@ | grep -E '[[:space:]](ldr|str|ldp|stp)[[:space:]]+q|[[:space:]]v[0-9]+\.'; then echo "$@ uses FP/SIMD" >&2; exit 1; fi
	@if $(AARCH64_OBJDUMP) -d $@ | grep -E '94000000[[:space:]]+bl'; then echo "Unresolved zero-offset bl in $@" >&2; exit 1; fi

$(BUILD)/selector.bin: $(BUILD)/selector.elf
	$(AARCH64_OBJCOPY) -O binary -j .text $< $@

test: | $(BUILD)
	$(CC) $(HOST_CFLAGS) tests/test_bootflag.c -o $(BUILD)/test_bootflag
	./$(BUILD)/test_bootflag

clean:
	rm -rf $(BUILD)
