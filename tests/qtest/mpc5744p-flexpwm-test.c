/*
 * qtest for the MPC5744P FlexPWM and the MOTC_CLK it runs from
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p);
 * not an upstream QEMU file. Written with AI assistance; under
 * docs/devel/code-provenance.rst it must never be submitted to upstream
 * QEMU.
 *
 * The waveforms are measured at the pads, from the SIUL2 "pad-out" lines
 * in virtual time. Expected values come from MPC5744PRM Rev. 6: chapter
 * 40 (counter 40.4.2.3, generation 40.4.2.4, deadtime 40.4.2.8, output
 * logic 40.4.2.9, loading 40.4.3, faults 40.4.2.11), 27.3.15 (MOTC_CLK
 * divider) and Table 4-7 (FlexPWM_0 A0, B0 and X0 on PD10, PD11, PD9).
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
#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define MSCR_OBE    0x02000000
#define PAD_X0      57
#define PAD_A0      58
#define PAD_B0      59
#define DRIVE_MODULE 0x80

/* MC_CGM (27.3): IRCOSC through divider 0 is MOTC_CLK */
#define CGM_AC0_SC  0xFFFB0800
#define CGM_AC0_DC0 0xFFFB0808
#define DC_DE       0x80000000
#define MOTC_NS     62.5            /* 16 MHz IRCOSC */

#define PWM         0xFBC00000      /* FlexPWM_0 */
#define CNT         0x00
#define INIT        0x02
#define CTRL2       0x04
#define CTRL1       0x06
#define VAL(n)      (0x08 + 2 * (n))
#define OCTRL       0x18
#define STS         0x1A
#define DISMAP      0x22
#define DTCNT0      0x24
#define DTCNT1      0x26
#define OUTEN       0x140
#define MASK        0x142
#define MCTRL       0x148
#define FCTRL       0x14C
#define FSTS        0x14E

#define CTRL2_INDEP 0x2000
#define CTRL1_FULL  0x0400
#define OCTRL_POLA  0x0400
#define STS_RUF     0x4000
#define STS_REF     0x2000
#define STS_RF      0x1000
#define OUTEN_ALL0  0x0111          /* A0, B0, X0 */
#define MASK_A0     0x0100
#define MASK_UPD0   0x1000
#define MCTRL_RUN0  0x0100
#define MCTRL_LDOK0 0x0001
#define FSTS_FTEST  0x1000
#define FSTS_FFLAG  0x000F

#define PERIOD      160             /* INIT 0 to VAL1 159 */

typedef struct {
    int64_t rise[2];
    int64_t fall;
} Edges;

static void wr(QTestState *qts, uint32_t reg, uint16_t val)
{
    qtest_writew(qts, PWM + reg, val);
}

static uint16_t rd(QTestState *qts, uint32_t reg)
{
    return qtest_readw(qts, PWM + reg);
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

/*
 * The machine, MOTC_CLK on at 16 MHz, the three outputs of submodule 0
 * on their pads, and the fault inputs (not routed: level 0) made
 * inactive with FLVL
 */
static QTestState *start(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    qtest_irq_intercept_out_named(qts, SIUL2_PATH, "pad-out");
    qtest_writel(qts, CGM_AC0_SC, 0);
    qtest_writel(qts, CGM_AC0_DC0, DC_DE);
    qtest_writel(qts, MSCR(PAD_A0), MSCR_OBE | 1);
    qtest_writel(qts, MSCR(PAD_B0), MSCR_OBE | 1);
    qtest_writel(qts, MSCR(PAD_X0), MSCR_OBE | 1);
    wr(qts, FCTRL, 0xF000);
    wr(qts, FSTS, FSTS_FFLAG);
    return qts;
}

/* Program submodule 0 and start it */
static void run(QTestState *qts, uint16_t ctrl2, const uint16_t val[6])
{
    int i;

    wr(qts, CTRL2, ctrl2);
    wr(qts, CTRL1, CTRL1_FULL);
    wr(qts, INIT, 0);
    for (i = 0; i < 6; i++) {
        wr(qts, VAL(i), val[i]);
    }
    wr(qts, OUTEN, OUTEN_ALL0);
    wr(qts, MCTRL, MCTRL_LDOK0);
    wr(qts, MCTRL, MCTRL_RUN0);
}

/*
 * Step virtual time from one timer deadline to the next and note when
 * @pad rises, falls and rises again; give up after @limit ns
 */
static bool edges(QTestState *qts, int pad, int64_t limit, Edges *e)
{
    int64_t end = qtest_clock_step(qts, 1) + limit;
    bool level = qtest_get_irq(qts, pad);
    int rises = 0;
    bool fell = false;

    while (rises < 2) {
        int64_t now = qtest_clock_step_next(qts);
        bool l = qtest_get_irq(qts, pad);

        if (now > end) {
            return false;
        }
        if (l && !level) {
            if (rises == 0 || fell) {
                e->rise[rises++] = now;
            }
        } else if (!l && level && rises == 1) {
            e->fall = now;
            fell = true;
        }
        level = l;
    }
    return true;
}

static void assert_ns(int64_t ns, double expect)
{
    g_assert_cmpfloat(ns, >=, expect - 1.0);
    g_assert_cmpfloat(ns, <=, expect + 1.0);
}

/* Independent, edge aligned outputs: period and duty at the pads */
static void test_independent(void)
{
    static const uint16_t val[6] = { 50, PERIOD - 1, 0, 40, 0, 80 };
    QTestState *qts = start();
    Edges a, b, x;

    run(qts, CTRL2_INDEP, val);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));
    assert_ns(a.rise[1] - a.rise[0], PERIOD * MOTC_NS);
    assert_ns(a.fall - a.rise[0], 40 * MOTC_NS);
    g_assert_true(edges(qts, PAD_B0, 100000, &b));
    assert_ns(b.rise[1] - b.rise[0], PERIOD * MOTC_NS);
    assert_ns(b.fall - b.rise[0], 80 * MOTC_NS);
    /* PWMX: set by VAL0, cleared by VAL1 */
    g_assert_true(edges(qts, PAD_X0, 100000, &x));
    assert_ns(x.rise[1] - x.rise[0], PERIOD * MOTC_NS);
    assert_ns(x.fall - x.rise[0], (PERIOD - 1 - 50) * MOTC_NS);

    g_assert_cmphex(rd(qts, STS) & STS_RF, ==, STS_RF);
    g_assert_cmphex(rd(qts, MCTRL) & MCTRL_LDOK0, ==, 0);
    qtest_quit(qts);
}

