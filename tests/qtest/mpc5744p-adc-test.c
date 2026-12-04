/*
 * qtest for the MPC5744P ADC register stub (ADC_1)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, T4.
 *
 * Expected values come from MPC5744PRM Rev. 6 chapter 31 (register
 * offsets, the VALID bit of ADC_CDRn).
 * The machine has no boot image: it stays in static mode with the core
 * halted, which these registers do not depend on.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define ADC1        0xFFE04000
#define MCR         (ADC1 + 0x000)
#define NCMR0       (ADC1 + 0x0A4)
#define CDR(n)      (ADC1 + 0x100 + 4 * (n))
#define CALBISTREG  (ADC1 + 0x3A0)

#define CDR_VALID   0x00080000
#define C_T_BUSY    0x00008000

static void set_input(QTestState *qts, int channel, int value)
{
    g_autofree char *prop = g_strdup_printf("input[%d]", channel);

    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': '/machine/soc/adc_1', "
                             "'property': %s, 'value': %d}}", prop, value);
}

static void test_inputs(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, CDR_VALID);
    set_input(qts, 6, 3000);
    set_input(qts, 15, 4095);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, CDR_VALID | 3000);
    g_assert_cmphex(qtest_readl(qts, CDR(15)), ==, CDR_VALID | 4095);
    g_assert_cmphex(qtest_readl(qts, CDR(5)), ==, CDR_VALID);
    /* The result is 12 bits */
    set_input(qts, 6, 0xFFFF);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, CDR_VALID | 0xFFF);
    /* The result registers are read-only */
    qtest_writel(qts, CDR(5), 0x123);
    g_assert_cmphex(qtest_readl(qts, CDR(5)), ==, CDR_VALID);
    qtest_quit(qts);
}

static void test_registers(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    qtest_writel(qts, MCR, 0xA0000100);
    qtest_writel(qts, NCMR0, 0x00000040);
    g_assert_cmphex(qtest_readl(qts, MCR), ==, 0xA0000100);
    g_assert_cmphex(qtest_readl(qts, NCMR0), ==, 0x00000040);

    /* A byte write changes its byte only */
    qtest_writeb(qts, MCR + 3, 0x01);
    g_assert_cmphex(qtest_readl(qts, MCR), ==, 0xA0000101);

    /* The calibration is never busy */
    qtest_writel(qts, CALBISTREG, 0xFFFFFFFF);
    g_assert_cmphex(qtest_readl(qts, CALBISTREG) & C_T_BUSY, ==, 0);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/mpc5744p-adc/inputs", test_inputs);
    qtest_add_func("/mpc5744p-adc/registers", test_registers);
    return g_test_run();
}
