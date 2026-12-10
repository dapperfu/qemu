# QEMU e200 V3 execution

The controlling scope stays [plans/qemu-e200-embedded-io-sil-proposal-v3.md](qemu-e200-embedded-io-sil-proposal-v3.md). This file is the execution order for that document, not a second requirements set.

## Todos

- [x] Rename `e200-vle-mpc5744p-v3` to `e200-vle-v3` without resetting history
- [ ] Pin LLVM SHA vs `e200_references` gitlink and write the revision manifest
- [x] Index manuals, LLVM target diff, discrepancies, and SRS/RTM with all inherited IDs at Not started
- [ ] Build baseline ppc system emulator and record pre-existing test results
- [ ] After G0: synthetic machine, socket protocol, and Python harness

## Baseline already identified

- Working branch is `e200-vle-v3` at `980cb5f064` ("Added references"), one commit above upstream `master` `fbb87b0d35`. The branch was renamed from `e200-vle-mpc5744p-v3` with `git branch -m e200-vle-v3`. The commit was not reset. The name is the full V3 scope, not the MPC5744P vertical slice. `origin` did not already have the old branch name, so no remote rename was required.
- Remote `origin` is `dapperfu/qemu-powerpc-e200-eabi`. No `upstream` remote, so the upstream-sync step is skipped.
- `e200_references` is already a submodule at `e565035d5bcf22525cd0c758d91af6be15f34cb4` (PDFs present, including DEVKIT-MPC5744P SCH-29333 Rev E1, MPC5744P manuals, and S32R274/S32R372 RMs).
- Main tree `hw/` has no `devkit-mpc5744p` or `e200z4251n3`. Branch `e200-vle-mpc5744p` is the previous development plan and its implementation. It is historical context only. Do not continue it, merge it, or treat its models, tests, or comments as evidence of hardware behavior. `.claude/worktrees/` belong to that earlier effort. V3 is implemented from this clean baseline and the reference corpus.
- Local experiment only. Do not prepare these changes as an upstream QEMU submission (`docs/devel/code-provenance.rst`, `AGENTS.md`).

## Phase 0 (Gate G0)

1. Pin the LLVM fork `powerpc-unknown-eabi` commit and its `e200_references` gitlink. Record both SHAs next to QEMU `980cb5f064` / `master` `fbb87b0d35` and reference submodule `e565035d`. If the LLVM gitlink differs from `e565035d`, stop and reconcile before claiming a single corpus.
2. Write a revision manifest (QEMU, LLVM, references, host toolchain versions) under a new evidence directory consistent with the repo, for example `docs/devel/e200/` plus machine-readable inventory (CSV/JSON). Do not copy manual text into QEMU sources.
3. Inventory references: document number, title, revision, path, hash, core/chip/board, and whether the file is a real PDF or an LFS pointer. Flag S32R and SPC58NH92 gaps explicitly even if files exist.
4. Diff pinned LLVM `PPCProcessors.td`, `PPCTargetParser.cpp`, `PPCTargetParser.def`, `reqs/`, and the capability matrix against Tables 1 and 2. Record AUD-001 through AUD-007 dispositions. Add requirement IDs only for confirmed extra targets.
5. Skeleton controlled artifacts: SRS (migrate the inherited IDs unchanged), RTM with every CPU-101..120 and MCU-101..122 at `Not started`, and a discrepancies register. No STR results before tests run.
6. Baseline QEMU configure/build for `ppc-softmmu` (or the upstream system-emulator target name on this tree) and record existing `check-tcg` / relevant PowerPC qtest failures separately.
7. Gate G0 is passed only when the manifest, index, alias audit, RTM, discrepancy register, and baseline logs exist. Unresolved manuals block the affected verification claim.

## Later phases (do not start until G0)

Follow the master plan order. Do not stop at the first board.

- **G1:** Minimal machine shell, exact CPU-name rejection, synthetic net/GPIO fixture, versioned local socket (JSONL), Python harness, deterministic time barrier. No production MCU advertised as complete.
- **G2:** `e200z4251n3` boot-critical VLE plus MPC5744P memory/clock/reset/INTC, SIUL2/GPIO/ADC/timer/watchdog/UART, DEVKIT-MPC5744P Rev E1 nets, LLVM ELF smoke path. Checker is not a second firmware CPU.
- **G3:** FlexCAN or the chip's real CAN block through QEMU's CAN backend, then the first-board acceptance demo.
- **G4:** All 20 CPU rows with independent opcode censuses and negative tests. No family fallback.
- **G5:** All 22 MCU machines from their own manuals. Shared device code only when the revision matches. S32R and SPC58NH92 stay blocked until the reference audit closes topology.
- **G6:** Frozen protocol, traces, reproducibility, limitations. A blocked mandatory row prevents a complete-V3 claim.

## Engineering constraints during execution

- QEMU C and upstream Python tests. QOM/sysbus/MemoryRegion/qdev GPIO, chardev, and CAN backends. SIL must not poke guest RAM or MMIO.
- Comments use `/* */` with `[Req:]` and `[Reference: document number; path; revision; section; printed page]` only when the page was read.
- Commits follow `.cursor/rules/git/` atomicity and the certification-style message trailer on this repo, one cohesive change at a time. Requirements documents commit before the code that implements them. Push only because `origin` exists.
- Preserve CPU vs machine vs package pin vs board net. `ppce500` is not an e200 machine.
