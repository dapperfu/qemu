/*
 * qtest for the MPC5744P LINFlexD in UART buffer mode and LIN mode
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
#include "qobject/qdict.h"

#define LINFLEXD0   0xFBE84000      /* serial0: OpenSDA on Rev. E1 */
#define LINFLEXD1   0xFFE90000
/* The instance under test, the one on serial0 */
#define DUT         LINFLEXD0
#define DUT_PATH    "/machine/soc/linflexd_0"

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

/*
 * The pins of LINFlexD_0 on the DEVKIT: TXD on PB2, RXD from PB3
 * (MPC5744PRM Table 4-7: MSCR18 SSS 1, IMCR165 SSS 1)
 */
#define SIUL2_PATH  "/machine/soc/siul2"
#define SIUL2       0xFFFC0000
#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define IMCR(n)     (SIUL2 + 0xA40 + 4 * (n))
#define MSCR_OBE    0x02000000
#define MSCR_IBE    0x00080000
#define PAD_TXD     18
#define PAD_RXD     19
#define IMCR_RXD    165
/* pad-drive (hw/gpio/mpc57xx_siul2.h): a module drives the pad high */
#define DRIVE_HIGH      0x02
#define DRIVE_MODULE    0x80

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

/* Route TXD and RXD of LINFlexD_0 to their pads, as firmware must */
static void mux(QTestState *qts, bool tx, bool rx)
{
    qtest_writel(qts, MSCR(PAD_TXD), tx ? MSCR_OBE | 1 : 0);
    qtest_writel(qts, MSCR(PAD_RXD), MSCR_IBE);
    qtest_writel(qts, IMCR(IMCR_RXD), rx ? 1 : 0);
}

static QTestState *start(void)
{
    QTestState *qts = qtest_initf(MACHINE_ARGS, boot_image);

    mux(qts, true, true);
    return qts;
}

static QTestState *start_unrouted(int *sock_fd)
{
    g_autofree char *args = g_strdup_printf(MACHINE_ARGS, boot_image);

    return qtest_init_with_serial(args, sock_fd);
}

static QTestState *start_with_serial(int *sock_fd)
{
    QTestState *qts = start_unrouted(sock_fd);

    mux(qts, true, true);
    return qts;
}

static int pad_drive(QTestState *qts, int pad)
{
    g_autofree char *prop = g_strdup_printf("drive[%d]", pad);
    QDict *rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                           "{ 'path': %s, 'property': %s } }",
                           SIUL2_PATH, prop);
    int val = qdict_get_int(rsp, "return");

    qobject_unref(rsp);
    return val;
}

static uint32_t rd(QTestState *qts, uint32_t reg)
{
    return qtest_readl(qts, DUT + reg);
}

static void wr(QTestState *qts, uint32_t reg, uint32_t val)
{
    qtest_writel(qts, DUT + reg, val);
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

    qtest_irq_intercept_out_named(qts, DUT_PATH,
                                  "sysbus-irq");
    uart_init(qts, UARTCR_8N1_TXRX, 0);

    /* A byte store to DATA0, as the DEVKIT example does */
    qtest_writeb(qts, DUT + BDRL + 3, 'A');
    g_assert_cmpint(recv(sock_fd, buf, 1, 0), ==, 1);
    g_assert_cmpint(buf[0], ==, 'A');
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DTF, ==, UARTSR_DTF);
    g_assert_false(qtest_get_irq(qts, IRQ_TX));

    /* DTF is write-1-to-clear; with DTIE it raises the TX line */
    wr(qts, UARTSR, UARTSR_DTF);
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DTF, ==, 0);
    wr(qts, LINIER, LINIER_DTIE);
    qtest_writeb(qts, DUT + BDRL + 3, 'B');
    g_assert_cmpint(recv(sock_fd, buf, 1, 0), ==, 1);
    g_assert_cmpint(buf[0], ==, 'B');
    g_assert_true(qtest_get_irq(qts, IRQ_TX));
    wr(qts, UARTSR, UARTSR_DTF);
    g_assert_false(qtest_get_irq(qts, IRQ_TX));

    /* Writing DATA1-DATA3 alone sends nothing */
    qtest_writeb(qts, DUT + BDRL + 2, 'x');
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DTF, ==, 0);

    close(sock_fd);
    qtest_quit(qts);
}

