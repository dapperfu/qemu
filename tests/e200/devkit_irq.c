/*
 * Startup, exception and interrupt test for devkit-mpc5744p: what
 * devkit_crt0.S sets up, and every interrupt path the machine models
 * that a program can drive on its own.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * It builds as Book E code (e200z446n3, e200z760n3) and as VLE code
 * (e200z4251n3), and runs with -M devkit-mpc5744p,test-device=on. It
 * prints one line per check on LINFlexD_0 (devkit_lib.c) and returns the
 * number of failures; the last line is "devkit-mpc5744p irq: PASS" or
 * "... FAIL". An interrupt that nothing handles ends QEMU with exit
 * status 0x40 + its slot (devkit_crt0.S).
 *
 *   - reset entry and linker script: the RCHW and start address at the
 *     third boot location, the 64 KB vector table in IVPR, the 4 KB
 *     aligned INTC vector table, INTC_CPR0 at 0, MSR[EE] clear, the stack
 *     in SRAM;
 *   - exceptions: an illegal instruction (program interrupt, ESR[PIL])
 *     that the handler skips, and a system call that returns a value
 *     through the saved r3;
 *   - INTC: a software-settable interrupt, masked by MSR[EE] and by
 *     INTC_CPR0 until they let it through;
 *   - timer: PIT_0 channel 0, three periods through INTC vector 226;
 *   - ADC: an end-of-chain interrupt of ADC_1 (vector 500) with the
 *     result of the conversion;
 *   - GPIO and SIUL2 external interrupts: PA3 (J1-2, REQ3) driven by its
 *     own GPIO output with the input buffer on, read back through GPDI,
 *     and its rising edge, not its falling one, raising REQ3 through
 *     IREER0, DIRER0 and INTC vector 243.
 * The external interrupt from a pin the harness drives is devkit_sil.c's.
 *
 * Register layouts cite MPC5744PRM Rev. 6 (devkit.h).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "devkit.h"

#if DEVKIT_VLE
#define RCHW_WORD   0x015A0000u     /* 56.4.5.2: BOOT_ID 0x5A, VLE */
#define TEST_NAME   "VLE"
#else
#define RCHW_WORD   0x005A0000u
#define TEST_NAME   "Book E"
#endif

#define BOOT_LOCATION   0x00FA0000u     /* Table 5-4, third location */
#define SRAM_BASE       0x40000000u
#define SRAM_SIZE       (384 * 1024)

#define WAIT_LIMIT      100000000

/* PIT_0 channel 0: 40 MHz module clock (the model's), 100 us */
#define PIT_LDVAL_100US 3999
#define POT_CHANNEL     6

#define J1_2            PAD('A', 3)
#define J1_2_REQ        3

/* Interrupt counts: the handlers write them, the tests poll them */
static volatile int sw_count, pit_count, adc_count, eirq_count;
/* What the handlers saw */
static volatile uint32_t adc_cdr, eirq_disr;
/* What the exception handlers saw */
static volatile uint32_t prog_esr, prog_srr0, prog_count, sc_count;

/* Poll a count that an interrupt handler raises */
static int wait_for(volatile int *count, int want)
{
    int i;

    for (i = 0; i < WAIT_LIMIT && *count < want; i++) {
    }
    return *count;
}

/* Exceptions */

static void program_handler(unsigned slot, struct exc_frame *f)
{
    prog_esr = mfspr(SPR_ESR);
    prog_srr0 = f->srr0;
    prog_count++;
    f->srr0 += ILLEGAL_INSN_SIZE;
}

static void syscall_handler(unsigned slot, struct exc_frame *f)
{
    sc_count++;
    f->r3_12[0] += 1;           /* the value the call returns in r3 */
}

static void __attribute__((noinline)) do_illegal(void)
{
#if DEVKIT_VLE
    __asm__ volatile(".globl illegal_insn\nillegal_insn: se_illegal"
                     : : : "memory");
#else
    /* Primary opcode 0 is not an instruction */
    __asm__ volatile(".globl illegal_insn\nillegal_insn: .long 0"
                     : : : "memory");
#endif
}

static uint32_t do_syscall(uint32_t arg)
{
    register uint32_t r3 __asm__("r3") = arg;

#if DEVKIT_VLE
    __asm__ volatile("se_sc" : "+r"(r3) : : "memory");
#else
    __asm__ volatile("sc" : "+r"(r3) : : "memory");
#endif
    return r3;
}

