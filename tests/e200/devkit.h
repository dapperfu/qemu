/*
 * Shared definitions for the firmware tests on devkit-mpc5744p: the
 * registers they use, and the interface of devkit_crt0.S (exception
 * hooks and the INTC vector table).
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * Register layouts cite MPC5744PRM Rev. 6. The same sources build as
 * Book E code for e200z446n3/e200z760n3 and as VLE code for the
 * e200z4251n3, the DEVKIT's core; __VLE__ tells them apart.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef E200_DEVKIT_H
#define E200_DEVKIT_H

#include <stdint.h>

/* 1 in the VLE build (-mvle), 0 in the Book E build */
#ifdef __VLE__
#define DEVKIT_VLE  1
#else
#define DEVKIT_VLE  0
#endif

/* Device registers: every access has to reach the bus, in order */
#define REG(type, a) (*(volatile type *)(uintptr_t)(a))
#define REG32(a)    REG(uint32_t, a)
#define REG16(a)    REG(uint16_t, a)
#define REG8(a)     REG(uint8_t, a)

/* Base addresses, Table 5-1 */
#define LINFLEXD_0  0xFBE84000u
#define INTC        0xFC040000u
#define SWT_0       0xFC050000u
#define ADC_1       0xFFE04000u
#define TESTDEV     0xFFF70000u     /* e200-testdev, test-device=on */
#define PIT_0       0xFFF84000u
#define SIUL2       0xFFFC0000u
#define SSCM        0xFFFF8000u

/* SIUL2 (16.2.3-16.2.7, 16.2.11-16.2.14) */
#define SIUL2_DISR0     (SIUL2 + 0x010)
#define SIUL2_DIRER0    (SIUL2 + 0x018)
#define SIUL2_DIRSR0    (SIUL2 + 0x020)
#define SIUL2_IREER0    (SIUL2 + 0x028)
#define SIUL2_IFEER0    (SIUL2 + 0x030)
#define MSCR(n)         (SIUL2 + 0x240 + 4 * (n))
#define IMCR(n)         (SIUL2 + 0xA40 + 4 * (n))
#define GPDO(n)         (SIUL2 + 0x1300 + (n))
#define GPDI(n)         (SIUL2 + 0x1500 + (n))
#define MSCR_OBE        0x02000000u
#define MSCR_IBE        0x00080000u
#define MSCR_PUE        0x00010000u
/* EIFn is bit 31 - n of DISR0 and the registers that follow it */
#define EIRQ_BIT(n)     (1u << (n))
/* REQn comes in through IMCR 173 + n (Table 4-7) */
#define IMCR_REQ(n)     (173 + (n))

/* The pad of port pin P[n] (Table 4-7: PA0 is pad 0, PB0 is pad 16) */
#define PAD(port, n)    (((port) - 'A') * 16 + (n))

/* INTC (21.5) */
#define INTC_CPR0       (INTC + 0x10)
#define INTC_IACKR0     (INTC + 0x20)
#define INTC_EOIR0      (INTC + 0x30)
#define INTC_SSCIR(n)   (INTC + 0x40 + (n))
#define INTC_PSR(n)     (INTC + 0x60 + 2 * (n))
#define PSR_PRC_SELN0   0x8000u
#define SSCIR_SET       0x02u
#define SSCIR_CLR       0x01u
#define INTC_NUM_VECTORS 754

/* INTC vectors (Table 7-16) */
#define VEC_SW(n)       (n)
#define VEC_PIT0_CH(n)  (226 + (n))
#define VEC_SIUL2(g)    (243 + (g))     /* REQ8g to REQ8g+7 */
#define VEC_ADC1_EOC    500

/* PIT (44.3) */
#define PIT_MCR         (PIT_0 + 0x000)
#define PIT_LDVAL(n)    (PIT_0 + 0x100 + 0x10 * (n))
#define PIT_CVAL(n)     (PIT_0 + 0x104 + 0x10 * (n))
#define PIT_TCTRL(n)    (PIT_0 + 0x108 + 0x10 * (n))
#define PIT_TFLG(n)     (PIT_0 + 0x10C + 0x10 * (n))
#define PIT_MCR_MDIS    0x00000002u
#define PIT_TCTRL_TIE   0x00000002u
#define PIT_TCTRL_TEN   0x00000001u
#define PIT_TFLG_TIF    0x00000001u

/* ADC_1 (36.4) */
#define ADC_MCR         (ADC_1 + 0x000)
#define ADC_ISR         (ADC_1 + 0x010)
#define ADC_IMR         (ADC_1 + 0x020)
#define ADC_NCMR0       (ADC_1 + 0x0A4)
#define ADC_CDR(n)      (ADC_1 + 0x100 + 4 * (n))
#define ADC_MCR_NSTART      0x01000000u
#define ADC_MCR_ADCLKSEL    0x00000100u
#define ADC_ISR_ECH     0x00000001u
#define CDR_VALID       0x00080000u
#define CDR_CDATA       0x00000fffu

