# QEMU emulator for the DEVKIT-MPC5744P (e200z4, VLE, Book E, SPE/SPE2): implementation plan

**Superseded by [`plans/qemu-mpc5xxx-spc5.md`](qemu-mpc5xxx-spc5.md).** Keep this file as
historical record of the MPC5744P-first milestones; do not treat it as
authoritative for new work.

Checkout: `/tun/projects/qemu`, `origin` = `github.com/dapperfu/qemu`, base
`master` @ fbb87b0d35 (QEMU 11.1.92). Work branch: `e200-vle-mpc5744p`.

This file was the plan of record for the emulator. The emulator exists for
serial round-trip testing: host-side tests talk to the firmware over the
board's serial bus, and QEMU exposes that bus as a virtual serial port so
the same tests run unchanged against QEMU and the real DEVKIT (D13, S1-S4).
Every other bus of the chip reaches a host process the same way (D14, S3,
S5).

The plan supersedes the first draft in
`llvm-project/plans/qemu-mpc5744p.md` (abcd60925e2b), which it re-checks
against this tree and extends with a third CPU model, the SPE/SPE2/EFPU2
design with host SIMD acceleration (D11) and serial round-trip testing
(D13). Companion plans in
the sibling LLVM fork: `plans/ppc-vle-e200.md` (VLE/e200 toolchain, the
emulator's main user and test oracle) and `plans/spe2pim.md` (SPE2
intrinsics and the SPE2 encoding decision).

## Contents

- Goal
- Ground rules
- Reference map
- The hardware
- Where QEMU stands
- Architecture decisions D1-D14 (D13: serial round-trip testing; D14: host
  bridges for the other buses)
- Milestones Q0-Q14, serial track S1-S5
- Peripheral coverage
- Testing T1-T11
- Status
- Open items
- Risks

## Goal

0. **Serial round-trip testing, the purpose of the whole plan.** A host
   test sends bytes to the firmware over the board's serial bus and checks
   the replies. On the DEVKIT that bus is LINFlexD_1 behind the OpenSDA USB
   virtual COM port (`/dev/ttyACM<n>`). QEMU exposes the same emulated bus
   as a virtual serial port (a pty with a stable path), so one test suite
   runs unchanged against the board and against QEMU and their transcripts
   can be compared byte for byte. The same holds for LINFlexD_0, LIN and
   CAN (SocketCAN), and for the chip's other buses: SPI, Ethernet (a host
   tap device), FlexRay, SENT and Zipwire (D14). Goals 1-5 serve this one
   (D13, D14, S1-S5, T11).
1. A QEMU machine `devkit-mpc5744p` boots the unmodified flash image of an
   NXP DEVKIT-MPC5744P program (RCHW boot header, startup, interrupts,
   peripherals) and runs the 20 examples in
   `/tun/projects/DEVKIT-Makefile/Examples/MPC5744P` the way the board
   does (UART text, LEDs, timers, CAN frames, ...). The images are EABI VLE
   ELF files (`powerpc-eabivle`) built by NXP GCC or by the LLVM e200
   toolchain.
2. The PowerPC VLE instruction set in QEMU's TCG translator, 16- and 32-bit
   instructions mixed freely, plus the e200z4 additions (`e_lmv*`/`e_stmv*`,
   `dnh`, `wait`, byte and halfword reservations).
3. Plain Book E (fixed-length 32-bit) code, and Book E and VLE mixed per
   page, through CPU models whose manuals document both: `e200z446n3`
   (`e200Z4.pdf`) and `e200z760n3` (`e200z760RM.pdf`).
4. SPE 1.1, SPE2 and EFPU2 complete and bit-exact to the manuals, executed
   through host hardware where it helps: TCG host vector code, SSE2 to
   AVX-512 helpers on x86-64 hosts, Advanced SIMD on aarch64 hosts, and a
   host-FPU fast path for embedded floating point. Every fast path is proven
   equal to a plain reference implementation by tests (D11, T8, T9).
5. A runner that lets LLVM tests (compiler-rt builtins, the test-suite, the
   DEVKIT board check) execute e200 code without the board.

## Ground rules

- **Fork only, never upstream.** QEMU's `docs/devel/code-provenance.rst`
  declines any contribution that includes or derives from AI-generated
  content, and `AGENTS.md` allows agents only research, static analysis,
  debugging and "local experiments not intended to be upstreamed". All of
  this work stays on the `e200-vle-mpc5744p` branch of the fork. It is never
  posted to qemu-devel or offered as an upstream patch, and every new file
  says so in its header comment.
- **Clean room.** Every instruction encoding, register layout, reset value
  and behaviour cites a document in `reference/` by manual plus section,
  table or figure (for example `MPC5744PRM 15.8.5.5`, `VLEPEM Table B-3`,
  `SPE2PIM p. 3-418`). Not read and not used: the `ppc-e200-vle` LLVM
  branch, any out-of-tree QEMU VLE or SPE patch, and GNU binutils, GDB and
  GCC sources (`ppc-opc.c` and the like).
- **The one exception is SPE2 encodings.** No public manual has them. They
  come from `llvm-project/plans/spe2-encodings.tsv` (995 rows), the
  committed output of black-box probes of the NXP assembler (user decision
  of 2026-12-03 in `plans/spe2pim.md`). Mnemonics, operands and semantics
  still cite SPE2PIM pages.
- QEMU's own code may be read and reused, including the e200 family that
  upstream removed in 984432c505 ("target/ppc: Remove the unusable e200
  CPUs", Oct 2025).
- Oracles, used as tools and never copied: the LLVM fork's `llvm-mc`,
  `llvm-objdump` and `clang`, the NXP GNU binaries under
  `S32DS/build_tools/powerpc-eabivle-4_9/bin` (comparison images only), and
  the real DEVKIT-MPC5744P board (`make flash`).
- **Speed never changes results.** A fast path (D11) is enabled only when
  its equivalence test against the reference implementation passes. A fast
  path that has no such test stays behind a disabled-by-default property.
- New files carry the SPDX line of their directory (`target/ppc`:
  LGPL-2.1-or-later; `hw/`: GPL-2.0-or-later) and follow
  `docs/devel/style.rst`.
- An unimplemented register or bit logs `LOG_UNIMP` when the guest touches
  it. A guest access that the manual forbids logs `LOG_GUEST_ERROR` and gets
  the hardware's response (D7).
- Commits follow this checkout's `CLAUDE.md` (one file per commit unless an
  exception applies; the plan's TODO checkoffs go in with the change that
  completes them).

## Reference map

Text extracts: `pdftotext -layout reference/X.pdf` into a scratch
directory. `reference/` is untracked in both checkouts.

Where a manual is not already in `reference/`, download the
manufacturer's document into `reference/`. Do not invent the behaviour
a missing manual would have described. If the file cannot be
downloaded, name the document and leave that behaviour unimplemented.

| What | Where |
| --- | --- |
| MPC5744P memory map | MPC5744PRM Table 5-1 (overview), Table 5-4 (flash blocks, boot locations) |
| Core e200z4251n3 overview | MPC5744PRM 2.10.1 (addendum), 14.2-14.4 (VLE only, EFPU2, LSP, MPU, DMEM, caches) |
| Core options per MPC57xx device | AN4802 Tables 2, 3, 5, 6 |
| Core SPRs | MPC5744PRM Table 7-2 (7.2.2) |
| Core interrupts, IVPR, offsets 0x00-0xB0 | MPC5744PRM 15.8.4, 15.8.5.1-15.8.5.13 |
| INTC software/hardware vector mode | MPC5744PRM 7.4.6.3, chapter 21 |
| Core MPU, `mpure`/`mpuwe`/`mpusync`, MAS0-3 | MPC5744PRM 15.9.1-15.9.10 |
| DMEM, end-to-end ECC | MPC5744PRM 2.11.1 (DMEMCTL0), 15.10, 15.11 |
| Boot: RCHW, boot sector search | MPC5744PRM 56.4.5 (SSCM), Table 5-4 |
| Clocking, modes, reset | MPC5744PRM ch. 13, 25 (PLLDIG), 27 (MC_CGM), 28 (XOSC), 29 (IRCOSC), 54 (MC_RGM), 59 (MC_ME) |
| Peripherals | MPC5744PRM ch. 16-72 (see Peripheral coverage) |
| Register access-size rules | `llvm-project/plans/tools/mpc5744p_access_rules.tsv` (MPC5744PRM 16.2.x, 17.2, 18.5, 19.3.1, 20.2, 24.2, 30.2, 31.4, 42.3, 43.3) |
| e200z446n3 (Book E + VLE, MMU, SPE 1.1, EFPU2) | `e200Z4.pdf` (e200z4RM Rev. 0): 1.2-1.3 features, 2.4.6 ESR[VLEMI]/ESR[MIF], ch. 6 EFPU2 (Table 6-1 SPEFSCR, 6.2.5 exceptions, Tables 6-16/6-17 opcodes), ch. 7 SPE, ch. 10 MMU (10.6.7 TLB entry 0 at reset) |
| e200z760n3 (Book E + VLE, MMU, SPE2, EFPU2) | `e200z760RM.pdf` ch. 5 (EFPU), ch. 6 (SPE 2), ch. 7 interrupts; AN4175 Table 1 and section 4 (64 MMU entries, SPE2 on MPC5674F) |
| VLE instruction set | VLEPEM (ch. 3, App. A formats, Table B-3 by opcode), VLEPIM 2.2 (ELF flags, `PF_PPC_VLE`), PowerISA 2.07B Book VLE |
| Book E MMU 2.06, MAS registers | EREFRM.pdf, PowerISA_V2.07B.pdf Book III-E |
| SPE 1.1 and embedded FP | SPEPEM.pdf (instruction pages with RTL), e200z4RM ch. 6-7 |
| SPE2 and EFP2 | SPE2PIM (`228988733-...pdf`): 3.1 SPEFSCR and ACC, 3.2 addressing (modify forms), 3.7 one page of RTL per intrinsic, 4.1 element numbering; index `llvm-project/plans/spe2pim-index.tsv`; errata in `plans/spe2pim.md` |
| SPE2 encodings | `llvm-project/plans/spe2-encodings.tsv` (black-box probe, see Ground rules) |
| EABI | PPCEABI.pdf, Power-Arch-32-bit-ABI-supp-1.0-Embedded.pdf, E500ABIUG.pdf |

## The hardware

### Core models

| | `e200z4251n3` (DEVKIT core) | `e200z446n3` | `e200z760n3` |
| --- | --- | --- | --- |
| Source | MPC5744PRM 2.10.1, ch. 14-15, Table 7-2; AN4802 | e200z4RM Rev. 0 | e200z760RM; AN4175 |
| Book E 32-bit encodings | no ("not directly supported", 2.10.1) | yes | yes |
| VLE | yes, always | yes, per page (MAS2[VLE]) | yes, per page |
| GPRs | 32-bit (AN4802 Table 3: 32x32) | 64-bit (e200z4RM ch. 2 introduction) | 64-bit |
| SPE | none: SPE vector and double instructions are illegal whatever MSR[SPV] says (MPC5744PRM 15.8.2) | SPE 1.1 | SPE2 |
| EFPU2 | scalar only (AN4802 Table 3) | scalar and vector | scalar and vector |
| LSP | yes (AN4802 Table 3), undocumented here (D10) | no | no |
| Memory | 24-region MPU, no translation | 16-entry TLB1 MMU | 64-entry TLB MMU (AN4175 Table 1) |
| Vectors | IVPR + fixed offsets, INTC hardware vectoring | IVPR + IVOR0-15, 32-35 | IVPR + IVORs |
| Timers | none in the core | TB, DEC, FIT, watchdog | TB, DEC, FIT, watchdog |
| Local memory, caches | 64 KB DMEM; I-cache 8 KB, D-cache 4 KB (AN4802 Table 5) | 4 KB I-cache | per e200z760RM |
| Lockstep | delayed, checker e200z424 (not modelled) | - | - |

Only `e200z4251n3` exists on the DEVKIT. The other two run the same SoC
with a core that executes Book E code and SPE (z446n3) or SPE2 (z760n3).
No such chip exists; the machine says so in its help text.

### MPC5744P facts the model needs

- **Interrupts.** No IVORs: each interrupt has a fixed offset after
  IVPR[0:23] (critical 0x00, machine check 0x10, DSI 0x20, ISI 0x30,
  external 0x40, alignment 0x50, program 0x60, performance monitor 0x70,
  system call 0x80, debug 0x90, EFP data 0xA0, EFP round 0xB0;
  MPC5744PRM 15.8.5.x). In INTC hardware vector mode the external-input
  vector is `IVPR[0:15] || (IVPR[16:29] | p_voffset[0:13]) || 0b00`
  (15.8.5.5) and the vector table must be 64 KB aligned (7.4.6.3.1). The
  DEVKIT examples use software vector mode: the handler reads `INTC_IACKR`
  (0xFC040020) and writes `INTC_EOIR` (0xFC040030) (`intc_sw_handlers.S`).
- **No timebase.** Table 7-2 lists no TBL/TBU/DEC/DECAR/TCR/TSR and 15.8.5
  has no decrementer, FIT or watchdog interrupt. Time comes from STM, PIT
  and SWT.
- **Memory map** (Table 5-1, 5-4). UTEST 0x00400000 (16 KB), data flash
  0x00800000 (96 KB), code flash 0x00F98000-0x011FFFFF (2 x 16 KB,
  6 x 64 KB, 8 x 256 KB), mirrors at 0x08A00000/0x09000000, SRAM 0x40000000
  (384 KB), DMEM 0x50800000 (64 KB), PBRIDGE_1 peripherals
  0xF8000000-0xFBFFFFFF, PBRIDGE_0 peripherals 0xFC000000-0xFFFFBFFF, SSCM
  0xFFFF8000, BAM 0xFFFFC000.
- **Boot** (56.4.5). The SSCM searches eight boot locations, lowest first:
  0x00F98000, 0x00F9C000, 0x00FA0000, 0x00FB0000, 0x01000000, 0x01040000,
  0x01080000, 0x010C0000 (Table 5-4). A sector boots if its first halfword
  (RCHW) has BOOT_ID (bits 8-15) = 0x5A; bit 7 is the VLE flag, which a
  VLE-only device needs set. Execution starts at the address stored at
  offset 4. No valid sector means static mode (serial boot through the BAM).
  The DEVKIT linker script puts RCHW 0x015A0000 at 0x00FA0000 and the reset
  vector `_start` at 0x00FA0004 (`57xx_flash.ld`, `flashrchw.c`).