/* Complementary pair from PWM23 with deadtime (40.4.2.8) */
static void test_deadtime(void)
{
    static const uint16_t val[6] = { 0, PERIOD - 1, 0, 80, 0, 0 };
    QTestState *qts = start();
    Edges a, b;

    wr(qts, DTCNT0, 16);
    wr(qts, DTCNT1, 32);
    run(qts, 0, val);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));
    assert_ns(a.rise[1] - a.rise[0], PERIOD * MOTC_NS);
    assert_ns(a.fall - a.rise[0], (80 - 16) * MOTC_NS);
    g_assert_true(edges(qts, PAD_B0, 100000, &b));
    assert_ns(b.rise[1] - b.rise[0], PERIOD * MOTC_NS);
    assert_ns(b.fall - b.rise[0], (80 - 32) * MOTC_NS);
    /* B turns on DTCNT1 after A turned off (b is a later period) */
    assert_ns((b.rise[0] - a.fall) % (int64_t)(PERIOD * MOTC_NS),
              32 * MOTC_NS);
    qtest_quit(qts);
}

/* POLA inverts PWMA after the generator (Figure 40-25) */
static void test_polarity(void)
{
    static const uint16_t val[6] = { 0, PERIOD - 1, 0, 40, 0, 80 };
    QTestState *qts = start();
    Edges a;

    wr(qts, OCTRL, OCTRL_POLA);
    run(qts, CTRL2_INDEP, val);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));
    assert_ns(a.fall - a.rise[0], (PERIOD - 40) * MOTC_NS);
    qtest_quit(qts);
}

/* New values wait for LDOK and the next reload (40.4.3) */
static void test_ldok(void)
{
    static const uint16_t val[6] = { 0, PERIOD - 1, 0, 40, 0, 80 };
    QTestState *qts = start();
    Edges a;

    run(qts, CTRL2_INDEP, val);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));
    assert_ns(a.fall - a.rise[0], 40 * MOTC_NS);

    /* Without LDOK: RUF, then a reload error, and the old duty */
    wr(qts, VAL(3), 120);
    g_assert_cmphex(rd(qts, STS) & STS_RUF, ==, STS_RUF);
    wr(qts, STS, STS_RF | STS_REF);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));
    assert_ns(a.fall - a.rise[0], 40 * MOTC_NS);
    g_assert_cmphex(rd(qts, STS) & (STS_REF | STS_RF), ==, STS_REF | STS_RF);

    /* With LDOK the next period has it; VAL3 cannot be written meanwhile */
    wr(qts, MCTRL, MCTRL_RUN0 | MCTRL_LDOK0);
    wr(qts, VAL(3), 20);
    g_assert_cmphex(rd(qts, VAL(3)), ==, 120);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));
    assert_ns(a.fall - a.rise[0], 120 * MOTC_NS);
    g_assert_cmphex(rd(qts, MCTRL) & MCTRL_LDOK0, ==, 0);
    g_assert_cmphex(rd(qts, STS) & STS_RUF, ==, 0);
    qtest_quit(qts);
}

