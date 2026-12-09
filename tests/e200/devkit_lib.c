/*
 * Console and checks for the firmware tests on devkit-mpc5744p: a polled
 * LINFlexD_0 UART and one line per check.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * LINFlexD_0 runs in UART buffer mode, polled (MPC5744PRM Rev. 6
 * 52.3.4.7, 52.5.5), on PB2 (TXD, MSCR18 SSS 1) and PB3 (RXD, IMCR165
 * SSS 1) of Table 4-7, which the board's OpenSDA bridge uses (SCH-29333
 * E1 sheet 8).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "devkit.h"

/* LINFlexD registers (52.4) */
#define LINCR1      0x00
#define LINSR       0x08
#define UARTCR      0x10
#define UARTSR      0x14
#define LINFBRR     0x24
#define LINIBRR     0x28
#define BDRL        0x38

#define LINCR1_INIT     0x00000001u
#define LINCR1_SLEEP    0x00000002u
#define LINS_INIT       0x1
#define UARTCR_UART     0x00000001u
#define UARTCR_WL0      0x00000002u     /* WL1:WL0 = 01: 8 data bits */
#define UARTCR_TXEN     0x00000010u
#define UARTCR_RXEN     0x00000020u
#define UARTSR_DTF      0x00000002u     /* w1c */
#define BDRL_DATA0      (BDRL + 3)      /* bits 24-31 (52.4.15) */

#define PB2             PAD('B', 2)
#define PB3             PAD('B', 3)

int failures;

void die(int code)
{
    REG32(TESTDEV) = code;
    for (;;) {
    }
}

uint32_t linflexd0_lins(void)
{
    return LINSR_LINS(REG32(LINFLEXD_0 + LINSR));
}

void uart_init(void)
{
    uint32_t v = REG32(LINFLEXD_0 + LINCR1);
    int i;

    /* LIN0TX on PB2, LIN0RX from PB3 */
    REG32(MSCR(PB2)) = MSCR_OBE | 1;
    REG32(MSCR(PB3)) = MSCR_IBE;
    REG32(IMCR(165)) = 1;

    /* Leave Sleep for Init mode */
    REG32(LINFLEXD_0 + LINCR1) = (v & ~LINCR1_SLEEP) | LINCR1_INIT;
    for (i = 0; linflexd0_lins() != LINS_INIT; i++) {
        if (i == POLL_LIMIT) {
            die(EXIT_UART_STUCK);
        }
    }

    /* UART must be set before the other UARTCR bits (52.4.5) */
    REG32(LINFLEXD_0 + UARTCR) = UARTCR_UART;
    REG32(LINFLEXD_0 + UARTCR) = UARTCR_UART | UARTCR_WL0 |
                                 UARTCR_TXEN | UARTCR_RXEN;

    /* 19200 baud from a 16 MHz module clock: 16e6 / (16 * 19200) = 52.08 */
    REG32(LINFLEXD_0 + LINIBRR) = 52;
    REG32(LINFLEXD_0 + LINFBRR) = 1;

    REG32(LINFLEXD_0 + LINCR1) &= ~LINCR1_INIT;
}

static void uart_putc(char c)
{
    int i;

    /* Buffer mode with TDFL = 0: one byte per write of DATA0 */
    REG8(LINFLEXD_0 + BDRL_DATA0) = (uint8_t)c;
    for (i = 0; !(REG32(LINFLEXD_0 + UARTSR) & UARTSR_DTF); i++) {
        if (i == POLL_LIMIT) {
            die(EXIT_UART_STUCK);
        }
    }
    REG32(LINFLEXD_0 + UARTSR) = UARTSR_DTF;
}

void uart_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            uart_putc('\r');
        }
        uart_putc(*s++);
    }
}

void uart_puthex(uint32_t v)
{
    static const char digits[] = "0123456789abcdef";
    int i;

    uart_puts("0x");
    for (i = 28; i >= 0; i -= 4) {
        uart_putc(digits[(v >> i) & 0xf]);
    }
}

void check_eq(const char *what, uint32_t got, uint32_t want)
{
    uart_puts(got == want ? "ok   " : "FAIL ");
    uart_puts(what);
    uart_puts(": ");
    uart_puthex(got);
    if (got != want) {
        uart_puts(", expected ");
        uart_puthex(want);
        failures++;
    }
    uart_puts("\n");
}
