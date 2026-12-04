/*
 * qtest for the MPC5744P periodic interrupt timer (PIT_0)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, T4.
 *
 * Expected values come from MPC5744PRM Rev. 6 chapter 41. The module
 * clock is the model's 40 MHz clock-frequency property.
 * The machine has no boot image: it stays in static mode with the core
 * halted, which these registers do not depend on.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define PIT         0xFFF84000
#define MCR         (PIT + 0x00)
#define LDVAL(n)    (PIT + 0x100 + 0x10 * (n))
#define CVAL(n)     (PIT + 0x104 + 0x10 * (n))
#define TCTRL(n)    (PIT + 0x108 + 0x10 * (n))
#define TFLG(n)     (PIT + 0x10C + 0x10 * (n))

#define MCR_MDIS    2
#define TCTRL_TEN   1
#define TCTRL_TIE   2

#define CLOCK_HZ    40000000
#define NS_PER_MS   1000000
/* 1 ms: the period is LDVAL + 1 cycles */
#define LDVAL_1MS   (CLOCK_HZ / 1000 - 1)

static QTestState *pit_start(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    qtest_irq_intercept_out_named(qts, "/machine/soc/pit_0", "sysbus-irq");
    return qts;
}

static void test_reset_values(void)
{
    QTestState *qts = pit_start();
    int i;

    g_assert_cmphex(qtest_readl(qts, MCR), ==, MCR_MDIS);
    for (i = 0; i < 4; i++) {
        g_assert_cmphex(qtest_readl(qts, LDVAL(i)), ==, 0);
        g_assert_cmphex(qtest_readl(qts, TCTRL(i)), ==, 0);
        g_assert_cmphex(qtest_readl(qts, TFLG(i)), ==, 0);
    }
    qtest_quit(qts);
}

static void test_period(void)
{
    QTestState *qts = pit_start();
    int hits = 0;
    int i;

    qtest_writel(qts, MCR, 0);
    qtest_writel(qts, LDVAL(0), LDVAL_1MS);
    qtest_writel(qts, TCTRL(0), TCTRL_TEN | TCTRL_TIE);

    qtest_clock_step(qts, NS_PER_MS * 9 / 10);
    g_assert_cmphex(qtest_readl(qts, TFLG(0)), ==, 0);
    g_assert_false(qtest_get_irq(qts, 0));

    qtest_clock_step(qts, NS_PER_MS * 2 / 10);
    g_assert_cmphex(qtest_readl(qts, TFLG(0)), ==, 1);
    g_assert_true(qtest_get_irq(qts, 0));

    /* Write 1 to clear; writing 0 leaves the flag */
    qtest_writel(qts, TFLG(0), 0);
    g_assert_cmphex(qtest_readl(qts, TFLG(0)), ==, 1);
    qtest_writel(qts, TFLG(0), 1);
    g_assert_cmphex(qtest_readl(qts, TFLG(0)), ==, 0);
    g_assert_false(qtest_get_irq(qts, 0));

    /* 100 more periods, looked at twice per period */
    for (i = 0; i < 200; i++) {
        qtest_clock_step(qts, NS_PER_MS / 2);
        if (qtest_readl(qts, TFLG(0))) {
            hits++;
            qtest_writel(qts, TFLG(0), 1);
        }
    }
    g_assert_cmpint(hits, ==, 100);
    qtest_quit(qts);
}

static void test_cval(void)
{
    QTestState *qts = pit_start();
    uint32_t cval;

    qtest_writel(qts, LDVAL(1), LDVAL_1MS);
    /* Stopped: the load value */
    g_assert_cmphex(qtest_readl(qts, CVAL(1)), ==, LDVAL_1MS);

    qtest_writel(qts, MCR, 0);
    qtest_writel(qts, TCTRL(1), TCTRL_TEN);
    qtest_clock_step(qts, NS_PER_MS / 4);
    cval = qtest_readl(qts, CVAL(1));
    g_assert_cmpuint(cval, >=, LDVAL_1MS * 3 / 4 - 2);
    g_assert_cmpuint(cval, <=, LDVAL_1MS * 3 / 4 + 2);
    qtest_quit(qts);
}

static void test_no_interrupt_without_tie(void)
{
    QTestState *qts = pit_start();

    qtest_writel(qts, MCR, 0);
    qtest_writel(qts, LDVAL(0), LDVAL_1MS);
    qtest_writel(qts, TCTRL(0), TCTRL_TEN);
    qtest_clock_step(qts, NS_PER_MS * 11 / 10);
    g_assert_cmphex(qtest_readl(qts, TFLG(0)), ==, 1);
    g_assert_false(qtest_get_irq(qts, 0));

    /* Enabling the interrupt with the flag set raises it */
    qtest_writel(qts, TCTRL(0), TCTRL_TEN | TCTRL_TIE);
    g_assert_true(qtest_get_irq(qts, 0));
    qtest_quit(qts);
}

static void test_disabled(void)
{
    QTestState *qts = pit_start();

    /* MCR[MDIS] is set out of reset: the channel does not count */
    qtest_writel(qts, LDVAL(0), LDVAL_1MS);
    qtest_writel(qts, TCTRL(0), TCTRL_TEN | TCTRL_TIE);
    qtest_clock_step(qts, 3 * NS_PER_MS);
    g_assert_cmphex(qtest_readl(qts, TFLG(0)), ==, 0);

    /* It starts when the module is enabled */
    qtest_writel(qts, MCR, 0);
    qtest_clock_step(qts, NS_PER_MS * 11 / 10);
    g_assert_cmphex(qtest_readl(qts, TFLG(0)), ==, 1);
    qtest_writel(qts, TFLG(0), 1);

    /* And stops with TEN clear */
    qtest_writel(qts, TCTRL(0), TCTRL_TIE);
    qtest_clock_step(qts, 3 * NS_PER_MS);
    g_assert_cmphex(qtest_readl(qts, TFLG(0)), ==, 0);
    qtest_quit(qts);
}

static void test_channels_independent(void)
{
    QTestState *qts = pit_start();

    qtest_writel(qts, MCR, 0);
    qtest_writel(qts, LDVAL(2), LDVAL_1MS);
    qtest_writel(qts, LDVAL(3), 2 * (LDVAL_1MS + 1) - 1);
    qtest_writel(qts, TCTRL(2), TCTRL_TEN | TCTRL_TIE);
    qtest_writel(qts, TCTRL(3), TCTRL_TEN | TCTRL_TIE);

    qtest_clock_step(qts, NS_PER_MS * 11 / 10);
    g_assert_true(qtest_get_irq(qts, 2));
    g_assert_false(qtest_get_irq(qts, 3));
    qtest_clock_step(qts, NS_PER_MS);
    g_assert_true(qtest_get_irq(qts, 3));
    g_assert_false(qtest_get_irq(qts, 0));
    g_assert_false(qtest_get_irq(qts, 1));
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/mpc5744p-pit/reset-values", test_reset_values);
    qtest_add_func("/mpc5744p-pit/period", test_period);
    qtest_add_func("/mpc5744p-pit/cval", test_cval);
    qtest_add_func("/mpc5744p-pit/no-interrupt-without-tie",
                   test_no_interrupt_without_tie);
    qtest_add_func("/mpc5744p-pit/disabled", test_disabled);
    qtest_add_func("/mpc5744p-pit/channels-independent",
                   test_channels_independent);
    return g_test_run();
}
