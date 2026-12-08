/*
 * qtest for the MPC5744P System Integration Unit Lite2 (SIUL2)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * Expected values come from MPC5744PRM Rev. 6 chapter 16, Table 4-7 (the
 * REQ pads) and 7.4.1.2 (MIDR1 and MIDR2).
 * The machine has no boot image: it stays in static mode with the core
 * halted, which these registers do not depend on. The tests use pads the
 * DEVKIT leaves to its headers.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define SIUL2_PATH  "/machine/soc/siul2"

#define SIUL2       0xFFFC0000
#define MIDR1       (SIUL2 + 0x04)
#define MIDR2       (SIUL2 + 0x08)
#define DISR0       (SIUL2 + 0x10)
#define DIRER0      (SIUL2 + 0x18)
#define DIRSR0      (SIUL2 + 0x20)
#define IREER0      (SIUL2 + 0x28)
#define IFEER0      (SIUL2 + 0x30)
#define IFMCR(n)    (SIUL2 + 0x40 + 4 * (n))
#define IFCPR       (SIUL2 + 0xC0)
#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define IMCR(n)     (SIUL2 + 0xA40 + 4 * (n))
#define GPDO(n)     (SIUL2 + 0x1300 + (n))
#define GPDI(n)     (SIUL2 + 0x1500 + (n))
#define PGPDO(n)    (SIUL2 + 0x1700 + 2 * (n))
#define PGPDI(n)    (SIUL2 + 0x1740 + 2 * (n))
#define MPGPDO(n)   (SIUL2 + 0x1780 + 4 * (n))

#define MSCR_OBE    0x02000000
#define MSCR_ODE    0x01000000
#define MSCR_IBE    0x00080000
#define MSCR_PUS    0x00020000
#define MSCR_PUE    0x00010000
#define MSCR_INV    0x00008000
#define MSCR_RESET  0x00840000

#define PAD(port, n)    (((port) - 'A') * 16 + (n))
#define NUM_PADS        155

/* REQ0 is PA0 and REQ9 is PA10 (Table 4-7) */
#define IMCR_REQ(n)     IMCR(173 + (n))

/* The ports below J[10] that have no pad (MPC5744PRM Table 4-8) */
static const uint8_t no_pad[] = {
    PAD('C', 3),  PAD('C', 8),  PAD('C', 9),  PAD('D', 13), PAD('D', 15),
    PAD('E', 1),  PAD('E', 3),  PAD('E', 8),  PAD('F', 1),  PAD('F', 2),
    PAD('G', 0),  PAD('G', 1),  PAD('G', 12), PAD('G', 13), PAD('G', 14),
    PAD('G', 15), PAD('H', 0),  PAD('H', 1),  PAD('H', 2),  PAD('H', 3),
};

static bool has_pad(int pad)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(no_pad); i++) {
        if (no_pad[i] == pad) {
            return false;
        }
    }
    return true;
}

static void pad_in(QTestState *qts, int pad, int level)
{
    qtest_set_irq_in(qts, SIUL2_PATH, "pad-in", pad, level);
}

static void test_reset_values(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    int i;

    g_assert_cmphex(qtest_readl(qts, MIDR1), ==, 0x57443413);
    g_assert_cmphex(qtest_readl(qts, MIDR2), ==, 0x39005000);
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 0);
    g_assert_cmphex(qtest_readl(qts, DIRER0), ==, 0);
    g_assert_cmphex(qtest_readl(qts, IFCPR), ==, 0);
    for (i = 0; i < NUM_PADS; i++) {
        if (has_pad(i)) {
            g_assert_cmphex(qtest_readl(qts, MSCR(i)), ==, MSCR_RESET);
        }
        g_assert_cmphex(qtest_readb(qts, GPDO(i)), ==, 0);
    }
    for (i = 32; i < 234; i++) {
        g_assert_cmphex(qtest_readl(qts, IMCR(i)), ==, 0);
    }

    /* The ID registers are read-only, the reserved bits read 0 */
    qtest_writel(qts, MIDR1, 0);
    g_assert_cmphex(qtest_readl(qts, MIDR1), ==, 0x57443413);
    qtest_writel(qts, MSCR(0), 0xFFFFFFFF);
    g_assert_cmphex(qtest_readl(qts, MSCR(0)), ==, 0x33CF800F);
    qtest_writel(qts, IMCR(165), 0xFFFFFFFF);
    g_assert_cmphex(qtest_readl(qts, IMCR(165)), ==, 0x0000800F);
    qtest_writel(qts, IFMCR(31), 0xFFFFFFFF);
    g_assert_cmphex(qtest_readl(qts, IFMCR(31)), ==, 0xF);
    qtest_quit(qts);
}

