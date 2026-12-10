# LLVM alias and scope audit

Pinned LLVM: `dapperfu/llvm-powerpc-e200-eabi` branch `powerpc-unknown-eabi` at `1973dfbaab790b0476a3e824a75d9956658a4e18`.

Sources inspected at that commit: `llvm/lib/Target/PowerPC/PPCProcessors.td`, `llvm/lib/TargetParser/PPCTargetParser.cpp`, `llvm/include/llvm/TargetParser/PPCTargetParser.def`, `plans/e200-capability-matrix.md`.

No local LLVM checkout was present. The files were read from that immutable commit. This audit does not claim the manuals were page-checked.

## Processor models in PPCProcessors.td

All 20 Table 1 spellings have a `ProcessorModel`: `e200z0`, `e200z0h`, `e200z1`, `e200z3`, `e200z4d`, `e200z446n3`, `e200z448n3`, `e200z4251n3`, `e200z425n3`, `e200z425Bn3`, `e200z4256n3`, `e200z4204n3`, `e200z4201n3`, `e200z210n3`, `e200z6`, `e200z6vle`, `e200z759n3`, `e200z760`, `e200z710n3`, `e200z7260n3`.

## Parser rows in PPCTargetParser.def

Nineteen `PPC_CPU` rows match Table 1. `e200z4d` is absent from `PPCTargetParser.def` even though `PPCProcessors.td` defines it. See discrepancy DR-001. No extra programmable `PPC_CPU` name was found beyond Table 1, so no new CPU requirement is allocated.

## Audit dispositions

| ID | Disposition at this pin |
|---|---|
| QEMU-SRS-AUD-001 | `SPC570S50E1` does not appear in the inspected processor or parser sources. `e200_references/chips/SPC570Sx Reference Manual [RM0349].pdf` is a real PDF. No machine requirement is added. |
| QEMU-SRS-AUD-002 | Checkers named in LLVM comments: `e200z424` (MPC5744P, MPC5743R), `e200z4246` (SPC58NH92), `e200z709` (MPC5777M), `e200z419` (S32R274, rejected as `-mcpu`). Not application CPU targets. |
| QEMU-SRS-AUD-003 | `e200z720n3` and `e200z719` remain out of scope in the capability matrix. |
| QEMU-SRS-AUD-004 | Capability matrix rejects ambiguous `e200z4`, `e200z7`, `e200z759`, and `mpc5777`. |
| QEMU-SRS-AUD-005 | Capability matrix rejects `mpc5748g`, `mpc5746c`, `mpc5777m` as single-ISA compiler CPUs. `s32r274` is rejected as a multi-CPU compiler selector. These remain QEMU machine identities after topology verification. |
| QEMU-SRS-AUD-006 | Matrix calls SPC58NH92 a lockstep pair with one programmable core `e200z4256n3` and checker `e200z4246`. Parser comments also cite multiple main cores and LSP in RM0452 and DS12304. Topology is not closed. |
| QEMU-SRS-AUD-007 | `S32R274RM.pdf` (23901217 bytes) and `S32R372RM.pdf` (18749717 bytes) are PDFs, not Git LFS pointers. LLVM comments still say the S32R274 manual used for the driver text was truncated and that no architecture PDF defines `s32r372`. Page-level topology is not verified here. Both stay mandatory and blocked for verification. |

## Known LLVM self-reported gaps

The capability matrix, not this QEMU tree, records these as LLVM partial items: `e200z1`, `e200z3`, `e200z4d`, `e200z446n3`, and `e200z6vle` omit `FeatureVLE` in the model; `e200z4256n3` LSP is not marked the same way as `e200z425n3`. QEMU must not copy those feature bits as hardware facts.