/* SPRs (e200z4RM Table 2-15) */
#define SPR_SRR0        26
#define SPR_SRR1        27
#define SPR_ESR         62
#define SPR_IVPR        63
#define SPR_PVR         287

/* ESR[PIL] (e200z4RM Table 2-6, MPC5744PRM Table 15-25) */
#define ESR_PIL         0x08000000u
/* MSR[EE] (e200z4RM Table 2-1, MPC5744PRM Table 15-26) */
#define MSR_EE          0x00008000u

#define mfspr(n) ({ uint32_t v_; \
                    __asm__ volatile("mfspr %0, %1" : "=r"(v_) : "i"(n)); \
                    v_; })

static inline uint32_t mfmsr(void)
{
    uint32_t v;

    __asm__ volatile("mfmsr %0" : "=r"(v));
    return v;
}

static inline void irq_enable(void)
{
    __asm__ volatile("wrteei 1" : : : "memory");
}

static inline void irq_disable(void)
{
    __asm__ volatile("wrteei 0" : : : "memory");
}

/*
 * The interface of devkit_crt0.S.
 *
 * The vector table has one 16-byte slot per interrupt, at the fixed
 * offsets of the e200z4251n3 (MPC5744PRM 15.8.5); on the IVOR cores the
 * startup points IVOR0-15 and IVOR32-34 at the same slots, and at the
 * slots from 12 up for the interrupts the e200z4251n3 does not have.
 */
enum {
    EXC_CRITICAL = 0,   /* fatal: CSRR0/1 */
    EXC_MCHECK = 1,     /* fatal: MCSRR0/1 */
    EXC_DSI = 2,
    EXC_ISI = 3,
    EXC_EXTERNAL = 4,   /* the INTC, through __intc_vectors */
    EXC_ALIGN = 5,
    EXC_PROGRAM = 6,
    EXC_PERFMON = 7,
    EXC_SYSCALL = 8,
    EXC_DEBUG = 9,      /* fatal: DSRR0/1 */
    EXC_EFPDI = 10,
    EXC_EFPRI = 11,
    /* IVOR cores only */
    EXC_FPU = 12,
    EXC_APU = 13,
    EXC_DECR = 14,
    EXC_FIT = 15,
    EXC_WDT = 16,       /* fatal: CSRR0/1 */
    EXC_DTLB = 17,
    EXC_ITLB = 18,
    EXC_SPEU = 19,
    EXC_SLOTS = 20,
};

/* Exit status of an interrupt nothing handles: 0x40 + its slot */
#define EXIT_EXCEPTION(slot)    (0x40 + (slot))

/* What the startup saves on the stack when an interrupt is taken */
struct exc_frame {
    uint32_t back_chain;
    uint32_t lr_save;           /* for the handler it calls */
    uint32_t r0;
    uint32_t r3_12[10];
    uint32_t cr, lr, ctr, xer;
    uint32_t srr0, srr1;
    uint32_t slot;
};

/*
 * A handler for the slots that return with rfi. It may change the frame,
 * for example move srr0 past the instruction that caused the interrupt.
 */
typedef void (*exc_handler)(unsigned slot, struct exc_frame *f);
extern exc_handler __exc_handlers[EXC_SLOTS];

/*
 * INTC software vector mode: the startup reads INTC_IACKR0 and calls the
 * entry of this table it points to, then writes INTC_EOIR0 (21.7.2.1).
 */
typedef void (*isr_fn)(void);
extern isr_fn __intc_vectors[INTC_NUM_VECTORS];

static inline void intc_install(unsigned vec, isr_fn isr, unsigned pri)
{
    __intc_vectors[vec] = isr;
    REG16(INTC_PSR(vec)) = PSR_PRC_SELN0 | (pri & 0x1f);
}

/* devkit_lib.c: the LINFlexD_0 console and the checks */
#define POLL_LIMIT          1000000
#define EXIT_UART_STUCK     0x7f
#define LINSR_LINS(v)       (((v) >> 12) & 0xf)     /* bits 16-19 */
#define LINS_IDLE           0x2

extern int failures;

void die(int code) __attribute__((noreturn));
void uart_init(void);
void uart_puts(const char *s);
void uart_puthex(uint32_t v);
uint32_t linflexd0_lins(void);
/* Print one line "ok" or "FAIL"; a FAIL counts in failures */
void check_eq(const char *what, uint32_t got, uint32_t want);

/* The size of the instruction at srr0 that a handler skips */
#if DEVKIT_VLE
#define ILLEGAL_INSN_SIZE   2       /* se_illegal */
#else
#define ILLEGAL_INSN_SIZE   4
#endif

/* devkit.ld and devkit_crt0.S */
extern char _start[], __vectors[], __stack_top[];
/* devkit_irq.c: the instruction its program interrupt test executes */
extern char illegal_insn[];

#endif