/*
 * The UART reaches the serial port only through its pads: MSCR[SSS] and
 * OBE for TXD, IMCR[SSS] and the pad's IBE for RXD (MPC5744PRM 16.2.11,
 * 16.2.12, Table 4-9: IMCR SSS 0 is "Disable"). Firmware that skips the
 * pin setup sends and hears nothing, as on the board.
 */
static void test_pins(void)
{
    int sock_fd;
    char buf[8];
    QTestState *qts = start_unrouted(&sock_fd);

    uart_init(qts, UARTCR_8N1_TXRX, 0);

    /* Not routed: the frame goes out of the UART but reaches no pin */
    g_assert_cmpint(pad_drive(qts, PAD_TXD) & DRIVE_MODULE, ==, 0);
    qtest_writeb(qts, DUT + BDRL + 3, 'A');
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DTF, ==, UARTSR_DTF);
    wr(qts, UARTSR, UARTSR_DTF);
    g_assert_cmpint(send(sock_fd, "z", 1, 0), ==, 1);
    g_usleep(50 * 1000);
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DRF, ==, 0);

    /* TXD on PB2: the pad shows the idle (recessive) high of TXD */
    mux(qts, true, false);
    g_assert_cmphex(pad_drive(qts, PAD_TXD), ==, DRIVE_MODULE | DRIVE_HIGH);
    qtest_writeb(qts, DUT + BDRL + 3, 'B');
    g_assert_cmpint(recv(sock_fd, buf, 1, 0), ==, 1);
    g_assert_cmpint(buf[0], ==, 'B');
    g_assert_cmphex(rd(qts, UARTSR) & UARTSR_DRF, ==, 0);

    /* RXD from PB3 */
    mux(qts, true, true);
    g_assert_cmpint(send(sock_fd, "y", 1, 0), ==, 1);
    wait_flag(qts, UARTSR, UARTSR_DRF);
    g_assert_cmphex(rd(qts, BDRM) & 0xff, ==, 'y');

    /* GPIO function on PB2 again: the module lets go of the pad */
    qtest_writel(qts, MSCR(PAD_TXD), MSCR_OBE);
    g_assert_cmpint(pad_drive(qts, PAD_TXD) & DRIVE_MODULE, ==, 0);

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

    qtest_irq_intercept_out_named(qts, DUT_PATH,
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
    qtest_writeb(qts, DUT + BDRL + 3, 0x5A);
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
    qtest_writeb(qts, DUT + BDRL + 3, 0x33);
    g_assert_cmphex(rd(qts, UARTSR) & 0x206, ==, 0x206);
    wr(qts, LINCR1, rd(qts, LINCR1) | LINCR1_INIT);
    g_assert_cmphex(rd(qts, UARTSR) & 0x206, ==, 0);
    qtest_quit(qts);
}

/*
 * LIN mode (MPC5744PRM 52.3.2 and 52.3.3). A frame is on the chardev what
 * a UART on the bus would see: 0x00 for the break, 0x55, the protected
 * identifier, the data and the checksum. The values are those of the NXP
 * LIN examples for the board: "Hello   " to identifier 0x35 and
 * "World   " from identifier 0x15, with the enhanced checksum.
 */
#define LINCR1_MME      0x00000010
#define LINCR1_BF       0x00000080
#define LINCR1_MBL13    0x00000300
#define LINIER_HRIE     0x00000001
#define LINSR_HRF       0x00000001
#define LINSR_DTF       0x00000002
#define LINSR_DRF       0x00000004
#define LINSR_RMB       0x00000200
#define LINESR_BOF      0x00000080
#define LINESR_IDPEF    0x00000200
#define LINESR_CEF      0x00001000
#define LINESR_BEF      0x00002000
#define LINESR_OCF      0x00004000
#define LINCR2_HTRQ     0x00000100
#define LINCR2_DTRQ     0x00000400
#define LINCR2_DDRQ     0x00000800
#define BIDR_TX8        0x00001E00  /* DFL = 7, DIR = 1, enhanced checksum */
#define BIDR_RX8        0x00001C00  /* DFL = 7, DIR = 0, enhanced checksum */

