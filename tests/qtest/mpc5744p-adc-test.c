/*
 * qtest for the MPC5744P ADC (ADC_1)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * Expected values come from MPC5744PRM Rev. 6 chapter 36. The times are
 * the model's: 80 cycles of the 80 MHz ADC clock for a conversion with
 * CTR0[INPSAMP] at its reset value, the last 60 of them after sampling.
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
#define MSR         (ADC1 + 0x004)
#define ISR         (ADC1 + 0x010)
#define CEOCFR0     (ADC1 + 0x014)
#define IMR         (ADC1 + 0x020)
#define CIMR0       (ADC1 + 0x024)
#define CTR0        (ADC1 + 0x094)
#define NCMR0       (ADC1 + 0x0A4)
#define JCMR0       (ADC1 + 0x0B4)
#define CDR(n)      (ADC1 + 0x100 + 4 * (n))
#define CALBISTREG  (ADC1 + 0x3A0)

#define MCR_OWREN   0x80000000
#define MCR_WLSIDE  0x40000000
#define MCR_MODE    0x20000000
#define MCR_NSTART  0x01000000
#define MCR_JSTART  0x00100000
#define MCR_ADCLKSEL 0x00000100
#define MCR_ABORT   0x00000040
#define MCR_PWDN    0x00000001
/* Out of power down, on the full clock */
#define MCR_ON      MCR_ADCLKSEL

#define MSR_CALIBRTD 0x80000000
#define MSR_NSTART  0x01000000
#define MSR_JSTART  0x00100000
#define MSR_CHADDR(n) ((n) << 9)
#define MSR_PWDN    1
#define MSR_SAMPLE  4
#define MSR_CONV    6

#define ISR_JEOC    0x08
#define ISR_JECH    0x04
#define ISR_EOC     0x02
#define ISR_ECH     0x01

#define CDR_VALID   0x00080000
#define CDR_OVERW   0x00040000
#define CDR_INJECTED 0x00010000

#define C_T_BUSY    0x00008000
#define TEST_EN     0x00000001

#define CONV_NS     1000

static QTestState *adc_start(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    qtest_irq_intercept_out_named(qts, "/machine/soc/adc_1", "sysbus-irq");
    return qts;
}

static void set_input(QTestState *qts, int channel, int value)
{
    g_autofree char *prop = g_strdup_printf("input[%d]", channel);

    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': '/machine/soc/adc_1', "
                             "'property': %s, 'value': %d}}", prop, value);
}

static void test_reset_values(void)
{
    QTestState *qts = adc_start();

    g_assert_cmphex(qtest_readl(qts, MCR), ==, MCR_ADCLKSEL | MCR_PWDN);
    g_assert_cmphex(qtest_readl(qts, MSR), ==, MSR_PWDN);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, CTR0), ==, 0x14);
    g_assert_cmphex(qtest_readl(qts, CALBISTREG), ==, 0xC03706F0);
    /* No result before a conversion, whatever the input */
    set_input(qts, 6, 3000);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, 0);

    /* A byte write changes its byte only */
    qtest_writel(qts, NCMR0, 0x00000040);
    qtest_writeb(qts, NCMR0 + 2, 0x80);
    g_assert_cmphex(qtest_readl(qts, NCMR0), ==, 0x00008040);
    /* NSTART cannot be set in power down, nor the clock changed out of it */
    qtest_writel(qts, MCR, MCR_NSTART | MCR_ADCLKSEL | MCR_PWDN);
    g_assert_cmphex(qtest_readl(qts, MCR), ==, MCR_ADCLKSEL | MCR_PWDN);
    qtest_writel(qts, MCR, MCR_ON);
    qtest_writel(qts, MCR, 0);
    g_assert_cmphex(qtest_readl(qts, MCR), ==, MCR_ON);
    g_assert_cmphex(qtest_readl(qts, MSR), ==, 0);
    qtest_quit(qts);
}

