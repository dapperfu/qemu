# Discrepancy register

| ID | Item | Impact | State |
|---|---|---|---|
| DR-001 | `e200z4d` is a `ProcessorModel` in `PPCProcessors.td` and is missing from `PPCTargetParser.def` at LLVM `1973dfbaab79`. | CPU-105 stays in scope from the processor definition and the capability matrix. Parser-only inventories are incomplete. | Open. Blocks any claim that the parser and processor tables agree. Does not remove the CPU requirement. |
| DR-002 | QEMU submodule was `e565035d`; LLVM gitlink is `f560858088f8`. | Resolved by moving the QEMU submodule to the LLVM gitlink. Tree delta is deletion of `README.md`. | Closed in `feb03b9633`. |
| DR-003 | SPC58NH92 matrix row says one programmable core plus `e200z4246`. Parser comments cite a wider core set and LSP. | Machine MCU-111 cannot be marked verified. | Open. Blocks SPC58NH92 topology verification. |
| DR-004 | S32R274 and S32R372 PDFs in this corpus are large PDF files. LLVM comments describe a truncated S32R274 download and no architecture PDF for `s32r372`. | Files are readable as PDFs. Contents have not been audited page by page in this gate. | Open. Blocks MCU-121 and MCU-122 verification. |
| DR-005 | `SPC570S50E1` is not in the pinned LLVM CPU inventory. RM0349 for SPC570Sx is present. | No machine ID allocated. | Open audit. Does not block other machines. |
| DR-006 | Reference index records file hashes and PDF versus non-PDF. It does not record manufacturer revision, printed page maps, or register reset values. | No reset value or encoding may be implemented from this index alone. | Open. Blocks per-instruction and per-register verification claims. |
| DR-007 | e200 CPU models use emulator PVR discriminators in the 0xE20001xx range. | These values are not silicon PVRs. | Open until each core manual PVR is recorded. |
| DR-008 | The VLEPEM mnemonic rows in docs/devel/e200/isa-census.tsv are decoded, or they are opcode 4/31 forms delegated to the Book E decoder. SPE2, EFPU2, and LSP rows in that census are not decoded. Classic+VLE cores select VLE when MSR[IR] is set and the Book E TLB attribute copied from MAS2[VLE] matches the instruction page. | CPU rows stay Not started for verification. | Open. |