#define INTC_CPR        0xFC040010
#define INTC_IACKR      0xFC040020
#define INTC_EOIR       0xFC040030
#define INTC_PSR(n)     (0xFC040060 + 2 * (n))
#define INTC_PSR_CPU0   0x8000

#define SWT0_CR         0xFC050000
#define SWT0_SR         0xFC050010

#define PID_35          0xF5
#define PID_15          0x55
#define PID_22          0xE2
#define PID_23          0xA3
#define HELLO_L         0x6C6C6548  /* "Hell" */
#define HELLO_M         0x2020206F  /* "o   " */
#define WORLD_L         0x6C726F57  /* "Worl" */
#define WORLD_M         0x20202064  /* "d   " */

static const uint8_t hello_35[] = { 'H', 'e', 'l', 'l', 'o', ' ', ' ', ' ',
                                    0xB3 };
static const uint8_t world_15[] = { 'W', 'o', 'r', 'l', 'd', ' ', ' ', ' ',
                                    0x40 };

/* The LIN examples' initLINFlexD_0: 10417 baud from 80 MHz */
static void lin_init(QTestState *qts, uint32_t lincr1)
{
    wr(qts, LINCR1, lincr1 | LINCR1_INIT);
    wr(qts, LINIBRR, 480);
    wr(qts, LINFBRR, 0);
    wr(qts, LINCR1, lincr1);
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 2);
}

static QTestState *start_lin(int *sock_fd, bool echo)
{
    g_autofree char *img = g_strdup_printf(MACHINE_ARGS, boot_image);
    g_autofree char *args =
        g_strdup_printf("%s -global mpc5744p-linflexd.echo=%s", img,
                        echo ? "on" : "off");
    QTestState *qts;

    qts = qtest_init_with_serial(args, sock_fd);
    mux(qts, true, true);
    /*
     * These tests step the clock past the SWT_0 timeout: unlock the
     * watchdog and stop it, as the startup code of an image does.
     */
    qtest_writel(qts, SWT0_SR, 0xC520);
    qtest_writel(qts, SWT0_SR, 0xD928);
    qtest_writel(qts, SWT0_CR, 0xFF00010A);
    return qts;
}

static void lin_expect(int sock_fd, const uint8_t *bytes, int len)
{
    uint8_t buf[16];
    int n = 0;

    g_assert_cmpint(len, <=, sizeof(buf));
    while (n < len) {
        int r = recv(sock_fd, buf + n, len - n, 0);

        g_assert_cmpint(r, >, 0);
        n += r;
    }
    g_assert_cmpmem(buf, len, bytes, len);
}

/* Received bytes come in at one each character time, 960 us here */
static bool lin_run(QTestState *qts, uint32_t reg, uint32_t flag, int ms)
{
    while (ms-- > 0) {
        if (rd(qts, reg) & flag) {
            return true;
        }
        g_usleep(1000);
        qtest_clock_step(qts, 1000000);
    }
    return rd(qts, reg) & flag;
}

static void lin_send(int sock_fd, const uint8_t *bytes, int len)
{
    g_assert_cmpint(send(sock_fd, bytes, len, 0), ==, len);
}

static void lin_send_header(int sock_fd, uint8_t pid)
{
    const uint8_t hdr[] = { 0x00, 0x55, pid };

    lin_send(sock_fd, hdr, sizeof(hdr));
}

