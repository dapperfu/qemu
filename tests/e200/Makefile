# Bare-metal tests for the e200 CPU models on the e200-test machine.
# e200 fork only; not for upstream (docs/devel/code-provenance.rst).
#
# Build needs clang and ld.lld with e200 support (the LLVM e200 fork):
#   make -C tests/e200 LLVM_TOOLCHAIN_DIR=/path/to/llvm-project/build-e200
# Run:
#   make -C tests/e200 check QEMU=build-e200/qemu-system-ppc
#
# `check` runs every test image on every listed CPU and fails if any run
# exits non-zero. Each run's serial output goes to build/<image>-<cpu>.log.
#
# `check-devkit` runs the devkit-mpc5744p images (boot header in code
# flash, found by the SSCM boot search; output on LINFlexD_1) the same
# way. A run passes when it exits 0 and its log ends in "boot: PASS".
#
# SPDX-License-Identifier: GPL-2.0-or-later

SRC_DIR := $(dir $(lastword $(MAKEFILE_LIST)))
BUILD := build

LLVM_TOOLCHAIN_DIR ?=
LLVM_BIN := $(if $(LLVM_TOOLCHAIN_DIR),$(LLVM_TOOLCHAIN_DIR)/bin/,)
CC := $(LLVM_BIN)clang

QEMU ?= $(SRC_DIR)../../build-e200/qemu-system-ppc
TIMEOUT ?= 60

# Book E (fixed-length) code; VLE images arrive with Q3
BOOKE_CFLAGS := --target=powerpc-unknown-eabi -mcpu=e200z4
CFLAGS := $(BOOKE_CFLAGS) -O2 -g -ffreestanding -fno-builtin \
          -fno-pic -Wall -Werror
LDFLAGS := $(BOOKE_CFLAGS) -fuse-ld=lld -nostdlib -static \
           -T $(SRC_DIR)e200-test.ld

LIB_OBJS := $(BUILD)/crt0.o $(BUILD)/lib.o $(BUILD)/faults.o
IMAGES := booke_q1
BOOKE_CPUS := e200z446n3 e200z760n3

# devkit-mpc5744p images: own startup and linker script, no lib.o
DEVKIT_LDFLAGS := $(BOOKE_CFLAGS) -fuse-ld=lld -nostdlib -static \
                  -T $(SRC_DIR)devkit.ld
DEVKIT_IMAGES := devkit_boot
DEVKIT_CPUS := e200z446n3 e200z760n3

all: $(IMAGES:%=$(BUILD)/%.elf) $(DEVKIT_IMAGES:%=$(BUILD)/%.elf)

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: $(SRC_DIR)%.S | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(SRC_DIR)%.c $(SRC_DIR)lib.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.elf: $(BUILD)/%.o $(LIB_OBJS) $(SRC_DIR)e200-test.ld
	$(CC) $(LDFLAGS) $(LIB_OBJS) $< -o $@

$(BUILD)/devkit_%.elf: $(BUILD)/devkit_%.o $(BUILD)/devkit_crt0.o \
                       $(SRC_DIR)devkit.ld
	$(CC) $(DEVKIT_LDFLAGS) $(BUILD)/devkit_crt0.o $< -o $@

check: all
	@status=0; \
	for img in $(IMAGES); do \
	  for cpu in $(BOOKE_CPUS); do \
	    log=$(BUILD)/$$img-$$cpu.log; \
	    timeout $(TIMEOUT) $(QEMU) -M e200-test -cpu $$cpu \
	      -display none -monitor none -serial file:$$log \
	      -kernel $(BUILD)/$$img.elf; \
	    rc=$$?; \
	    if [ $$rc -eq 0 ]; then echo "PASS $$img on $$cpu"; \
	    else echo "FAIL $$img on $$cpu (exit $$rc)"; \
	         cat $$log; status=1; fi; \
	  done; \
	done; \
	exit $$status

check-devkit: $(DEVKIT_IMAGES:%=$(BUILD)/%.elf)
	@status=0; \
	for img in $(DEVKIT_IMAGES); do \
	  for cpu in $(DEVKIT_CPUS); do \
	    log=$(BUILD)/$$img-$$cpu.log; \
	    timeout $(TIMEOUT) $(QEMU) -M devkit-mpc5744p,test-device=on \
	      -cpu $$cpu -display none -monitor none -serial file:$$log \
	      -kernel $(BUILD)/$$img.elf; \
	    rc=$$?; \
	    if [ $$rc -eq 0 ] && grep -q 'boot: PASS' $$log; then \
	      echo "PASS $$img on $$cpu"; \
	    else echo "FAIL $$img on $$cpu (exit $$rc)"; \
	         cat $$log; status=1; fi; \
	  done; \
	done; \
	exit $$status

clean:
	rm -rf $(BUILD)

.PHONY: all check check-devkit clean
.SECONDARY:
