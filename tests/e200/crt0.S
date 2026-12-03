/*
 * Startup and interrupt vectors for Book E tests on the e200-test machine.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * _start sets the stack, IVPR and IVOR0-15/32-34, clears .bss, calls
 * main() and writes its return value to the test control device, which
 * ends QEMU with that exit status.
 *
 * Every vector is a 16-byte stub (IVORs must be multiples of 16,
 * e200z4RM 1.3.3) that pushes a frame, puts its IVOR number in r3 and
 * jumps to a common handler. The common handler saves the volatile
 * registers, calls e200_exception(ivor) in C and returns with rfi.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define SPR_IVPR    63
#define SPR_IVOR0   400
#define SPR_IVOR32  528
#define FRAME       80
#define TEST_CTL    0xF0001000

    .section .text.start, "ax"
    .globl _start
_start:
    lis     %r1, __stack_top@ha
    addi    %r1, %r1, __stack_top@l
    li      %r0, 0
    stwu    %r0, -16(%r1)

    lis     %r3, __vectors@h
    mtspr   SPR_IVPR, %r3

    .irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    li      %r3, \n * 16
    mtspr   SPR_IVOR0 + \n, %r3
    .endr
    .irp n, 0, 1, 2
    li      %r3, (16 + \n) * 16
    mtspr   SPR_IVOR32 + \n, %r3
    .endr
    isync

    /* Clear .bss */
    lis     %r3, __bss_start@ha
    addi    %r3, %r3, __bss_start@l
    lis     %r4, __bss_end@ha
    addi    %r4, %r4, __bss_end@l
    li      %r0, 0
1:  cmplw   %r3, %r4
    bge     2f
    stw     %r0, 0(%r3)
    addi    %r3, %r3, 4
    b       1b
2:
    bl      main

    /* Exit QEMU with main's return value */
    lis     %r4, TEST_CTL@h
    ori     %r4, %r4, TEST_CTL@l
    stw     %r3, 0(%r4)
3:  b       3b

    .section .vectors, "ax"
    /* Stubs for IVOR0-15 at offsets 0x000-0x0F0, IVOR32-34 at 0x100-0x120 */
    .irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 32, 33, 34
    stwu    %r1, -FRAME(%r1)
    stw     %r3, 8(%r1)
    li      %r3, \n
    b       common_handler
    .endr

common_handler:
    stw     %r0, 12(%r1)
    stw     %r4, 16(%r1)
    stw     %r5, 20(%r1)
    stw     %r6, 24(%r1)
    stw     %r7, 28(%r1)
    stw     %r8, 32(%r1)
    stw     %r9, 36(%r1)
    stw     %r10, 40(%r1)
    stw     %r11, 44(%r1)
    stw     %r12, 48(%r1)
    mflr    %r0
    stw     %r0, 52(%r1)
    mfctr   %r0
    stw     %r0, 56(%r1)
    mfxer   %r0
    stw     %r0, 60(%r1)
    mfcr    %r0
    stw     %r0, 64(%r1)

    bl      e200_exception

    lwz     %r0, 64(%r1)
    mtcr    %r0
    lwz     %r0, 60(%r1)
    mtxer   %r0
    lwz     %r0, 56(%r1)
    mtctr   %r0
    lwz     %r0, 52(%r1)
    mtlr    %r0
    lwz     %r12, 48(%r1)
    lwz     %r11, 44(%r1)
    lwz     %r10, 40(%r1)
    lwz     %r9, 36(%r1)
    lwz     %r8, 32(%r1)
    lwz     %r7, 28(%r1)
    lwz     %r6, 24(%r1)
    lwz     %r5, 20(%r1)
    lwz     %r4, 16(%r1)
    lwz     %r0, 12(%r1)
    lwz     %r3, 8(%r1)
    addi    %r1, %r1, FRAME
    rfi