static void test_exceptions(void)
{
    __exc_handlers[EXC_PROGRAM] = program_handler;
    __exc_handlers[EXC_SYSCALL] = syscall_handler;

    /* e200z4RM 5.7.7 (MPC5744PRM 15.8.5.7): SRR0 at the instruction */
    do_illegal();
    check_eq("program interrupts", prog_count, 1);
    check_eq("program SRR0", prog_srr0, (uint32_t)(uintptr_t)illegal_insn);
    check_eq("program ESR[PIL]", prog_esr & ESR_PIL, ESR_PIL);

    /* e200z4RM 5.7.9 (15.8.5.9): SRR0 past sc, registers as they were */
    check_eq("system call return value", do_syscall(41), 42);
    check_eq("system calls", sc_count, 1);
}

/* INTC */

static void sw_isr(void)
{
    sw_count++;
    REG8(INTC_SSCIR(0)) = SSCIR_CLR;
}

static void test_intc(void)
{
    int i;

    intc_install(VEC_SW(0), sw_isr, 3);

    /* MSR[EE] clear: the request waits (e200z4RM 5.7.5) */
    REG8(INTC_SSCIR(0)) = SSCIR_SET;
    for (i = 0; i < 1000; i++) {
    }
    check_eq("software interrupt held by MSR[EE]", sw_count, 0);
    irq_enable();
    check_eq("software interrupt taken", wait_for(&sw_count, 1), 1);
    check_eq("INTC_CPR0 back after INTC_EOIR0", REG32(INTC_CPR0), 0);

    /* A priority not above INTC_CPR0 is masked (21.5.2) */
    REG32(INTC_CPR0) = 3;
    REG8(INTC_SSCIR(0)) = SSCIR_SET;
    for (i = 0; i < 1000; i++) {
    }
    check_eq("software interrupt held by INTC_CPR0", sw_count, 1);
    REG32(INTC_CPR0) = 0;
    check_eq("software interrupt after INTC_CPR0", wait_for(&sw_count, 2), 2);
    irq_disable();
}

/* PIT_0 channel 0 */

static void pit_isr(void)
{
    REG32(PIT_TFLG(0)) = PIT_TFLG_TIF;
    pit_count++;
}

static void test_pit(void)
{
    intc_install(VEC_PIT0_CH(0), pit_isr, 2);
    REG32(PIT_MCR) = 0;                     /* MDIS = 0 (44.3.1) */
    REG32(PIT_LDVAL(0)) = PIT_LDVAL_100US;
    REG32(PIT_TCTRL(0)) = PIT_TCTRL_TIE | PIT_TCTRL_TEN;
    irq_enable();
    check_eq("PIT_0 channel 0 interrupts", wait_for(&pit_count, 3) >= 3, 1);
    irq_disable();
    REG32(PIT_TCTRL(0)) = 0;
    REG32(PIT_TFLG(0)) = PIT_TFLG_TIF;
    check_eq("PIT_0 TFLG0 after the stop", REG32(PIT_TFLG(0)), 0);
}

/* ADC_1 */

static void adc_isr(void)
{
    adc_cdr = REG32(ADC_CDR(POT_CHANNEL));
    REG32(ADC_ISR) = ADC_ISR_ECH;           /* w1c (36.4.3) */
    adc_count++;
}

static void test_adc(void)
{
    intc_install(VEC_ADC1_EOC, adc_isr, 4);
    REG32(ADC_NCMR0) = 1u << POT_CHANNEL;
    REG32(ADC_IMR) = ADC_ISR_ECH;
    REG32(ADC_MCR) = ADC_MCR_ADCLKSEL;      /* out of power down */
    irq_enable();
    REG32(ADC_MCR) = ADC_MCR_ADCLKSEL | ADC_MCR_NSTART;
    check_eq("ADC_1 end-of-chain interrupts", wait_for(&adc_count, 1), 1);
    check_eq("ADC_1 CDR6[VALID] in the ISR", adc_cdr & CDR_VALID, CDR_VALID);
    irq_disable();
    REG32(ADC_IMR) = 0;
}

/* GPIO and SIUL2 REQ3 on PA3 */

static void eirq_isr(void)
{
    eirq_disr = REG32(SIUL2_DISR0);
    REG32(SIUL2_DISR0) = EIRQ_BIT(J1_2_REQ);   /* w1c (16.2.3) */
    eirq_count++;
}

