/*
 * Boot header, startup and interrupt vectors for the firmware tests on
 * the devkit-mpc5744p machine.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * The file builds twice: as Book E code for e200z446n3 and e200z760n3,
 * and with -mvle (__VLE__) as VLE code for the e200z4251n3, the core of
 * the MPC5744P. The macros below pick the instruction of each set; the
 * VLE assembler refuses a Book E instruction, so nothing slips through.
 *
 * Boot header at 0x00FA0000 (MPC5744PRM 56.4.5): the RCHW word with
 * BOOT_ID 0x5A and the VLE flag (bit 7) set for the VLE build, then the
 * start address. The SSCM search finds it and starts at _start.
 *
 * _start disables SWT_0 first: it runs from reset and resets the chip
 * after its time-out (MPC5744PRM ch. 43). The unlock keys and the SWT_CR
 * value are those of the DEVKIT startup. Then it sets the stack, IVPR
 * (and the IVORs on the Book E cores), copies .data from flash to SRAM,
 * clears .bss, sets up the INTC for software vector mode, calls main()
 * and writes its return value to the test device, which ends QEMU with
 * that exit status (-M devkit-mpc5744p,test-device=on).
 *
 * The machine maps flash, SRAM, DMEM and both peripheral windows in TLB1
 * before the first instruction on the MMU cores (boot-tlb-map=on, the
 * default), so the startup writes no TLB entries.
 *
 * Interrupts. The vector table has a 16-byte slot for each interrupt at
 * the fixed offsets of the e200z4251n3, which has no IVORs (MPC5744PRM
 * 15.8.5.1-15.8.5.12: critical input 0x00 to EFP round 0xB0); on the IVOR
 * cores (e200z4RM 5.6) the startup points each IVOR at the slot of the
 * same interrupt, and the interrupts the e200z4251n3 does not have get
 * the slots from 12 up (devkit.h lists them).
 *
 *   - Critical input, machine check, debug and watchdog save their state
 *     in CSRR0/1, MCSRR0/1 or DSRR0/1: their slots end QEMU with exit
 *     status 0x40 + the slot.
 *   - Every other slot saves the volatile registers, SRR0 and SRR1 on the
 *     stack and calls __exc_handlers[slot](slot, frame); with no handler
 *     QEMU ends with exit status 0x40 + the slot. The handler returns
 *     through rfi, with whatever it left in the frame.
 *   - The external input (slot 4) is the INTC in software vector mode
 *     (MPC5744PRM 21.7.2.1): reading INTC_IACKR0 acknowledges the request
 *     and gives the address of its entry in __intc_vectors, which is
 *     called; then mbar, so that the ISR's store that clears its flag is
 *     done, and a write of INTC_EOIR0 restores the priority. An empty
 *     entry ends QEMU with exit status 0x44. MSR[EE] stays clear in the
 *     ISR: interrupts do not nest.
 *
 * The startup leaves INTC_CPR0 at 0 and MSR[EE] clear: a test enables
 * the sources it wants (intc_install) and then MSR[EE].
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#define SPR_SRR0    26
#define SPR_SRR1    27
#define SPR_IVPR    63
#define SPR_IVOR0   400
#define SPR_IVOR32  528

#define SWT_0       0xFC050000      /* MPC5744PRM Table 5-1 */
#define SWT_CR      0x00
#define SWT_SR      0x10
#define SWT_KEY1    0xC520          /* soft-lock clear keys (ch. 43) */
#define SWT_KEY2    0xD928
#define SWT_CR_OFF  0xFF00010A      /* WEN = 0 */

#define INTC        0xFC040000      /* MPC5744PRM Table 5-1, 21.5 */
#define INTC_CPR0   0x10
#define INTC_IACKR0 0x20
#define INTC_EOIR0  0x30

#define TESTDEV     0xFFF70000      /* e200-testdev, test-device=on */
#define EXC_EXIT    0x40

#define SLOT_EXTERNAL   4
#define NUM_SLOTS       20

/* The stack frame of an interrupt, struct exc_frame in devkit.h */
#define F_R0        8
#define F_R(n)      (12 + 4 * ((n) - 3))
#define F_CR        52
#define F_LR        56
#define F_CTR       60
#define F_XER       64
#define F_SRR0      68
#define F_SRR1      72
#define F_SLOT      76
#define FRAME       80

#ifdef __VLE__
/* RCHW (56.4.5.2): BOOT_ID 0x5A, VLE flag set */
#define RCHW        0x015A0000
#define LI          e_li
#define LIS         e_lis
#define ADDI        e_add16i
#define LWZ         e_lwz
#define STW         e_stw
#define STWU        e_stwu
#define SLWI        e_slwi
#define CMPLWI      e_cmpl16i
#define CMPWI       e_cmp16i
#define B           e_b
#define BL          e_bl
#define BEQ         e_beq
#define BNE         e_bne
#define BGE         e_bge
#define BCTRL       se_bctrl
#define RFI         se_rfi
#define ISYNC       se_isync
/* e_or2i: rD |= UI, so the source is the destination */
.macro OR_IMM rd, rs, ui
    e_or2i  \rd, \ui