static void test_one_shot(void)
{
    QTestState *qts = adc_start();

    set_input(qts, 6, 3000);
    set_input(qts, 15, 0xFFFF);
    qtest_writel(qts, NCMR0, 0x8040);
    qtest_writel(qts, MCR, MCR_ON);
    qtest_writel(qts, MCR, MCR_ON | MCR_NSTART);

    /* 36.5.1.2.1: MCR[NSTART] is free again, MSR[NSTART] tells */
    g_assert_cmphex(qtest_readl(qts, MCR), ==, MCR_ON);
    g_assert_cmphex(qtest_readl(qts, MSR), ==,
                    MSR_NSTART | MSR_CHADDR(6) | MSR_SAMPLE);
    qtest_clock_step(qts, CONV_NS / 2);
    g_assert_cmphex(qtest_readl(qts, MSR), ==,
                    MSR_NSTART | MSR_CHADDR(6) | MSR_CONV);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, 0);

    qtest_clock_step(qts, CONV_NS / 2);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, ISR_EOC);
    g_assert_cmphex(qtest_readl(qts, CEOCFR0), ==, 0x0040);
    g_assert_cmphex(qtest_readl(qts, MSR), ==,
                    MSR_NSTART | MSR_CHADDR(15) | MSR_SAMPLE);
    /* 36.4.19: VALID goes with the read */
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, CDR_VALID | 3000);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, 3000);

    qtest_clock_step(qts, CONV_NS);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, ISR_EOC | ISR_ECH);
    g_assert_cmphex(qtest_readl(qts, CEOCFR0), ==, 0x8040);
    g_assert_cmphex(qtest_readl(qts, MSR), ==, 0);
    /* The result is 12 bits */
    g_assert_cmphex(qtest_readl(qts, CDR(15)), ==, CDR_VALID | 0xFFF);
    /* The result registers are read-only */
    qtest_writel(qts, CDR(15), 0x123);
    g_assert_cmphex(qtest_readl(qts, CDR(15)), ==, 0xFFF);

    /* Write 1 to clear */
    qtest_writel(qts, ISR, ISR_EOC);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, ISR_ECH);
    qtest_writel(qts, CEOCFR0, 0x0040);
    g_assert_cmphex(qtest_readl(qts, CEOCFR0), ==, 0x8000);

    /* Nothing converts after the chain */
    qtest_clock_step(qts, 10 * CONV_NS);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, 3000);

    /* Left-aligned data (MCR[WLSIDE]) */
    qtest_writel(qts, MCR, MCR_ON | MCR_WLSIDE | MCR_NSTART);
    qtest_clock_step(qts, 2 * CONV_NS);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, CDR_VALID | 3000 << 4);

    /* 36.4.3: a chain without a channel is over at once */
    qtest_writel(qts, ISR, ISR_EOC | ISR_ECH);
    qtest_writel(qts, NCMR0, 0);
    qtest_writel(qts, MCR, MCR_ON | MCR_NSTART);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, ISR_ECH);
    g_assert_cmphex(qtest_readl(qts, MSR), ==, 0);

    /* Half the clock, the longest sampling: (255 + 60) cycles at 40 MHz */
    qtest_writel(qts, ISR, ISR_ECH);
    qtest_writel(qts, MCR, MCR_PWDN);
    qtest_writel(qts, MCR, 0);
    qtest_writel(qts, CTR0, 0xFF);
    qtest_writel(qts, NCMR0, 0x0040);
    qtest_writel(qts, MCR, MCR_NSTART);
    qtest_clock_step(qts, 7874);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, ISR_EOC | ISR_ECH);
    qtest_quit(qts);
}