static void test_lin_master(void)
{
    static const uint8_t hdr_35[] = { 0x00, 0x55, PID_35 };
    static const uint8_t hdr_15[] = { 0x00, 0x55, PID_15 };
    uint8_t bad[sizeof(world_15)];
    int sock_fd;
    QTestState *qts = start_lin(&sock_fd, true);

    lin_init(qts, LINCR1_MME | LINCR1_MBL13);

    /* The master sends the header and the response */
    wr(qts, BDRM, HELLO_M);
    wr(qts, BDRL, HELLO_L);
    wr(qts, BIDR, BIDR_TX8 | 0x35);
    wr(qts, LINCR2, rd(qts, LINCR2) | LINCR2_HTRQ);
    lin_expect(sock_fd, hdr_35, sizeof(hdr_35));
    lin_expect(sock_fd, hello_35, sizeof(hello_35));
    /* DTF comes when the frame has had the time to go out, 124 bits */
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==, 0x8000);
    g_assert_cmphex(rd(qts, LINCR2) & 0x1f00, ==, LINCR2_HTRQ | LINCR2_DTRQ);
    qtest_clock_step(qts, 123 * 96000);
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==, 0x8000);
    qtest_clock_step(qts, 96000);
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==, 0x2000 | LINSR_DTF);
    g_assert_cmphex(rd(qts, LINESR), ==, 0);
    g_assert_cmphex(rd(qts, LINCR2), ==, 0x00006000);
    g_assert_cmphex(rd(qts, LINCFR), ==, 0xB3);
    wr(qts, LINSR, LINSR_DTF);

    /* The master sends the header, a slave the response */
    wr(qts, BIDR, BIDR_RX8 | 0x15);
    wr(qts, LINCR2, rd(qts, LINCR2) | LINCR2_HTRQ);
    lin_expect(sock_fd, hdr_15, sizeof(hdr_15));
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 7);
    lin_send(sock_fd, world_15, sizeof(world_15));
    g_assert_true(lin_run(qts, LINSR, LINSR_DRF, 50));
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==,
                    0x2000 | LINSR_DRF | LINSR_RMB);
    g_assert_cmphex(rd(qts, BDRL), ==, WORLD_L);
    g_assert_cmphex(rd(qts, BDRM), ==, WORLD_M);
    g_assert_cmphex(rd(qts, LINESR), ==, 0);
    wr(qts, LINSR, LINSR_DRF | LINSR_RMB);

    /* A response with a wrong checksum */
    memcpy(bad, world_15, sizeof(bad));
    bad[8] ^= 1;
    wr(qts, LINCR2, rd(qts, LINCR2) | LINCR2_HTRQ);
    lin_expect(sock_fd, hdr_15, sizeof(hdr_15));
    lin_send(sock_fd, bad, sizeof(bad));
    g_assert_true(lin_run(qts, LINESR, LINESR_CEF, 50));
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==, 0x2000);
    wr(qts, LINESR, LINESR_CEF);

    /* No response: the timeout ends the frame (LINTCSR[IOT] = 1) */
    wr(qts, LINCR2, rd(qts, LINCR2) | LINCR2_HTRQ);
    lin_expect(sock_fd, hdr_15, sizeof(hdr_15));
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 7);
    qtest_clock_step(qts, 30 * 1000000);
    g_assert_cmphex(rd(qts, LINESR), ==, LINESR_OCF);
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 2);

    close(sock_fd);
    qtest_quit(qts);
}