- **What the DEVKIT startup does** (`MPC5744P/Startup_Code/startup.S`):
  unlocks and disables SWT_0 (keys 0xC520/0xD928 at 0xFC050010, then
  `SWT_CR` = 0xFF00010A), flushes and enables the BTB (`BUCSR` = 0x201),
  zeroes GPRs and SPRs, initialises the SRAM and DMEM ECC with `e_stmw`
  loops, copies `.data`/`.sdata`, sets MSR[ME], invalidates and enables both
  L1 caches by polling `L1CSR0`/`L1CSR1` until the invalidate bit clears,
  clears `.bss`, sets r1/r2/r13 and calls `main`.
- **Floating point in the examples.** `MPC5744P.mk` builds with
  `-mcpu=e200z4 -mvle -mhard-float`, and `TSENS_MPC5744P` and
  `eTimer_Freq_Measurement_MPC5744P` use `float`, so EFPU2 scalar
  instructions run on the board image (D11 matters for the DEVKIT, not only
  for the what-if cores).
- **Board wiring** (from the examples). USB virtual COM port = LINFlexD_1 on
  PD9 (TX) / PD12 (RX): "LIN1 RX/TX (PD9/PD12) is hardwired to USB" (TSENS
  example). LINFlexD_0 on PB2/PB3 goes to the motherboard LIN PHY. RGB LED on
  PC11 (red), PC12, PC13, active low; SW1 on PF12, SW2 on PF13. XOSC is
  40 MHz ("40 MHz XOSC selected as input of PLL0", `mode_entry.c`); IRCOSC
  is 16 MHz. The SPI examples need jumpers from DSPI_1 to DSPI_2.
- **Serial use in the examples.** The examples only transmit to the PC:
  `LINFlexD_UART_MPC5744P` sets LINFlexD_1 to 19200 8N1 ("Terminal: 19200,
  8N1") and sends a test message (`testLINFlexD_1`). None reads from the
  PC. `testLINFlexD_0` is an on-board loopback from LINFlexD_0 to
  LINFlexD_1. Round-trip testing therefore needs its own firmware (D13).
- **Flashing.** `make flash` runs `osf flash <elf>` (opensda_flasher,
  `DEVKIT-Makefile/include.mk`).

## Where QEMU stands (checked at fbb87b0d35)

- **No e200 CPU.** Removed by 984432c505; the alias `e200` -> `e200z6` is
  still in `cpu-models.c` and points nowhere. `init_excp_e200` survives as
  `init_excp_e500`.
- **No VLE anywhere.** Leftovers: `ESR_VLEMI`/`ESR_MIF` (`cpu.h`),
  `MAS2_VLE` (`cpu.h`, `mmu_helper.c`), and the note "XXX: beware: this is
  false if VLE is supported" on `env->nip = nip & ~3` in
  `tcg-excp_helper.c`.
- **Translator.** `ppc_tr_translate_insn` (`translate.c`) always fetches 32
  bits with `translator_ldl_end`, then tries `decode_insn32` (decodetree,
  `insn32.decode`), `decode_legacy`, and for ISA 3.1 prefixes
  `decode_insn64`. TB flags are `env->hflags`; bits 7, 11, 12, 21, 22 and 24
  are free (`HFLAGS_*` enum, `cpu.h`). `translator_lduw_end` exists for
  16-bit fetches.
- **SPE today** (`translate/spe-impl.c.inc`, `spe-ops.c.inc`, written for
  e500):
  - Legacy `GEN_SPE` opcode tables, not decodetree.
  - A 64-bit SPE register is two separate 32-bit arrays,
    `env->gpr[32]` (low) and `env->gprh[32]` (high), with TCG globals
    `cpu_gpr`/`cpu_gprh`. Code outside the translator reads `env->gpr[]`
    directly in 314 places (target/ppc, hw/ppc, linux-user/ppc).
  - Implemented: 2 x 32-bit logic, add/sub, shifts, rotates, compares,
    merges, splats, `evsel`, `brinc`, loads and stores,
    `evmwumi*`/`evmwsmi*`.
  - Not implemented: the fractional, saturating and accumulating
    multiplies. They are `speundef` placeholders that raise an illegal
    instruction, for example `GEN_SPE(speundef, evmhessf, 0x01, 0x10, ...)`.
- **Embedded FP today** (`fpu_helper.c`, `efsadd` and friends): plain IEEE
  softfloat on `env->vec_status`. Missing: the mode-0 default results
  (Inf/NaN to pmax/nmax, denormals as zero, overflow to pmax/nmax, underflow
  to zero; e200z4RM `efsadd` page), every SPEFSCR status bit (`spe_fscr` is
  written only by `mtspr`, gdbstub and migration), the EFP data and round
  exceptions (`POWERPC_EXCP_EFPDI`/`EFPRI` are never raised by TCG), and all
  EFPU2 additions (`efsmax`, `efsmin`, `efssqrt`, `efsmadd` family,
  half-precision converts, `evfsaddsub`, `evfssum`, `evfsmule`, ...).
- **Host vector support.**
  - TCG gvec (`include/tcg/tcg-op-gvec-common.h`) has saturating
    add/sub, min/max, shifts, rotates and bitsel for 8-, 16-, 32- and
    64-bit lanes.
  - The x86-64 backend emits V64/V128 code only on AVX hosts
    (`TCG_TARGET_HAS_v64 have_avx1`, `tcg/x86_64/tcg-target-has.h`).
    Without AVX, gvec expands to i64 code or helpers. The aarch64 backend
    always has V64/V128.
  - SWAR i64 helpers exist for 8- and 16-bit lanes
    (`tcg_gen_vec_add16_i64`, `tcg_gen_vec_sar16i_i64`, ...).
- **Host feature detection.** `cpuinfo`
  (`host/include/x86_64/host/cpuinfo.h`, `util/cpuinfo-i386.c`) reports
  SSE2, AVX1/2, AVX-512F/VL/BW/DQ/VBMI2, AES, PCLMUL and GFNI. It has no
  SSSE3, SSE4.1, FMA or AVX-512 VNNI bit. Precedents for host-specific code
  paths: `host/include/x86_64/host/crypto/aes-round.h` and
  `host/include/*/host/bufferiszero.c.inc`.
- **softfloat hardfloat** (`fpu/softfloat.c`, `can_use_fpu`) uses the host
  FPU only for IEEE round-to-nearest with inexact already raised. It cannot
  serve EFPU mode 0 as it is.
- **Serial and bus backends** for D13:
  - `-chardev pty` takes `path=` and creates a symlink to the allocated
    `/dev/pts/<n>`, so tests get a stable port name (`chardev/char-pty.c`).
  - A `serial` chardev (host tty) applies `CHR_IOCTL_SERIAL_SET_PARAMS`
    (speed, parity, data bits, stop bits) and `CHR_IOCTL_SERIAL_SET_BREAK`
    from the device model (`chardev/char-serial.c`); `CHR_EVENT_BREAK`
    reports breaks the other way (`include/chardev/char.h`).
  - `can-host-socketcan` joins a `can-bus` to a host SocketCAN interface
    (`net/can/can_socketcan.c`), real (`can0`) or virtual (`vcan0`).
  - NIC backends join an emulated MAC to a host tap device
    (`net/tap-linux.c`), user-mode networking (`net/slirp.c`) or another
    QEMU (`net/stream.c`, `net/dgram.c`). `hw/net/imx_fec.c`
    (`TYPE_IMX_ENET`) maps its registers `DEVICE_NATIVE_ENDIAN` and reads
    buffer descriptors in host byte order (`imx_enet_read_bd`). The
    MPC5744P ENET's descriptors are big-endian: ECR[DBSWP] resets to 0 and
    must not be changed (MPC5744PRM 53.4.5, 53.5.13).
  - Nothing for SPI, FlexRay, SENT or Zipwire. SSI devices (`hw/ssi/`)
    talk only to other emulated devices, and QEMU has no FlexRay, SENT or
    SIPI/LFAST code. Linux has no virtual interface for any of them
    (`spidev` needs a real controller).
  - Record/replay (`-icount ...,rr=record|replay`) covers chardev input, so
    a failing serial session can be replayed exactly.
- **Reusable:** Book E exception delivery (`powerpc_excp_booke`), the Book E
  2.06 MMU (`mmu-booke.c`, `POWERPC_MMU_BOOKE206`), Book E timers
  (`ppc_booke_timers_init`, `hw/ppc/ppc_booke.c`), FlexCAN
  (`hw/net/can/flexcan.c`, `tests/qtest/flexcan-test.c`) with the `can-bus`
  backend, i.MX ENET (`hw/net/imx_fec.c`), the Clock framework, `ptimer`,
  `create_unimplemented_device`, `ppc_cpu_do_transaction_failed`, the
  gdbstub SPE register set (`gdbstub/gdb-xml/power-spe.xml`,
  `gdb_get_spe_reg`).
- **Precedents:** RISC-V's two decoders (`insn16.decode` with
  `--insnwidth=16`, `insn32.decode`); RX and LoongArch disassemblers
  generated from the translator's decodetree files (`target/rx/disas.c`);
  ARM's page attributes in `CPUTLBEntryFull.extra.arm`
  (`include/hw/core/cpu.h`); ARM PMSA sub-page MPU regions via
  `lg_page_size < TARGET_PAGE_BITS` (`target/arm/ptw.c`); MCU machines with
  qtests (`hw/arm/stm32l4x5_soc.c`); the PPE42 test machine
  (`hw/ppc/ppe42_machine.c`, `tests/functional/ppc/test_ppe42.py`); VMX
  element-order macros `VsrB`/`VsrH` (`target/ppc/cpu.h`).
- **Disassembly** of ppc goes through Capstone, which has no VLE and no
  SPE2.

## Architecture decisions

### D1. One softmmu target, fork branch

Only `ppc-softmmu` (32-bit). Build directory `build-e200`:
`../configure --target-list=ppc-softmmu --enable-debug-tcg` for
development, plus `build-e200-release` (`--disable-debug-tcg`, QEMU's
default `-O2 -g`) for test runs and benchmarks. On the build host the
`python3` in `PATH` is a project venv, so both are configured with
`--python=/usr/bin/python3`. The VLE and SPE work touches shared translator
code, so the existing ppc tests (`check-qtest-ppc`,
`check-functional-ppc`) must keep passing on the branch. `make check-tcg`
has nothing to run for `ppc-softmmu`: `tests/tcg` has only ppc64 and
ppc64le linux-user tests. e500 models keep their current SPE path
unchanged (D11.2).

### D2. Three e200 CPU models

The table in "Core models" is the specification. All three live in a new
e200 family in `cpu_init.c` that starts from the removed `init_proc_e200`
(SPR registration, HID0/HID1, L1CSR0/1, BUCSR, cache line size 32) and adds
each core's SPR list from its manual. Feature flags select the units:

| Flag | z4251n3 | z446n3 | z760n3 |
| --- | --- | --- | --- |
| `PPC2_VLE` (new) | yes | yes | yes |
| `PPC2_VLE_ONLY` (new: no fixed-length Book E encodings) | yes | no | no |
| `PPC_SPE` | no | yes | yes |
| `PPC2_SPE2` (new) | no | no | yes |
| `PPC2_EFPU2` (new) | yes | yes | yes |
| `POWERPC_FLAG_SPE` (64-bit GPRs, so `evfs*` vector EFPU2) | no | yes | yes |
| `PPC2_LSP` (new) | yes | no | no |
| `POWERPC_FLAG_E200` (new: e200 alignment rules, D4) | yes | yes | yes |
| MMU model | `POWERPC_MMU_REAL` until Q4, then `POWERPC_MMU_E200_MPU` (new) | `POWERPC_MMU_BOOKE206`, 16-entry TLB1, no TLB0 | `POWERPC_MMU_BOOKE206`, 64 entries, no TLB0 |
| Exception model | Book E delivery, fixed offsets as the vector table; `POWERPC_EXCP_E200` in Q4 | Book E delivery, IVORs | Book E delivery, IVORs |

As built in Q1: the e200z4251n3 registers exactly the SPRs of MPC5744PRM
Table 7-2 (no IVORs, TCR, TSR, DEC or SPRG4-9) and leaves MSR[SPV] out of
its MSR mask, because QEMU reads MSR bit 38 as SPE, which implies 64-bit
GPRs (revisit in Q5). PVR[0:15] comes from the manuals (0x8155 for z446n3,
0x8163 for z760n3); the z4251n3 value 0x8150 is a placeholder, and
PVR[16:31] and SVR are 0 until the board probe.

`devkit-mpc5744p` defaults to `e200z4251n3` and accepts the other two with
`-cpu`. `e200-test` (Q1) accepts all three. PVR, SVR and PIR values come
from the board where possible (Open items).

### D3. VLE in the translator

- **Length.** A VLE instruction is 32 bits when OPCD bits 0:3 are 1, 3, 5
  or 7, and 16 bits otherwise: in VLEPEM Table B-3 every 16-bit opcode starts
  with hex 0, 2, 4, 6 or 8-E and every 32-bit one with 1, 3, 5 or 7.
- **Decoders.** `target/ppc/vle16.decode` (`--insnwidth=16`) and
  `target/ppc/vle32.decode`, with semantics in `translate/vle-impl.c.inc`.
  Formats and fields follow VLEPEM Appendix A (Table A-1); immediates follow
  VLEPEM Table 3-2 (SCI8, OIM5, SD4, LI20, ...). Where a VLE instruction
  re-encodes a Book E one, its `trans_` function calls the existing gen
  code, so the two share semantics.
- **Shared opcodes.** 32-bit instructions with primary opcode 31 or 4 keep
  their Book E encoding and meaning in VLE (VLEPEM 2.2, 2.6). Opcode 31 goes
  to the existing `decode_insn32`/`decode_legacy`, gated by an allow-list
  built from VLEPEM Table 3-1 plus each core's additions (e200z4RM
  3.11-3.15: `lbarx`/`lharx`/`stbcx.`/`sthcx.`, `dnh`, `e_lmv*`). Opcode 4
  (SPE, SPE2, EFPU2) goes to the D11 decoders, so SPE code runs the same
  from VLE and Book E pages. No other Book E primary opcode is reachable in
  VLE mode.
