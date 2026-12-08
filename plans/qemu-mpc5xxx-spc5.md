# QEMU emulation of NXP MPC5xxx and ST SPC5 (e200): master plan

e200 fork only (`github.com/dapperfu/qemu`, branch `e200-vle-mpc5744p`).
Not for upstream (`docs/devel/code-provenance.rst`, `AGENTS.md`).

This is the plan of record for family-wide MPC5xxx / SPC5 work. It
supersedes [`plans/qemu-mpc5744p.md`](qemu-mpc5744p.md), which remains as
historical record of the MPC5744P-first milestones.

Companion material: LLVM e200 toolchain plans in
`/tun/projects/llvm-project/plans/` (`ppc-vle-e200.md`, `spe2pim.md`).
Manuals live in untracked `reference/` (same set as the LLVM fork).

## Decisions

- Exact CPU implementation per core; no generic e200 superset.
- Exact chip designation; no silent substitution of derivatives.
- Implement each peripheral IP revision once; compose SoCs from typed
  topology.
- Heterogeneous multicore and lockstep follow documented boot and mode
  entry; secondary cores are not auto-released.
- Phase 1 is CPU-only: no new SoC/machine until CPU acceptance tests pass.
- Existing `mpc5744p-soc` / `devkit-mpc5744p` stay; later phases absorb
  remaining MPC5744P peripheral work as reusable IP.

## Mapping from the superseded MPC5744P plan

| Old milestone | Absorbed into |
| --- | --- |
| Q0 Plan and fork | Phase 0 (done historically) |
| Q1 CPU models, Book E | Phase 1 (keep refining) |
| Q2 SoC skeleton, boot | Phase 3 (MPC5744P already present) |
| Q3 VLE | Phase 1 |
| Q4 e200z4251n3 completion | Phase 1 |
| Q5 EFPU2 / SPE 1.1 | Phase 1 |
| Q6 Clocks, modes, platform | Phase 2 |
| Q7 Interrupts, timers, GPIO | Phase 3 (partially present) |
| Q8 Communication, DMA | Phase 3 / 8 |
| Q9 Analog, motor control | Phase 3 / 8 |
| Q10 Safety, flash | Phase 3 / 8 |
| Q11 SPE2, e200z760n3 | Phase 1 |
| Q12 Tooling, LLVM | Phase 9 |
| Q14 Ethernet, FlexRay, … | Phase 8 / 9 |
| S1–S5 serial / bus round trips | Phase 9 (SIL) |

Architecture decisions D1–D14 in the old plan still inform implementation
(fork-only softmmu, three early CPU models, VLE translator, exceptions,
MPU, SoC/board split, fidelity levels, debug, generated tables, LSP, SPE
host acceleration, performance budget, serial round-trip, host bridges)
unless this file says otherwise.

## Phases

0. Repository and documentation audit (this file; baseline below).
1. CPU architecture: exact models, VLE, SPE/SPE2, EFPU/EFPU2, tests.
2. Reusable SoC infrastructure (memory, topology, clocks, reset, MC_ME).
3. Representative single-core devices (finish/generalize MPC5744P IP).
4. MPC5748G heterogeneous multicore (mandatory combined-flash test).
5. Lockstep and safety-oriented devices.
6. SPC58 multicore and HSM topology.
7. Remaining validated derivatives.
8. Complete peripheral coverage.
9. SIL, RTOS, hardware validation, documentation.

## Dependency graph

```text
Phase 1: exact e200 CPUs + VLE + SPE/EFPU
    |
    +--> Phase 2: shared automotive SoC infra (MC_ME, MC_CGM, MC_RGM, …)
            |
            +--> Phase 3: single-core SoCs (MPC5744P IP as first revisions)
            |         |
            |         +--> Phase 4: MPC5748G (2x e200z4204n3 + e200z210n3)
            |                     |
            |                     +--> Phase 5: lockstep / safety
            |                     +--> Phase 6: SPC58 + HSM
            |                     +--> Phase 7: remaining chips
            +--> Phase 8: remaining peripheral IP
                    |
                    +--> Phase 9: SIL / RTOS / HW validation
```

## Existing implementation (audit snapshot)