static void test_gpio_eirq(void)
{
    int i;

    REG8(GPDO(J1_2)) = 0;
    REG32(MSCR(J1_2)) = MSCR_OBE | MSCR_IBE;
    check_eq("PA3 GPDI with GPDO 0", REG8(GPDI(J1_2)), 0);
    REG8(GPDO(J1_2)) = 1;
    check_eq("PA3 GPDI with GPDO 1", REG8(GPDI(J1_2)), 1);
    REG8(GPDO(J1_2)) = 0;

    /* REQ3 from PA3: IMCR176 SSS 1 (Table 4-7) */
    REG32(IMCR(IMCR_REQ(J1_2_REQ))) = 1;
    REG32(SIUL2_IREER0) = EIRQ_BIT(J1_2_REQ);
    REG32(SIUL2_IFEER0) = 0;
    REG32(SIUL2_DISR0) = 0xffffffffu;

    /* The flag without DIRER0: no request (16.2.3, 16.2.4) */
    REG8(GPDO(J1_2)) = 1;
    check_eq("DISR0[EIF3] on the rising edge",
             REG32(SIUL2_DISR0) & EIRQ_BIT(J1_2_REQ), EIRQ_BIT(J1_2_REQ));
    REG8(GPDO(J1_2)) = 0;
    REG32(SIUL2_DISR0) = EIRQ_BIT(J1_2_REQ);
    check_eq("DISR0[EIF3] cleared by w1c",
             REG32(SIUL2_DISR0) & EIRQ_BIT(J1_2_REQ), 0);

    intc_install(VEC_SIUL2(J1_2_REQ / 8), eirq_isr, 6);
    REG32(SIUL2_DIRER0) = EIRQ_BIT(J1_2_REQ);
    irq_enable();
    REG8(GPDO(J1_2)) = 1;
    check_eq("REQ3 interrupts on the rising edge",
             wait_for(&eirq_count, 1), 1);
    check_eq("DISR0 seen by the ISR", eirq_disr, EIRQ_BIT(J1_2_REQ));
    REG8(GPDO(J1_2)) = 0;
    for (i = 0; i < 1000; i++) {
    }
    check_eq("no REQ3 interrupt on the falling edge", eirq_count, 1);
    irq_disable();
    REG32(SIUL2_DIRER0) = 0;
    REG32(SIUL2_IREER0) = 0;
    REG32(MSCR(J1_2)) = 0;
}

int main(void)
{
    uint32_t sp;

    __asm__ volatile("mr %0, %%r1" : "=r"(sp));

    uart_init();
    uart_puts("devkit-mpc5744p " TEST_NAME " interrupt test\n");

    /* Reset entry: the boot header the SSCM search found (56.4.5) */
    check_eq("RCHW", REG32(BOOT_LOCATION), RCHW_WORD);
    check_eq("start address", REG32(BOOT_LOCATION + 4),
             (uint32_t)(uintptr_t)_start);

    /* What the startup and the linker script left */
    check_eq("IVPR", mfspr(SPR_IVPR) & 0xffff0000u,
             (uint32_t)(uintptr_t)__vectors);
    check_eq("vector table 64 KB aligned (MPC5744PRM 7.4.6.3.1)",
             (uint32_t)(uintptr_t)__vectors & 0xffff, 0);
    /*
     * INTC_IACKR0 is not read here: in software vector mode a read
     * acknowledges (21.5.3). The software interrupt below goes through
     * the VTBA the startup wrote.
     */
    check_eq("INTC vector table 4 KB aligned",
             (uint32_t)(uintptr_t)__intc_vectors & 0xfff, 0);
    check_eq("INTC_CPR0", REG32(INTC_CPR0), 0);
    check_eq("MSR[EE] in main", mfmsr() & MSR_EE, 0);
    check_eq("stack in SRAM",
             sp >= SRAM_BASE && sp < SRAM_BASE + SRAM_SIZE &&
             sp < (uint32_t)(uintptr_t)__stack_top, 1);

    test_exceptions();
    test_intc();
    test_pit();
    test_adc();
    test_gpio_eirq();

    uart_puts(failures ? "devkit-mpc5744p irq: FAIL\n"
                       : "devkit-mpc5744p irq: PASS\n");
    return failures;
}