- **Fetch loop.** `ppc_tr_translate_insn` reads a halfword with
  `translator_lduw_end`, reads the second halfword for a 32-bit instruction,
  and advances `pc_next` by 2 or 4. `ctx->cia` stays the instruction
  address, so SRR0 and the existing exception helpers keep working.
- **Branches and returns.** Link = `cia + 2` or `cia + 4`. Branches through
  LR/CTR and every return from interrupt (`se_rfi`, `se_rfci`, `se_rfdi`,
  `se_rfmci`, and `rfi` and its siblings on an e200) keep address bit 30,
  masking with `~1` instead of `~3` (VLEPEM 2.2.2.1). This fixes the "XXX"
  in `tcg-excp_helper.c`. Entering a non-VLE page at an odd halfword raises
  ISI with ESR[MIF] (e200z4RM 2.4.6.2).
- **Exceptions from VLE code** set ESR[VLEMI] for the interrupt types in
  e200z4RM Table 2-6 (2.4.6.1). A VLE page marked little-endian raises ISI
  (VLEPEM 2.2.2.1). A 32-bit VLE instruction whose second half misses the
  ITLB raises an instruction TLB error with ESR[MIF] and SRR0 at the first
  half (e200z4RM 2.4.6.2).
- **Which mode a TB is in.**
  - VLE-only core: a new `HFLAGS_VLE` (free bit 7), set from the CPU class,
    so it is part of the TB flags.
  - MMU cores: the fetch page's MAS2[VLE] is stored in `CPUTLBEntryFull`
    (a new `extra.ppc.vle`, next to `extra.arm`) when the TLB is filled.
    The translator reads it with `probe_access_full(..., MMU_INST_FETCH,
    ...)` at the start of each TB and ends the TB at a page boundary when
    the next page's mode differs. A PowerPC TB is keyed by virtual PC,
    physical page and flags (no `CF_PCREL`), so the only stale case is the
    same mapping changing its VLE bit: `tlbwe`, `tlbivax`, `tlbilx` and the
    MMUCSR0 flash invalidate call `tb_flush` when they can change the VLE
    bit of an executable mapping. If an RTOS makes that costly, move to a
    VLE-map generation number in `cs_base`.
- **Disassembler.** `target/ppc/vle-disas.c`, generated from the same
  `.decode` files with printing `trans_` functions (RX/LoongArch pattern),
  covers VLE, SPE, SPE2 and EFPU2. It is used for e200 CPUs, so `-d in_asm`
  and the monitor's `x/i` show the right mnemonics. Its output must match
  `llvm-objdump` (T1).

### D4. Exceptions and interrupt inputs

- A new exception model `POWERPC_EXCP_E200` with two vector schemes: IVORs
  (z446n3, z760n3) and IVPR plus a fixed offset (z4251n3, 15.8.5.x). Both
  use the Book E save/restore pairs (SRR, CSRR, DSRR, MCSRR) and the MSR
  effects in each interrupt's table in 15.8.5.
- EFP unavailable, EFP data and EFP round (IVOR32-34, or 0xA0/0xB0 on
  z4251n3) are raised by D11 with the SRR0, SRR1, ESR[SPE] and SPEFSCR
  effects of e200z4RM 6.2.5.1-6.2.5.3, including SRR0 = next instruction
  for the round exception.
- CPU inputs: external input from INTC_0, critical input, machine check
  (FCCU and bus errors), reset. For hardware vector mode the INTC registers
  a callback on the CPU that returns `p_voffset` and acknowledges the
  request when the core takes the interrupt; autovectored requests use
  0x40.
- Bus errors: `ppc_cpu_do_transaction_failed` gets an e200 case that raises
  machine check with the MCSR bits of chapter 15. A forbidden access width
  (D7) or a write to a protected register (REG_PROT, ch. 71) reaches the
  core this way.
- `wait` halts the CPU until an interrupt. `dnh`/`e_dnh`/`se_dnh` stop at
  the gdbstub when a debugger is attached and otherwise follow DBCR0[EDM]
  (e200z4RM 3.11.1).

### D5. MPU of the e200z4251n3

`POWERPC_MMU_E200_MPU`: 24 entries (6 instruction, 12 data, 6 shared),
MAS0-MAS3 as in 15.9.9-15.9.10, MPU0CSR0 enable and per-access-type bypass
(15.9.8), read-only MMUCFG/MPU0CFG (15.9.6, 15.9.7). `mpure`, `mpuwe` and
`mpusync` are opcode-31 X-forms with bit 6 set and the
`tlbre`/`tlbwe`/`tlbsync` extended opcodes (15.9.3-15.9.5), so the decode
of those three checks bit 6. Addresses are not translated. A region that
does not cover a whole 4 KB page gets a TLB entry smaller than the page, so
every access to that page is checked (ARM PMSA precedent). Violations raise
ISI/DSI with the ESR bits of 15.8.5.3/15.8.5.4.

### D6. SoC, board and boot

- `hw/ppc/mpc5744p_soc.c` (`TYPE_MPC5744P_SOC`) owns the CPU, memories and
  peripherals. `hw/ppc/devkit_mpc5744p.c` is the board: 40 MHz XOSC,
  `serial0` = LINFlexD_1 (USB virtual COM port), `serial1` = LINFlexD_0, LED
  and button GPIOs, `canbus0`-`canbus2` links for the three FlexCANs (one
  shared bus unless the command line splits them), SPI jumper wiring, and
  the D14 backends: `-nic` for ENET_0, chardevs for DSPI, SRX and SIPI, a
  `flexray-bus` link. The backends for round-trip testing are in D13 and
  D14.
- Memory regions follow Table 5-1/5-4. Code flash, data flash and UTEST are
  ROM devices (`romd`) behind the C55FMC model, so reads are fast and
  program/erase goes through the controller. Mirrors are aliases. SRAM and
  DMEM are RAM. Every peripheral slot in Table 5-1 without a model is a
  named `create_unimplemented_device`. As built in Q2: plain ROM read as
  erased (0xFF) until Q10 adds the controller; the code flash mirror at
  0x08F98000 is an alias.
- Boot. At reset the machine does what the SSCM does: scan the eight boot
  locations for BOOT_ID 0x5A, check the VLE flag against the core (warn when
  a VLE-only core gets a non-VLE sector), and start at the word at offset 4.
  No valid sector means static mode, which is reported and halts (BAM serial
  boot is not emulated). Images load with `-kernel x.elf`, `-device
  loader,...`, or a raw flash image with `-drive if=pflash`. On the MMU
  cores, where e200z4RM 10.6.7 gives only a 4 KB TLB entry 0 at reset, the
  boot also writes TLB1 entries for flash, SRAM, DMEM and the two peripheral
  windows, VLE as the RCHW says; with `-kernel`, each executable ELF
  segment's `PF_PPC_VLE` (VLEPIM 2.2.2) decides instead. This is an
  emulator convenience and is documented as one.
- Boot as built in Q2 (`hw/ppc/mpc5744p_soc.c`): the search runs in the
  SoC's reset exit phase, after every device reset and the ROM loader, and
  reports BMODE 011, the VLE flag and SSCM_PSA in the SSCM. Without a valid
  sector, `-kernel` starts the core at the ELF entry (as a debugger starts
  a RAM image; a warning says so); with no image at all the chip is in
  static mode: the core halts, SSCM_PSA points at the BAM, and SWT_0 is
  unlocked and disabled through its registers as the BAM must do, so the
  run does not reset every 16 ms (an assumption; the BAM code is not
  available). The TLB1 map is machine property `boot-tlb-map` (on by
  default): entry 0 flash 0x00000000 32 MB, 1 SRAM 512 KB, 2 DMEM 64 KB,
  3 PBRIDGE_1 and 4 PBRIDGE_0 (64 MB each, I and G), all IPROT; off gives
  only the 10.6.7 entry 0. The per-segment `PF_PPC_VLE` choice moves to
  Q3 with the rest of VLE. `-drive if=pflash` is a raw code flash image
  whose offset 0 is 0x00F98000 (the SoC claims the drive). The Book E
  time base of the MMU cores runs at 16 MHz (IRCOSC) until Q6.
- Reset values come from the module chapters. SWT_0 runs from reset, as the
  startup expects.
- `test-device=on` (off by default) adds an emulator-only exit/console
  device in a reserved slot of Table 5-1. A write of an exit code ends QEMU
  with that status. It exists for test runners (Q12). As built:
  `e200-testdev` (`hw/misc/e200_testdev.c`, shared with `e200-test`) at
  0xFFF70000, inside the PBRIDGE_0 window; +0 exit status, +4 reads
  0x45323030. There is no console register: test output goes through
  LINFlexD_1 as on the board.

### D7. Peripheral fidelity

- **R (register file).** A data-driven device: table of registers with
  offset, width, reset value, writable mask, write-1-to-clear mask and
  allowed access sizes, generated from the RM register tables. Writes to
  bits with unmodelled side effects log `LOG_UNIMP`. For configuration-only
  modules.
- **S (status-complete).** R plus the handshakes software polls: mode
  transitions complete at once, PLL and oscillators report locked or stable,
  cache invalidate bits self-clear.
- **F (functional).** Real behaviour with timers, interrupts, DMA requests,
  chardevs, GPIO lines, `can-bus`, NIC backends or `flexray-bus`.
- Access sizes follow `mpc5744p_access_rules.tsv` (and the per-register
  rules of 52.3.4.7 for LINFlexD BDRL/BDRM). A forbidden width is a transfer
  error (D4), as on the chip; `-global mpc5744p-soc.strict-access=off` turns
  it into a log line.
- Clocks use the Clock framework: IRCOSC 16 MHz and XOSC 40 MHz feed
  PLLDIG, MC_CGM selects and divides, and PIT, STM, SWT, LINFlexD and ADC
  read their input clock, so timer rates follow the program's PLL setup.
- Test runs use `-icount shift=<n>,sleep=off` so timer-driven output is
  deterministic.

### D8. Debugging and tracing

- gdbstub: core registers, SPEFSCR, ACC and the upper GPR halves (reuse
  `power-spe.xml`) on the SPE cores; SPEFSCR on z4251n3. Breakpoints and
  single-step use QEMU's own mechanism, so they work in VLE code without
  patching memory.