static void test_scan(void)
{
    QTestState *qts = adc_start();

    set_input(qts, 6, 100);
    qtest_writel(qts, NCMR0, 0x0040);
    qtest_writel(qts, MCR, MCR_ON | MCR_MODE);
    qtest_writel(qts, MCR, MCR_ON | MCR_MODE | MCR_NSTART);
    /* 36.5.1.2.2: in scan mode the start bit stays */
    g_assert_cmphex(qtest_readl(qts, MCR), ==,
                    MCR_ON | MCR_MODE | MCR_NSTART);

    /* MCR[OWREN] = 0: a result that was not read is kept */
    qtest_clock_step(qts, CONV_NS);
    set_input(qts, 6, 200);
    qtest_clock_step(qts, CONV_NS);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, ISR_EOC | ISR_ECH);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==,
                    CDR_VALID | CDR_OVERW | 100);
    qtest_clock_step(qts, CONV_NS);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, CDR_VALID | 200);

    /* However long it is left alone */
    set_input(qts, 6, 300);
    qtest_clock_step(qts, 1000000000);
    g_assert_cmphex(qtest_readl(qts, MSR) & MSR_NSTART, ==, MSR_NSTART);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==,
                    CDR_VALID | CDR_OVERW | 300);

    /* MCR[OWREN] = 1: the newest result */
    qtest_writel(qts, MCR, MCR_ON | MCR_MODE | MCR_NSTART | MCR_OWREN);
    qtest_clock_step(qts, CONV_NS);
    set_input(qts, 6, 400);
    qtest_clock_step(qts, CONV_NS);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==,
                    CDR_VALID | CDR_OVERW | 400);

    /* Without the start bit the scan stops after its chain */
    qtest_writel(qts, MCR, MCR_ON | MCR_MODE | MCR_OWREN);
    g_assert_cmphex(qtest_readl(qts, MSR) & MSR_NSTART, ==, MSR_NSTART);
    qtest_clock_step(qts, CONV_NS);
    g_assert_cmphex(qtest_readl(qts, MSR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, CDR_VALID | 400);
    qtest_clock_step(qts, 10 * CONV_NS);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, 400);

    /* Power down ends a scan there and then */
    qtest_writel(qts, MCR, MCR_ON | MCR_MODE | MCR_NSTART);
    qtest_writel(qts, MCR, MCR_ON | MCR_MODE | MCR_NSTART | MCR_PWDN);
    g_assert_cmphex(qtest_readl(qts, MCR), ==,
                    MCR_ON | MCR_MODE | MCR_PWDN);
    g_assert_cmphex(qtest_readl(qts, MSR), ==, MSR_PWDN);
    qtest_quit(qts);
}

static void test_injected(void)
{
    QTestState *qts = adc_start();

    set_input(qts, 5, 55);
    set_input(qts, 6, 66);
    qtest_writel(qts, NCMR0, 0x0040);
    qtest_writel(qts, JCMR0, 0x0020);
    qtest_writel(qts, MCR, MCR_ON);
    qtest_writel(qts, MCR, MCR_ON | MCR_NSTART);
    qtest_clock_step(qts, CONV_NS / 2);

    /* 36.5.1.3: the normal conversion is put off and starts over after */
    qtest_writel(qts, MCR, MCR_ON | MCR_JSTART);
    g_assert_cmphex(qtest_readl(qts, MCR), ==, MCR_ON);
    g_assert_cmphex(qtest_readl(qts, MSR), ==,
                    MSR_NSTART | MSR_JSTART | MSR_CHADDR(5) | MSR_SAMPLE);
    qtest_clock_step(qts, CONV_NS);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, ISR_JEOC | ISR_JECH);
    g_assert_cmphex(qtest_readl(qts, MSR), ==,
                    MSR_NSTART | MSR_CHADDR(6) | MSR_SAMPLE);
    g_assert_cmphex(qtest_readl(qts, CDR(5)), ==,
                    CDR_VALID | CDR_INJECTED | 55);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, 0);
    qtest_clock_step(qts, CONV_NS);
    g_assert_cmphex(qtest_readl(qts, ISR), ==,
                    ISR_JEOC | ISR_JECH | ISR_EOC | ISR_ECH);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, CDR_VALID | 66);
    g_assert_cmphex(qtest_readl(qts, MSR), ==, 0);
    qtest_quit(qts);
}

