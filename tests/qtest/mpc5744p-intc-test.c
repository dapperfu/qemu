/*
 * qtest for the MPC5744P interrupt controller (INTC_0)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, T4.
 *
 * Expected values come from MPC5744PRM Rev. 6 chapter 22 (software vector
 * mode, priority LIFO, software interrupts).
 * The machine has no boot image: it stays in static mode with the core
 * halted, which these registers do not depend on.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define INTC        0xFC040000
#define BCR         (INTC + 0x00)
#define CPR         (INTC + 0x10)
#define IACKR       (INTC + 0x20)
#define EOIR        (INTC + 0x30)
#define SSCIR(n)    (INTC + 0x40 + (n))
#define PSR(n)      (INTC + 0x60 + 2 * (n))

#define SSCIR_SET   2
#define SSCIR_CLR   1
#define PSR_CPU0    0x8000
#define VTBA        0x40001000
#define NUM_SW      32

static QTestState *intc_start(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    qtest_irq_intercept_out_named(qts, "/machine/soc/intc_0", "sysbus-irq");
    return qts;
}

static bool request(QTestState *qts)
{
    return qtest_get_irq(qts, 0);
}

static void test_reset_values(void)
{
    QTestState *qts = intc_start();

    g_assert_cmphex(qtest_readl(qts, BCR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 0x1f);
    g_assert_cmphex(qtest_readw(qts, PSR(0)), ==, 0);
    g_assert_cmphex(qtest_readw(qts, PSR(753)), ==, 0);
    g_assert_cmphex(qtest_readb(qts, SSCIR(0)), ==, 0);
    g_assert_false(request(qts));
    qtest_quit(qts);
}

static void test_software_interrupt(void)
{
    QTestState *qts = intc_start();

    qtest_writel(qts, IACKR, VTBA);
    qtest_writel(qts, CPR, 0);
    qtest_writew(qts, PSR(5), PSR_CPU0 | 1);
    g_assert_cmphex(qtest_readw(qts, PSR(5)), ==, PSR_CPU0 | 1);

    qtest_writeb(qts, SSCIR(5), SSCIR_SET);
    g_assert_cmphex(qtest_readb(qts, SSCIR(5)), ==, SSCIR_CLR);
    g_assert_true(request(qts));

    /* The acknowledge raises the priority: the request goes away */
    g_assert_cmphex(qtest_readl(qts, IACKR), ==, VTBA | (5 << 2));
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 1);
    g_assert_false(request(qts));

    qtest_writeb(qts, SSCIR(5), SSCIR_CLR);
    g_assert_cmphex(qtest_readb(qts, SSCIR(5)), ==, 0);
    qtest_writel(qts, EOIR, 0);
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 0);
    g_assert_false(request(qts));
    qtest_quit(qts);
}

/* A flag left set asks again once the end of interrupt lowers CPR */
static void test_flag_left_set(void)
{
    QTestState *qts = intc_start();

    qtest_writel(qts, CPR, 0);
    qtest_writew(qts, PSR(0), PSR_CPU0 | 1);
    qtest_writeb(qts, SSCIR(0), SSCIR_SET);
    qtest_readl(qts, IACKR);
    g_assert_false(request(qts));
    qtest_writel(qts, EOIR, 0);
    g_assert_true(request(qts));
    qtest_quit(qts);
}

static void test_masking(void)
{
    QTestState *qts = intc_start();

    qtest_writel(qts, CPR, 0);

    /* Priority 0 never interrupts */
    qtest_writew(qts, PSR(1), PSR_CPU0 | 0);
    qtest_writeb(qts, SSCIR(1), SSCIR_SET);
    g_assert_false(request(qts));

    /* Not sent to processor 0 */
    qtest_writew(qts, PSR(1), 3);
    g_assert_false(request(qts));

    qtest_writew(qts, PSR(1), PSR_CPU0 | 3);
    g_assert_true(request(qts));

    /* Only a priority above CPR interrupts */
    qtest_writel(qts, CPR, 3);
    g_assert_false(request(qts));
    qtest_writel(qts, CPR, 2);
    g_assert_true(request(qts));

    /* A spurious acknowledge changes nothing */
    qtest_writel(qts, CPR, 3);
    qtest_readl(qts, IACKR);
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 3);
    qtest_quit(qts);
}

