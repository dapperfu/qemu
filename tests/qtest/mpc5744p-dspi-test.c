/*
 * qtest for the MPC5744P DSPI (MPC5744PRM Rev. 6 chapter 49)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * The test is the firmware: it routes DSPI_2 to PA0 (SCK), PA1 (SOUT),
 * PA2 (SIN, IMCR47) and PA3 (CS0) as MPC5744PRM Table 4-9 allows, and
 * drives the module through its registers. The protocol clock is IRCOSC,
 * 16 MHz, so with PBR = 2 and BR = 2 SCK runs at 4 MHz.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define SIUL2       0xFFFC0000
#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define IMCR(n)     (SIUL2 + 0xA40 + 4 * (n))
#define MSCR_OBE    0x02000000
#define MSCR_IBE    0x00080000

#define DSPI2       0xFBE70000
#define MCR         (DSPI2 + 0x00)
#define TCR         (DSPI2 + 0x08)
#define CTAR(n)     (DSPI2 + 0x0C + 4 * (n))
#define SR          (DSPI2 + 0x2C)
#define RSER        (DSPI2 + 0x30)
#define PUSHR       (DSPI2 + 0x34)
#define POPR        (DSPI2 + 0x38)
#define TXFR(n)     (DSPI2 + 0x3C + 4 * (n))
#define RXFR(n)     (DSPI2 + 0x7C + 4 * (n))

#define MCR_MSTR    0x80000000
#define MCR_ROOE    0x01000000
#define MCR_PCSIS0  0x00010000
#define MCR_MDIS    0x00004000
#define MCR_DIS_TXF 0x00002000
#define MCR_CLR_TXF 0x00000800
#define MCR_CLR_RXF 0x00000400
#define MCR_HALT    0x00000001

#define SR_TCF      0x80000000
#define SR_TXRXS    0x40000000
#define SR_EOQF     0x10000000
#define SR_TFFF     0x02000000
#define SR_RFOF     0x00080000
#define SR_RFDF     0x00020000
#define SR_TXCTR(x) (((x) >> 12) & 0xf)
#define SR_RXCTR(x) (((x) >> 4) & 0xf)

#define RSER_TCF_RE     0x80000000
#define RSER_EOQF_RE    0x10000000
#define RSER_TFFF_RE    0x02000000
#define RSER_TFFF_DIRS  0x01000000
#define RSER_RFDF_RE    0x00020000

#define CMD_CONT    0x80000000
#define CMD_EOQ     0x08000000
#define CMD_CTCNT   0x04000000
#define CMD_PCS0    0x00010000

/* Vectors of DSPI_2 (Addendum Table 7-16): the sysbus IRQs in this order */
#define IRQ_TFUF_RFOF   0
#define IRQ_EOQF        1
#define IRQ_TFFF        2
#define IRQ_TCF         3
#define IRQ_RFDF        4

#define PA0 0
#define PA1 1
#define PA2 2
#define PA3 3

static uint32_t ctar(unsigned bits, bool cpol, bool cpha, bool lsbfe,
                     unsigned br)
{
    return ((bits - 1) << 27) | (cpol << 26) | (cpha << 25) |
           (lsbfe << 24) | br;
}

static void route(QTestState *qts)
{
    qtest_writel(qts, MSCR(PA0), MSCR_OBE | 2);
    qtest_writel(qts, MSCR(PA1), MSCR_OBE | 2);
    qtest_writel(qts, MSCR(PA2), MSCR_IBE);
    qtest_writel(qts, IMCR(47), 2);
    qtest_writel(qts, MSCR(PA3), MSCR_OBE | 2);
}

/* A master on CS0 (active low), halted, with CTAR0 = @c */
static void master(QTestState *qts, uint32_t c)
{
    route(qts);
    qtest_writel(qts, MCR, MCR_MSTR | MCR_PCSIS0 | MCR_HALT);
    qtest_writel(qts, CTAR(0), c);
}

static void run(QTestState *qts)
{
    qtest_writel(qts, MCR, qtest_readl(qts, MCR) & ~MCR_HALT);
}

static void test_reset(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    int i;

    /* MPC5744PRM 49.3, the memory map's reset values */
    g_assert_cmphex(qtest_readl(qts, MCR), ==, 0x00004001);
    g_assert_cmphex(qtest_readl(qts, TCR), ==, 0);
    for (i = 0; i < 4; i++) {
        g_assert_cmphex(qtest_readl(qts, CTAR(i)), ==, 0x78000000);
    }
    g_assert_cmphex(qtest_readl(qts, SR), ==, 0x02000000);
    g_assert_cmphex(qtest_readl(qts, RSER), ==, 0);
    g_assert_cmphex(qtest_readl(qts, PUSHR), ==, 0);

    /* Module Disable: PUSHR does not reach the FIFO (49.4.8.2) */
    qtest_writel(qts, PUSHR, CMD_PCS0 | 0x55);
    g_assert_cmpuint(SR_TXCTR(qtest_readl(qts, SR)), ==, 0);
    qtest_quit(qts);
}