- A TCG plugin `mpc5744p-mmio` (in the fork's `contrib/plugins`) logs every
  load and store to the peripheral windows as `pc, address, size, value,
  r/w` and checks each against `mpc5744p_access_rules.tsv` (T6).
- Trace events for every new device (`-trace mpc5744p_*`), and for D11 a
  `ppc_efpu_slowpath` event that names the instruction and the reason it
  left the fast path, for tuning (T10).

### D9. Generated tables

Register tables (D7), the MMIO checker and the SPE2 decoder (D11.2) read
machine-readable files from `llvm-project/plans/` and `plans/tools/`. A
generator script copies them into the fork under `plans/data/` with their
provenance line, so one source feeds both the LLVM board check and the
emulator. Each row cites its RM table or SPE2PIM page.

### D10. LSP

No document in `reference/` gives LSP encodings or semantics. Until one
does, LSP instructions raise the illegal-instruction program interrupt with
a `LOG_UNIMP` line naming the opcode. The DEVKIT examples do not use LSP
(the board check's `opcodes` histogram shows it). If a reference appears,
LSP joins D11 as a fourth decoder with the same reference-plus-fast-path
structure.

### D11. SPE, SPE2 and EFPU2 engine with host acceleration

#### D11.1 Semantics first

- `target/ppc/spe-ref.c` and `target/ppc/efpu-ref.c` are plain C reference
  implementations, one function per instruction or family, each citing its
  SPEPEM, SPE2PIM or e200z4RM page. They are the definition of correct.
  Every result, SPEFSCR bit (OV, OVH, SOV, SOVH, FG, FGH, FX, FXH, FINV,
  FDBZ, FUNF, FOVF, FINXS and the sticky summaries), ACC update and
  exception decision comes from them.
- EFPU2 mode 0 rules (e200z4RM 6.3 and the instruction pages): Inf, NaN or
  denormal inputs set FINV and produce pmax/nmax or a signed zero as the
  page says; overflow gives pmax/nmax and sets FOVF; underflow gives +0 (RN,
  RZ, RP) or -0 (RM) and sets FUNF; FG and FX hold the guard and sticky
  bits of the unrounded result; an enabled data exception leaves rD
  unchanged; an enabled round exception stores the truncated result and
  sets SRR0 to the next instruction (6.2.5.2, 6.2.5.3). The reference uses
  softfloat only for operations it can express exactly (round-to-odd
  intermediates) and implements the mode 0 rules around it.
- The SPE2PIM RTL is the source for SPE2 semantics. `plans/tools/` gains a
  script that turns the RTL of each 3.7 page into a Python model, so tests
  (T9) can check the C reference against the manual's own RTL. Pages the
  script cannot parse are modelled by hand and listed.

#### D11.2 Decoding

- `target/ppc/spe.decode`: SPE 1.1 and EFPU2 (SPEPEM, e200z4RM Tables 6-16
  and 6-17).
- `target/ppc/spe2.decode`: generated by `scripts/ppc/gen-spe2-decode.py`
  from `spe2-encodings.tsv` (fixed bits, mask, fields), with one family tag
  per row that selects the `trans_` template.
- Both decoders are reached from the Book E path and from opcode 4 in VLE
  (D3), and both are gated by the CPU flags of D2: SPE vector instructions
  on z4251n3 are illegal (15.8.2), `evfs*` without `PPC2_EFPU2_VEC` raise
  EFP unavailable or illegal as the manual says, SPE2-only rows need
  `PPC2_SPE2`.
- e500 models keep the legacy `GEN_SPE` tables, so the e500 machines
  (`test_mpc8544ds.py`) see no change. Moving e500 to the new engine is a
  later, separately tested step (Q13).

#### D11.3 Execution tiers

Each instruction is assigned to the cheapest tier that is still exact.

| Tier | What runs | Used for |
| --- | --- | --- |
| A. Inline TCG on 32-bit halves | two i32 ops on `cpu_gpr`/`cpu_gprh` | 2 x 32-bit logic, add/sub, shifts, rotates, compares, merges, splats, `evsel`, loads/stores, `brinc` (the existing e500 code, ported) |
| B. Inline TCG on a 64-bit value | `tcg_gen_concat_i32_i64` of the halves, SWAR ops (`tcg_gen_vec_add8_i64`, `tcg_gen_vec_add16_i64`, `tcg_gen_vec_shl16i_i64`, ...), split back | SPE2 byte and halfword lane ops that set no SPEFSCR bits (modulo add/sub, shifts by immediate, logic) |
| C. Out-of-line helper with host SIMD | one helper call per instruction, written on 64-bit host vectors (D11.4) | saturating ops with OV/SOV, fractional and integer multiplies, accumulates into ACC, dot products, SAD, abs-diff, min/max, permutes, packs/unpacks, divides |
| D. EFPU2 helper | host-FPU fast path with fallback to `efpu-ref.c` (D11.5) | `efs*`, `evfs*` |

One rule holds across tiers: an instruction's SPEFSCR effects and its
exception decision are computed in the same helper as its result, so no
tier can produce a result without the matching status bits.

#### D11.4 Host SIMD for integer SPE and SPE2

- **Register file.** Keep `gpr[]` and `gprh[]` as they are: changing them
  touches 314 direct uses. A tier-C helper takes `env` and a packed
  descriptor of rD/rA/rB plus immediates, builds each operand as
  `(uint64_t)gprh[r] << 32 | gpr[r]`, computes, and writes rD, ACC and
  SPEFSCR back.
- **Spike S1 (measured, not assumed).** Interleave the halves as an 8-byte
  aligned `gpr64[32]`, convert the 314 uses with Coccinelle to a
  `ppc_gpr(env, n)` accessor, and run tier A/B/C ops as gvec on V64 so TCG
  emits host vector instructions inline (on x86-64 only when the host has
  AVX). Keep S1 only if T10 shows at least a 25% gain on the SPE kernels;
  otherwise drop the branch. The rebase cost against upstream is the price
  to weigh.
- **Element order.** SPE numbers elements from the most significant end
  (SPE2PIM 4.1, Figures 4-1 and 4-2). In a host vector built from the
  64-bit value, element i of n is host lane n-1-i on little-endian hosts.
  `EVB(i)`, `EVH(i)`, `EVW(i)` macros in `target/ppc/spe-simd.h` hide this,
  as `VsrB`/`VsrH` do for VMX, and are the identity on big-endian hosts.
  Lane-uniform operations ignore the order; even/odd, high/low, merge and
  permute operations must use the macros.
- **Portable baseline.** Helpers use GCC/Clang vector extensions
  (`vector_size(8)` and `(16)` types, `__builtin_convertvector`,
  `__builtin_shufflevector`) and widening to detect saturation. On x86-64
  these compile to SSE2, which every x86-64 host has; on aarch64, to
  Advanced SIMD. No intrinsics are needed for correctness.
- **Tuned variants.** Where a host instruction matches a family exactly, a
  second helper is built with `__attribute__((target("...")))`. The
  translator picks the variant when it translates the instruction, from
  `cpuinfo`, so a TB calls the right helper directly and pays nothing per
  call. Missing `cpuinfo` bits (SSSE3, SSE4.1, FMA, AVX-512 VNNI) are added
  to `util/cpuinfo-i386.c` and `host/include/x86_64/host/cpuinfo.h`.
  Candidate mappings, each adopted only when T9 shows it equal to the
  reference on every lane value class:

  | SPE/SPE2 family (examples) | x86-64 | aarch64 |
  | --- | --- | --- |
  | Saturating byte/halfword add/sub (`evaddbss`, `evaddhus`, ...) with OV/OVH | SSE2 `paddsb`/`paddusw` and `psub*s`, overflow = compare with the wrapping result, then `pmovmskb` or AVX-512BW mask registers | `sqadd`/`uqadd` and a compare |
  | Min/max (`evmaxbs`, `evminbu`, `evmaxbpsh`, ...) | SSE2 `pmaxsw`/`pminub`; SSE4.1 `pmaxsb`/`pminsd`/`pmaxud` | `smax`/`umin` |
  | Absolute difference, SAD (`evabsdifub`, `evsad2uh`, ...) | SSE2 `psadbw`; SSSE3 `pabsb`/`pabsw` | `uabd`/`uabal` |
  | Halfword fractional multiplies (`evmhessf`, `evmhesmf`, `evmhssfr`, ...) | SSE2 `pmaddwd` with masked lanes, `pmulhw`/`pmullw`; SSSE3 `pmulhrsw` for the rounding Q15 forms | `sqdmull`, `sqrdmulh` (saturate the -1 x -1 case, to be checked against the RTL) |
  | Halfword dot products (`evdotphw*`, `evdotp4h*`, `evdotpha*`) | SSE2 `pmaddwd`; AVX-512 VNNI `vpdpwssd`/`vpdpwssds` | `smull`/`smlal` and `addp` |
  | Word multiplies into ACC (`evmwsmiaa`, `evmwhssf`, `evmwlumi*`) | SSE2 `pmuludq`; SSE4.1 `pmuldq` | `smull`/`umull` |
  | Permutes, swaps, unpacks, splats (`evperm*`, `evswap*`, `evunpkhi*`, `evsplat*`) | constant control: `__builtin_shufflevector` (`pshufb`, `pshuflw`, `punpck*`); register control: SSSE3 `pshufb` | `tbl`, `zip`/`uzp` |
  | Saturating packs (`evsat*`) | SSE2 `packsswb`/`packuswb`; SSE4.1 `packusdw` | `sqxtn`/`uqxtn` |
  | Divides (`evdivws`, `evdivwsf`, ...) | scalar per lane (no host SIMD integer divide) | scalar |

- **What AVX/AVX2/AVX-512 width buys.** An SPE register is 64 bits, so one
  instruction never needs more than an SSE register. AVX matters because the
  TCG x86-64 backend needs it for inline vector code (S1); AVX-512 BW/VL
  helps through mask registers (per-lane overflow bits) and VNNI dot
  products. Wide vectors pay off in the test harness, which sweeps billions
  of inputs (T8), not in a single emulated instruction.

#### D11.5 EFPU2 floating point on the host FPU

- **Fast-path conditions.** Every source operand is a normal number
  (exponent field 1-254), and the result is normal: no Inf/NaN/denormal
  inputs, no zero result, no overflow or underflow. Everything else goes to
  `efpu-ref.c`. The fast path handles all four FRMC rounding modes and
  FINXE=1 (it computes the truncated result, FG and FX exactly), so only
  data-exception cases leave it.
- **No host rounding-mode changes.** The operation runs in host double
  precision with the host's round-to-nearest (SSE2 `addsd`/`mulsd`/
  `divsd`/`sqrtsd`; the vector forms `evfs*` use the packed `cvtps2pd`,
  `addpd`, `mulpd`, `divpd`, `sqrtpd` on both lanes at once; Advanced SIMD
  `fcvtl` and `.2d` ops on aarch64). The fast path then builds the exact
  result rounded to odd at 53 bits, and an integer routine rounds that to
  24 bits in the FRMC mode. It reads FG, FX and inexact from the same bits.
  Rounding to odd with at least 2 extra bits and then rounding once more
  gives the correctly rounded result in every mode (Boldo and Melquiond,
  rounding to odd).
  - add/sub: `s = a + b` in double plus the TwoSum error term `e`, which is
    exact. If `e != 0`, step `s` one unit toward the exact value when
    needed and set its lowest bit.
  - mul: the product of two 24-bit significands is exact in double.
  - madd family: the exact product, then TwoSum with the addend as for add.
    This gives the fused result; whether EFPU2 rounds the product first is
    an open item settled by the board (T3).
  - div and sqrt: truncate the double quotient (root) to a 24-bit candidate
    `t`, then compute the residuals `a - t*b` and `a - m*b` with
    `m = t + ulp/2` (`a - t*t` and `a - m*m` for sqrt). Each product has at
    most 50 significant bits and nearly cancels `a`, so both residuals fit
    in 53 bits and are exact in double. Their signs fix `t` if it is one unit off, and give
    inexact, FG and FX. No host FMA is needed.
- **Flags.** SPEFSCR is updated from the fast path's results without
  reading MXCSR or FPCR. FINXS is sticky. When FINXE=1 and the result is
  inexact, the helper raises the round exception with the truncated result
  in rD, as e200z4RM 6.2.5.3 requires.
- **Build flags.** `efpu-fast.c` is compiled with `-ffp-contract=off` and
  never with `-ffast-math`, so the compiler cannot fuse or reorder the
  TwoSum and residual steps. QEMU supports only 64-bit hosts
  (`supported_cpus` in `meson.build`), so x87 excess precision does not
  arise.
- **Switch.** `-cpu e200z4251n3,efpu-fast=off` forces the reference path
  for every instruction, for debugging and for T8.

#### D11.6 Register state and migration

`spe_acc` and `spe_fscr` stay where they are. EFPU2 adds no new state.
`vmstate` for the e200 models carries `gprh`, ACC and SPEFSCR (the
z4251n3 has no `gprh` contents and leaves them zero). SPE2 modify-form
loads and stores (`evlddmx`, ...) keep their circular and bit-reversed
address state in rA, as SPE2PIM 3.2.3 defines. They need no new CPU state.

### D12. Performance budget

- QEMU's TCG speed is the baseline. Work on D11 is measured with T10, not
  guessed, and kept only when it pays.
- Initial targets, to revise after the first T10 run:
  - Tier A and B ops: no slower than the e500 code today.
  - EFPU2 fast path: at least 3x faster per instruction than the reference
    path on normal operands.
  - Tier C helpers: at least 2x faster than a scalar C version of the same
    helper.
  - `efpu-fast` must stay correct on every host. A host without a usable
    double FPU path (none known among QEMU's 64-bit hosts) uses the
    reference path.

### D13. Serial round-trip testing

The emulator exists to run serial round-trip tests. A host program sends
bytes to the firmware over the board's serial bus and checks what comes
back. The same test, unchanged, runs against the real DEVKIT and against
QEMU, which stands in for the board by exposing the emulated bus as a
virtual serial port that host tools open like the physical one.

- **Ports.**

  | Bus | Real DEVKIT | QEMU |
  | --- | --- | --- |
  | LINFlexD_1 UART, USB virtual COM through OpenSDA | `/dev/ttyACM<n>` (`/dev/serial/by-id/...`) | `-chardev pty,id=lin1,path=<run dir>/ttyLIN1` on `serial0`: a stable symlink to `/dev/pts/<n>` |
  | LINFlexD_0 UART or LIN (PB2/PB3, LIN PHY) | USB-UART or USB-LIN adapter on the motherboard | pty in UART mode; socket chardev with the LIN frame protocol (Q8) in LIN mode |
  | FlexCAN CAN_0-2 | USB-CAN adapter as SocketCAN `can0` | `can-bus` plus `can-host-socketcan,if=vcan0` |

  Either way host tools see a tty (pyserial, minicom, FreeMASTER-style
  monitors) or a SocketCAN interface (`candump`, python-can). The other
  buses follow the same rule (D14).
- **Line settings follow the guest.** LINFlexD computes the baud rate from
  LINIBRR/LINFBRR and its input clock (Clock framework, D7), and word
  length, parity and stop bits from UARTCR. On every change it calls
  `qemu_chr_fe_ioctl(CHR_IOCTL_SERIAL_SET_PARAMS)`, so a `serial` backend
  (a real host tty) runs at the guest's settings. Breaks pass both ways
  through `CHR_IOCTL_SERIAL_SET_BREAK` and `CHR_EVENT_BREAK`.
- **Line mismatch, as on the board.** A pty passes no baud rate to QEMU,
  but the termios that the host tool set on the slave side can be read
  from the master (to verify in S2). `line-check=warn` (default) logs when
  the host side's baud or format differs from the guest's. `line-check=error`
  delivers the received bytes with framing errors (UARTSR FEF), as a
  mismatched board would, so a firmware baud-rate bug fails in QEMU the way
  it fails on the board.
- **Character timing.** Bytes move at the configured baud rate in virtual
  time: one character takes (start + data + parity + stop bits) / baud.
  The TX-complete and RX-ready flags, the UART timeout counters
  (UARTPTO/UARTCTO) and DMA requests follow that timing, so firmware that
  waits on them behaves as on the board. When the guest reads too slowly,
  the model stops accepting host bytes by default (`can_receive` returns 0,
  nothing is lost); `rx-overrun=model` drops them and sets the overrun flag
  as the chip does.
- **Time base.** Round trips with a host process need guest time to track
  the wall clock: run without `-icount` or with `-icount
  shift=auto,sleep=on`. For deterministic CI runs the harness drives a
  socket chardev under `-icount shift=<n>,sleep=off`, and records the
  session (`rr=record`) so a failure replays exactly.
- **Board in the loop.** `-chardev serial,path=/dev/ttyUSB<n>` connects an
  emulated LINFlexD to a physical USB-UART. Wired to the real board's
  LINFlexD_0 pins, QEMU and the DEVKIT talk across a real wire. Two QEMU
  instances talk over a socket chardev.
- **Harness.** `tests/serial-roundtrip/` in the fork, Python with pyserial
  (python-can for CAN, scapy for Ethernet, `busproto.py` for the D14
  socket protocols). Each test is written once against a target
  interface:
  - `board`: flash with `osf flash <elf>`, open the OpenSDA port, reset
    (method in Open items), read LEDs through the firmware.
  - `qemu`: start `qemu-system-ppc -M devkit-mpc5744p -kernel <elf>` with
    the pty backend and QMP, open the symlink, reset with QMP
    `system_reset`, read LEDs with `qom-get`.
  Every run writes a transcript: bytes in each direction with timestamps
  and line settings.
- **Round-trip firmware.** `UART_RoundTrip_MPC5744P`, built from the DEVKIT
  startup with both toolchains, speaks a framed command protocol on
  LINFlexD_1 (length, command, payload, CRC-16). Commands:
  - echo;
  - identify (PVR, SVR, PIR, SIUL2_MIDR1/2, build ID, toolchain);
  - set line parameters, acknowledged at the old rate and then used at
    the new one;
  - peek and poke memory and registers, limited to an allow-list;
  - run a numbered kernel on operands from the host and return the result
    with CR, XER, SPEFSCR and any interrupt report (SRR0, SRR1, ESR). The
    T3 signature cases become kernels, so the host drives them with any
    operands it likes;
  - set LEDs and read buttons.
  Polled, interrupt-driven and DMA-driven builds of the same protocol
  exercise LINFlexD's three data paths.
- **Comparison.** Board and QEMU transcripts must match byte for byte.
  Timing is reported with a tolerance, not asserted, until S2 has checked
  the clock and UART timing model against the board.

### D14. Host bridges for the other buses

Every off-chip bus of the MPC5744P reaches a host process, so D13's rule
(one test, two targets) covers more than the UART, LIN and CAN. Where Linux
has an interface for the bus, QEMU joins it, and host tools use it exactly
as they use the board through an adapter: a pty for the UART, SocketCAN for
CAN, a tap device for Ethernet. Where QEMU has no host backend for the bus
(SPI, LIN, FlexRay, SENT, Zipwire), QEMU speaks a framed protocol on a
chardev or socket, and a
Python peer in `tests/serial-roundtrip/` plays the other node. The MPC5744P
has no I2C and no PSI5 (Table 5-1).

| Bus | Module (base, RM ch.) | QEMU side | Linux host side | Real DEVKIT side |
| --- | --- | --- | --- | --- |
| UART, LIN | LINFlexD_0/1 (52) | D13 | pty; LIN frame protocol on a socket | `/dev/ttyACM<n>`, USB-UART, USB-LIN |
| CAN | CAN_0-2 (45) | `can-bus` objects on the board's `canbus0`-`canbus2`, `can-host-socketcan` | `vcan0`-`vcan2`, or one `vcan0` for all three | USB-CAN adapter as `can0` |
| Ethernet | ENET_0 (0xFC0B0000, 53) | `imx_fec.c` ENET with big-endian registers and descriptors, MII PHY, `-nic`/`-netdev` | `tap0` (`-netdev tap,ifname=tap0,script=no,downscript=no`); `-netdev user` without root; `-netdev stream`/`dgram` between two QEMUs | PHY and connector, if the board brings them out (Open items) |
| SPI | DSPI_0-3 (49) | an `spi-chardev` SSI slave per chip select forwards each frame on a chardev; a DSPI in slave mode takes frames from its chardev | Python SPI peer | USB-SPI adapter as master for DSPI slave tests; DSPI_1-DSPI_2 jumpers |
| FlexRay | FLEXRAY_0 (0xFFE50000, 50; protocol 2.1 Rev A, channels A and B) | new `flexray-bus` object (modelled on `can-bus`) carrying frames by cycle and slot in virtual time; `flexray-host-socket` backend | Python node: the second coldstart node, sending in its own slots | FlexRay interface with a Linux API (Open items) |
| SENT | SRX_0/1 (0xFFE5C000, 0xFBE5C000, 51; SAE J2716, receive only) | one chardev per SRX; each message as a tick period and its pulse widths in ticks | Python SENT sensor model | a SENT source wired to SENT_RX (Open items) |
| Zipwire | SIPI_0, LFAST_0 (0xFFFD0000, 0xFFFD8000, 47-48) | SIPI frames (8-, 16- and 32-bit read and write, ID request, trigger, channel 2 streaming) on a socket chardev; LFAST as link state only | Python initiator, and a target with its own memory; or a second QEMU | second Zipwire device (Open items) |

- **One framing.** The LIN, SPI, SENT and Zipwire chardev protocols and
  the FlexRay socket share one frame layout: length, bus type, channel,
  virtual timestamp in ns, payload, CRC-16. It is documented in
  `docs/system/ppc/devkit-mpc5744p.rst` (Q12) and implemented once, in
  `tests/serial-roundtrip/busproto.py`.
- **Peers act ahead, as the hardware does.** No host reply has to arrive
  within one guest instruction:
  - An SPI slave shifts out data it already holds. The host peer queues
    its next reply words; with none queued, MISO reads as `spi-idle`
    (default all ones) and the model logs it.
  - A FlexRay node fills its message buffers before its slot. The host
    node sends slot contents in advance, and QEMU transmits them when the
    schedule, which runs in virtual time, reaches that slot.
  - SIPI has its own response timeouts (ch. 47). They count in virtual
    time, so a slow host gives the same timeout error the chip would.
- **Error injection.** Each protocol carries what the bus can get wrong:
  CAN error frames, SENT pulse-width, CRC and pause errors, FlexRay
  syntax and CRC errors, SIPI CRC and timeout errors. The models report them
  through the status bits the RM gives, so firmware error paths can be
  tested in QEMU.
- **Host setup.** `tests/serial-roundtrip/host-setup.sh` runs once per boot
  as root. It creates `vcan0`-`vcan2` and a `tap0` owned by the user (`ip
  tuntap add dev tap0 mode tap user <user>`), so test runs need no
  privileges. `-netdev user` and the socket protocols need no setup.
- **Two QEMUs.** Every bridge also joins two QEMU instances: a shared
  `vcan`, `-netdev stream` (one side listening), or the socket protocols
  with one side listening. So firmware pairs (SPI master and slave,
  FlexRay nodes, Zipwire initiator and target) run without a board.
- **Board in the loop.** Where an adapter exists, QEMU can share a wire with
  the board: `cangw` rules (module `can-gw`) forward `vcan0` to `can0` and
  back, and `tap0` bridged to the host NIC cabled to the board's Ethernet.
- **Time base.** As in D13: real time for host round trips; `-icount` with
  socket peers and a recorded session for deterministic CI.

## Milestones

Each milestone ends with its exit test passing and the Status table
updated. Q-numbers avoid confusion with the LLVM plan's M-numbers.

Three tracks run in parallel after Q3: the SoC track (Q6-Q10, Q14), the
SPE track (Q5, Q11) and the serial round-trip track (S1-S5), which starts
as soon as a VLE image can echo bytes (S1) and grows as the SoC track adds
clocks, interrupts, DMA and buses. Q4 needs Q3; Q12 needs all three tracks,
except Q14 and S5, which the LLVM integration does not use.

| Milestone | Needs |
| --- | --- |
| Q0 Plan, branch | - |
| Q1 CPU models, Book E, `e200-test` | Q0 |
| Q2 SoC skeleton, boot | Q1 |
| Q3 VLE | Q1 |
| Q4 z4251n3 core | Q2, Q3 |
| Q5 EFPU2 and SPE 1.1 engine | Q1 (Q3 for VLE tests) |
| Q6-Q10 SoC peripherals | Q4 |
| Q11 SPE2 and `e200z760n3` | Q5 |
| Q14 Ethernet, FlexRay, SENT, Zipwire | Q7, Q8 |
| S1 First serial round trip | Q2, Q3 |
| S2 Line settings and timing | S1, Q6 |
| S3 Interrupt, DMA, LIN, CAN and SPI round trips | S2, Q7, Q8 |
| S4 Feature round trips (board vs QEMU) | S1, Q4, Q5 |
| S5 Ethernet, FlexRay, SENT and Zipwire round trips | S3, Q14 |
| Q12 Tooling, LLVM integration | Q5, Q10, Q11, S3, S4 |
| Q13 Later | - |

### Q0: Plan and fork branch

- [x] This plan (`plans/qemu-mpc5744p.md`).
- [x] Create `e200-vle-mpc5744p` from `master`.
- [x] Add `README.e200` with a pointer to this plan and the fork-only rule.
- [x] Set up `build-e200` (debug and release) and confirm the stock ppc
      tests pass (baseline under Status).

Exit: `qemu-system-ppc -M none` builds and the stock ppc tests pass.

### Q1: e200 CPU models running Book E code

- [x] Re-add the e200 family (D2) with `e200z446n3`: SPRs from e200z4RM
      ch. 2, MSR mask, `POWERPC_MMU_BOOKE206` with a 16-entry TLB1 and reset
      TLB entry 0 (10.6.7), IVOR exception model (D4), Book E timers via
      `ppc_booke_timers_init`, SPE 1.1 and EFPU2 flags (still running the
      e500 SPE code until Q5). The reset TLB entry is the board's job:
      `e200-test` writes its own two entries, `devkit-mpc5744p` (Q2) writes
      the 10.6.7 entry. Found and fixed on the way: TLB1CFG[P2PSA] page
      sizes, 1 KB/2 KB page translation (EPN compare and softmmu page size),
      the e200 alignment rules (`lmw`/`stmw`, `dcbz`, DEAR and ESR[ST]).
      Bare-metal tests: `tests/e200/` (`make -C tests/e200 check`).
- [x] `e200z4251n3` class with its SPRs (Table 7-2), fixed-offset vectors
      (15.8.5), no timebase. Not usable before Q3, since it has no Book E.
      Q4 must give it a timebase-free `mftb`/TBL path: the generic TBL/TBU
      SPRs are registered for every CPU and expect a `tb_env`.
- [x] `e200z760n3` class: SPRs from e200z760RM, 64-entry TLB, flags with
      `PPC2_SPE2` (SPE2 rows raise illegal until Q11). Its L1CFGn values
      and any SPR differences from the z446n3 are filled in Q11.
- [x] Remove the dangling `e200` alias or point it at `e200z4251n3`.
- [x] `e200-test` machine: RAM, the test device, a trivial UART, any of the
      three CPUs. It stays after Q2, as the machine for LLVM test runs and
      the D11 tests. Built as `hw/ppc/e200_test.c`: RAM at 0 (`-m`, default
      64 MiB), a 16550 UART at 0xF0000000 on `serial0` and the external
      input, a control device at 0xF0001000 (write the exit status at +0,
      read "E200" at +4), Book E timers at 100 MHz, `-kernel` ELF entry,
      and two TLB1 entries written at every reset (RAM; I/O window,
      cache-inhibited and guarded). It refuses `e200z4251n3` until Q3.

Exit: Book E programs built by clang `-mcpu=e200z4` without VLE run on
`e200z446n3`: ALU, loads/stores, `isel`, `lmw`/`stmw`, `sc`, program and
alignment interrupts, DEC interrupt.

Met 2026-12-03: `tests/e200/booke_q1.c` (11 tests, also a 2 KB TLB1 page
and the ID/configuration registers) passes on `e200z446n3` and
`e200z760n3` with the debug and release builds; `check-qtest-ppc` (16 OK,
2 empty suites skipped) and `check-functional-ppc` (19 OK) match the Q0
baseline.

### Q2: SoC skeleton and boot

- [x] `mpc5744p_soc` and `devkit-mpc5744p` (D6): memories, aliases,
      unimplemented-device slots for all of Table 5-1. Built as
      `hw/ppc/mpc5744p_soc.c` and `hw/ppc/devkit_mpc5744p.c`; the
      as-built boot, TLB and test-device details are in D6.
- [x] SSCM boot search (56.4.5) and image loading (ELF, raw flash; S19 and
      HEX through `objcopy -O binary` in the runner). SSCM registers in
      `hw/misc/mpc5744p_sscm.c` (MEMCONFIG from Addendum 2.4.11).
- [x] LINFlexD in UART buffer mode, polled, transmit and receive (enough
      for `TransmitData` and the S1 echo firmware), on any chardev backend.
      `hw/char/mpc5744p_linflexd.c`: all registers, the Init-mode write
      rules, TDFL/RDFL frames, BOF/RBLM, loop back, the BDRL/BDRM transfer
      errors and the three interrupt lines. Transfers are instantaneous;
      until S2 the receiver holds bytes in the chardev while DRF is set
      instead of overrunning. LIN mode, FIFO mode and DMA are Q8.
- [x] The test device (`hw/misc/e200_testdev.c`, D6).
- [x] SWT_0 functional (unlock keys, disable, timeout reset), since every
      startup touches it first. `hw/watchdog/mpc5744p_swt.c`: fixed and
      keyed service, window mode, interrupt then reset, invalid accesses;
      the reset request is QEMU's `-action watchdog` (reset by default)
      until the FCCU takes NCF[14] in Q10.

Exit: an LLVM-built Book E image boots from its RCHW on `-cpu e200z446n3`
and prints over `serial0`.

Met 2026-12-03: `tests/e200/devkit_boot.c` (written in the parallel
session "CAN bus to virtual CAN on Linux", commit e34fad6586; `make -C
tests/e200 check-devkit`) boots from its RCHW at 0x00FA0000 on
`e200z446n3` and `e200z760n3`, disables SWT_0, sets up LINFlexD_1 and
prints its nine checks and "devkit-mpc5744p boot: PASS" over `serial0`,
with the debug and release builds; the same image boots from `-drive
if=pflash` and `-device loader`. New qtests (T4): `mpc5744p-swt-test`
(10 cases), `mpc5744p-linflexd-test` (9), `mpc5744p-boot-test` (4).
`tests/e200` Q1 tests still pass on `e200-test`. Regressions:
`check-qtest-ppc` 19 OK (the 16 of the Q0 baseline plus the three new
ones; the same 2 empty suites skipped), `check-functional-ppc` 19 OK, as
in the Q0 baseline.

### Q3: VLE

- [ ] `vle16.decode`/`vle32.decode` covering every instruction in VLEPEM
      Table B-3, plus e200z4RM 3.11-3.15 (`e_dnh`/`se_dnh`, `e_lmv*`/
      `e_stmv*`, the byte and halfword reservations).
- [ ] Fetch loop, shared opcode 4/31 paths with the allow-list,
      branch/return masking, ESR[VLEMI], ISI cases (D3).
- [ ] VLE mode per page on the MMU cores (`extra.ppc.vle`, `tb_flush` on
      VLE changes) and fixed VLE on `e200z4251n3`. Also from Q2: the
      `devkit-mpc5744p` boot TLB takes the VLE bit from each `-kernel`
      segment's `PF_PPC_VLE` (D6), and `e200-test` accepts
      `e200z4251n3`.
- [ ] The VLE disassembler.
- [ ] Remaining core items: `wait`, `dnh`, L1CSR0/1 and BUCSR self-clearing
      bits, HID0, DMEM.

Exit: T1 and T2 pass; the DEVKIT `startup.S` reaches `main` in
`Hello_World` on `e200z4251n3` (Q6 modules stubbed as R).

### Q4: e200z4251n3 core completion

- [ ] The MPU (D5).
- [ ] Fixed-offset interrupt delivery with the INTC hardware vectoring hook
      (D4).
- [ ] Debug resources: DBCR0-8, IAC1-8, DAC1-4, DVC as QEMU breakpoints and
      watchpoints, debug interrupt, DBSR (chapter 15 and Table 7-2).
- [ ] Performance monitor counters for the events QEMU can count
      (instructions, cycles under icount, interrupts); others read zero and
      log.
- [ ] Machine check sources: bus error (D4); ECC errors from MEMU/EIM come
      in Q10.

Exit: MPU and interrupt tests (T3 list) pass in QEMU.

### Q5: EFPU2 and SPE 1.1 engine

- [ ] `efpu-ref.c`: all EFPU2 scalar and vector instructions of e200z4RM
      Tables 6-16 and 6-17 with mode 0 results, SPEFSCR, and the data and
      round exceptions (D11.1, D4).
- [ ] `spe-ref.c`: all SPE 1.1 instructions of SPEPEM, including the
      fractional, saturating and accumulating multiplies that QEMU leaves
      as `speundef`.
- [ ] `spe.decode` and its `trans_` functions (D11.2), reachable from Book E
      and VLE; the e200 models switch to it, e500 stays on `GEN_SPE`.
- [ ] Tier A and B inline code; tier C helpers on the portable SIMD layer
      (`spe-simd.h`, element-order macros).
- [ ] `efpu-fast.c` (D11.5) behind `efpu-fast=on`, the default only after
      T8 passes.
- [ ] T8 harness and the first T9 cases; T10 benchmarks with a baseline
      run.
- [ ] Tuned x86-64 and aarch64 helper variants for the families where T10
      shows the baseline is the bottleneck, plus the new `cpuinfo` bits.

Exit: T8 passes exhaustively for the unary EFPU2 instructions and on the
random and edge corpus for the binary and ternary ones; T9 passes for SPE
1.1 on `e200z446n3`; `TSENS_MPC5744P` produces the same temperature text
with `efpu-fast=on` and `off`; T10 meets the D12 targets or the misses are
recorded with their cause.

### Q6: Clocks, modes, reset, platform

Modules (fidelity): MC_ME (S: mode transitions with the key sequence,
`GS.S_MTRANS`, peripheral run configurations, STOP/HALT as CPU halt until a
wakeup), MC_CGM (S, Clock outputs), PLLDIG (S, Clock outputs), XOSC and
IRCOSC (S), MC_RGM (F: functional and destructive resets through
`qemu_system_reset_request`, reset status), MC_PCU/PMC (R), SSCM (R plus
boot status), PFLASH (R), PRAMC (R), PCM (R), PBRIDGE_0/1 (R; access control
later if needed), XBAR (R), XBIC_0/1 (R), SMPU_0 (R first, F if an example
depends on a violation), CMU_0-4 (R).

- [ ] Modules above.

Exit: `Hello_World` and `Hello_World_PLL` reach their main loop with the
red LED on, and after `system160mhz()` the modelled system clock is
160 MHz (trace event or QOM property).

### Q7: Interrupts, timers, GPIO

- [ ] INTC_0 (F, ch. 21): software and hardware vector modes, priorities,
      PSR, CPR, IACKR/EOIR with the priority stack, software interrupts
      (SSCIR).
- [ ] PIT_0 (F, ch. 44), STM_0 (F, ch. 42), SWT_0 interrupt-then-reset
      mode.
- [ ] SIUL2 (F, ch. 16): MSCR/IMCR muxing, GPDO/GPDI/PGPDO/PGPDI/MPGPDO,
      MIDR1/2, external interrupts (EIRQ) to INTC, GPIO lines to the board's
      LEDs and buttons (QOM properties so tests can read the LEDs and press
      SW1/SW2). Built except for the muxing of the other modules' signals,
      the glitch filters and the DMA requests; see "Board parts as built".
- [ ] REG_PROT (F, ch. 71) for SIUL2: soft and hard locks, protected writes
      become transfer errors.
- [ ] WKPU (F, ch. 72): wakeup and NMI to the core.

Exit: `Hello_World_PLL_Interrupt`, `LP_STOP_MPC5744P` and
`SIUL_RegisterProtection_MPC5744P` behave as their descriptions say.

### Q8: Communication and DMA

- [ ] LINFlexD_0/1 (F, ch. 52): UART buffer and FIFO modes, DMA requests,
      interrupts, the BDRL/BDRM access rules of Tables 52-3/52-4; LIN master
      and slave with a LIN-frame chardev protocol so two QEMU instances (or
      a test script) form a LIN bus.
- [ ] eDMA DMA_0 (F, ch. 22): 32 channels, TCDs, minor/major loops,
      linking, scatter-gather, interrupts; DMAMUX_0/1 (F, ch. 23).
- [ ] DSPI_0-3 (F, ch. 49): master/slave, PUSHR/POPR FIFOs, DMA, SSI bus;
      DSPI_1 wired to DSPI_2 like the example's jumpers (`spi-jumpers=on`);
      `spi-chardev` and the slave-mode chardev input for a host SPI peer
      (D14).
- [ ] FlexCAN CAN_0-2 (F, ch. 45) from `hw/net/can/flexcan.c`: big-endian
      registers, the MPC5744P message-buffer count and RAM layout, MB lock
      rules (45.4.6.3), the module clock from the Clock framework instead of
      the i.MX CCM link that `flexcan_realize` requires; linked through the
      board's `canbus0`-`canbus2` (one shared bus by default), which a host
      SocketCAN joins (D14).

Exit: `LINFlexD_UART`, `LINFlexD_LIN_Master`/`Slave` (two instances),
`eDMA`, `SPI`, `SPI_DMA`, `FlexCAN` and `XBIC_DMA` (XBIC as R) run.

### Q9: Analog, motor control, timers

- [ ] ADC_0-3 (F, ch. 35-36): normal/injected chains, CDR with VALID
      clear-on-read (36.4.19), ISR/IMR, thresholds; input voltages as QOM
      properties (the DEVKIT potentiometer, Vbg).
- [ ] TSENS (ch. 37): temperature property to ADC channel values through
      the chapter's formula and the UTEST calibration words; a default
      UTEST image with documented placeholder constants.
- [ ] eTimer_0-2 (F, ch. 39): count, compare, capture, interrupts; capture
      inputs from SIUL2 pins or another timer's output.
- [ ] FlexPWM_0/1 (ch. 40), SGEN_0 (ch. 38), CTU_0/1 (ch. 41): registers,
      counters, reload and interrupts; outputs as GPIO edges where an
      example observes them.

Exit: `ADC`, `TSENS`, `eTimer`, `eTimer_Freq_Measurement` and
`SGEN_FlexPWM` run.

### Q10: Safety and flash

- [ ] FCCU (F, ch. 69/3): state machine (CONFIG, NORMAL, ALARM, FAULT),
      keys, fault injection, NCF status, error-out to the red LED path the
      example uses.
- [ ] MEMU (F, ch. 68), EIM (F, ch. 24): error reporting tables, ECC error
      injection producing machine checks or MEMU records.
- [ ] C55FMC (F, ch. 32): program and erase interlocks, block locks, UTEST
      writes, ECC; the flash ROM device changes on program/erase.
- [ ] STCU2 (R), CRC_0 (F, ch. 67), DCF records (ch. 9): defaults only.

Exit: `FCCU` and `FLASH_ECC_Error_Injection` run, including their exception
handlers.

### Q11: SPE2 and `e200z760n3`

- [ ] Copy `spe2-encodings.tsv` into `plans/data/` (D9) and write
      `gen-spe2-decode.py`; tag every row with a family (element size,
      signedness, saturate, fractional, rounding, accumulate mode `a`, `aa`,
      `an`, `aaw`, `anw`, `aa3`, operand form).
- [ ] `spe2.decode` and `trans_` templates per family; SPE2 modify-form
      loads and stores (linear, circular, bit-reversed; SPE2PIM 3.2.3).
- [ ] `spe-ref.c` for every SPE2 row, from the SPE2PIM RTL; the RTL-to-Python
      model (D11.1) and the T9 comparison for each family.
- [ ] Tier B/C code for SPE2 on the portable SIMD layer, then tuned variants
      where T10 shows a gain (table in D11.4).
- [ ] `e200z760n3` passes the Q1 Book E tests and runs SPE2 programs built
      by the LLVM fork (`-mcpu=e200z7 -mspe2`) on `e200-test`.

Exit: every row of `spe2-encodings.tsv` decodes (T1 against `llvm-objdump`)
and passes T9; the LLVM fork's SPE2 intrinsic tests, compiled and run on
`e200-test`, match the Python model.

### Q14: Ethernet, FlexRay, SENT, Zipwire

None of the 20 examples uses these modules. They are here so every bus of
the chip reaches the host (D14).

- [ ] ENET_0 (F, ch. 53) from `hw/net/imx_fec.c`: big-endian registers and
      buffer descriptors (53.4.5, 53.5.13), the MPC5744P interrupt lines, an
      MII PHY, the IEEE 1588 timer in virtual time; `-nic`/`-netdev` on the
      board.
- [ ] FLEXRAY_0 (F at frame level, ch. 50): `flexray-bus` and
      `flexray-host-socket` (D14); POC states, coldstart with one other
      node, static and dynamic segments, message buffers, receive FIFOs,
      interrupts. Symbol windows and electrical wakeup are not modelled and
      log `LOG_UNIMP`.
- [ ] SRX_0/1 (F, ch. 51): per-channel tick calibration and drift
      compensation, fast and slow serial messages, 4-bit CRC (legacy and
      recommended) and 6-bit enhanced CRC, the SAE diagnostics from injected
      pulse errors, the fast-message FIFO, DMA and interrupts; chardev input
      (D14).
- [ ] SIPI_0 (F, ch. 47) and LFAST_0 (S, ch. 48): SIPI initiator and target
      over the D14 socket protocol, all four channels with channel 2
      streaming, CRC and timeout errors in virtual time; LFAST link state,
      ping and PLL lock only.
- [ ] Python peers for each bus in `tests/serial-roundtrip/busproto.py`;
      one qtest per module (T4).

Exit: for each bus, a two-QEMU test and a host-peer test pass: Ethernet
frames echoed through `tap0` and through `-netdev stream`, FlexRay frames in
static and dynamic slots with the Python node, SENT messages and injected
errors reported as sent, and SIPI reads and writes of the peer's memory.

### S1: First serial round trip

- [ ] `devkit-mpc5744p` documents the round-trip setup: `serial0` on
      `-chardev pty,id=lin1,path=<run dir>/ttyLIN1`, QMP on a socket.
- [ ] Round-trip firmware (D13) with the echo and identify commands,
      polled LINFlexD_1, built with both toolchains; it lives next to the
      DEVKIT examples so `osf flash` puts it on the board.
- [ ] Harness skeleton (`tests/serial-roundtrip/`) with the `qemu` and
      `board` targets and transcripts.
- [ ] Echo suite: every byte value, frame lengths 1-4096, back-to-back
      frames, host-side close and reopen of the port.

Exit: the echo suite passes on QEMU (`e200z4251n3`) and on the DEVKIT with
the same command line apart from `--target`, and the transcripts match.

### S2: Line settings and timing

- [ ] Baud rate from LINIBRR/LINFBRR and the Clock framework, formats from
      UARTCR; `CHR_IOCTL_SERIAL_SET_PARAMS` and the break ioctl out,
      `CHR_EVENT_BREAK` in.
- [ ] Character timing in virtual time, UARTPTO/UARTCTO timeouts,
      `rx-overrun`.
- [ ] `line-check`, after checking that the pty master reports the
      termios the host tool set on the slave (Linux).
- [ ] Set-line-parameters command; sweep of the baud rates and formats the
      OpenSDA bridge supports (Open items) on both targets.
- [ ] Measure round-trip latency and throughput on the board and calibrate
      the timing tolerance from it.

Exit: the sweep passes on both targets; a deliberately wrong host baud rate
fails on the board and, with `line-check=error`, fails the same way in
QEMU.

### S3: Interrupt, DMA, LIN, CAN and SPI round trips

- [ ] Interrupt-driven and DMA-driven builds of the firmware (FIFO mode,
      eDMA); burst and back-pressure tests.
- [ ] LINFlexD_0 UART on a second pty; LIN mode over the socket frame
      protocol with a host-side LIN master and slave; the board side
      through a USB-LIN adapter (Open items).
- [ ] FlexCAN round trip: the firmware returns each frame with ID + 1; QEMU
      on `vcan0` through `can-host-socketcan`, the board on `can0` through
      a USB-CAN adapter; one python-can test for both.
- [ ] DSPI round trip: as SPI master the firmware sends each host command
      to the peer and returns what the peer shifted back; as slave it
      returns each received word, one frame later. QEMU through the D14
      SPI chardev, the board through a USB-SPI adapter; one test for both.
- [ ] Board in the loop: QEMU's LINFlexD_0 on a USB-UART wired to the
      board's LINFlexD_0 pins; each side's transcript checks the other.

Exit: the S1 and S2 suites pass on the interrupt and DMA builds on both
targets; the LIN, CAN and SPI round trips pass on QEMU, and on the board
when the adapters are attached.

### S4: Feature round trips, board against QEMU

- [ ] Kernel commands for the T3 cases: VLE ALU/CR corner cases, EFPU2
      default results and SPEFSCR (FG/FX, `efsmadd`), `e_lmv*`, alignment,
      program and system-call interrupt reports, MPU violations.
- [ ] Random-operand campaigns: the harness sends the same operand stream
      to the board and to QEMU and compares every reply; a mismatch is
      reduced to a minimal case and recorded in this plan.
- [ ] The same protocol on `e200-test`'s UART, so SPE and SPE2 kernels on
      the what-if cores use the same harness (compared with the D11
      reference, since no board has those cores).

Exit: 10^6 random EFPU2 operations and every T3 case agree between the
board and QEMU; the FG/FX and `efsmadd` Open items are closed from the
results.

### S5: Ethernet, FlexRay, SENT and Zipwire round trips

- [ ] Round-trip firmware commands per bus: Ethernet echoes each frame
      with source and destination swapped; FlexRay returns each received
      frame in its own slot with the payload + 1; SENT reports each decoded
      message with its diagnostics; SIPI reads and writes the peer's memory
      on host command, and as a target exposes an allow-listed window.
- [ ] One Python test per bus against the D14 host side: scapy raw frames
      on `tap0`, and the `busproto.py` peers for the others.
- [ ] The board side for each bus that Open items finds an adapter for;
      otherwise the test skips and says why.

Exit: the S5 suites pass on QEMU in both T11 modes; each board-side suite
passes when its adapter is attached.

### Q12: Tooling and LLVM integration

- [ ] `plans/tools/e200_qemu_run.sh` (in the LLVM fork): runs an ELF on
      `e200-test` or `devkit-mpc5744p` with the test device, icount and
      `serial0` on stdout; the exit code is the test result.
- [ ] compiler-rt builtins tests with `COMPILER_RT_EMULATOR` set to the
      runner; LLVM test-suite `SingleSource` with `TEST_SUITE_RUN_UNDER`;
      the SPE/SPE2 intrinsic tests.
- [ ] `e200_devkit_check.sh` gains a `qemu` stage (T6).
- [ ] Board signature suite (T3) runs on QEMU and on the DEVKIT.
- [ ] `docs/system/ppc/devkit-mpc5744p.rst` and `docs/system/ppc/e200.rst`
      in the fork: options (`-cpu`, `efpu-fast`, `strict-access`,
      `test-device`, `line-check`, `rx-overrun`, `spi-idle`), wiring, the
      round-trip setup and harness, the D14 bus backends and their framing,
      limits.

Exit: all 20 examples pass T5 with both toolchains; T3 (through S4) and
T11 match the board.

### Q13: Later

Other e200 cores and boards the LLVM plan covers (e200z0/z1/z3/z6/z7,
MPC5748G multicore), e500 on the new SPE engine, LSP once documented, BAM
serial boot, spike S1 if it was deferred.

## Peripheral coverage

| Module | Base | RM ch. | Fidelity | Q | Examples that need it |
| --- | --- | --- | --- | --- | --- |
| SWT_0 | 0xFC050000 | 43 | F | Q2 | all (startup) |
| LINFlexD_1 / LINFlexD_0 | 0xFFE90000 / 0xFBE84000 | 52 | F | Q2, Q8 | 12 (UART), LIN pair |
| MC_ME | 0xFFFB8000 | 59 | S | Q6 | 19 (all but Hello_World) |
| MC_CGM, IRCOSC, XOSC, PLLDIG | 0xFFFB0000 (+0x000, +0x080, +0x100, +0x700) | 25, 27-29 | S | Q6 | all |
| MC_RGM, MC_PCU/PMC | 0xFFFA8000, 0xFFFA0000/0xFFFA0400 | 54, 57-58 | F, R | Q6 | all (reset status) |
| PFLASH, PRAMC, PCM | 0xFC030000, 0xFC020000, 0xFC028000 | 31, 30, 7.3 | R | Q6 | Hello_World* |
| PBRIDGE_0/1, XBAR_0, SMPU_0 | 0xFC000000/0xF8000000, 0xFC004000, 0xFC010000 | 19, 17, 20 | R | Q6 | eDMA, SPI* |
| XBIC_0/1 | 0xFC018000, 0xFC034000 | 18 | R | Q6 | XBIC_DMA |
| INTC_0 | 0xFC040000 | 21 | F | Q7 | all |
| PIT_0 | 0xFFF84000 | 44 | F | Q7 | PLL_Interrupt, LP_STOP, TSENS, eTimer_Freq |
| STM_0 | 0xFC068000 | 42 | F | Q7 | (RTOS ticks) |
| SIUL2 (+REG_PROT) | 0xFFFC0000 | 16, 71 | F | Q7 | all |
| WKPU | 0xFFF98000 | 72 | F | Q7 | LP_STOP |
| DMA_0, DMAMUX_0/1 | 0xFC0A0000, 0xFFF6C000/0xFBF6C000 | 22, 23 | F | Q8 | eDMA, SPI_DMA, XBIC_DMA, Hello_World* |
| DSPI_0-3 | 0xFFE70000, 0xFFE74000, 0xFBE70000, 0xFBE74000 | 49 | F | Q8 | SPI, SPI_DMA |
| CAN_0-2 | 0xFFEC0000, 0xFFEC4000, 0xFFEC8000 | 45 | F | Q8 | FlexCAN |
| ADC_0-3, TSENS | 0xFBE00000, 0xFFE04000, 0xFBE08000, 0xFFE0C000 | 35-37 | F | Q9 | ADC, TSENS |
| ETIMER_0-2 | 0xFBC20000, 0xFFC24000, 0xFBC28000 | 39 | F | Q9 | eTimer, eTimer_Freq |
| FlexPWM_0/1, SGEN_0, CTU_0/1 | 0xFBC00000/0xFFC04000, 0xFBC40000, 0xFBC10000/0xFFC14000 | 40, 38, 41 | F (partial) | Q9 | SGEN_FlexPWM |
| FCCU, MEMU, EIM | 0xFBF58000, 0xFFF50000, 0xFC07C000 | 69, 68, 24 | F | Q10 | FCCU, FLASH_ECC |
| C55FMC | 0xFFFE0000 | 32 | F | Q10 | FLASH_ECC |
| CRC_0, STCU2 | 0xFFF64000, 0xFFF44000 | 67, 70 | F, R | Q10 | - |
| SSCM, BAM | 0xFFFF8000, 0xFFFFC000 | 56, 55 | R, boot logic | Q2 | boot |
| ENET_0 | 0xFC0B0000 | 53 | F | Q14 | - (D14) |
| FLEXRAY_0 | 0xFFE50000 | 50 | F (frame level) | Q14 | - (D14) |
| SRX_0/1 | 0xFFE5C000, 0xFBE5C000 | 51 | F | Q14 | - (D14) |
| SIPI_0, LFAST_0 | 0xFFFD0000, 0xFFFD8000 | 47, 48 | F, S | Q14 | - (D14) |

Base addresses come from the first draft and were spot-checked against
Table 5-1 for SWT_0, LINFlexD_1, INTC_0, STM_0, PIT_0 and SIUL2, and for
every bus module (LINFlexD_0, DSPI_0-3, CAN_0-2, ENET_0, FLEXRAY_0,
SRX_0/1, SIPI_0, LFAST_0). Each device's implementation step re-checks its
own base.

## Testing

- **T1 Decode agreement.** Assemble every VLE, SPE and SPE2 line of the
  LLVM MC tests (`llvm/test/MC/PowerPC/*vle*`, `*e200*`, `*spe*`) plus a
  generated sweep of all VLEPEM Table B-3 forms and all
  `spe2-encodings.tsv` rows with random operands, using the LLVM fork's
  `llvm-mc`. Disassemble with QEMU's disassembler and `llvm-objdump`. Any
  difference is settled against the manual and the loser is fixed (an LLVM
  bug goes to `plans/ppc-vle-e200.md`).
- **T2 VLE = Book E.** On `e200z446n3`, a generator emits pairs of a VLE
  instruction and the Book E instruction (or sequence) VLEPEM says it equals
  (`e_add16i` and `addi`, `se_slw` and `slw`, SCI8 forms and the expanded
  immediate, `e_cmph` and its sequence, ...), runs both with random inputs
  in one image (one VLE page, one Book E page), and compares GPRs, CR, XER,
  LR and CTR.
- **T3 Board signatures.** Instruction sequences, interrupts and MPU
  cases, run as kernel commands of the round-trip firmware (S4) on the
  DEVKIT and on QEMU; the replies must match. Cases: VLE
  ALU/CR corner cases, EFPU2 default results and SPEFSCR bits (including FG
  and FX after non-exception instructions and the `efsmadd` rounding),
  `e_lmv*`, alignment/program/system-call interrupts with SRR0/SRR1/ESR, MPU
  violations, and a probe that prints PVR, SVR, PIR, MMUCFG, MPU0CFG,
  L1CFG0, DMEMCFG0 and SIUL2_MIDR1/2 (fills Open items).
- **T4 qtests.** One `tests/qtest/mpc5744p-<dev>-test.c` per F device:
  reset values from the RM tables, key sequences, interrupt and DMA
  behaviour, access-size errors.
- **T5 Examples.** `tests/functional/ppc/test_devkit_mpc5744p.py` boots
  each DEVKIT example (LLVM and GCC builds from a local build directory
  given by an environment variable; no network assets) and checks UART
  text, LED state (QMP `qom-get`), CAN frames and LIN responses.
- **T6 GCC vs LLVM, dynamically.** The board check's `qemu` stage runs both
  images of each example under the `mpc5744p-mmio` plugin and compares UART
  output and the sequence of device-register accesses, each checked against
  `mpc5744p_access_rules.tsv`.
- **T7 No regressions.** `make check-qtest-ppc` and `make
  check-functional-ppc` (quick and thorough) pass on the branch after each
  milestone, matching the Q0 baseline under Status, including the
  e500 functional test (`test_mpc8544ds.py`), which runs on the untouched
  legacy SPE path.
- **T8 EFPU fast path = reference.** A host unit test
  (`tests/unit/test-ppc-efpu.c`) runs `efpu-fast.c` against `efpu-ref.c`:
  - unary instructions (`efssqrt`, conversions, `efscfh`, ...): all 2^32
    inputs in all four FRMC modes;
  - binary and ternary instructions: 10^9 random inputs per mode, biased
    toward exponent differences of 20-35, near-halfway significands,
    products near the overflow and underflow thresholds, and powers of
    two;
  - every vector form against two scalar calls.
  The sweeps use every host core and the widest SIMD the host has; they
  run in the release build as a long test, and a 10^6 subset runs in
  `make check-unit`.
- **T9 SPE/SPE2 helper = reference = manual.** For each SPE 1.1 and SPE2
  family, generated cases compare three things: the tier B/C code (each
  host variant, forced in turn with a test-only `cpuinfo` mask), the C
  reference, and the Python model from the SPE2PIM/SPEPEM RTL. Lane value
  classes: 0, 1, -1, min, max, min+1, max-1, 0x8000/0x80 fractional -1, and
  random. Each case also compares ACC and SPEFSCR. Guest-level copies of a
  subset run on `e200-test` to cover decode and writeback.
- **T10 Performance.** Kernels built by the LLVM fork and run on
  `e200-test` without `-icount`: FIR and IIR filters (SPE fractional
  MACs), complex FFT radix-2 (SPE2 dot products), 8-bit SAD block search
  (SPE2), EFPU2 matrix multiply and `sqrt`/`div` loops, and the DEVKIT TSENS
  loop. Each is reported as guest MIPS and host ns per guest instruction
  for: reference only, fast paths on, each tuned variant, and S1 if built.
  Results go into this plan's Status section with the host CPU model.
- **T11 Serial and bus round trips.** The S1-S5 suites of
  `tests/serial-roundtrip/`.
  Against QEMU they run in CI in both modes: real time on a pty, and
  deterministic on a socket with `-icount` and a recorded session. Against
  the DEVKIT they run whenever a board is attached (`/dev/serial/by-id/`
  present). A run passes when every reply is right and, for runs on both
  targets, the transcripts match byte for byte; timing differences are
  reported with the S2 tolerance.

## Status

| Milestone | State |
| --- | --- |
| Q0 Plan and fork branch | done (2026-12-03): plan, branch, `README.e200`, debug and release builds, stock tests pass |
| Q1 CPU models, Book E | done (2026-12-03): three e200 models, `e200-test`, `tests/e200` passes on z446n3 and z760n3 (debug and release builds); stock ppc tests unchanged from the Q0 baseline |
| Q2 SoC skeleton, boot | done (2026-12-03): `mpc5744p-soc`, `devkit-mpc5744p`, SSCM boot search, LINFlexD UART, SWT_0, test device; Book E boot image passes on z446n3 and z760n3; three new qtests |
| Q3 VLE | in progress (2026-12-04): hand-written decoder `target/ppc/translate/vle-impl.c.inc` for VLE-only cores (`HFLAGS_VLE`), enough to run a FreeRTOS firmware built by GCC 4.9 and by clang on `e200z4251n3`; see "Q3, Q7, Q8, Q9 as built so far" |
| Q4 e200z4251n3 core | not started |
| Q5 EFPU2 and SPE 1.1 engine | not started |
| Q6 Clocks, modes, platform | not started |
| Q7 Interrupts, timers, GPIO | in progress (2026-12-04): INTC_0 in software vector mode, PIT_0 and SIUL2 (GPIO and external interrupts, with the board's LED and buttons); STM, eTimer not started |
| Q8 Communication, DMA | in progress (2026-12-04): FlexCAN_0-2 message buffers on a `can-bus` (`-M devkit-mpc5744p,canbus0=<id>`); Rx FIFO, DSPI, DMA not started |
| Q9 Analog, motor control | in progress (2026-12-04): ADC_1 with software-started conversions and settable inputs; the rest not started |
| Q10 Safety, flash | not started |
| Q11 SPE2, e200z760n3 | not started |
| Q14 Ethernet, FlexRay, SENT, Zipwire | not started |
| S1 First serial round trip | not started |
| S2 Line settings and timing | not started |
| S3 Interrupt, DMA, LIN, CAN, SPI round trips | not started |
| S4 Feature round trips | not started |
| S5 Ethernet, FlexRay, SENT, Zipwire round trips | not started |
| Q12 Tooling, LLVM integration | not started |

### Q3, Q7, Q8, Q9 as built so far (2026-12-04)

Done out of milestone order, to run one firmware end to end: the
`FreeRTOS_XCP_MPC5744P` example of the DEVKIT-Makefile repository (FreeRTOS
tick on PIT_0, yield on INTC software interrupt 0, UART on LINFlexD_1, CAN
and XCP on FlexCAN_0, ADC_1 channel 6).

- VLE: the decoder is a hand-written switch, not the decodetree files D3
  describes; D3 stays the target. Selected by `HFLAGS_VLE`, which is set for
  `PPC2_VLE_ONLY` cores only: per-page VLE (MAS2[VLE]) on the MMU cores is
  not done. Branch targets and the `rfi` family keep address bit 30 in VLE.
  Opcodes 4 and 31 fall through to the Book E decoders without the
  allow-list of D3. Not done: ESR[VLEMI], `se_dnh`/`e_dnh`, `se_illegal` as
  a debug event, the disassembler, a `tests/e200` VLE image.
- `hw/intc/mpc5744p_intc.c`: software vector mode only.
- `hw/timer/mpc5744p_pit.c`: clocked by a fixed `clock-frequency` property
  (40 MHz) until MC_CGM exists (Q6).
- `hw/net/can/mpc5744p_flexcan.c`: written new, because
  `hw/net/can/flexcan.c` is tied to the i.MX clock controller and has one
  interrupt output. No Rx FIFO, no bit timing, no error states.
- `hw/adc/mpc5744p_adc.c`: at first a stub whose `ADC_CDRn` read the QOM
  property `input[n]`; it converts since "Board parts as built".
- MC_ME, MC_CGM and PLLDIG are still unimplemented devices: the
  firmware's mode transition loop ends because `MC_ME_GS` reads 0.
- Test, in a user namespace with a `vcan` interface and
  `can-host-socketcan`: UART counter lines, CAN frames 0x100 at 1 Hz and
  0x101 at 10 Hz, the ADC frame following `input[6]`, XCP CONNECT and
  SHORT_UPLOAD on 0x7E0/0x7E1. Passes for the GCC 4.9 and the clang builds
  of the firmware (release build of QEMU).
- qtests: `mpc5744p-intc-test` (7), `mpc5744p-pit-test` (6),
  `mpc5744p-flexcan-test` (8, CAN_0 and CAN_1 on one `can-bus`) and
  `mpc5744p-adc-test` (2). Writing them showed the FlexCAN global receive
  masks reset to 0 in the model; they now reset to all ones.
- `mpc5744p-linflexd-test` `/receive` failed in some runs: it expected the
  receive interrupt low right after DRF was cleared, while the byte that
  was waiting could already have arrived. That check is gone (the end of
  the test makes it with no byte waiting); 40 runs in a row pass.
- `check-qtest-ppc` (release): 23 OK, 2 skipped as in the Q0 baseline.

### Q0 baseline (2026-12-03, base fbb87b0d35)

- Host: `5700G`, AMD Ryzen 7 5700G (16 threads; SSE2-SSE4.2, SSSE3, AVX,
  AVX2, FMA; no AVX-512), Linux Mint 22.2, GCC 13.3.0.
- Builds: `build-e200` (TCG debug on) and `build-e200-release` (TCG debug
  off), `ppc-softmmu` only, native x86_64 TCG backend, with pixman 0.42.2,
  fdt, capstone 4.0.2 and slirp 4.7.0. Each takes about 2 min 45 s with
  `-j16`; no compiler warnings. Each build directory has a local
  `.gitignore` of `*`, as meson writes for directories it creates.
- `make check-qtest-ppc` (release): 16 OK, 0 failed, 2 skipped. The skips
  are `cdrom-test` and `qos-test`, which register no test cases for this
  build (TAP plan `1..0`).
- `make check-functional-ppc` (release, quick and thorough, assets
  downloaded): 19 OK, 0 failed, no skipped subtests, 5 min 26 s. Machines
  booted: 40p, openbsd, 74xx, amiga, bamboo, mac, mpc8544ds, ppe42,
  replay, sam460ex, tuxrun, virtex_ml507.
- `make check-tcg`: not applicable to `ppc-softmmu` (D1).

### Board parts as built (2026-12-04)

What the DEVKIT-MPC5744P exposes, and where it is on `devkit-mpc5744p`:

| Board part | Pins | In QEMU |
| --- | --- | --- |
| USB virtual COM port (OpenSDA) | LINFlexD_1, PD9/PD12 | `serial0` |
| LIN connector | LINFlexD_0, PB2/PB3, through the LIN transceiver | `serial1`: the chardev is the bus, byte for byte, with the break as a break or 0x00; the transceiver's echo is in the model (`lin-transceiver`) |
| CAN connector | FlexCAN_0, PB0/PB1, through the CAN transceiver | `canbus0` |
| RGB LED | PC11 red, PC12 green, PC13 blue, lit when low | LED devices on the SIUL2 pads; `led-red`, `led-green`, `led-blue` (read-only) |
| SW1, SW2 | PF12, PF13 (REQ30, REQ31), high when pressed | `sw1`, `sw2` (`qom-set`, or `-M devkit-mpc5744p,sw1=on`) |
| Potentiometer | PE12, ADC1_AN6 | `potentiometer`, 0 to 4095 (alias of `adc_1` `input[6]`) |
| Reset button | RESET_B | `system_reset` |
| Headers | every other pad | `pad-in` and `pad-out` GPIO lines of `/machine/soc/siul2`; CAN_1 and CAN_2 on `canbus1` and `canbus2` |
| A test harness on the pins | every pad, ADC_1 inputs | `-M devkit-mpc5744p,sil=<chardev>`: the software-in-the-loop bridge (2026-12-05, below) |

- `hw/gpio/mpc5744p_siul2.c`: pads, the three views of the output data,
  inputs with pulls and open drain, the 32 external interrupts on INTC
  vectors 243-246. qtest `mpc5744p-siul2-test` (5).
- `tests/qtest/devkit-mpc5744p-test.c` (3): LED polarity, the buttons with
  SW1 as REQ30, the potentiometer.
- `Hello_World_PLL_Interrupt` (clang, lld) counts on the three LED colours.

### Software-in-the-loop bridge (2026-12-05)

`hw/misc/e200_sil.c`, on the chardev named by the `sil` machine property;
the protocol is in `docs/system/ppc/e200-sil.rst`. One JSON object on a
line each way, with a version, a session, a sequence number and the
virtual time in every message. It is for a harness outside QEMU (a plant
model, a Python test), apart from QMP and from qtest, and it adds to D14:
the buses keep their own host interfaces there.

- Done: `hello` and `capabilities` (pins, analog inputs, what is not
  supported), `drive_gpio` and `drive_analog` (in millivolts, against
  `adc-vref-mv`), both at once or at a virtual time, `gpio_changed` for
  every pad, `advance_time` and `run_until` in the deterministic time
  mode, `reset`, and an error with a code for everything refused.
- The bridge sits on the SIUL2 `pad-out` lines and drives `pad-in`, so
  the SIUL2 decides what a level from outside does. A level on a pad the
  firmware drives is accepted and reported as contention.
- With `-icount` the machine stops at exactly the time asked for. A
  timer of the virtual clock must not call `vm_stop()` from the main
  loop (it waits for itself); the bridge asks the main loop to stop.
- qtest `devkit-mpc5744p-sil-test` (5). `check-qtest-ppc` (release): 26
  OK, 2 skipped as in the Q0 baseline.
- `tests/e200` `check-sil`: `devkit_sil.elf` (the red LED follows SW1,
  the green one the potentiometer, SW2 ends it; polled) with
  `sil_harness.py` on z446n3 and z760n3 under `-icount shift=4`, twice
  each. The two traces of the bridge are the same to the nanosecond.
  The last step is left out of them: the test device's exit is taken by
  the main loop some time after the write, so the run ends at a
  different point each time. Not yet a VLE image on e200z4251n3, and no
  pad interrupt: `devkit_crt0.S` has no handlers.
- Not done: `uart_rx`/`uart_tx` and `can_rx`/`can_tx` (use `-serial` and
  `canbusN`), `pwm_edge`, `interrupt`, `watchdog_reset` (a watchdog reset
  shows as `reset`, without its cause); a Python client library; trace
  replay from a file; migration of the bridge. The 3.3 V default of `adc-vref-mv` is
  an assumption until the schematic is in `reference/`.

Still different from the board:

- **Pin muxing is not enforced.** LINFlexD and FlexCAN are wired to their
  pads whatever MSCR[SSS] and the IMCRs say, so firmware that forgets the
  muxing works here and not on the board.
- **LIN.** LINFlexD does master and slave frames of up to eight bytes, and
  `serial1` carries them as a UART on the bus would see them: a break,
  0x55, the protected identifier, the data, the checksum. The break is the
  backend's break where it has one (a host serial port) and a 0x00 byte
  otherwise. The NXP `LINFlexD_LIN_Master` and `LINFlexD_LIN_Slave`
  examples talk to each other on two machines whose `serial1` share a
  socket. LINFlexD_0 hears what it sends, as through the transceiver;
  `-M devkit-mpc5744p,lin-transceiver=off` is the board on USB power
  alone, where a LIN master ends its frame on a bit error. Still open:
  that the transceiver is dead without the 12 V input is from how LIN
  transceivers are supplied, not from the board's schematic (Open items);
  HRF and DRF for a master's own frame in loop back mode follow the NXP
  self test example, not the manual; the response timeout is counted for
  each byte, not for the frame; frames longer than eight bytes,
  autosynchronisation and wakeup from Sleep are not modelled.
- **LINFlexD interrupts** reach the INTC (vectors 376-378 and 380-382).
- **ADC.** `ADC_1` converts (normal, scan and injected chains, the status
  flags, the ADC_EOC interrupt, calibration that passes at once); the
  `ADC_MPC5744P` example shows the potentiometer on the LED. The length of
  a conversion (INPSAMP + 60 cycles) is an estimate to check on the board.
  CTU and external triggers, DMA, the watchdog thresholds and the self
  test are not modelled, and ADC_0, ADC_2 and ADC_3 are still
  unimplemented slots (Q9).
- **Clocks.** The 40 MHz XOSC, PLLDIG, MC_CGM and MC_ME are not modelled
  (Q6); the mode transition loops end because `MC_ME_GS` reads 0.
- **MSCR reset value** (0x00840000, from the register figure of 16.2.11) and
  the MIDR1 mask revision are to be read from the board (T3).

## Open items

- **IDs.** PVR, SVR and PIR reset values of the e200z4251n3 are not in
  MPC5744PRM; Table 7-2 gives only the SPR numbers. SIUL2_MIDR1/MIDR2 are in
  Table 7-3 (7.4.1.2): MIDR1 = 0x5744_3413 (mask 1N15P) or 0x5744_3412
  (1N65H) in the 144 LQFP package, 0x5744_4013/0x5744_4012 in the 257
  MAPBGA; MIDR2 = 0x3900_5000. The board's package and mask set and the SPR
  values come from the T3 probe; the model takes them as properties with
  the probe's values as defaults. PVRs for z446n3 and z760n3 come from their
  manuals or stay documented placeholders.
- **FG/FX.** e200z4RM Table 6-1 says FG/FX are "supplied for use by the
  Floating-point Round exception handler"; the instruction pages describe
  them for the inexact case. Whether they change on every instruction when
  FINXE=0 is settled by T3. The fast path computes them either way, so
  either answer is cheap.
- **`efsmadd` rounding.** The page writes `(RA Xfp RB) +sp RD` and talks of
  an "intermediate product". Fused or rounded product is settled by T3;
  D11.5 supports both.
- **OpenSDA serial bridge** (S1, S2): the baud rates and formats the
  DEVKIT's OpenSDA virtual COM port supports, whether it passes breaks, and
  how the harness resets the board between tests (an `osf` reset command,
  or a firmware reset command through MC_RGM). To be checked on the board
  with `osf`.
- **Adapters for S3**: which USB-LIN, USB-CAN, USB-SPI (master, at the
  board's I/O voltage) and USB-UART (3.3 V/5 V TTL for the LINFlexD_0
  pins) hardware is at hand.
- **Adapters for S5**: whether the DEVKIT brings ENET_0 (PHY and
  connector), FLEXRAY_0 (transceiver), SENT_RX and the LFAST pins out (board
  documents); a FlexRay interface with a Linux API; a SENT source (a sensor,
  a pulse generator, or another board's timer output); a second Zipwire
  device. Without one, that bus's board-side test skips, and QEMU is checked
  against the Python peer and the RM only.
- **AVX-512 test host** (Q5, Q11): the build host has no AVX-512, so the
  AVX-512 BW/VL and VNNI helper variants (D11.4) cannot run there. They
  need an AVX-512 machine or an instruction emulator such as Intel SDE for
  T9, or they stay disabled. SSE2 to AVX2 and FMA variants can be tested
  locally.
- **pty line settings** (S2): `line-check` assumes the pty master can read
  the termios set on the slave. If it cannot, `line-check` works only on
  socket and `serial` backends and the plan says so.
- **Board documents.** The DEVKIT-MPC5744P user guide and schematic are not
  in `reference/`. The potentiometer's ADC channel, the CAN/LIN transceiver
  wiring and the OpenSDA details come from the examples' comments until
  they are added.
- **LSP** (D10): get NXP's LSP APU document, or black-box probe NXP
  `as -mlsp` for encodings (the SPE2 approach) plus board signature tests
  for semantics.
- **SPE2 semantics.** SPE2PIM's RTL has known errata (`plans/spe2pim.md`)
  and one self-contradiction (3.6.1.4 vs 3.2.3; follow 3.2.3). No SPE2
  hardware is at hand (z760n3 is on MPC5674F), so SPE2 results are checked
  against the manual's RTL only, not against silicon.
- **SPE 1.1 differences** between QEMU's e500 code and e200z446n3 are
  listed from SPEPEM and e200z4RM ch. 7 in Q5.
- **`e_sc` and `se_rfgi`** appear in PowerISA 2.07B Book VLE but in none of
  the e200 manuals (`plans/ppc-vle-e200.md` Open items); all three models
  treat them as illegal.
- **Not modelled:** the lockstep checker core (its only visible effect is
  through FCCU fault injection, which Q10 models directly), Nexus/JTAG,
  cache contents and timing, BAM serial boot, DCF records beyond defaults.

## Risks

| Risk | Effect | Mitigation |
| --- | --- | --- |
| Shared translator changes break other ppc CPUs | regressions in upstream machines on the branch | VLE and SPE paths gated by new CPU flags; e500 keeps `GEN_SPE`; T7 after each milestone |
| Fast path differs from the reference in a corner case | wrong guest results that only show in rare data | D11.5 conditions are narrow; T8 is exhaustive where possible; `efpu-fast=off` switch; the slow-path trace event shows what left the fast path |
| SPE2 encodings or RTL wrong | SPE2 code misbehaves with no silicon to compare | T1 against `llvm-objdump` (same probe data, so this catches decode bugs, not probe bugs); T9 against RTL; errata list kept current |
| S1 register-file change is invasive | rebase pain against upstream | S1 is a measured spike, adopted only above the D12 gain threshold |
| Serial round trips are flaky against a real-time guest | tests fail on host load, not on bugs | the protocol assumes nothing about timing beyond generous timeouts; CI also runs the deterministic socket + `-icount` mode; recorded sessions replay failures |
| QEMU and board disagree on UART timing | timing-sensitive firmware passes in QEMU and fails on the board | S2 measures the board and sets the tolerance; transcripts carry timestamps so drift is visible |
| Peripheral scope grows | the board track drags | fidelity tiers (D7); each example names the modules it needs; unimplemented devices log instead of failing |
| Buses without a Linux interface use fork-made protocols | SPI, FlexRay, SENT and Zipwire tests check QEMU against our own peer, not silicon | one documented framing with one Python implementation (D14); board-side tests wherever an adapter exists; peers follow the RM's timing (preloaded SPI replies, FlexRay slots, SIPI timeouts), so firmware cannot come to rely on a host reaction the chip would never see |
| Fork rules | work offered upstream by mistake | header comment in every new file, `README.e200`, fork-only rule in Ground rules |