static void test_priority_and_nesting(void)
{
    QTestState *qts = intc_start();

    qtest_writel(qts, IACKR, VTBA);
    qtest_writel(qts, CPR, 0);
    qtest_writew(qts, PSR(1), PSR_CPU0 | 3);
    qtest_writew(qts, PSR(2), PSR_CPU0 | 2);
    qtest_writew(qts, PSR(3), PSR_CPU0 | 4);
    qtest_writew(qts, PSR(4), PSR_CPU0 | 4);

    qtest_writeb(qts, SSCIR(2), SSCIR_SET);
    g_assert_cmphex(qtest_readl(qts, IACKR), ==, VTBA | (2 << 2));
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 2);
    qtest_writeb(qts, SSCIR(2), SSCIR_CLR);

    /* A higher priority preempts */
    qtest_writeb(qts, SSCIR(1), SSCIR_SET);
    g_assert_true(request(qts));
    g_assert_cmphex(qtest_readl(qts, IACKR), ==, VTBA | (1 << 2));
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 3);
    qtest_writeb(qts, SSCIR(1), SSCIR_CLR);

    /* Equal priorities: the lowest vector number first */
    qtest_writeb(qts, SSCIR(4), SSCIR_SET);
    qtest_writeb(qts, SSCIR(3), SSCIR_SET);
    g_assert_cmphex(qtest_readl(qts, IACKR), ==, VTBA | (3 << 2));
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 4);
    qtest_writeb(qts, SSCIR(3), SSCIR_CLR);
    qtest_writeb(qts, SSCIR(4), SSCIR_CLR);

    /* The LIFO gives the priorities back in reverse order */
    qtest_writel(qts, EOIR, 0);
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 3);
    qtest_writel(qts, EOIR, 0);
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 2);
    qtest_writel(qts, EOIR, 0);
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 0);
    /* Empty LIFO: priority 0 */
    qtest_writel(qts, EOIR, 0);
    g_assert_cmphex(qtest_readl(qts, CPR), ==, 0);
    qtest_quit(qts);
}

/* SSCIR registers are bytes: a word write reaches four of them */
static void test_sscir_word_write(void)
{
    QTestState *qts = intc_start();

    qtest_writel(qts, SSCIR(4), 0x02000200);
    g_assert_cmphex(qtest_readl(qts, SSCIR(4)), ==, 0x01000100);
    /* CLR wins over SET */
    qtest_writeb(qts, SSCIR(4), SSCIR_SET | SSCIR_CLR);
    g_assert_cmphex(qtest_readl(qts, SSCIR(4)), ==, 0x00000100);
    qtest_quit(qts);
}

static void test_peripheral_request(void)
{
    QTestState *qts = intc_start();
    int vector = 226;   /* PIT_0 channel 0 */

    qtest_writel(qts, IACKR, VTBA);
    qtest_writel(qts, CPR, 0);
    qtest_writew(qts, PSR(vector), PSR_CPU0 | 2);

    qtest_set_irq_in(qts, "/machine/soc/intc_0", NULL, vector - NUM_SW, 1);
    g_assert_true(request(qts));
    g_assert_cmphex(qtest_readl(qts, IACKR), ==, VTBA | (vector << 2));
    g_assert_false(request(qts));

    /* The source takes its request away, then the handler ends */
    qtest_set_irq_in(qts, "/machine/soc/intc_0", NULL, vector - NUM_SW, 0);
    qtest_writel(qts, EOIR, 0);
    g_assert_false(request(qts));
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/mpc5744p-intc/reset-values", test_reset_values);
    qtest_add_func("/mpc5744p-intc/software-interrupt",
                   test_software_interrupt);
    qtest_add_func("/mpc5744p-intc/flag-left-set", test_flag_left_set);
    qtest_add_func("/mpc5744p-intc/masking", test_masking);
    qtest_add_func("/mpc5744p-intc/priority-and-nesting",
                   test_priority_and_nesting);
    qtest_add_func("/mpc5744p-intc/sscir-word-write", test_sscir_word_write);
    qtest_add_func("/mpc5744p-intc/peripheral-request",
                   test_peripheral_request);
    return g_test_run();
}
