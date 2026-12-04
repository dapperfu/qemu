/*
 * qtest for the MPC5744P LINFlexD in UART buffer mode
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, T4.
 *
 * Expected values come from MPC5744PRM Rev. 6 chapter 52: reset values of
 * 52.4 (master/slave layout, 7.10.6), operating modes 52.3.2.1, UART mode
 * 52.3.4, BDRL/BDRM rules of Tables 52-3 and 52-4, loop back 52.3.2.2 and
 * the interrupt lines of Table 52-19. The UART setup sequence is the one
 * of the DEVKIT LINFlexD_UART_MPC5744P example (UARTCR = 0x1, then 0x33).
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define LINFLEXD0   0xFBE84000
#define LINFLEXD1   0xFFE90000      /* serial0 */

#define LINCR1      0x00
#define LINIER      0x04
#define LINSR       0x08
#define LINESR      0x0C
#define UARTCR      0x10
#define UARTSR      0x14
#define LINTCSR     0x18
#define LINOCR      0x1C
#define LINTOCR     0x20
#define LINFBRR     0x24
#define LINIBRR     0x28
#define LINCFR      0x2C
#define LINCR2      0x30
#define BIDR        0x34
#define BDRL        0x38
#define BDRM        0x3C
#define IFER        0x40
#define IFMI        0x44
#define IFMR        0x48
#define IFCR0       0x4C
#define GCR         0x8C
#define UARTPTO     0x90
#define UARTCTO     0x94
#define DMATXE      0x98
#define DMARXE      0x9C

#define LINCR1_INIT     0x00000001
#define LINCR1_SLEEP    0x00000002
#define LINCR1_RBLM     0x00000004
#define LINCR1_LBKM     0x00000020
#define LINSR_LINS(v)   (((v) >> 12) & 0xf)
#define UARTCR_UART     0x00000001
#define UARTCR_8N1_TXRX 0x00000033  /* UART, WL0, TXEN, RXEN */
#define UARTCR_TDFL(n)  (((n) - 1) << 13)
#define UARTCR_RDFL(n)  (((n) - 1) << 10)
#define UARTSR_DTF      0x00000002
#define UARTSR_DRF      0x00000004
#define UARTSR_RDI      0x00000040
#define UARTSR_BOF      0x00000080
#define UARTSR_RMB      0x00000200
#define LINIER_DTIE     0x00000002
#define LINIER_DRIE     0x00000004
#define LINIER_BOIE     0x00000080

enum { IRQ_RX, IRQ_TX, IRQ_ERR };

static char *boot_image;

/* A boot sector, so that the machine does not enter static mode */
static void make_boot_image(void)
{
    static const uint8_t img[8] = {
        0x00, 0x5A, 0x00, 0x00, 0x00, 0xFA, 0x00, 0x08,
    };
    GError *err = NULL;
    int fd = g_file_open_tmp("mpc5744p-boot-XXXXXX.bin", &boot_image, &err);

    g_assert_no_error(err);
    g_assert_cmpint(write(fd, img, sizeof(img)), ==, sizeof(img));
    close(fd);
}

#define MACHINE_ARGS "-M devkit-mpc5744p -cpu e200z446n3 " \
                     "-device loader,file=%s,addr=0x00FA0000,force-raw=on"

static QTestState *start(void)
{
    return qtest_initf(MACHINE_ARGS, boot_image);
}

static QTestState *start_with_serial(int *sock_fd)
{
    g_autofree char *args = g_strdup_printf(MACHINE_ARGS, boot_image);

    return qtest_init_with_serial(args, sock_fd);
}

static uint32_t rd(QTestState *qts, uint32_t reg)
{
    return qtest_readl(qts, LINFLEXD1 + reg);
}

static void wr(QTestState *qts, uint32_t reg, uint32_t val)
{
    qtest_writel(qts, LINFLEXD1 + reg, val);
}

