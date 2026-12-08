/*
 * Q2 exit test (plans/qemu-mpc5744p.md): an image boots on
 * devkit-mpc5744p from its RCHW and prints over serial0 (LINFlexD_0, the
 * OpenSDA serial port of the Rev. E1 board). It builds as Book E code
 * for e200z446n3 and e200z760n3 and as VLE code (-mvle) for the
 * e200z4251n3; the RCHW of devkit_crt0.S says which.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * Run with -M devkit-mpc5744p,test-device=on -cpu e200z446n3 (or
 * e200z760n3) -kernel devkit_boot.elf, or -cpu e200z4251n3 with the VLE
 * build. The program checks what the boot left behind (SSCM status and
 * start address, SWT_0 disabled, .data and .bss in SRAM), prints one
 * line per check on LINFlexD_0 (devkit_lib.c) and returns the number of
 * failures, which devkit_crt0.S passes to the test device as QEMU's exit
 * status. The last line is "devkit-mpc5744p boot: PASS" or "... FAIL".
 *
 * Register layouts cite MPC5744PRM Rev. 6.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "devkit.h"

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

#if DEVKIT_VLE
#define BOOT_VLE    SSCM_VLE
#define TEST_NAME   "VLE"
#else
#define BOOT_VLE    0
#define TEST_NAME   "Book E"
#endif

static uint32_t data_word = 0x12345678u;    /* copied from flash */
static uint32_t bss_word;                   /* cleared by the startup */

int main(void)
{
    uint16_t status;
    int i;

    uart_init();
    uart_puts("devkit-mpc5744p " TEST_NAME " boot test\n");

    check_eq("test device ID", REG32(TESTDEV + TESTDEV_ID),
             TESTDEV_ID_VALUE);

    /* The boot search found our RCHW (56.4.5) */
    status = REG16(SSCM + SSCM_STATUS);
    check_eq("SSCM_STATUS[BMODE]", SSCM_BMODE(status), SSCM_BMODE_SC);
    check_eq("SSCM_STATUS[VLE]", status & SSCM_VLE, BOOT_VLE);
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
        if (linflexd0_lins() == LINS_IDLE) {
            break;
        }
    }
    check_eq("LINFlexD_0 LINSR[LINS]", linflexd0_lins(), LINS_IDLE);

    uart_puts(failures ? "devkit-mpc5744p boot: FAIL\n"
                       : "devkit-mpc5744p boot: PASS\n");
    return failures;
}