/* FTEST makes every fault active: the outputs go to PWMxFS at once */
static void test_fault(void)
{
    static const uint16_t val[6] = { 0, PERIOD - 1, 0, 80, 0, 80 };
    QTestState *qts = start();
    Edges a;
    int i;

    run(qts, CTRL2_INDEP, val);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));

    wr(qts, FSTS, FSTS_FTEST);
    g_assert_cmphex(rd(qts, FSTS) & 0x0F0F, ==, 0x0F0F);  /* FFPIN, FFLAG */
    for (i = 0; i < 4 * PERIOD; i += 10) {
        qtest_clock_step(qts, 10 * MOTC_NS);
        g_assert_false(qtest_get_irq(qts, PAD_A0));
    }

    /* Manual clearing: the fault input goes away, FFLAG stays */
    wr(qts, FSTS, 0);
    g_assert_false(edges(qts, PAD_A0, 3 * PERIOD * MOTC_NS, &a));
    /* FFLAG cleared: the outputs come back at the next cycle */
    wr(qts, FSTS, FSTS_FFLAG);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));
    assert_ns(a.fall - a.rise[0], 80 * MOTC_NS);

    /* DISMAP 0: no fault reaches the outputs */
    wr(qts, DISMAP, 0);
    wr(qts, FSTS, FSTS_FTEST);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));
    qtest_quit(qts);
}

/* MASK, OUTEN and the pin mux decide what the pad drives */
static void test_output_enable(void)
{
    static const uint16_t val[6] = { 0, PERIOD - 1, 0, 80, 0, 80 };
    QTestState *qts = start();
    Edges a;

    /* Before RUN and with OUTEN clear the output is tristated (40.5) */
    g_assert_cmphex(pad_drive(qts, PAD_A0), ==, DRIVE_MODULE);
    run(qts, CTRL2_INDEP, val);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));

    /* MASK forces 0 once UPDATE_MASK takes it */
    wr(qts, MASK, MASK_A0 | MASK_UPD0);
    g_assert_false(edges(qts, PAD_A0, 3 * PERIOD * MOTC_NS, &a));
    wr(qts, MASK, MASK_UPD0);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));

    /* OUTEN clear: the pad is not driven */
    wr(qts, OUTEN, OUTEN_ALL0 & ~0x0100);
    g_assert_cmphex(pad_drive(qts, PAD_A0), ==, DRIVE_MODULE);
    g_assert_false(edges(qts, PAD_A0, 3 * PERIOD * MOTC_NS, &a));
    wr(qts, OUTEN, OUTEN_ALL0);

    /* PD10 as GPIO: the PWM no longer reaches it */
    qtest_writel(qts, MSCR(PAD_A0), MSCR_OBE);
    g_assert_false(edges(qts, PAD_A0, 3 * PERIOD * MOTC_NS, &a));
    qtest_quit(qts);
}

/* MOTC_CLK is off at reset (27.3.15 DE = 0): the counter does not move */
static void test_motc_clk(void)
{
    static const uint16_t val[6] = { 0, PERIOD - 1, 0, 40, 0, 80 };
    QTestState *qts = start();
    Edges a;

    qtest_writel(qts, CGM_AC0_DC0, 0);
    run(qts, CTRL2_INDEP, val);
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(rd(qts, CNT), ==, 0);
    g_assert_false(edges(qts, PAD_A0, 3 * PERIOD * MOTC_NS, &a));

    /* Divided by 2: twice the period */
    qtest_writel(qts, CGM_AC0_DC0, DC_DE | 0x00010000);
    g_assert_true(edges(qts, PAD_A0, 100000, &a));
    assert_ns(a.rise[1] - a.rise[0], 2 * PERIOD * MOTC_NS);
    assert_ns(a.fall - a.rise[0], 2 * 40 * MOTC_NS);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/mpc5744p-flexpwm/independent", test_independent);
    qtest_add_func("/mpc5744p-flexpwm/deadtime", test_deadtime);
    qtest_add_func("/mpc5744p-flexpwm/polarity", test_polarity);
    qtest_add_func("/mpc5744p-flexpwm/ldok", test_ldok);
    qtest_add_func("/mpc5744p-flexpwm/fault", test_fault);
    qtest_add_func("/mpc5744p-flexpwm/output-enable", test_output_enable);
    qtest_add_func("/mpc5744p-flexpwm/motc-clk", test_motc_clk);
    return g_test_run();
}