static void test_abort(void)
{
    QTestState *qts = adc_start();

    qtest_writel(qts, NCMR0, 0x8040);
    qtest_writel(qts, MCR, MCR_ON);
    /* Aborting an idle ADC does nothing */
    qtest_writel(qts, MCR, MCR_ON | MCR_ABORT);
    g_assert_cmphex(qtest_readl(qts, MCR), ==, MCR_ON);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, 0);

    /* 36.5.1.4: no EOC for the aborted channel, the next one starts */
    qtest_writel(qts, MCR, MCR_ON | MCR_NSTART);
    qtest_clock_step(qts, CONV_NS / 2);
    qtest_writel(qts, MCR, MCR_ON | MCR_ABORT);
    g_assert_cmphex(qtest_readl(qts, MCR), ==, MCR_ON);
    g_assert_cmphex(qtest_readl(qts, MSR), ==,
                    MSR_NSTART | MSR_CHADDR(15) | MSR_SAMPLE);
    qtest_clock_step(qts, CONV_NS - 1);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, 0);
    qtest_clock_step(qts, 1);
    g_assert_cmphex(qtest_readl(qts, ISR), ==, ISR_EOC | ISR_ECH);
    g_assert_cmphex(qtest_readl(qts, CEOCFR0), ==, 0x8000);
    g_assert_cmphex(qtest_readl(qts, CDR(6)), ==, 0);
    qtest_quit(qts);
}

static void test_interrupts(void)
{
    QTestState *qts = adc_start();

    qtest_writel(qts, NCMR0, 0x8040);
    qtest_writel(qts, MCR, MCR_ON);

    /* End of chain */
    qtest_writel(qts, IMR, ISR_ECH);
    qtest_writel(qts, MCR, MCR_ON | MCR_NSTART);
    qtest_clock_step(qts, 2 * CONV_NS - 1);
    g_assert_false(qtest_get_irq(qts, 0));
    qtest_clock_step(qts, 1);
    g_assert_true(qtest_get_irq(qts, 0));
    qtest_writel(qts, ISR, ISR_ECH);
    g_assert_false(qtest_get_irq(qts, 0));
    qtest_writel(qts, ISR, ISR_EOC);
    qtest_writel(qts, CEOCFR0, 0xFFFF);

    /* 36.5.1.2.3: end of conversion, for the channels CIMR0 selects */
    qtest_writel(qts, IMR, ISR_EOC);
    qtest_writel(qts, CIMR0, 0x8000);
    qtest_writel(qts, MCR, MCR_ON | MCR_NSTART);
    qtest_clock_step(qts, CONV_NS);
    g_assert_false(qtest_get_irq(qts, 0));
    qtest_clock_step(qts, CONV_NS);
    g_assert_true(qtest_get_irq(qts, 0));
    qtest_writel(qts, IMR, 0);
    g_assert_false(qtest_get_irq(qts, 0));
    qtest_quit(qts);
}

static void test_calibration(void)
{
    QTestState *qts = adc_start();
    uint32_t reg = qtest_readl(qts, CALBISTREG);

    /* The order of the NXP examples: the test runs out of power down */
    qtest_writel(qts, MCR, MCR_PWDN);
    qtest_writel(qts, CALBISTREG, reg | TEST_EN);
    g_assert_cmphex(qtest_readl(qts, CALBISTREG), ==,
                    reg | TEST_EN | C_T_BUSY);
    g_assert_cmphex(qtest_readl(qts, MSR), ==, MSR_PWDN);
    qtest_writel(qts, MCR, 0);
    g_assert_cmphex(qtest_readl(qts, CALBISTREG), ==, reg);
    g_assert_cmphex(qtest_readl(qts, MSR), ==, MSR_CALIBRTD);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/mpc5744p-adc/reset-values", test_reset_values);
    qtest_add_func("/mpc5744p-adc/one-shot", test_one_shot);
    qtest_add_func("/mpc5744p-adc/scan", test_scan);
    qtest_add_func("/mpc5744p-adc/injected", test_injected);
    qtest_add_func("/mpc5744p-adc/abort", test_abort);
    qtest_add_func("/mpc5744p-adc/interrupts", test_interrupts);
    qtest_add_func("/mpc5744p-adc/calibration", test_calibration);
    return g_test_run();
}