static void test_lin_slave(void)
{
    int sock_fd;
    QTestState *qts = start_lin(&sock_fd, true);

    qtest_irq_intercept_out_named(qts, DUT_PATH,
                                  "sysbus-irq");
    lin_init(qts, LINCR1_BF | LINCR1_MBL13);
    wr(qts, LINIER, LINIER_HRIE);

    /* A frame for this node: software sets the length after the header */
    lin_send_header(sock_fd, PID_35);
    g_assert_true(lin_run(qts, LINSR, LINSR_HRF, 50));
    g_assert_true(qtest_get_irq(qts, IRQ_RX));
    g_assert_cmphex(rd(qts, BIDR) & 0x3f, ==, 0x35);
    g_assert_cmphex(rd(qts, IFMI), ==, 0);
    wr(qts, LINSR, LINSR_HRF);
    g_assert_false(qtest_get_irq(qts, IRQ_RX));
    wr(qts, BIDR, BIDR_RX8 | 0x35);
    lin_send(sock_fd, hello_35, sizeof(hello_35));
    g_assert_true(lin_run(qts, LINSR, LINSR_DRF, 50));
    g_assert_cmphex(rd(qts, BDRL), ==, HELLO_L);
    g_assert_cmphex(rd(qts, BDRM), ==, HELLO_M);
    g_assert_cmphex(rd(qts, LINESR), ==, 0);
    wr(qts, LINSR, LINSR_DRF | LINSR_RMB);

    /* A frame this node answers; DTRQ needs HRF */
    wr(qts, LINCR2, rd(qts, LINCR2) | LINCR2_DTRQ);
    g_assert_cmphex(rd(qts, LINSR) & LINSR_DTF, ==, 0);
    lin_send_header(sock_fd, PID_15);
    g_assert_true(lin_run(qts, LINSR, LINSR_HRF, 50));
    g_assert_cmphex(rd(qts, BIDR) & 0x3f, ==, 0x15);
    wr(qts, BDRL, WORLD_L);
    wr(qts, BDRM, WORLD_M);
    wr(qts, BIDR, BIDR_TX8 | 0x15);
    wr(qts, LINCR2, rd(qts, LINCR2) | LINCR2_DTRQ);
    lin_expect(sock_fd, world_15, sizeof(world_15));
    /*
     * The slave example clears HRF now with a read-modify-write of LINSR;
     * DTF must not be set yet or that would clear it too.
     */
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==, 0x8000 | LINSR_HRF);
    wr(qts, LINSR, rd(qts, LINSR) | LINSR_HRF);
    g_assert_true(lin_run(qts, LINSR, LINSR_DTF, 20));
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==, 0x2000 | LINSR_DTF);
    g_assert_cmphex(rd(qts, LINCR2), ==, 0x00006000);
    wr(qts, LINSR, LINSR_DTF);

    /* A frame for another node, discarded */
    lin_send_header(sock_fd, PID_22);
    g_assert_true(lin_run(qts, LINSR, LINSR_HRF, 50));
    wr(qts, LINCR2, rd(qts, LINCR2) | LINCR2_DDRQ);
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==, 0x2000);

    /* A wrong identifier parity (LINCR2[IOPE] = 1) */
    lin_send_header(sock_fd, PID_35 ^ 0x80);
    g_assert_true(lin_run(qts, LINESR, LINESR_IDPEF, 50));
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==, 0x2000);
    g_assert_false(qtest_get_irq(qts, IRQ_ERR));

    close(sock_fd);
    qtest_quit(qts);
}

/* An identifier filter gives the length; no HRF for a receive filter */
static void test_lin_filter(void)
{
    int sock_fd;
    QTestState *qts = start_lin(&sock_fd, true);
    uint8_t frame[] = { 0x11, 0x22, 0 };

    wr(qts, LINCR1, LINCR1_MBL13 | LINCR1_INIT);
    wr(qts, IFCR0 + 4, 0x0400 | 0x22);      /* two bytes, receive */
    wr(qts, IFER, 0x2);
    lin_init(qts, LINCR1_MBL13);

    /* No match and BF = 0: the header is dropped */
    lin_send_header(sock_fd, PID_23);
    g_assert_false(lin_run(qts, LINSR, LINSR_HRF, 10));
    g_assert_cmpuint(LINSR_LINS(rd(qts, LINSR)), ==, 2);

    /* 0x33 + PID 0xE2 = 0x115 -> 0x16, inverted 0xE9 */
    frame[2] = 0xE9;
    lin_send_header(sock_fd, PID_22);
    lin_send(sock_fd, frame, sizeof(frame));
    g_assert_true(lin_run(qts, LINSR, LINSR_DRF, 50));
    g_assert_cmphex(rd(qts, LINSR) & LINSR_HRF, ==, 0);
    g_assert_cmphex(rd(qts, IFMI), ==, 2);
    g_assert_cmphex(rd(qts, BIDR), ==, 0x0400 | 0x22);
    g_assert_cmphex(rd(qts, BDRL) & 0xffff, ==, 0x2211);

    close(sock_fd);
    qtest_quit(qts);
}

/*
 * With nothing to bring TXD back to RXD the transmitter sees a bit error
 * on the break and gives up (LINCR2[IOBE] = 1). Loop back mode needs no
 * transceiver; the master then receives its own frame.
 */