/* The DEVKIT example's initLINFlexD_1 sequence, with extra UARTCR bits */
static void uart_init(QTestState *qts, uint32_t uartcr, uint32_t lincr1)
{
    wr(qts, LINCR1, (rd(qts, LINCR1) & ~LINCR1_SLEEP) | LINCR1_INIT);
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 1);
    wr(qts, UARTCR, UARTCR_UART);
    wr(qts, UARTCR, uartcr);
    if (lincr1) {
        wr(qts, LINCR1, rd(qts, LINCR1) | lincr1);
    }
    wr(qts, LINIBRR, 52);
    wr(qts, LINFBRR, 1);
    wr(qts, LINCR1, rd(qts, LINCR1) & ~LINCR1_INIT);
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 2);
}

static void wait_flag(QTestState *qts, uint32_t reg, uint32_t flag)
{
    /* The meson harness times out a hung test */
    while (!(rd(qts, reg) & flag)) {
        g_usleep(1000);
    }
}

static void check_reset_values(QTestState *qts, uint32_t base)
{
    int i;

    g_assert_cmphex(qtest_readl(qts, base + LINCR1), ==, 0x00000082);
    g_assert_cmphex(qtest_readl(qts, base + LINIER), ==, 0);
    /* LINS = 0 (Sleep); RDI shows the idle RX line */
    g_assert_cmphex(qtest_readl(qts, base + LINSR), ==, 0x00000040);
    g_assert_cmphex(qtest_readl(qts, base + LINESR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + UARTCR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + UARTSR), ==, UARTSR_RDI);
    g_assert_cmphex(qtest_readl(qts, base + LINTCSR), ==, 0x00000200);
    g_assert_cmphex(qtest_readl(qts, base + LINOCR), ==, 0x0000FFFF);
    g_assert_cmphex(qtest_readl(qts, base + LINTOCR), ==, 0x00000E2C);
    g_assert_cmphex(qtest_readl(qts, base + LINFBRR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + LINIBRR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + LINCFR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + LINCR2), ==, 0x00006000);
    g_assert_cmphex(qtest_readl(qts, base + BIDR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + BDRL), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + BDRM), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + IFER), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + IFMI), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + IFMR), ==, 0);
    for (i = 0; i < 16; i++) {
        g_assert_cmphex(qtest_readl(qts, base + IFCR0 + 4 * i), ==, 0);
    }
    g_assert_cmphex(qtest_readl(qts, base + GCR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + UARTPTO), ==, 0x00000FFF);
    g_assert_cmphex(qtest_readl(qts, base + UARTCTO), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + DMATXE), ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + DMARXE), ==, 0);
}

static void test_reset_values(void)
{
    QTestState *qts = start();

    check_reset_values(qts, LINFLEXD0);
    check_reset_values(qts, LINFLEXD1);
    qtest_quit(qts);
}

/* Figure 52-8: SLEEP takes priority over INIT */
static void test_modes(void)
{
    QTestState *qts = start();

    wr(qts, LINCR1, 0x82 | LINCR1_INIT);
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 0);
    wr(qts, LINCR1, 0x80 | LINCR1_INIT);
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 1);
    wr(qts, LINCR1, 0x80);
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 2);
    wr(qts, LINCR1, 0x80 | LINCR1_SLEEP);
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 0);
    qtest_quit(qts);
}

/* UARTCR: UART first, then the rest, and only in Initialization mode */
static void test_uartcr_rules(void)
{
    QTestState *qts = start();

    wr(qts, LINCR1, 0x80 | LINCR1_INIT);
    /* Without UART set, only UART is taken */
    wr(qts, UARTCR, UARTCR_8N1_TXRX);
    g_assert_cmphex(rd(qts, UARTCR), ==, UARTCR_UART);
    wr(qts, UARTCR, UARTCR_8N1_TXRX);
    g_assert_cmphex(rd(qts, UARTCR), ==, UARTCR_8N1_TXRX);
    /* GCR is writable in Initialization mode */
    wr(qts, GCR, 0x2);
    g_assert_cmphex(rd(qts, GCR), ==, 0x2);

    wr(qts, LINCR1, 0x80);
    /* Normal mode: TXEN/RXEN change, configuration bits do not */
    wr(qts, UARTCR, UARTCR_UART | 0x10);
    g_assert_cmphex(rd(qts, UARTCR), ==, 0x13);
    wr(qts, GCR, 0);
    g_assert_cmphex(rd(qts, GCR), ==, 0x2);
    /* LINCR1 configuration bits are read-only too */
    wr(qts, LINCR1, 0x80 | LINCR1_LBKM);
    g_assert_cmphex(rd(qts, LINCR1), ==, 0x80);
    qtest_quit(qts);
}