| Area | State |
| --- | --- |
| CPUs | `e200z4251n3`, `e200z446n3`, `e200z760n3` in `target/ppc/cpu_init.c` |
| VLE | Partial hand-written `target/ppc/translate/vle-impl.c.inc` |
| SPE / EFPU | Flags ahead of engines; Q5/Q11 not done |
| Machines | `mpc5744p-soc`, `devkit-mpc5744p`, `e200-test` |
| Peripherals | INTC (SW vector), PIT, SWT, LINFlexD, SIUL2, FlexCAN MB, ADC_1, SSCM |
| Board / SIL | `e200-board`, `e200-sil-bridge` |
| Tests | qtests under `tests/qtest/mpc5744p-*`, `devkit-*`; `tests/e200` |

## CPU support matrix

| CPU model | Manuals | Book E | VLE | SPE | SPE2 | EFPU2 | MMU/MPU | Status |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| e200z4251n3 | MPC5744PRM; AN4802 | VLE-only | yes (`vle_q1`) | no | no | EFPU scalar | MPU storage; functional TODO | Phase 1 OK |
| e200z446n3 | e200Z4.pdf / e200z4RM | yes | per-page MAS2[VLE] | SPE 1.1 (`spe_q1`) | no | EFPU (`spe_q1`) | TLB1 16 | Phase 1 OK |
| e200z760n3 | e200z760RM; AN4175 | yes | per-page MAS2[VLE] | SPE 1.1 | SPE2 flagged; decode TBD | EFPU | TLB1 64 | Phase 1 OK; SPE2 open |
| e200z4204n3 | MPC5748GRM ch. 58/62; e200z4RM | yes | per-page MAS2[VLE] | no SPE vector | no | EFPU scalar (`spe_q1`) | TLB1 16 | Phase 1 OK |
| e200z210n3 | MPC5748GRM ch. 58–59 | VLE-only | yes (`vle_q1`) | no | no | no | REAL (CRM gap) | Phase 1 OK; **no standalone z2 CRM** |
| e200z0 / z1 / z3 / z6 / other z7 | manuals in `reference/` | — | — | — | — | — | — | deferred until consuming chip |

MPC5748G application topology (MPC5748GRM Rev 7.1 ch. 58): two
`e200z4204n3` and one `e200z210n3`. AN4802 Table 1 lists Core 0 as
`e200z4204n34`; treat that as a documentation discrepancy and model the
RM names. Do not invent a silent alias.

## Peripheral IP reuse map (seed)

| IP | First model in tree | Type name | Later consumers |
| --- | --- | --- | --- |
| INTC (SW vector) | MPC5744P | `mpc5744p-intc` | MPC57xx / SPC57/58 as revised |
| PIT | MPC5744P | `mpc5744p-pit` | shared where identical |
| SWT | MPC5744P | `mpc5744p-swt` | shared |
| LINFlexD | MPC5744P | `mpc5744p-linflexd` | shared |
| SIUL2 | MPC57xx base + 5744P/5748G types | `mpc57xx-siul2` | MPC5748G already typed |
| FlexCAN | MPC5744P | `mpc5744p-flexcan` | CAN-FD revisions later |
| SAR ADC | MPC5744P ADC_1 | `mpc5744p-adc` | other instances/revisions |
| SSCM | MPC5744P | `mpc5744p-sscm` | boot variants |

Unimplemented on MPC5744P (still stubs or absent): MC_ME, MC_CGM, PLLDIG,
MC_RGM, eDMA, DSPI, STM, eTimer, FlexPWM, FCCU, flash programming, ENET,
FlexRay, etc. Those land as reusable devices in Phases 2–8.

## Chip inventory

Status values: `NOT STARTED`, `BLOCKED BY DOCUMENTATION`, `IN TREE`
(partial SoC), `PHASE 1+`. Machine names are provisional until Phase 3+.

### NXP / Freescale MPC5xxx

