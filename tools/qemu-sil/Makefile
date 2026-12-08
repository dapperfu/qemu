# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build the e200 SIL laboratory client (tools/qemu-sil).
#
# e200 fork only; not an upstream QEMU file
# (docs/devel/code-provenance.rst). Meson does not build this workspace,
# so a QEMU build does not need a Rust toolchain. From the QEMU source
# tree:
#
#   make qemu-sil
#   make check-qemu-sil
#   make qemu-sil-clean
#
# Or here:
#
#   make -C tools/qemu-sil
#   make -C tools/qemu-sil check
#
# CARGO_TARGET_DIR defaults to tools/qemu-sil/target so Cargo's output
# stays out of a configured QEMU build directory.

SIL_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
CARGO ?= cargo
# Keep the binary in-tree even when the environment exports another
# CARGO_TARGET_DIR (for example a CI or sandbox cache).
override CARGO_TARGET_DIR := $(SIL_DIR)/target
export CARGO_TARGET_DIR

# release is the default for the CLI people run; check uses debug.
PROFILE ?= release
ifeq ($(PROFILE),release)
CARGO_PROFILE_FLAG := --release
else
CARGO_PROFILE_FLAG :=
endif

BIN := $(CARGO_TARGET_DIR)/$(PROFILE)/qemu-sil

.PHONY: all qemu-sil check test clean clippy fmt help
all: qemu-sil

qemu-sil:
	$(CARGO) build --manifest-path $(SIL_DIR)/Cargo.toml \
		$(CARGO_PROFILE_FLAG) -p qemu-sil

check test:
	$(CARGO) test --manifest-path $(SIL_DIR)/Cargo.toml --workspace

clippy:
	$(CARGO) clippy --manifest-path $(SIL_DIR)/Cargo.toml \
		--workspace --all-targets -- -D warnings

fmt:
	$(CARGO) fmt --manifest-path $(SIL_DIR)/Cargo.toml --all -- --check

clean:
	$(CARGO) clean --manifest-path $(SIL_DIR)/Cargo.toml
	rm -rf $(CARGO_TARGET_DIR)

help:
	@echo 'targets: all (qemu-sil), check, clippy, fmt, clean'
	@echo "binary:  $(BIN)"
	@echo "PROFILE=$(PROFILE)  CARGO_TARGET_DIR=$(CARGO_TARGET_DIR)"