static void test_transmit(void)
{
    int sock_fd;
    char buf[8];
    QTestState *qts = start_with_serial(&sock_fd);

    qtest_irq_intercept_out_named(qts, "/machine/soc/linflexd_1",
                                  "sysbus-irq");
    uart_init(qts, UARTCR_8N1_TXRX, 0);

    /* A byte store to DATA0, as the DEVKIT example does */
    qtest_writeb(qts, LINFLEXD1 + BDRL + 3, 'A');
    g_assert_cmpint(recv(sock_fd, buf, 1, 0), ==, 1);
    g_assert_cmpint(buf[0], ==, 'A');
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DTF, ==, UARTSR_DTF);
    g_assert_false(qtest_get_irq(qts, IRQ_TX));

    /* DTF is write-1-to-clear; with DTIE it raises the TX line */
    wr(qts, UARTSR, UARTSR_DTF);
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DTF, ==, 0);
    wr(qts, LINIER, LINIER_DTIE);
    qtest_writeb(qts, LINFLEXD1 + BDRL + 3, 'B');
    g_assert_cmpint(recv(sock_fd, buf, 1, 0), ==, 1);
    g_assert_cmpint(buf[0], ==, 'B');
    g_assert_true(qtest_get_irq(qts, IRQ_TX));
    wr(qts, UARTSR, UARTSR_DTF);
    g_assert_false(qtest_get_irq(qts, IRQ_TX));

    /* Writing DATA1-DATA3 alone sends nothing */
    qtest_writeb(qts, LINFLEXD1 + BDRL + 2, 'x');
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DTF, ==, 0);

    close(sock_fd);
    qtest_quit(qts);
}

/* TDFL = 4 bytes: one word write sends DATA0..DATA3 */
static void test_transmit_four(void)
{
    int sock_fd;
    char buf[8];
    int n = 0;
    QTestState *qts = start_with_serial(&sock_fd);

    uart_init(qts, UARTCR_8N1_TXRX | UARTCR_TDFL(4), 0);
    wr(qts, BDRL, 0x44434241);
    while (n < 4) {
        int r = recv(sock_fd, buf + n, 4 - n, 0);

        g_assert_cmpint(r, >, 0);
        n += r;
    }
    g_assert_cmpmem(buf, 4, "ABCD", 4);
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DTF, ==, UARTSR_DTF);
    close(sock_fd);
    qtest_quit(qts);
}

static void test_receive(void)
{
    int sock_fd;
    QTestState *qts = start_with_serial(&sock_fd);

    qtest_irq_intercept_out_named(qts, "/machine/soc/linflexd_1",
                                  "sysbus-irq");
    uart_init(qts, UARTCR_8N1_TXRX, 0);
    wr(qts, LINIER, LINIER_DRIE | LINIER_BOIE);

    g_assert_cmpint(send(sock_fd, "xy", 2, 0), ==, 2);
    wait_flag(qts, UARTSR, UARTSR_DRF);
    g_assert_cmphex(rd(qts, BDRM) & 0xff, ==, 'x');
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_RMB, ==, UARTSR_RMB);
    g_assert_true(qtest_get_irq(qts, IRQ_RX));

    /* The next byte waits while DRF is set */
    g_usleep(50 * 1000);
    g_assert_cmphex(rd(qts, BDRM) & 0xff, ==, 'x');

    /*
     * Clear DRF only: the next frame finds RMB set, BOF, overwrite.
     * The waiting byte may arrive right after the write, so the receive
     * interrupt is not looked at here: it may already be set again. The
     * end of this test checks that clearing DRF lowers it, with no byte
     * waiting.
     */
    wr(qts, UARTSR, UARTSR_DRF);
    wait_flag(qts, UARTSR, UARTSR_DRF);
    g_assert_true(qtest_get_irq(qts, IRQ_RX));
    g_assert_cmphex(rd(qts, BDRM) & 0xff, ==, 'y');
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_BOF, ==, UARTSR_BOF);
    g_assert_true(qtest_get_irq(qts, IRQ_ERR));
    wr(qts, UARTSR, UARTSR_DRF | UARTSR_RMB | UARTSR_BOF);
    g_assert_false(qtest_get_irq(qts, IRQ_ERR));
    g_assert_false(qtest_get_irq(qts, IRQ_RX));

    /* BDRM is read-only in UART mode: the write is a transfer error */
    wr(qts, BDRM, 0x12345678);
    g_assert_cmphex(rd(qts, BDRM) & 0xff, ==, 'y');

    close(sock_fd);
    qtest_quit(qts);
}