| Designation | Cores (from available docs) | Reference in tree | Status |
| --- | --- | --- | --- |
| MPC5534 | TBD | **missing** | BLOCKED BY DOCUMENTATION |
| MPC5553 | e200z6 (DS/RM) | `MPC5553_MPC5554_RM.pdf`, `MPC5553.pdf` | NOT STARTED |
| MPC5554 | e200z6 | same RM, `MPC5554.pdf` | NOT STARTED |
| MPC5565 | e200z6 | `MPC5565.pdf` DS only | BLOCKED BY DOCUMENTATION (need RM) |
| MPC5566 | e200z6 | `MPC5566RM.pdf`, DS | NOT STARTED |
| MPC5604P | TBD | **missing** NXP RM | BLOCKED BY DOCUMENTATION |
| MPC5607B | e200z0 | `MPC5607BRM.pdf`, DS | NOT STARTED |
| MPC5644A | e200z4 | `MPC5644ARM.pdf`, DS | NOT STARTED |
| MPC5674F | e200z7 (`e200z760n3`) | DS + ANs; **no chip RM** | BLOCKED BY DOCUMENTATION |
| MPC5676R | TBD | AN3971 only | BLOCKED BY DOCUMENTATION |
| MPC5744P | e200z4251n3 (cut 2) | `MPC5744PRM-cankao.pdf` / 6.1 | IN TREE (`mpc5744p-soc`, `devkit-mpc5744p`) |
| MPC5746C | TBD | **missing** | BLOCKED BY DOCUMENTATION |
| MPC5748G | 2× e200z4204n3 + e200z210n3 | `MPC5748GRM_Rev7.1.pdf`, DS, DEVKIT | NOT STARTED (Phase 4) |
| MPC5777C | see `MPC5777CRM_Rev8.pdf` | RM + DS + errata | NOT STARTED (canonical for “MPC5777”) |
| MPC5777M | see DS | `MPC5777M.pdf` DS only | BLOCKED BY DOCUMENTATION |

Do not silently select MPC5777C when a user asks for MPC5777M.

### ST SPC56 (selected mapping via ST RMs)

| Designation | ST RM (in tree) | Status |
| --- | --- | --- |
| SPC560D30 / D40 | RM0045 | NOT STARTED |
| SPC560B40 / B50 / C40 / C50 | RM0017; DS `SPC560B50.pdf` | NOT STARTED |
| SPC560B54 / B60 / B64 | RM0037 | NOT STARTED |
| SPC560P34 / P40 | RM0046 | NOT STARTED |
| SPC560P44 / P50 | RM0022 | NOT STARTED |
| SPC560P54 / P60, SPC56AP54 / AP60 | RM0083; DS `SPC56AP54L3.pdf` | NOT STARTED |
| SPC563M60 / M64 | RM0015 | NOT STARTED |
| SPC564A70 | RM0068; DS | NOT STARTED |
| SPC564A80 | RM0029; DS | NOT STARTED |
| SPC564Bxx / SPC56ECxx | RM0070; DS `SPC564B.pdf` | NOT STARTED |
| SPC56EL54 / EL60 / EL70 | RM0032; DS `SPC56EL60.pdf` | NOT STARTED |
| SPC564L / SPC56EL lockstep lines | RM0032 family | Phase 5 |

Book E programmer material: RM0004. SPE APU: PM0045. VLE PIM: UM0438.

### ST SPC57

| Designation | ST RM | Status |
| --- | --- | --- |
| SPC570S40 / S50 | RM0349 | NOT STARTED |
| SPC572L60 / L64 | RM0400 | NOT STARTED |
| SPC574S60 / S64 | RM0387 | NOT STARTED |
| SPC574K72 | RM0408; GTM RM0361 | NOT STARTED |
| SPC57EM80 | TBD against RMs on hand | validate before implement |

### ST SPC58

| Line / examples | ST RM | Status |
| --- | --- | --- |
| 2B (SPC582B…) | RM0403 | NOT STARTED |
| 4B (SPC584B…) | RM0449 | NOT STARTED |
| C (SPC584C…) | RM0407 | NOT STARTED |
| E/G (SPC58EG…, SPC58EE…) | RM0391 | NOT STARTED |
| N (SPC58xNx) | RM0421 | NOT STARTED |
| H (SPC58NH92, EH…) | RM0452, DS12304 | NOT STARTED |

Validate each marketing designation against the covering RM before adding
a machine; package-only suffixes share silicon with documented parents.

## Missing-document register