static void test_output(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    int pa3 = PAD('A', 3);
    int pb6 = PAD('B', 6);
    int pb9 = PAD('B', 9);

    qtest_irq_intercept_out_named(qts, SIUL2_PATH, "pad-out");

    /* PB9 is GPI[25], input only (Table 4-7): OBE does not make it drive */
    qtest_writel(qts, MSCR(pb9), MSCR_OBE);
    qtest_writew(qts, PGPDO(1), 0x0040);
    g_assert_false(qtest_get_irq(qts, pb9));
    qtest_writew(qts, PGPDO(1), 0);

    /* PDO does not reach the pad while the output buffer is off */
    qtest_writeb(qts, GPDO(pa3), 1);
    g_assert_false(qtest_get_irq(qts, pa3));
    qtest_writel(qts, MSCR(pa3), MSCR_OBE);
    g_assert_true(qtest_get_irq(qts, pa3));
    /* The pad is not read back without the input buffer */
    g_assert_cmphex(qtest_readb(qts, GPDI(pa3)), ==, 0);
    qtest_writel(qts, MSCR(pa3), MSCR_OBE | MSCR_IBE);
    g_assert_cmphex(qtest_readb(qts, GPDI(pa3)), ==, 1);

    /* GPDO, PGPDO and MPGPDO are views of the same bits (16.2.15) */
    g_assert_cmphex(qtest_readw(qts, PGPDO(0)), ==, 0x1000);
    g_assert_cmphex(qtest_readl(qts, GPDO(0)), ==, 0x00000001);
    g_assert_cmphex(qtest_readw(qts, PGPDI(0)), ==, 0x1000);
    qtest_writew(qts, PGPDO(0), 0);
    g_assert_false(qtest_get_irq(qts, pa3));
    g_assert_cmphex(qtest_readb(qts, GPDO(pa3)), ==, 0);

    qtest_writel(qts, MSCR(pb6), MSCR_OBE);
    qtest_writew(qts, PGPDO(1), 0x0200);
    g_assert_true(qtest_get_irq(qts, pb6));
    g_assert_cmphex(qtest_readb(qts, GPDO(pb6)), ==, 1);
    /* MPGPDO writes only the bits its mask selects and reads 0 */
    qtest_writel(qts, MPGPDO(1), 0x8000FDFF);
    g_assert_cmphex(qtest_readw(qts, PGPDO(1)), ==, 0x8200);
    qtest_writel(qts, MPGPDO(1), 0x02000000);
    g_assert_cmphex(qtest_readw(qts, PGPDO(1)), ==, 0x8000);
    g_assert_false(qtest_get_irq(qts, pb6));
    g_assert_cmphex(qtest_readl(qts, MPGPDO(1)), ==, 0);

    /* INV inverts what goes to the pad */
    qtest_writel(qts, MSCR(pb6), MSCR_OBE | MSCR_INV);
    g_assert_true(qtest_get_irq(qts, pb6));

    /* A pad handed to another module is not driven from PDO */
    qtest_writeb(qts, GPDO(pa3), 1);
    g_assert_true(qtest_get_irq(qts, pa3));
    qtest_writel(qts, MSCR(pa3), MSCR_OBE | 1);
    g_assert_false(qtest_get_irq(qts, pa3));

    /* Pads past J[10] do not exist */
    qtest_writel(qts, GPDO(152), 0x01010101);
    g_assert_cmphex(qtest_readl(qts, GPDO(152)), ==, 0x01010100);
    g_assert_cmphex(qtest_readw(qts, PGPDO(9)), ==, 0x00E0);
    qtest_quit(qts);
}

static void test_input(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    /* PB4 is on no net of the board, so only the test puts levels on it */
    int pb4 = PAD('B', 4);

    qtest_irq_intercept_out_named(qts, SIUL2_PATH, "pad-out");

    qtest_writel(qts, MSCR(pb4), MSCR_IBE);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 0);
    pad_in(qts, pb4, 1);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 1);
    g_assert_cmphex(qtest_readw(qts, PGPDI(1)), ==, 0x0800);
    g_assert_cmphex(qtest_readl(qts, GPDI(pb4 - 1)), ==, 0x00010000);
    g_assert_true(qtest_get_irq(qts, pb4));
    /* The data input registers are read-only */
    qtest_writeb(qts, GPDI(pb4), 0);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 1);
    pad_in(qts, pb4, 0);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 0);

    /* The board's level wins over the pull, a floating pad follows it */
    qtest_writel(qts, MSCR(pb4), MSCR_IBE | MSCR_PUE | MSCR_PUS);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 0);
    pad_in(qts, pb4, -1);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 1);
    qtest_writel(qts, MSCR(pb4), MSCR_IBE | MSCR_PUE);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 0);

    /* Open drain: a 1 releases the pad, a 0 drives it */
    pad_in(qts, pb4, 1);
    qtest_writel(qts, MSCR(pb4), MSCR_IBE | MSCR_OBE | MSCR_ODE);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 0);
    qtest_writeb(qts, GPDO(pb4), 1);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 1);
    pad_in(qts, pb4, 0);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 0);

    /* What the board puts on a pad outlasts a reset of the chip */
    pad_in(qts, pb4, 1);
    qtest_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, MSCR(pb4)), ==, MSCR_RESET);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 0);
    qtest_writel(qts, MSCR(pb4), MSCR_IBE);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb4)), ==, 1);
    qtest_quit(qts);
}