/* RDFL = 2 bytes: DRF after the second byte; RBLM discards on overrun */
static void test_receive_two_locked(void)
{
    int sock_fd;
    QTestState *qts = start_with_serial(&sock_fd);

    uart_init(qts, UARTCR_8N1_TXRX | UARTCR_RDFL(2), LINCR1_RBLM);
    g_assert_cmpint(send(sock_fd, "pq", 2, 0), ==, 2);
    wait_flag(qts, UARTSR, UARTSR_DRF);
    g_assert_cmphex(rd(qts, BDRM) & 0xffff, ==, ('q' << 8) | 'p');

    /* RMB still set and RBLM on: the next frame is discarded */
    wr(qts, UARTSR, UARTSR_DRF);
    g_assert_cmpint(send(sock_fd, "rs", 2, 0), ==, 2);
    wait_flag(qts, UARTSR, UARTSR_BOF);
    g_assert_cmphex(rd(qts, BDRM) & 0xffff, ==, ('q' << 8) | 'p');
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DRF, ==, 0);

    close(sock_fd);
    qtest_quit(qts);
}

/* Loop back: the receiver sees the transmitter */
static void test_loopback(void)
{
    QTestState *qts = start();

    uart_init(qts, UARTCR_8N1_TXRX, LINCR1_LBKM);
    qtest_writeb(qts, LINFLEXD1 + BDRL + 3, 0x5A);
    g_assert_cmphex(rd(qts, UARTSR) & (UARTSR_DTF | UARTSR_DRF), ==,
                    UARTSR_DTF | UARTSR_DRF);
    g_assert_cmphex(rd(qts, BDRM) & 0xff, ==, 0x5A);
    qtest_quit(qts);
}

/* Entering Initialization mode clears DRF, DTF and RMB */
static void test_init_clears_flags(void)
{
    QTestState *qts = start();

    uart_init(qts, UARTCR_8N1_TXRX, LINCR1_LBKM);
    qtest_writeb(qts, LINFLEXD1 + BDRL + 3, 0x33);
    g_assert_cmphex(rd(qts, UARTSR) & 0x206, ==, 0x206);
    wr(qts, LINCR1, rd(qts, LINCR1) | LINCR1_INIT);
    g_assert_cmphex(rd(qts, UARTSR) & 0x206, ==, 0);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    make_boot_image();

    qtest_add_func("/mpc5744p-linflexd/reset-values", test_reset_values);
    qtest_add_func("/mpc5744p-linflexd/modes", test_modes);
    qtest_add_func("/mpc5744p-linflexd/uartcr-rules", test_uartcr_rules);
    qtest_add_func("/mpc5744p-linflexd/transmit", test_transmit);
    qtest_add_func("/mpc5744p-linflexd/transmit-four", test_transmit_four);
    qtest_add_func("/mpc5744p-linflexd/receive", test_receive);
    qtest_add_func("/mpc5744p-linflexd/receive-two-locked",
                   test_receive_two_locked);
    qtest_add_func("/mpc5744p-linflexd/loopback", test_loopback);
    qtest_add_func("/mpc5744p-linflexd/init-clears-flags",
                   test_init_clears_flags);

    ret = g_test_run();
    unlink(boot_image);
    g_free(boot_image);
    return ret;
}