static void test_lin_bit_error(void)
{
    static const uint8_t brk[] = { 0x00 };
    static const uint8_t hdr_35[] = { 0x00, 0x55, PID_35 };
    int sock_fd;
    QTestState *qts = start_lin(&sock_fd, false);

    lin_init(qts, LINCR1_MME | LINCR1_MBL13);
    wr(qts, BDRM, HELLO_M);
    wr(qts, BDRL, HELLO_L);
    wr(qts, BIDR, BIDR_TX8 | 0x35);
    wr(qts, LINCR2, rd(qts, LINCR2) | LINCR2_HTRQ);
    g_assert_cmphex(rd(qts, LINESR), ==, LINESR_BEF);
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==, 0x2000);
    lin_expect(sock_fd, brk, sizeof(brk));
    wr(qts, LINESR, LINESR_BEF);

    lin_init(qts, LINCR1_MME | LINCR1_MBL13 | LINCR1_LBKM | LINCR1_BF);
    wr(qts, LINCR2, rd(qts, LINCR2) | LINCR2_HTRQ);
    g_assert_cmphex(rd(qts, LINESR), ==, 0);
    g_assert_true(lin_run(qts, LINSR, LINSR_DTF, 20));
    g_assert_cmphex(rd(qts, LINSR) & 0xf207, ==,
                    0x2000 | LINSR_HRF | LINSR_DTF | LINSR_DRF | LINSR_RMB);
    lin_expect(sock_fd, hdr_35, sizeof(hdr_35));
    lin_expect(sock_fd, hello_35, sizeof(hello_35));

    close(sock_fd);
    qtest_quit(qts);
}

/* The RXI, TXI and ERR vectors of both instances (MPC5744PRM Table 7-16) */
static void test_intc_vectors(void)
{
    static const struct {
        uint32_t base;
        unsigned vector;
    } inst[] = { { LINFLEXD0, 376 }, { LINFLEXD1, 380 } };
    QTestState *qts = start();
    int i;

    qtest_writel(qts, INTC_CPR, 0);
    for (i = 0; i < ARRAY_SIZE(inst); i++) {
        uint32_t base = inst[i].base;
        unsigned rxi = inst[i].vector, txi = rxi + 1, err = rxi + 2;

        qtest_writew(qts, INTC_PSR(rxi), INTC_PSR_CPU0 | 1);
        qtest_writew(qts, INTC_PSR(txi), INTC_PSR_CPU0 | 2);
        qtest_writew(qts, INTC_PSR(err), INTC_PSR_CPU0 | 3);

        /* UART loop back, one byte: DTF and DRF, then a second for BOF */
        qtest_writel(qts, base + LINCR1, LINCR1_LBKM | LINCR1_INIT);
        qtest_writel(qts, base + UARTCR, UARTCR_UART);
        qtest_writel(qts, base + UARTCR, UARTCR_8N1_TXRX);
        qtest_writel(qts, base + LINCR1, LINCR1_LBKM);
        qtest_writeb(qts, base + BDRL + 3, 0x11);
        qtest_writeb(qts, base + BDRL + 3, 0x22);

        qtest_writel(qts, base + LINIER, LINIER_DRIE);
        g_assert_cmphex(qtest_readl(qts, INTC_IACKR) >> 2, ==, rxi);
        qtest_writel(qts, base + LINIER, LINIER_DTIE);
        g_assert_cmphex(qtest_readl(qts, INTC_IACKR) >> 2, ==, txi);
        qtest_writel(qts, base + LINIER, LINIER_BOIE);
        g_assert_cmphex(qtest_readl(qts, INTC_IACKR) >> 2, ==, err);
        qtest_writel(qts, base + LINIER, 0);
        qtest_writel(qts, INTC_EOIR, 0);
        qtest_writel(qts, INTC_EOIR, 0);
        qtest_writel(qts, INTC_EOIR, 0);
    }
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
    qtest_add_func("/mpc5744p-linflexd/pins", test_pins);
    qtest_add_func("/mpc5744p-linflexd/receive", test_receive);
    qtest_add_func("/mpc5744p-linflexd/receive-two-locked",
                   test_receive_two_locked);
    qtest_add_func("/mpc5744p-linflexd/loopback", test_loopback);
    qtest_add_func("/mpc5744p-linflexd/init-clears-flags",
                   test_init_clears_flags);
    qtest_add_func("/mpc5744p-linflexd/intc-vectors", test_intc_vectors);
    qtest_add_func("/mpc5744p-linflexd/lin-master", test_lin_master);
    qtest_add_func("/mpc5744p-linflexd/lin-slave", test_lin_slave);
    qtest_add_func("/mpc5744p-linflexd/lin-filter", test_lin_filter);
    qtest_add_func("/mpc5744p-linflexd/lin-bit-error", test_lin_bit_error);

    ret = g_test_run();
    unlink(boot_image);
    g_free(boot_image);
    return ret;
}
