/*
 * qtest for what the DEVKIT-MPC5744P board adds around the MPC5744P
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * The wiring is that of the Rev. E1 schematic (SCH-29333 E1): the RGB LED
 * D7 on PC11, PC12 and PC13 (lit when low, sheet 9), SW1 and SW2 on PF12
 * and PF13 (high when pressed, REQ30 and REQ31 of MPC5744PRM Table 4-7),
 * the potentiometer on ADC1_AN6, the OpenSDA serial port on LINFlexD_0
 * (sheet 8) and the SBC's LIN transceiver on LINFlexD_1 through J175
 * (sheet 11).
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define SIUL2       0xFFFC0000
#define DISR0       (SIUL2 + 0x10)
#define DIRER0      (SIUL2 + 0x18)
#define IREER0      (SIUL2 + 0x28)
#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define IMCR(n)     (SIUL2 + 0xA40 + 4 * (n))
#define GPDO(n)     (SIUL2 + 0x1300 + (n))
#define GPDI(n)     (SIUL2 + 0x1500 + (n))

#define MSCR_OBE    0x02000000
#define MSCR_IBE    0x00080000

#define ADC1_MCR    0xFFE04000
#define ADC1_NCMR0  (ADC1_MCR + 0x0A4)
#define ADC1_CDR(n) (ADC1_MCR + 0x100 + 4 * (n))
#define ADC_MCR_NSTART      0x01000000
#define ADC_MCR_ADCLKSEL    0x00000100
#define CDR_VALID   0x00080000

#define LINFLEXD0   0xFBE84000
#define LINFLEXD1   0xFFE90000
#define LINCR1      0x00
#define UARTCR      0x10
#define UARTSR      0x14
#define BDRL        0x38
#define BDRM        0x3C
#define UARTSR_DTF  0x00000002
#define UARTSR_DRF  0x00000004

#define PC11        43
#define PC12        44
#define PC13        45
#define PF12        92
#define PF13        93

static const struct {
    const char *prop;
    int pad;
} leds[] = {
    { "led-red", PC11 }, { "led-green", PC12 }, { "led-blue", PC13 },
};

static void test_leds(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");
    int i, j;

    for (i = 0; i < ARRAY_SIZE(leds); i++) {
        /* Dark while the pad is not driven, whatever PDO holds */
        g_assert_false(qtest_qom_get_bool(qts, "/machine", leds[i].prop));
        qtest_writel(qts, MSCR(leds[i].pad), MSCR_OBE);
        g_assert_true(qtest_qom_get_bool(qts, "/machine", leds[i].prop));
        qtest_writeb(qts, GPDO(leds[i].pad), 1);
        g_assert_false(qtest_qom_get_bool(qts, "/machine", leds[i].prop));
        qtest_writeb(qts, GPDO(leds[i].pad), 0);
        for (j = 0; j < ARRAY_SIZE(leds); j++) {
            g_assert(qtest_qom_get_bool(qts, "/machine", leds[j].prop) ==
                     (j <= i));
        }
    }

    qtest_system_reset(qts);
    for (i = 0; i < ARRAY_SIZE(leds); i++) {
        g_assert_false(qtest_qom_get_bool(qts, "/machine", leds[i].prop));
    }
    qtest_quit(qts);
}

static void test_buttons(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p,sw2=on");

    qtest_irq_intercept_out_named(qts, "/machine/soc/siul2", "sysbus-irq");

    qtest_writel(qts, MSCR(PF12), MSCR_IBE);
    qtest_writel(qts, MSCR(PF13), MSCR_IBE);
    g_assert_cmphex(qtest_readw(qts, GPDI(PF12)), ==, 0x0001);
    g_assert_false(qtest_qom_get_bool(qts, "/machine", "sw1"));
    g_assert_true(qtest_qom_get_bool(qts, "/machine", "sw2"));

    /* SW1 as REQ30, as the FCCU example sets it up */
    qtest_writel(qts, IMCR(203), 1);
    qtest_writel(qts, IREER0, 1u << 30);
    qtest_writel(qts, DIRER0, 1u << 30);
    g_assert_false(qtest_get_irq(qts, 3));

    qtest_qom_set_bool(qts, "/machine", "sw1", true);
    g_assert_cmphex(qtest_readw(qts, GPDI(PF12)), ==, 0x0101);
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 1u << 30);
    g_assert_true(qtest_get_irq(qts, 3));
    qtest_writel(qts, DISR0, 1u << 30);

    qtest_qom_set_bool(qts, "/machine", "sw1", false);
    qtest_qom_set_bool(qts, "/machine", "sw2", false);
    g_assert_cmphex(qtest_readw(qts, GPDI(PF12)), ==, 0x0000);
    g_assert_cmphex(qtest_readl(qts, DISR0), ==, 0);
    g_assert_false(qtest_get_irq(qts, 3));
    qtest_quit(qts);
}

