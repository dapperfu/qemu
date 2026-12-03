/*
 * Instruction sequences that raise interrupts, for the Book E tests.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * Each faulting instruction has a global *_pc label so the tests can
 * check SRR0. The handler in lib.c skips a faulting instruction after a
 * program or alignment interrupt, so each function returns normally.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

    .text

/* Opcode 0 is in the illegal instruction class: program interrupt, PIL */
    .globl  fault_illegal, fault_illegal_pc
fault_illegal:
fault_illegal_pc:
    .long   0x00000000
    blr

/* tw 31,0,0 traps unconditionally: program interrupt, PTR */
    .globl  fault_trap, fault_trap_pc
fault_trap:
fault_trap_pc:
    tw      31, %r0, %r0
    blr

/* sc: system call interrupt, SRR0 = the next instruction */
    .globl  do_sc, do_sc_pc
do_sc:
do_sc_pc:
    sc
    blr

/* void fault_lmw(void *p): lmw with p not word aligned */
    .globl  fault_lmw, fault_lmw_pc
fault_lmw:
    stwu    %r1, -16(%r1)
    stw     %r30, 8(%r1)
    stw     %r31, 12(%r1)
fault_lmw_pc:
    lmw     %r30, 0(%r3)
    lwz     %r30, 8(%r1)
    lwz     %r31, 12(%r1)
    addi    %r1, %r1, 16
    blr

/* void fault_stmw(void *p): stmw with p not word aligned */
    .globl  fault_stmw, fault_stmw_pc
fault_stmw:
fault_stmw_pc:
    stmw    %r30, 0(%r3)
    blr

/* void fault_dcbz(void *p): every dcbz raises alignment on e200z4 */
    .globl  fault_dcbz, fault_dcbz_pc
fault_dcbz:
fault_dcbz_pc:
    dcbz    0, %r3
    blr

/* void copy4_lmw(uint32_t *dst, const uint32_t *src): lmw/stmw of r28-r31 */
    .globl  copy4_lmw
copy4_lmw:
    stwu    %r1, -32(%r1)
    stmw    %r28, 8(%r1)
    lmw     %r28, 0(%r4)
    stmw    %r28, 0(%r3)
    lmw     %r28, 8(%r1)
    addi    %r1, %r1, 32
    blr

/*
 * void run_user_priv(void): enter problem state (MSR[PR] = 1) at
 * user_code, which runs the privileged mfmsr and then sc. The sc handler
 * resumes at user_resume_pc with user_saved_msr.
 */
    .globl  run_user_priv, user_priv_pc
run_user_priv:
    mflr    %r0
    stw     %r0, 4(%r1)
    stwu    %r1, -16(%r1)
    lis     %r4, 1f@ha
    addi    %r4, %r4, 1f@l
    lis     %r5, user_resume_pc@ha
    stw     %r4, user_resume_pc@l(%r5)
    mfmsr   %r6
    lis     %r5, user_saved_msr@ha
    stw     %r6, user_saved_msr@l(%r5)
    lis     %r4, user_code@ha
    addi    %r4, %r4, user_code@l
    mtsrr0  %r4
    ori     %r6, %r6, 0x4000        /* MSR[PR] */
    mtsrr1  %r6
    rfi
1:  addi    %r1, %r1, 16
    lwz     %r0, 4(%r1)
    mtlr    %r0
    blr

user_code:
user_priv_pc:
    mfmsr   %r3
    sc