static void test_access_sizes(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    /* 16.2.11, 16.2.17: 8- and 16-bit writes are not supported */
    qtest_writeb(qts, MSCR(7), 0x02);
    qtest_writew(qts, MSCR(7) + 2, 0x000F);
    g_assert_cmphex(qtest_readl(qts, MSCR(7)), ==, MSCR_RESET);
    qtest_writew(qts, MPGPDO(0), 0xFFFF);
    qtest_writew(qts, MPGPDO(0) + 2, 0xFFFF);
    g_assert_cmphex(qtest_readw(qts, PGPDO(0)), ==, 0);
    qtest_writeb(qts, IFCPR + 3, 0x5);
    g_assert_cmphex(qtest_readl(qts, IFCPR), ==, 0);

    /* 16.2.3-16.2.8: the interrupt registers take every size */
    qtest_writeb(qts, IREER0, 0x80);
    qtest_writew(qts, IREER0 + 2, 0x0102);
    g_assert_cmphex(qtest_readl(qts, IREER0), ==, 0x80000102);
    g_assert_cmphex(qtest_readb(qts, IREER0 + 3), ==, 0x02);
    g_assert_cmphex(qtest_readw(qts, IREER0), ==, 0x8000);
    qtest_quit(qts);
}

/* The pads and their functions follow MPC5744PRM Tables 4-7 and 4-8 */
static void test_pin_table(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    int pb5 = PAD('B', 5), pc2 = PAD('C', 2), pc4 = PAD('C', 4);
    int i;

    /* 4.3.5: the MSCR of a port without a pad is not there to write */
    for (i = 0; i < ARRAY_SIZE(no_pad); i++) {
        qtest_writel(qts, MSCR(no_pad[i]), MSCR_IBE);
        pad_in(qts, no_pad[i], 1);
        g_assert_cmphex(qtest_readb(qts, GPDI(no_pad[i])), ==, 0);
    }
    /* Its neighbours on both sides are */
    qtest_writel(qts, MSCR(pc2), MSCR_IBE);
    g_assert_cmphex(qtest_readl(qts, MSCR(pc2)), ==, MSCR_IBE);
    qtest_writel(qts, MSCR(pc4), MSCR_IBE);
    g_assert_cmphex(qtest_readl(qts, MSCR(pc4)), ==, MSCR_IBE);
    /* NMI_B has the last MSCR */
    g_assert_cmphex(qtest_readl(qts, MSCR(154)), ==, MSCR_RESET);

    /*
     * Table 4-7, B[5]: SSS 0 is GPIO[21], 1 is CS7 of DSPI0 and 2 to 15
     * are reserved. Footnote 1: a reserved function turns the input and
     * the output buffer off. PB5 is on no net of the board.
     */
    pad_in(qts, pb5, 1);
    for (i = 0; i < 16; i++) {
        qtest_writel(qts, MSCR(pb5), MSCR_IBE | i);
        g_assert_cmphex(qtest_readl(qts, MSCR(pb5)), ==, MSCR_IBE | i);
        g_assert_cmphex(qtest_readb(qts, GPDI(pb5)), ==, i < 2);
    }
    qtest_quit(qts);
}

/* pad-drive: what a pad puts on its board net (hw/gpio/mpc57xx_siul2.h) */
#define DRIVE_NONE      0x00
#define DRIVE_LOW       0x01
#define DRIVE_HIGH      0x02
#define DRIVE_PERIPH    0x03
#define DRIVE_PULL_DOWN 0x08
#define DRIVE_PULL_UP   0x10
#define DRIVE_IBE       0x20
#define DRIVE_NULL      0x40
#define LEVEL_UNDEFINED 2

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