static void test_potentiometer(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p");

    qtest_qmp_assert_success(qts, "{'execute': 'qom-set', 'arguments': "
                             "{'path': '/machine', "
                             "'property': 'potentiometer', 'value': 2048}}");
    /* A one-shot conversion of channel 6, out of power down */
    qtest_writel(qts, ADC1_NCMR0, 1 << 6);
    qtest_writel(qts, ADC1_MCR, ADC_MCR_ADCLKSEL);
    qtest_writel(qts, ADC1_MCR, ADC_MCR_ADCLKSEL | ADC_MCR_NSTART);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readl(qts, ADC1_CDR(6)), ==, CDR_VALID | 2048);
    qtest_quit(qts);
}

/*
 * LINFlexD_1 is behind the SBC's LIN transceiver, which puts what TXD
 * sends on RXD too while J175 joins them and the SBC has its 12 V.
 * LINFlexD_0 goes to the OpenSDA serial port and hears nothing back.
 */
static void lin_echo(const char *args, bool echo)
{
    static const uint32_t base[] = { LINFLEXD0, LINFLEXD1 };
    QTestState *qts = qtest_init(args);
    int i;

    /*
     * The pins the board uses: LIN0 TXD on PB2 (MSCR18 SSS 1), RXD from
     * PB3 (IMCR165 SSS 1); LIN1 TXD on PD9 (MSCR57 SSS 2), RXD from PD12
     * (IMCR166 SSS 2). MPC5744PRM Table 4-7.
     */
    qtest_writel(qts, MSCR(18), MSCR_OBE | 1);
    qtest_writel(qts, MSCR(19), MSCR_IBE);
    qtest_writel(qts, IMCR(165), 1);
    qtest_writel(qts, MSCR(57), MSCR_OBE | 2);
    qtest_writel(qts, MSCR(60), MSCR_IBE);
    qtest_writel(qts, IMCR(166), 2);

    for (i = 0; i < ARRAY_SIZE(base); i++) {
        /* UART mode, 8 bits, transmitter and receiver on */
        qtest_writel(qts, base[i] + LINCR1, 0x81);
        qtest_writel(qts, base[i] + UARTCR, 0x01);
        qtest_writel(qts, base[i] + UARTCR, 0x33);
        qtest_writel(qts, base[i] + LINCR1, 0x80);
        qtest_writeb(qts, base[i] + BDRL + 3, 0xA5);
        g_assert_cmphex(qtest_readl(qts, base[i] + UARTSR) &
                        (UARTSR_DTF | UARTSR_DRF), ==,
                        UARTSR_DTF | (i == 1 && echo ? UARTSR_DRF : 0));
        g_assert_cmphex(qtest_readl(qts, base[i] + BDRM) & 0xff, ==,
                        i == 1 && echo ? 0xA5 : 0);
    }
    qtest_quit(qts);
}

static void test_lin_echo(void)
{
    lin_echo("-M devkit-mpc5744p", true);
    lin_echo("-M devkit-mpc5744p,ext-12v=off", false);
    lin_echo("-M devkit-mpc5744p,jumpers=J175=3-5+4-6", false);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/devkit-mpc5744p/leds", test_leds);
    qtest_add_func("/devkit-mpc5744p/buttons", test_buttons);
    qtest_add_func("/devkit-mpc5744p/potentiometer", test_potentiometer);
    qtest_add_func("/devkit-mpc5744p/lin-echo", test_lin_echo);
    return g_test_run();
}