.endm
#else
#define RCHW        0x005A0000      /* BOOT_ID 0x5A, VLE flag clear */
#define LI          li
#define LIS         lis
#define ADDI        addi
#define LWZ         lwz
#define STW         stw
#define STWU        stwu
#define SLWI        slwi
#define CMPLWI      cmplwi
#define CMPWI       cmpwi
#define B           b
#define BL          bl
#define BEQ         beq
#define BNE         bne
#define BGE         bge
#define BCTRL       bctrl
#define RFI         rfi
#define ISYNC       isync
.macro OR_IMM rd, rs, ui
    ori     \rd, \rs, \ui
.endm
#endif

#ifndef __VLE__
.macro SET_IVOR spr, slot
    LI      %r3, (\slot) * 16
    mtspr   \spr, %r3
.endm
#endif

/* rd = 32-bit constant */
.macro LI32 rd, val
    LIS     \rd, (\val)@h
    OR_IMM  \rd, \rd, (\val)@l
.endm

/* rd = address of sym */
.macro LOAD_ADDR rd, sym
    LIS     \rd, \sym@ha
    ADDI    \rd, \rd, \sym@l
.endm

    .section .rchw, "a"
    .long   RCHW
    .long   _start

    .section .text.start, "ax"
    .globl _start
    .balign 4
_start:
    /* SWT_0: unlock, then disable (word accesses only) */
    LI32    %r3, SWT_0
    LI32    %r4, SWT_KEY1               /* li would sign-extend it */
    STW     %r4, SWT_SR(%r3)
    LI32    %r4, SWT_KEY2
    STW     %r4, SWT_SR(%r3)
    LI32    %r4, SWT_CR_OFF
    STW     %r4, SWT_CR(%r3)

    LOAD_ADDR %r1, __stack_top
    LI      %r0, 0
    STWU    %r0, -16(%r1)

    /* IVPR holds bits 0:15 of the table (e200z4RM 5.5; 0:23 on the
     * e200z4251n3, MPC5744PRM 15.8.4) */
    LIS     %r3, __vectors@h
    mtspr   SPR_IVPR, %r3
#ifndef __VLE__
    /* IVORn = slot * 16 (e200z4RM 5.6, Table 5-8) */
    SET_IVOR SPR_IVOR0 + 0, 0
    SET_IVOR SPR_IVOR0 + 1, 1
    SET_IVOR SPR_IVOR0 + 2, 2
    SET_IVOR SPR_IVOR0 + 3, 3
    SET_IVOR SPR_IVOR0 + 4, 4
    SET_IVOR SPR_IVOR0 + 5, 5
    SET_IVOR SPR_IVOR0 + 6, 6
    SET_IVOR SPR_IVOR0 + 7, 12      /* floating-point unavailable */
    SET_IVOR SPR_IVOR0 + 8, 8
    SET_IVOR SPR_IVOR0 + 9, 13      /* auxiliary processor unavailable */
    SET_IVOR SPR_IVOR0 + 10, 14     /* decrementer */
    SET_IVOR SPR_IVOR0 + 11, 15     /* fixed-interval timer */
    SET_IVOR SPR_IVOR0 + 12, 16     /* watchdog */
    SET_IVOR SPR_IVOR0 + 13, 17     /* data TLB error */
    SET_IVOR SPR_IVOR0 + 14, 18     /* instruction TLB error */
    SET_IVOR SPR_IVOR0 + 15, 9      /* debug */
    SET_IVOR SPR_IVOR32 + 0, 19     /* SPE unavailable */
    SET_IVOR SPR_IVOR32 + 1, 10     /* EFP data */
    SET_IVOR SPR_IVOR32 + 2, 11     /* EFP round */
#endif
    ISYNC

    /* Copy .data from its load address in flash to SRAM */
    LOAD_ADDR %r3, __data_start
    LOAD_ADDR %r4, __data_end
    LOAD_ADDR %r5, __data_load
1:  cmplw   %r3, %r4
    BGE     2f
    LWZ     %r0, 0(%r5)
    STW     %r0, 0(%r3)
    ADDI    %r3, %r3, 4
    ADDI    %r5, %r5, 4
    B       1b
2:
    /* Clear .bss */
    LOAD_ADDR %r3, __bss_start
    LOAD_ADDR %r4, __bss_end
    LI      %r0, 0
3:  cmplw   %r3, %r4
    BGE     4f
    STW     %r0, 0(%r3)
    ADDI    %r3, %r3, 4
    B       3b
