/*
 * Q2 exit test (plans/qemu-mpc5744p.md): a Book E image boots on
 * devkit-mpc5744p from its RCHW and prints over serial0 (LINFlexD_0, the
 * OpenSDA serial port of the Rev. E1 board).
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * Run with -M devkit-mpc5744p,test-device=on -cpu e200z446n3 (or
 * e200z760n3) -kernel devkit_boot.elf. The program checks what the boot
 * left behind (SSCM status and start address, SWT_0 disabled, .data and
 * .bss in SRAM), prints one line per check on LINFlexD_0 and returns the
 * number of failures, which devkit_crt0.S passes to the test device as
 * QEMU's exit status. The last line is "devkit-mpc5744p boot: PASS" or
 * "... FAIL".
 *
 * Register layouts cite MPC5744PRM Rev. 6. LINFlexD_0 runs in UART buffer
 * mode, polled (52.3.4.7, 52.5.5), on PB2 (TXD, MSCR18 SSS 1) and PB3
 * (RXD, IMCR165 SSS 1) of Table 4-7, which the board's OpenSDA bridge
 * uses (SCH-29333 E1 sheet 8).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define REG16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define REG8(a)  (*(volatile uint8_t *)(uintptr_t)(a))

/* Base addresses, Table 5-1 */
#define LINFLEXD_0  0xFBE84000u
#define SIUL2       0xFFFC0000u
#define SWT_0       0xFC050000u
#define SSCM        0xFFFF8000u
#define TESTDEV     0xFFF70000u     /* e200-testdev, test-device=on */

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
#define LINSR_LINS(v)   (((v) >> 12) & 0xf)     /* bits 16-19 */
#define LINS_INIT       0x1
#define LINS_IDLE       0x2
#define UARTCR_UART     0x00000001u
#define UARTCR_WL0      0x00000002u     /* WL1:WL0 = 01: 8 data bits */
#define UARTCR_TXEN     0x00000010u
#define UARTCR_RXEN     0x00000020u
#define UARTSR_DTF      0x00000002u     /* w1c */
#define BDRL_DATA0      (BDRL + 3)      /* bits 24-31 (52.4.15) */

/* SIUL2 (16.2.11, 16.2.12) */
#define MSCR(n)         (SIUL2 + 0x240 + 4 * (n))
#define IMCR(n)         (SIUL2 + 0xA40 + 4 * (n))
#define MSCR_OBE        0x02000000u
#define MSCR_IBE        0x00080000u
#define PB2             18
#define PB3             19

/* SWT (ch. 43) */
#define SWT_CR          0x00
#define SWT_CR_WEN      0x00000001u

/* SSCM (56.3) */
#define SSCM_STATUS     0x00            /* 16-bit */
#define SSCM_PSA        0x28
#define SSCM_BMODE(v)   (((v) >> 5) & 0x7)      /* bits 8-10 */
#define SSCM_BMODE_SC   0x3                     /* single chip */
#define SSCM_VLE        0x0010u                 /* bit 11 */

/* e200-testdev */
#define TESTDEV_ID          0x04
#define TESTDEV_ID_VALUE    0x45323030u     /* "E200" */
#define EXIT_UART_STUCK     0x7f

#define POLL_LIMIT  1000000

extern char _start[];

static uint32_t data_word = 0x12345678u;    /* copied from flash */
static uint32_t bss_word;                   /* cleared by the startup */
static int failures;

static void die(int code)
{
    REG32(TESTDEV) = code;
    for (;;) {
    }
}

static void uart_init(void)
{
    uint32_t v = REG32(LINFLEXD_0 + LINCR1);
    int i;

    /* LIN0TX on PB2, LIN0RX from PB3 */
    REG32(MSCR(PB2)) = MSCR_OBE | 1;
    REG32(MSCR(PB3)) = MSCR_IBE;
    REG32(IMCR(165)) = 1;

    /* Leave Sleep for Init mode */
    REG32(LINFLEXD_0 + LINCR1) = (v & ~LINCR1_SLEEP) | LINCR1_INIT;
    for (i = 0; LINSR_LINS(REG32(LINFLEXD_0 + LINSR)) != LINS_INIT; i++) {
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

static void uart_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            uart_putc('\r');
        }
        uart_putc(*s++);
    }
}

static void uart_puthex(uint32_t v)
{
    static const char digits[] = "0123456789abcdef";
    int i;

    uart_puts("0x");
    for (i = 28; i >= 0; i -= 4) {
        uart_putc(digits[(v >> i) & 0xf]);
    }
}

static void check_eq(const char *what, uint32_t got, uint32_t want)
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

int main(void)
{
    uint16_t status;
    int i;

    uart_init();
    uart_puts("devkit-mpc5744p Book E boot test\n");

    check_eq("test device ID", REG32(TESTDEV + TESTDEV_ID),
             TESTDEV_ID_VALUE);

    /* The boot search found our RCHW (56.4.5) */
    status = REG16(SSCM + SSCM_STATUS);
    check_eq("SSCM_STATUS[BMODE]", SSCM_BMODE(status), SSCM_BMODE_SC);
    check_eq("SSCM_STATUS[VLE]", status & SSCM_VLE, 0);
    check_eq("SSCM_PSA", REG32(SSCM + SSCM_PSA), (uint32_t)(uintptr_t)_start);

    /* The startup disabled SWT_0 */
    check_eq("SWT_CR[WEN]", REG32(SWT_0 + SWT_CR) & SWT_CR_WEN, 0);

    /* .data copied to SRAM, .bss cleared, both through the boot TLB map */
    check_eq(".data in SRAM", data_word, 0x12345678u);
    check_eq(".bss in SRAM", bss_word, 0);
    check_eq("&data_word in SRAM",
             (uint32_t)(uintptr_t)&data_word >> 24, 0x40);

    /* LINFlexD_0 left Init for Idle (LINS 0010) */
    for (i = 0; i < POLL_LIMIT; i++) {
        if (LINSR_LINS(REG32(LINFLEXD_0 + LINSR)) == LINS_IDLE) {
            break;
        }
    }
    check_eq("LINFlexD_0 LINSR[LINS]",
             LINSR_LINS(REG32(LINFLEXD_0 + LINSR)), LINS_IDLE);

    uart_puts(failures ? "devkit-mpc5744p boot: FAIL\n"
                       : "devkit-mpc5744p boot: PASS\n");
    return failures;
}