/* With no slave, SIN is pulled by nothing: the frames still complete */
static void test_fifo(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    uint32_t sr;
    int i;

    master(qts, ctar(8, 0, 0, 0, 0));
    /* Halted: five entries fill the TX FIFO, a sixth is dropped */
    for (i = 0; i < 6; i++) {
        qtest_writel(qts, PUSHR, CMD_PCS0 | (0x10 + i));
    }
    sr = qtest_readl(qts, SR);
    g_assert_cmpuint(SR_TXCTR(sr), ==, 5);
    g_assert_false(sr & SR_TFFF);
    g_assert_false(sr & SR_TXRXS);
    g_assert_cmphex(qtest_readl(qts, TXFR(0)), ==, CMD_PCS0 | 0x10);
    g_assert_cmphex(qtest_readl(qts, TXFR(4)), ==, CMD_PCS0 | 0x14);

    /* CLR_TXF empties it */
    qtest_writel(qts, MCR, MCR_MSTR | MCR_PCSIS0 | MCR_HALT | MCR_CLR_TXF);
    g_assert_cmpuint(SR_TXCTR(qtest_readl(qts, SR)), ==, 0);
    g_assert_cmphex(qtest_readl(qts, MCR) & MCR_CLR_TXF, ==, 0);

    /*
     * Seven frames, no POPR: five fill the RX FIFO, the sixth waits in
     * the shift register, the seventh starts with both full: RFOF, and
     * with ROOE clear its data is dropped (49.4.2.5.1)
     */
    for (i = 0; i < 5; i++) {
        qtest_writel(qts, PUSHR, CMD_PCS0 | i);
    }
    run(qts);
    qtest_clock_step(qts, 30000);
    qtest_writel(qts, PUSHR, CMD_PCS0 | 5);
    qtest_writel(qts, PUSHR, CMD_PCS0 | 6);
    qtest_clock_step(qts, 30000);
    sr = qtest_readl(qts, SR);
    g_assert_cmpuint(SR_RXCTR(sr), ==, 5);
    g_assert_true(sr & SR_RFOF);
    g_assert_true(sr & SR_RFDF);
    g_assert_true(sr & SR_TCF);
    g_assert_cmphex(qtest_readl(qts, TCR) >> 16, ==, 7);
    for (i = 0; i < 6; i++) {
        qtest_readl(qts, POPR);
    }
    sr = qtest_readl(qts, SR);
    g_assert_cmpuint(SR_RXCTR(sr), ==, 0);
    g_assert_false(sr & SR_RFDF);

    /* The flags clear by writing 1 */
    qtest_writel(qts, SR, SR_RFOF | SR_TCF);
    g_assert_false(qtest_readl(qts, SR) & (SR_RFOF | SR_TCF));

    /* CTCNT clears TCR before its frame */
    qtest_writel(qts, PUSHR, CMD_CTCNT | CMD_PCS0);
    qtest_clock_step(qts, 30000);
    g_assert_cmphex(qtest_readl(qts, TCR) >> 16, ==, 1);
    qtest_quit(qts);
}

static void test_eoq(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    uint32_t sr;

    master(qts, ctar(8, 0, 0, 0, 0));
    run(qts);
    g_assert_true(qtest_readl(qts, SR) & SR_TXRXS);
    qtest_writel(qts, PUSHR, CMD_EOQ | CMD_PCS0 | 1);
    qtest_writel(qts, PUSHR, CMD_PCS0 | 2);
    qtest_clock_step(qts, 30000);

    /* EOQF stops the module after the EOQ frame (49.4.1) */
    sr = qtest_readl(qts, SR);
    g_assert_true(sr & SR_EOQF);
    g_assert_false(sr & SR_TXRXS);
    g_assert_cmpuint(SR_TXCTR(sr), ==, 1);
    g_assert_cmpuint(SR_RXCTR(sr), ==, 1);

    /* Clearing EOQF lets the next frame go */
    qtest_writel(qts, SR, SR_EOQF);
    qtest_clock_step(qts, 30000);
    sr = qtest_readl(qts, SR);
    g_assert_cmpuint(SR_TXCTR(sr), ==, 0);
    g_assert_cmpuint(SR_RXCTR(sr), ==, 2);
    qtest_quit(qts);
}