4:
    /*
     * INTC in software vector mode (BCR[HVEN0] = 0 from reset): VTBA in
     * INTC_IACKR0 (21.5.3), then INTC_CPR0 from 15 down to 0 (21.5.2)
     * so that every source with a priority above 0 can interrupt.
     */
    LI32    %r3, INTC
    LOAD_ADDR %r4, __intc_vectors
    STW     %r4, INTC_IACKR0(%r3)
    LI      %r4, 0
    STW     %r4, INTC_CPR0(%r3)

    BL      main

    /* Exit QEMU with main's return value */
    LI32    %r4, TESTDEV
    STW     %r3, 0(%r4)
5:  B       5b

/*
 * A slot: 16 bytes, 4 instructions in either set. A fatal one loads its
 * exit status and branches; any other opens the frame, keeps r3 and
 * passes the slot number in it.
 */
.macro FATAL_SLOT n
    .balign 16
    LI      %r3, EXC_EXIT + \n
    B       unexpected_interrupt
.endm
.macro SLOT n
    .balign 16
    STWU    %r1, -FRAME(%r1)
    STW     %r3, F_R(3)(%r1)
    LI      %r3, \n
    B       exc_common
.endm

    .section .vectors, "ax"
    FATAL_SLOT 0                    /* 0x00 critical input */
    FATAL_SLOT 1                    /* 0x10 machine check */
    SLOT    2                       /* 0x20 data storage */
    SLOT    3                       /* 0x30 instruction storage */
    SLOT    4                       /* 0x40 external input (INTC) */
    SLOT    5                       /* 0x50 alignment */
    SLOT    6                       /* 0x60 program */
    SLOT    7                       /* 0x70 performance monitor */
    SLOT    8                       /* 0x80 system call */
    FATAL_SLOT 9                    /* 0x90 debug */
    SLOT    10                      /* 0xA0 EFP data */
    SLOT    11                      /* 0xB0 EFP round */
    SLOT    12                      /* IVOR cores only, from here */
    SLOT    13
    SLOT    14
    SLOT    15
    FATAL_SLOT 16
    SLOT    17
    SLOT    18
    SLOT    19

exc_common:
    STW     %r0, F_R0(%r1)
    .irp n, 4, 5, 6, 7, 8, 9, 10, 11, 12
    STW     %r\n, F_R(\n)(%r1)
    .endr
    mfcr    %r0
    STW     %r0, F_CR(%r1)
    mflr    %r0
    STW     %r0, F_LR(%r1)
    mfctr   %r0
    STW     %r0, F_CTR(%r1)
    mfxer   %r0
    STW     %r0, F_XER(%r1)
    mfspr   %r0, SPR_SRR0
    STW     %r0, F_SRR0(%r1)
    mfspr   %r0, SPR_SRR1
    STW     %r0, F_SRR1(%r1)
    STW     %r3, F_SLOT(%r1)

    CMPLWI  %r3, SLOT_EXTERNAL
    BNE     6f

    /* INTC software vector mode, MPC5744PRM 21.7.2.1 */
    LI32    %r5, INTC
    LWZ     %r4, INTC_IACKR0(%r5)   /* acknowledges; VTBA | INTVEC << 2 */
    LWZ     %r12, 0(%r4)
    CMPWI   %r12, 0
    BEQ     8f
    mtctr   %r12
    BCTRL
    mbar
    LI32    %r5, INTC
    LI      %r4, 0
    STW     %r4, INTC_EOIR0(%r5)
    B       7f

6:  /* __exc_handlers[slot](slot, frame) */
    LOAD_ADDR %r5, __exc_handlers
    SLWI    %r4, %r3, 2
    lwzx    %r12, %r5, %r4
    CMPWI   %r12, 0
    BEQ     8f
    mr      %r4, %r1
    mtctr   %r12
    BCTRL

7:  LWZ     %r0, F_SRR1(%r1)
    mtspr   SPR_SRR1, %r0
    LWZ     %r0, F_SRR0(%r1)
    mtspr   SPR_SRR0, %r0
    LWZ     %r0, F_XER(%r1)
    mtxer   %r0
    LWZ     %r0, F_CTR(%r1)
    mtctr   %r0
    LWZ     %r0, F_LR(%r1)
    mtlr    %r0
    LWZ     %r0, F_CR(%r1)
    mtcr    %r0
    LWZ     %r0, F_R0(%r1)
    .irp n, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12
    LWZ     %r\n, F_R(\n)(%r1)
    .endr
    ADDI    %r1, %r1, FRAME
    RFI

8:  /* Nothing handles it */
    LWZ     %r3, F_SLOT(%r1)
    ADDI    %r3, %r3, EXC_EXIT

unexpected_interrupt:
    LI32    %r4, TESTDEV
    STW     %r3, 0(%r4)
9:  B       9b

    /* Filled in by the tests; .bss, so empty until they do */
    .section .bss.exc, "aw", @nobits
    .globl __exc_handlers
    .balign 4
__exc_handlers:
    .space  4 * NUM_SLOTS

    /* VTBA is bits 0:19 of INTC_IACKR0 (21.5.3): 4 KB aligned */
    .section .bss.intc, "aw", @nobits
    .globl __intc_vectors
    .balign 4096
__intc_vectors:
    .space  4 * 754
