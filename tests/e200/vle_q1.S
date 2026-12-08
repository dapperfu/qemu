/*
 * VLE smoke test for e200-test (plans/qemu-mpc5xxx-spc5.md Phase 1).
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * Build with -mcpu=e200z4251n3 -mvle. se_* register fields only address
 * r0-r7 and r24-r31 (VLEPEM). ESR checks cite e200z4RM Table 2-6.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define SPR_IVPR    63
#define SPR_SRR0    26
#define SPR_ESR     62
#define TEST_CTL    0xF0001000

    .section .text.start, "ax"
    .globl _start
    .align 2
_start:
    e_lis   %r1, __stack_top@ha
    e_add16i %r1, %r1, __stack_top@l

    e_lis   %r3, __vectors@h
    mtspr   SPR_IVPR, %r3

    se_li   %r31, 0

    /* se_mr / se_add / se_cmpli */
    se_li   %r3, 2
    se_li   %r4, 5
    se_mr   %r5, %r3
    se_add  %r5, %r4
    se_cmpli %r5, 7
    se_beq  1f
    se_addi %r31, 1
1:
    /* e_add16i of a small SCI-friendly constant */
    e_lis   %r6, 0
    e_add16i %r6, %r6, 100
    e_cmpi  %cr0, %r6, 100
    se_beq  2f
    se_addi %r31, 1
2:
    /* se_illegal → program interrupt */
    e_lis   %r7, got_illegal@ha
    e_add16i %r7, %r7, got_illegal@l
    se_li   %r0, 0
    e_stw   %r0, 0(%r7)
    se_illegal
    se_addi %r31, 1
after_illegal:
    e_lis   %r7, got_illegal@ha
    e_add16i %r7, %r7, got_illegal@l
    e_lwz   %r0, 0(%r7)
    se_cmpli %r0, 1
    se_beq  3f
    se_addi %r31, 1
3:
    e_lis   %r3, TEST_CTL@h
    e_add16i %r3, %r3, TEST_CTL@l
    e_stw   %r31, 0(%r3)
hang:
    se_b    hang

    .section .bss
    .align 2
got_illegal:
    .long   0

    .section .vectors, "ax"
    .align 8
    /* program interrupt at IVPR+0x60 (MPC5744PRM 15.8.5) */
    .space  0x60
prog_vec:
    e_lis   %r3, got_illegal@ha
    e_add16i %r3, %r3, got_illegal@l
    se_li   %r4, 1
    e_stw   %r4, 0(%r3)
    mfspr   %r3, SPR_ESR
    /* ESR_PIL = 0x08000000 */
    e_lis   %r4, 0x0800
    se_and  %r4, %r3
    e_cmpi  %cr0, %r4, 0
    se_beq  bad_esr
    /* ESR_VLEMI = 0x00000020 */
    e_andi. %r0, %r3, 0x0020
    se_beq  bad_esr
    e_lis   %r4, after_illegal@ha
    e_add16i %r4, %r4, after_illegal@l
    mtspr   SPR_SRR0, %r4
    se_rfi
bad_esr:
    e_lis   %r3, TEST_CTL@h
    e_add16i %r3, %r3, TEST_CTL@l
    se_li   %r4, 99
    e_stw   %r4, 0(%r3)
    se_b    bad_esr