static void test_irq(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    qtest_irq_intercept_out_named(qts, "/machine/soc/dspi_2", "sysbus-irq");
    master(qts, ctar(8, 0, 0, 0, 0));
    qtest_writel(qts, RSER, RSER_TCF_RE | RSER_EOQF_RE | RSER_RFDF_RE |
                 RSER_TFFF_RE);
    /* TFFF is set while the TX FIFO has room */
    g_assert_true(qtest_get_irq(qts, IRQ_TFFF));
    g_assert_false(qtest_get_irq(qts, IRQ_TCF));
    run(qts);
    qtest_writel(qts, PUSHR, CMD_EOQ | CMD_PCS0 | 0x5a);
    qtest_clock_step(qts, 30000);
    g_assert_true(qtest_get_irq(qts, IRQ_TCF));
    g_assert_true(qtest_get_irq(qts, IRQ_EOQF));
    g_assert_true(qtest_get_irq(qts, IRQ_RFDF));
    g_assert_false(qtest_get_irq(qts, IRQ_TFUF_RFOF));

    qtest_writel(qts, SR, SR_TCF | SR_EOQF);
    g_assert_false(qtest_get_irq(qts, IRQ_TCF));
    g_assert_false(qtest_get_irq(qts, IRQ_EOQF));
    qtest_readl(qts, POPR);
    g_assert_false(qtest_get_irq(qts, IRQ_RFDF));

    /* TFFF_DIRS turns the TFFF request into a DMA request */
    qtest_writel(qts, RSER, RSER_TFFF_RE | RSER_TFFF_DIRS);
    g_assert_false(qtest_get_irq(qts, IRQ_TFFF));
    qtest_quit(qts);
}

static void test_dma(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    qtest_irq_intercept_out_named(qts, "/machine/soc/dspi_2", "dma-tx");
    master(qts, ctar(8, 0, 0, 0, 0));
    g_assert_false(qtest_get_irq(qts, 0));
    qtest_writel(qts, RSER, RSER_TFFF_RE | RSER_TFFF_DIRS);
    g_assert_true(qtest_get_irq(qts, 0));
    qtest_quit(qts);
}

/*
 * A frame of 8 bits with PBR = 2, BR = 2 (SCK 4 MHz, 125 ns a half
 * period) and every delay at its least, 2 clocks or 125 ns (Table 49-3):
 * tCSC + 15 half periods + tASC = 2125 ns
 */
static void test_timing(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    master(qts, ctar(8, 0, 0, 0, 0));
    run(qts);
    qtest_writel(qts, PUSHR, CMD_PCS0 | 0xa5);
    qtest_clock_step(qts, 2100);
    g_assert_false(qtest_readl(qts, SR) & SR_TCF);
    qtest_clock_step(qts, 50);
    g_assert_true(qtest_readl(qts, SR) & SR_TCF);

    /* BR = 128 (0b0111): SCK 62.5 kHz, 8 bits take 120 us and more */
    qtest_writel(qts, SR, SR_TCF);
    qtest_writel(qts, MCR, MCR_MSTR | MCR_PCSIS0 | MCR_HALT);
    qtest_writel(qts, CTAR(0), ctar(8, 0, 0, 0, 7));
    run(qts);
    qtest_writel(qts, PUSHR, CMD_PCS0 | 0xa5);
    qtest_clock_step(qts, 100000);
    g_assert_false(qtest_readl(qts, SR) & SR_TCF);
    qtest_clock_step(qts, 30000);
    g_assert_true(qtest_readl(qts, SR) & SR_TCF);
    qtest_quit(qts);
}

/*
 * A QEMU SSI peripheral on the bus of DSPI_2, an n25q064 flash on PCS0:
 * READ ID (0x9F) in one continuous selection gives its JEDEC ID 20 BA 17
 * (hw/block/m25p80.c). Its answer goes out on the SIN net.
 */
static void test_ssi_flash(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p "
                                 "-device n25q064,bus=dspi2,cs=0");
    static const uint8_t id[] = { 0x20, 0xba, 0x17 };
    int i;

    master(qts, ctar(8, 0, 0, 0, 0));
    run(qts);
    qtest_writel(qts, PUSHR, CMD_CONT | CMD_PCS0 | 0x9f);
    qtest_writel(qts, PUSHR, CMD_CONT | CMD_PCS0);
    qtest_writel(qts, PUSHR, CMD_CONT | CMD_PCS0);
    qtest_writel(qts, PUSHR, CMD_PCS0);
    qtest_clock_step(qts, 30000);
    g_assert_cmpuint(SR_RXCTR(qtest_readl(qts, SR)), ==, 4);
    qtest_readl(qts, POPR);
    for (i = 0; i < 3; i++) {
        g_assert_cmphex(qtest_readl(qts, POPR), ==, id[i]);
    }

    /* PCS0 not routed to a pad: the flash is never selected */
    qtest_writel(qts, MSCR(PA3), 0);
    qtest_writel(qts, PUSHR, CMD_CONT | CMD_PCS0 | 0x9f);
    qtest_writel(qts, PUSHR, CMD_PCS0);
    qtest_clock_step(qts, 30000);
    qtest_readl(qts, POPR);
    g_assert_cmphex(qtest_readl(qts, POPR), ==, 0);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/mpc5744p-dspi/reset", test_reset);
    qtest_add_func("/mpc5744p-dspi/fifo", test_fifo);
    qtest_add_func("/mpc5744p-dspi/eoq", test_eoq);
    qtest_add_func("/mpc5744p-dspi/irq", test_irq);
    qtest_add_func("/mpc5744p-dspi/dma", test_dma);
    qtest_add_func("/mpc5744p-dspi/timing", test_timing);
    qtest_add_func("/mpc5744p-dspi/ssi-flash", test_ssi_flash);
    return g_test_run();
}
