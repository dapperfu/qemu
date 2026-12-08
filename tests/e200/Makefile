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
# `check-sil` runs devkit_sil.elf with sil_harness.py on the harness
# interface (docs/system/ppc/e200-sil.rst, protocol 2), in strict
# lockstep, twice on each CPU: the harness plays the buttons, the
# potentiometer and a header pin and checks the LEDs and another header
# pin, and the two logs of the protocol have to be the same.
#
# `check-freertos` runs the Hello_World_FreeRTOS example of the
# DEVKIT-MPC5744P examples (a VLE image for the e200z4251n3, ELF or BIN)
# with freertos_leds.py: stepped under -icount, where the LEDs have to
# change at their periods and a step ends on the nanosecond, and in real
# time. The image is not
# part of this tree:
#   make -C tests/e200 check-freertos FREERTOS_IMAGE=/path/to/image
# Without FREERTOS_IMAGE the target says so and passes.
#
# SPDX-License-Identifier: GPL-2.0-or-later

SRC_DIR := $(dir $(lastword $(MAKEFILE_LIST)))
BUILD := build

LLVM_TOOLCHAIN_DIR ?=
LLVM_BIN := $(if $(LLVM_TOOLCHAIN_DIR),$(LLVM_TOOLCHAIN_DIR)/bin/,)
CC := $(LLVM_BIN)clang

QEMU ?= $(SRC_DIR)../../build-e200/qemu-system-ppc
TIMEOUT ?= 60

# Book E (fixed-length). Exact -mcpu; suppress missing-multilib (family
# multilibs are keyed as e200z4 while clang wants a concrete variant).
BOOKE_CFLAGS := --target=powerpc-unknown-eabi -mcpu=e200z446n3 -mno-vle \
                -Wno-missing-multilib
CFLAGS := $(BOOKE_CFLAGS) -O2 -g -ffreestanding -fno-builtin \
          -fno-pic -Wall -Werror
LDFLAGS := $(BOOKE_CFLAGS) -fuse-ld=lld -nostdlib -static \
           -T $(SRC_DIR)e200-test.ld

# VLE-only images (Phase 1)
VLE_CFLAGS := --target=powerpc-unknown-eabi -mcpu=e200z4251n3 -mvle \
              -Wno-missing-multilib \
              -O2 -g -ffreestanding -fno-builtin -fno-pic -Wall -Werror
VLE_LDFLAGS := $(VLE_CFLAGS) -fuse-ld=lld -nostdlib -static \
               -T $(SRC_DIR)e200-test.ld

LIB_OBJS := $(BUILD)/crt0.o $(BUILD)/lib.o $(BUILD)/faults.o
IMAGES := booke_q1 spe_q1
VLE_IMAGES := vle_q1
BOOKE_CPUS := e200z446n3 e200z760n3 e200z4204n3
VLE_CPUS := e200z4251n3 e200z210n3

# devkit-mpc5744p images: own startup and linker script, no lib.o
DEVKIT_LDFLAGS := $(BOOKE_CFLAGS) -fuse-ld=lld -nostdlib -static \
                  -T $(SRC_DIR)devkit.ld
DEVKIT_IMAGES := devkit_boot
# Run by sil_harness.py, not on their own
SIL_IMAGES := devkit_sil
DEVKIT_CPUS := e200z446n3 e200z760n3

all: $(IMAGES:%=$(BUILD)/%.elf) $(VLE_IMAGES:%=$(BUILD)/%.elf) \
     $(DEVKIT_IMAGES:%=$(BUILD)/%.elf) $(SIL_IMAGES:%=$(BUILD)/%.elf)

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: $(SRC_DIR)%.S | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/vle_%.o: $(SRC_DIR)vle_%.S | $(BUILD)
	$(CC) $(VLE_CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(SRC_DIR)%.c $(SRC_DIR)lib.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(LIB_OBJS): | $(BUILD)

$(BUILD)/%.elf: $(BUILD)/%.o $(LIB_OBJS) $(SRC_DIR)e200-test.ld | $(BUILD)
	$(CC) $(LDFLAGS) $(LIB_OBJS) $< -o $@

$(BUILD)/vle_%.elf: $(BUILD)/vle_%.o $(SRC_DIR)e200-test.ld | $(BUILD)
	$(CC) $(VLE_LDFLAGS) $< -o $@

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
	for img in $(VLE_IMAGES); do \
	  for cpu in $(VLE_CPUS); do \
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

check-sil: $(SIL_IMAGES:%=$(BUILD)/%.elf)
	@status=0; \
	for img in $(SIL_IMAGES); do \
	  for cpu in $(DEVKIT_CPUS); do \
	    log=$(BUILD)/$$img-$$cpu.log; \
	    ok=1; \
	    for run in 1 2; do \
	      timeout $(TIMEOUT) python3 $(SRC_DIR)sil_harness.py \
	        --qemu $(QEMU) --cpu $$cpu \
	        --log $(BUILD)/$$img-$$cpu.sil$$run.jsonl \
	        $(BUILD)/$$img.elf > $$log 2>&1 || ok=0; \
	    done; \
	    if [ $$ok -eq 1 ] && cmp -s $(BUILD)/$$img-$$cpu.sil1.jsonl \
	                              $(BUILD)/$$img-$$cpu.sil2.jsonl; then \
	      echo "PASS $$img on $$cpu"; \
	    else echo "FAIL $$img on $$cpu"; \
	         cat $$log; status=1; fi; \
	  done; \
	done; \
	exit $$status

FREERTOS_IMAGE ?=

check-freertos:
	@if [ -z "$(FREERTOS_IMAGE)" ]; then \
	  echo "SKIP freertos_leds: FREERTOS_IMAGE is not set"; exit 0; fi; \
	mkdir -p $(BUILD); status=0; \
	for mode in stepped realtime; do \
	  log=$(BUILD)/freertos_leds-$$mode.log; \
	  if timeout $(TIMEOUT) python3 $(SRC_DIR)freertos_leds.py \
	       --qemu $(QEMU) --mode $$mode $(FREERTOS_IMAGE) > $$log 2>&1; then \
	    echo "PASS freertos_leds $$mode"; \
	  else echo "FAIL freertos_leds $$mode"; cat $$log; status=1; fi; \
	done; \
	exit $$status

clean:
	rm -rf $(BUILD)

.PHONY: all check check-devkit check-sil check-freertos clean
.SECONDARY:
