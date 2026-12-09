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
# flash, found by the SSCM boot search; output on LINFlexD_0) the same
# way: the Book E build on e200z446n3 and e200z760n3, the VLE build
# (build/vle/, -mvle, RCHW VLE flag set) on the e200z4251n3, the core of
# the MPC5744P. A run passes when it exits 0 and its log has
# "devkit-mpc5744p <test>: PASS". What the machine cannot run yet is
# listed as UNSUPPORTED, with the reason: not a pass, not a failure.
#
# `check-sil` runs devkit_sil.elf with sil_harness.py on the harness
# interface (docs/system/ppc/e200-sil.rst, protocol 2), in strict
# lockstep under -icount, twice on each CPU, the VLE build on the
# e200z4251n3: the harness plays the buttons, the potentiometer and a
# header pin and checks the LEDs, a header pin and the LED that the
# SIUL2 external interrupt of SW1 toggles, and the two logs of the
# protocol have to be the same.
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

# devkit-mpc5744p images: own startup (devkit_crt0.S), console
# (devkit_lib.c) and linker script, no lib.o. Each builds as Book E code
# in build/ and as VLE code in build/vle/.
DEVKIT_LDFLAGS := $(BOOKE_CFLAGS) -fuse-ld=lld -nostdlib -static \
                  -T $(SRC_DIR)devkit.ld
DEVKIT_VLE_LDFLAGS := $(VLE_CFLAGS) -fuse-ld=lld -nostdlib -static \
                      -T $(SRC_DIR)devkit.ld
DEVKIT_OBJS := devkit_crt0.o devkit_lib.o
DEVKIT_IMAGES := devkit_boot devkit_irq
# Run by sil_harness.py, not on their own
SIL_IMAGES := devkit_sil
DEVKIT_CPUS := e200z446n3 e200z760n3
# The VLE build sets no IVORs (the e200z4251n3 has fixed offsets), so it
# runs on that core only
DEVKIT_VLE_CPUS := e200z4251n3

# name:cpu:elf of every run of the images in $(1)
devkit_runs = $(foreach i,$(1),$(foreach c,$(DEVKIT_CPUS), \
                $(i):$(c):$(BUILD)/$(i).elf)) \
              $(foreach i,$(1),$(foreach c,$(DEVKIT_VLE_CPUS), \
                $(i)-vle:$(c):$(BUILD)/vle/$(i).elf))
DEVKIT_ELFS := $(foreach i,$(DEVKIT_IMAGES) $(SIL_IMAGES), \
                 $(BUILD)/$(i).elf $(BUILD)/vle/$(i).elf)

# What the firmware tests cannot check on devkit-mpc5744p, and why.
# check-devkit prints each as UNSUPPORTED; none of them counts as a pass.
DEVKIT_UNSUPPORTED := \
  "eDMA: no model, dma_0 and dmamux_0/1 are unimplemented slots" \
  "SPI: no model, dspi_0-3 are unimplemented slots" \
  "PWM: no model, flexpwm_0/1 are unimplemented slots" \
  "eTimer, CTU, STM: no model (etimer_0-2, ctu_0/1, stm_0 unimplemented)" \
  "ADC_0, ADC_2, ADC_3: no model, unimplemented slots (ADC_1 is tested)" \
  "I2C: the MPC5744P has none (MPC5744PRM Table 5-1)" \
  "core timers: the e200z4251n3 has none (MPC5744PRM 15.8.5)" \
  "multicore: one core on the MPC5744P; no devkit-mpc5748g images"

all: $(IMAGES:%=$(BUILD)/%.elf) $(VLE_IMAGES:%=$(BUILD)/%.elf) \
     $(DEVKIT_ELFS)

$(BUILD) $(BUILD)/vle:
	mkdir -p $@