| Item | Required document | Why insufficient | Affected functionality | URL hint |
| --- | --- | --- | --- | --- |
| MPC5534 | MPC5534 Reference Manual (+ DS) | Absent from `reference/` | Entire SoC | NXP / legacy Freescale doc store |
| MPC5604P | MPC5604P Reference Manual | Absent; ST chassis RMs are not the NXP part | Entire SoC | NXP |
| MPC5565 | MPC5565 Microcontroller Reference Manual | DS only (`MPC5565.pdf`) | Registers, memory map, peripherals | NXP (DS cover cites the RM) |
| MPC5674F | MPC5674F Reference Manual | DS + app notes only | Peripherals, boot, clocks beyond core | NXP |
| MPC5676R | MPC5676R RM and/or DS | Only AN3971 | Entire SoC | NXP |
| MPC5746C | MPC5746C RM (+ DS) | Absent | Sister part to 5748G; cross-checks | NXP |
| MPC5777M | MPC5777M Reference Manual | DS only | Must not use 5777C RM as substitute | NXP |
| e200z2 CRM | e200z210 / e200z2 Core Reference Manual | No standalone CRM; only MPC5748GRM ch. 58–59 | Full z210n3 SPR/exception/debug fidelity | NXP (device RM used until obtained) |

Do not fabricate memory maps, reset values, or topologies for blocked
items. Continue independent documented work; keep this register updated.

## Phase 1 Definition of Done

- Exact CPU types for active models; capabilities from manuals only.
- VLE complete enough for positive/negative tests; illegal encodings
  raise the architectural exception (incl. ESR[VLEMI] where required).
- SPE 1.1 / SPE2 / EFPU2 engines with tests; host fast paths gated on
  equivalence.
- `e200-test` + `tests/e200` pass on those models.
- `check-qtest-ppc` no worse than Phase 0 baseline.
- CPU matrix above updated.
- **No** new `-M mpc5748g` / SPC machines in Phase 1.

## Status

| Item | State |
| --- | --- |
| Phase 0 master plan + inventory | done (2026-12-08) |
| Phase 0 baseline `check-qtest-ppc` / `tests/e200` | recorded 2026-12-08 (see below) |
| Phase 1 VLE | done 2026-12-08: ESR[VLEMI], se_illegal/se_dnh/e_dnh, per-page MAS2[VLE], `vle_q1` |
| Phase 1 SPE / EFPU | done 2026-12-08 for SPE 1.1 + EFPU scalar (`spe_q1`); SPE2 decode still open; host SIMD fast paths remain off |
| Phase 1 `e200z4204n3` / `e200z210n3` | done 2026-12-08 |
| Phase 1 acceptance | done 2026-12-08: `tests/e200 check` all PASS |
| Phase 2+ | not started |

### Phase 0 baseline (2026-12-08, `build-e200`)

- Host: same tree tip as plan creation; `ppc-softmmu` in `build-e200`.
- `make check-qtest-ppc`: **25 OK, 1 FAIL, 2 skipped**.
  - FAIL: `netdev-socket` — multicast add failed
    (`can't add socket to multicast group … No such device`); host
    network namespace limitation, not an e200 regression.
  - Skips: unchanged from historical Q0 pattern for this build.
  - All `mpc5744p-*` and `devkit-mpc5744p*` qtests passed.
- `make -C tests/e200 check`
  (`LLVM_TOOLCHAIN_DIR=/tun/projects/llvm-project/build-e200`), Phase 0:
  **PASS** `booke_q1` on `e200z446n3` and `e200z760n3`.
- Phase 1 acceptance (same command after CPU/VLE/SPE work):
  **PASS** `booke_q1` on z446n3 / z760n3 / z4204n3;
  **PASS** `spe_q1` on z446n3 / z760n3 / z4204n3;
  **PASS** `vle_q1` on z4251n3 / z210n3.

## Open items

- Obtain e200z2 CRM for full `e200z210n3` fidelity.
- Resolve AN4802 `e200z4204n34` vs MPC5748GRM `e200z4204n3` with silicon
  or errata if available; until then follow the chip RM.
- Probe or document PVR/SVR/MIDR values that manuals leave as pin/option
  fields (do not invent).
- SPE2 encodings: probe TSV lives under the LLVM fork (e.g.
  `plans/spe2-encodings.tsv` in worktrees); not yet wired into the
  translator. Semantics still cite SPE2PIM. Host SIMD / FPU fast paths
  stay disabled until equivalence tests land.
- Opcode 31 VLE allow-list tightening and the VLE disassembler.
- Functional MPU for `e200z4251n3`.