static void test_pad_drive(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    /* PB5 is on no net of the board: the level below is the test's */
    int pa3 = PAD('A', 3), pb5 = PAD('B', 5);

    /* GPIO output, push-pull: the PDO bit drives the net */
    qtest_writel(qts, MSCR(pa3), MSCR_OBE | MSCR_IBE);
    g_assert_cmpint(pad_drive(qts, pa3), ==, DRIVE_LOW | DRIVE_IBE);
    qtest_writeb(qts, GPDO(pa3), 1);
    g_assert_cmpint(pad_drive(qts, pa3), ==,
                    DRIVE_HIGH | DRIVE_IBE);
    /* Open drain lets go of a 1 (16.2.11 ODE) */
    qtest_writel(qts, MSCR(pa3), MSCR_OBE | MSCR_ODE | MSCR_PUE | MSCR_PUS);
    g_assert_cmpint(pad_drive(qts, pa3), ==,
                    DRIVE_NONE | DRIVE_PULL_UP);
    /* A module function owns the pad: ETC3 of eTimer_0 (Table 4-7) */
    qtest_writel(qts, MSCR(pa3), MSCR_OBE | MSCR_PUE | 1);
    g_assert_cmpint(pad_drive(qts, pa3), ==,
                    DRIVE_PERIPH | DRIVE_PULL_DOWN);
    /* A reserved SSS is the null state, whatever else the MSCR says */
    qtest_writel(qts, MSCR(pb5), MSCR_OBE | MSCR_IBE | 7);
    g_assert_cmpint(pad_drive(qts, pb5), ==, DRIVE_NULL);

    /*
     * A net the board cannot resolve reads as 0, which is no level the
     * chip promises; the board is told about the read.
     */
    qtest_writel(qts, MSCR(pb5), MSCR_IBE);
    pad_in(qts, pb5, 1);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb5)), ==, 1);
    pad_in(qts, pb5, LEVEL_UNDEFINED);
    g_assert_cmphex(qtest_readb(qts, GPDI(pb5)), ==, 0);
    qtest_quit(qts);
}

static void test_external_interrupts(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    int pa0 = PAD('A', 0);
    int pa10 = PAD('A', 10);

    qtest_irq_intercept_out_named(qts, SIUL2_PATH, "sysbus-irq");

    /* REQ0 on PA0, rising edges */
    qtest_writel(qts, MSCR(pa0), MSCR_IBE);
    qtest_writel(qts, IREER0, 1);
    pad_in(qts, pa0, 1);
    /* Not connected to the pad yet */
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 0);
    pad_in(qts, pa0, 0);
    qtest_writel(qts, IMCR_REQ(0), 1);
    pad_in(qts, pa0, 1);
    /* The flag does not wait for the enable, the request does */
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 1);
    g_assert_false(qtest_get_irq(qts, 0));
    qtest_writel(qts, DIRER0, 1);
    g_assert_true(qtest_get_irq(qts, 0));
    /* Write 1 to clear; the falling edge is not enabled */
    qtest_writel(qts, DISR0, 0);
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 1);
    qtest_writel(qts, DISR0, 1);
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 0);
    g_assert_false(qtest_get_irq(qts, 0));
    pad_in(qts, pa0, 0);
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 0);

    /* REQ9 on PA10, falling edges: the second vector (Table 16-1) */
    qtest_writel(qts, MSCR(pa10), MSCR_IBE);
    pad_in(qts, pa10, 1);
    qtest_writel(qts, IMCR_REQ(9), 1);
    qtest_writel(qts, IFEER0, 1 << 9);
    qtest_writel(qts, DIRER0, 1 | 1 << 9);
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 0);
    pad_in(qts, pa10, 0);
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 1 << 9);
    g_assert_false(qtest_get_irq(qts, 0));
    g_assert_true(qtest_get_irq(qts, 1));
    g_assert_false(qtest_get_irq(qts, 2));
    g_assert_false(qtest_get_irq(qts, 3));

    /* A request selected for DMA does not go to the INTC */
    qtest_writel(qts, DIRSR0, 1 << 9);
    g_assert_false(qtest_get_irq(qts, 1));
    qtest_writel(qts, DIRSR0, 0);
    g_assert_true(qtest_get_irq(qts, 1));
    qtest_writeb(qts, DISR0 + 2, 0x02);
    g_assert_false(qtest_get_irq(qts, 1));
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/mpc5744p/siul2/reset-values", test_reset_values);
    qtest_add_func("/mpc5744p/siul2/output", test_output);
    qtest_add_func("/mpc5744p/siul2/input", test_input);
    qtest_add_func("/mpc5744p/siul2/access-sizes", test_access_sizes);
    qtest_add_func("/mpc5744p/siul2/pin-table", test_pin_table);
    qtest_add_func("/mpc5744p/siul2/pad-drive", test_pad_drive);
    qtest_add_func("/mpc5744p/siul2/external-interrupts",
                   test_external_interrupts);
    return g_test_run();
}
