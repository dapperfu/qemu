/*
 * Boot header, startup and interrupt vectors for Book E boot tests on the
 * devkit-mpc5744p machine (e200z446n3 or e200z760n3).
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * Boot header at 0x00FA0000 (MPC5744PRM 56.4.5): the RCHW word with
 * BOOT_ID 0x5A and the VLE flag clear, because this is Book E code, then
 * the start address. The SSCM search finds it and starts at _start.
 *
 * _start disables SWT_0 first: it runs from reset and resets the chip
 * after its time-out (MPC5744PRM ch. 43). The unlock keys and the SWT_CR
 * value are those of the DEVKIT startup. Then it sets the stack, IVPR
 * and IVOR0-15/32-34, copies .data from flash to SRAM, clears .bss,
 * calls main() and writes its return value to the test device, which
 * ends QEMU with that exit status (-M devkit-mpc5744p,test-device=on).
 *
 * The machine maps flash, SRAM, DMEM and both peripheral windows in TLB1
 * before the first instruction (boot-tlb-map=on, the default), so the
 * startup writes no TLB entries.
 *
 * Every interrupt is unexpected here: each vector stub ends QEMU with
 * exit status 0x40 + its IVOR number.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define SPR_IVPR    63
#define SPR_IVOR0   400
#define SPR_IVOR32  528

#define RCHW_BOOK_E 0x005A0000      /* BOOT_ID 0x5A, VLE flag clear */

#define SWT_0       0xFC050000      /* MPC5744PRM Table 5-1 */
#define SWT_CR      0x00
#define SWT_SR      0x10
#define SWT_KEY1    0xC520          /* soft-lock clear keys (ch. 43) */
#define SWT_KEY2    0xD928
#define SWT_CR_OFF  0xFF00010A      /* WEN = 0 */

#define TESTDEV     0xFFF70000      /* e200-testdev, test-device=on */
#define EXC_EXIT    0x40

    .section .rchw, "a"
    .long   RCHW_BOOK_E
    .long   _start

    .section .text.start, "ax"
    .globl _start
_start:
    /* SWT_0: unlock, then disable (word accesses only) */
    lis     %r3, SWT_0@h
    ori     %r3, %r3, SWT_0@l
    li      %r4, 0                  /* li would sign-extend the keys */
    ori     %r4, %r4, SWT_KEY1
    stw     %r4, SWT_SR(%r3)
    li      %r4, 0
    ori     %r4, %r4, SWT_KEY2
    stw     %r4, SWT_SR(%r3)
    lis     %r4, SWT_CR_OFF@h
    ori     %r4, %r4, SWT_CR_OFF@l
    stw     %r4, SWT_CR(%r3)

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

    /* Copy .data from its load address in flash to SRAM */
    lis     %r3, __data_start@ha
    addi    %r3, %r3, __data_start@l
    lis     %r4, __data_end@ha
    addi    %r4, %r4, __data_end@l
    lis     %r5, __data_load@ha
    addi    %r5, %r5, __data_load@l
1:  cmplw   %r3, %r4
    bge     2f
    lwz     %r0, 0(%r5)
    stw     %r0, 0(%r3)
    addi    %r3, %r3, 4
    addi    %r5, %r5, 4
    b       1b
2:
    /* Clear .bss */
    lis     %r3, __bss_start@ha
    addi    %r3, %r3, __bss_start@l
    lis     %r4, __bss_end@ha
    addi    %r4, %r4, __bss_end@l
    li      %r0, 0
3:  cmplw   %r3, %r4
    bge     4f
    stw     %r0, 0(%r3)
    addi    %r3, %r3, 4
    b       3b
4:
    bl      main

    /* Exit QEMU with main's return value */
    lis     %r4, TESTDEV@h
    ori     %r4, %r4, TESTDEV@l
    stw     %r3, 0(%r4)
5:  b       5b

    .section .vectors, "ax"
    /* Stubs for IVOR0-15 at offsets 0x000-0x0F0, IVOR32-34 at 0x100-0x120 */
    .irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 32, 33, 34
    li      %r3, EXC_EXIT + \n
    b       unexpected_interrupt
    nop
    nop
    .endr

unexpected_interrupt:
    lis     %r4, TESTDEV@h
    ori     %r4, %r4, TESTDEV@l
    stw     %r3, 0(%r4)
6:  b       6b
