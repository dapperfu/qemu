/*
 * Support library for bare-metal tests on the e200-test machine.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * Output goes to the 16550 UART at 0xF0000000 (THR at offset 0, LSR at
 * offset 5 with THRE = 0x20); the machine connects it to serial0.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "lib.h"

#define UART_BASE   0xF0000000u
#define UART_LSR    5
#define LSR_THRE    0x20
#define TEST_CTL    0xF0001000u

volatile struct exc_record last_exc;
volatile struct exc_record exc_log[EXC_LOG_SIZE];
volatile uint32_t exc_log_n;
volatile uint32_t dec_count;
volatile uint32_t user_resume_pc;
volatile uint32_t user_saved_msr;
int failures;

static int test_failures;
static const char *test_name;

void putc_uart(char c)
{
    volatile uint8_t *uart = (volatile uint8_t *)UART_BASE;

    while (!(uart[UART_LSR] & LSR_THRE)) {
        /* wait */
    }
    uart[0] = (uint8_t)c;
}

void puts_uart(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            putc_uart('\r');
        }
        putc_uart(*s++);
    }
}

void puthex(uint32_t v)
{
    static const char digits[] = "0123456789abcdef";
    int i;

    puts_uart("0x");
    for (i = 28; i >= 0; i -= 4) {
        putc_uart(digits[(v >> i) & 0xf]);
    }
}

void exc_reset(void)
{
    last_exc.ivor = 0xffffffffu;
    last_exc.srr0 = 0;
    last_exc.srr1 = 0;
    last_exc.esr = 0;
    last_exc.dear = 0;
    last_exc.count = 0;
    exc_log_n = 0;
}

void check_one(int ok, const char *what, const char *file, int line)
{
    if (!ok) {
        test_failures++;
        puts_uart("  FAIL: ");
        puts_uart(what);
        puts_uart(" (line ");
        puthex((uint32_t)line);
        puts_uart(")\n");
    }
    (void)file;
}

void check_eq(uint32_t a, uint32_t b, const char *sa, const char *sb,
              int line)
{
    if (a != b) {
        test_failures++;
        puts_uart("  FAIL: ");
        puts_uart(sa);
        puts_uart(" = ");
        puthex(a);
        puts_uart(", expected ");
        puts_uart(sb);
        puts_uart(" = ");
        puthex(b);
        puts_uart(" (line ");
        puthex((uint32_t)line);
        puts_uart(")\n");
    }
}

void test_begin(const char *name)
{
    test_name = name;
    test_failures = 0;
}

void test_end(void)
{
    puts_uart(test_failures ? "not ok - " : "ok - ");
    puts_uart(test_name);
    puts_uart("\n");
    failures += test_failures ? 1 : 0;
}

static void unexpected(uint32_t ivor)
{
    volatile uint32_t *ctl = (volatile uint32_t *)TEST_CTL;

    puts_uart("unexpected interrupt IVOR");
    puthex(ivor);
    puts_uart(" SRR0 ");
    puthex(MFSPR(SPR_SRR0));
    puts_uart(" ESR ");
    puthex(MFSPR(SPR_ESR));
    puts_uart("\n");
    *ctl = 0x80 | ivor;
    for (;;) {
        /* QEMU exits */
    }
}

/* Called from the vector stubs in crt0.S with the IVOR number */
void e200_exception(uint32_t ivor)
{
    last_exc.ivor = ivor;
    last_exc.srr0 = MFSPR(SPR_SRR0);
    last_exc.srr1 = MFSPR(SPR_SRR1);
    last_exc.esr = MFSPR(SPR_ESR);
    last_exc.dear = MFSPR(SPR_DEAR);
    last_exc.count++;
    if (exc_log_n < EXC_LOG_SIZE) {
        exc_log[exc_log_n].ivor = last_exc.ivor;
        exc_log[exc_log_n].srr0 = last_exc.srr0;
        exc_log[exc_log_n].srr1 = last_exc.srr1;
        exc_log[exc_log_n].esr = last_exc.esr;
        exc_log[exc_log_n].dear = last_exc.dear;
        exc_log[exc_log_n].count = last_exc.count;
        exc_log_n++;
    }

    switch (ivor) {
    case IVOR_PROGRAM:
    case IVOR_ALIGN:
    case IVOR_DTLB:
        /* Skip the faulting instruction */
        MTSPR(SPR_SRR0, last_exc.srr0 + 4);
        break;
    case IVOR_SYSCALL:
        if (user_resume_pc) {
            /* Back to supervisor state after run_user_priv() */
            MTSPR(SPR_SRR0, user_resume_pc);
            MTSPR(SPR_SRR1, user_saved_msr);
            user_resume_pc = 0;
        }
        break;
    case IVOR_DEC:
        /* TSR is write-1-to-clear; stop further decrementer interrupts */
        MTSPR(SPR_TSR, TSR_DIS);
        MTSPR(SPR_TCR, 0);
        dec_count++;
        break;
    default:
        unexpected(ivor);
    }
}