$(BUILD)/%.o: $(SRC_DIR)%.S | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/vle_%.o: $(SRC_DIR)vle_%.S | $(BUILD)
	$(CC) $(VLE_CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(SRC_DIR)%.c $(SRC_DIR)lib.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/devkit_%.o: $(SRC_DIR)devkit_%.c $(SRC_DIR)devkit.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/vle/devkit_%.o: $(SRC_DIR)devkit_%.c $(SRC_DIR)devkit.h \
                         | $(BUILD)/vle
	$(CC) $(VLE_CFLAGS) -c $< -o $@

# Explicit, so that an image's chain of pattern rules does not need the
# devkit_%.o rule twice (make will not use one twice in a chain)
$(BUILD)/devkit_crt0.o: $(SRC_DIR)devkit_crt0.S | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/devkit_lib.o: $(SRC_DIR)devkit_lib.c $(SRC_DIR)devkit.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/vle/devkit_crt0.o: $(SRC_DIR)devkit_crt0.S | $(BUILD)/vle
	$(CC) $(VLE_CFLAGS) -c $< -o $@

$(BUILD)/vle/devkit_lib.o: $(SRC_DIR)devkit_lib.c $(SRC_DIR)devkit.h \
                           | $(BUILD)/vle
	$(CC) $(VLE_CFLAGS) -c $< -o $@

$(LIB_OBJS): | $(BUILD)

$(BUILD)/%.elf: $(BUILD)/%.o $(LIB_OBJS) $(SRC_DIR)e200-test.ld | $(BUILD)
	$(CC) $(LDFLAGS) $(LIB_OBJS) $< -o $@

$(BUILD)/vle_%.elf: $(BUILD)/vle_%.o $(SRC_DIR)e200-test.ld | $(BUILD)
	$(CC) $(VLE_LDFLAGS) $< -o $@

$(BUILD)/devkit_%.elf: $(BUILD)/devkit_%.o \
                       $(DEVKIT_OBJS:%=$(BUILD)/%) $(SRC_DIR)devkit.ld
	$(CC) $(DEVKIT_LDFLAGS) $(DEVKIT_OBJS:%=$(BUILD)/%) $< -o $@

$(BUILD)/vle/devkit_%.elf: $(BUILD)/vle/devkit_%.o \
                           $(DEVKIT_OBJS:%=$(BUILD)/vle/%) $(SRC_DIR)devkit.ld
	$(CC) $(DEVKIT_VLE_LDFLAGS) $(DEVKIT_OBJS:%=$(BUILD)/vle/%) $< -o $@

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

check-devkit: $(DEVKIT_ELFS)
	@status=0; \
	for run in $(call devkit_runs,$(DEVKIT_IMAGES)); do \
	  name=$${run%%:*}; rest=$${run#*:}; cpu=$${rest%%:*}; \
	  elf=$${rest#*:}; log=$(BUILD)/$$name-$$cpu.log; \
	  timeout $(TIMEOUT) $(QEMU) -M devkit-mpc5744p,test-device=on \
	    -cpu $$cpu -display none -monitor none -serial file:$$log \
	    -kernel $$elf; \
	  rc=$$?; \
	  if [ $$rc -eq 0 ] && \
	     grep -q '^devkit-mpc5744p [a-z]*: PASS' $$log; then \
	    echo "PASS $$name on $$cpu"; \
	  else echo "FAIL $$name on $$cpu (exit $$rc)"; \
	       cat $$log; status=1; fi; \
	done; \
	for what in $(DEVKIT_UNSUPPORTED); do \
	  echo "UNSUPPORTED $$what"; \
	done; \
	exit $$status

check-sil: $(DEVKIT_ELFS)
	@status=0; \
	for run in $(call devkit_runs,$(SIL_IMAGES)); do \
	  name=$${run%%:*}; rest=$${run#*:}; cpu=$${rest%%:*}; \
	  elf=$${rest#*:}; log=$(BUILD)/$$name-$$cpu.log; \
	  ok=1; : > $$log; \
	  for n in 1 2; do \
	    timeout $(TIMEOUT) python3 $(SRC_DIR)sil_harness.py \
	      --qemu $(QEMU) --cpu $$cpu \
	      --log $(BUILD)/$$name-$$cpu.sil$$n.jsonl \
	      $$elf >> $$log 2>&1 || ok=0; \
	  done; \
	  if [ $$ok -eq 1 ] && cmp -s $(BUILD)/$$name-$$cpu.sil1.jsonl \
	                            $(BUILD)/$$name-$$cpu.sil2.jsonl; then \
	    echo "PASS $$name on $$cpu ($$(wc -l < \
	      $(BUILD)/$$name-$$cpu.sil1.jsonl) messages, the two runs" \
	      "the same)"; \
	  else echo "FAIL $$name on $$cpu"; \
	       cat $$log; status=1; fi; \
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
