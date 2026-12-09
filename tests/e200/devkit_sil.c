/*
 * A firmware for the software-in-the-loop bridge of devkit-mpc5744p
 * (docs/system/ppc/e200-sil.rst): it does what a small application on
 * the DEVKIT-MPC5744P would, and sil_harness.py plays the board's
 * buttons and potentiometer and watches the LEDs and header pins.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 *   - the red LED (PC11) is lit while SW1 (PF12) is pressed, polled;
 *   - each press of SW1 toggles the blue LED (PC13) from an interrupt:
 *     PF12 is REQ30 (IMCR203 SSS 1, Table 4-7), its rising edge sets
 *     DISR0[EIF30] (IREER0, 16.2.6) and requests INTC vector 246, the
 *     SIUL2 group of REQ24-31 (DIRER0, 16.2.4; Table 7-16); the ISR
 *     clears the flag and toggles the LED;
 *   - header pin J1-6 (PA5) toggles on every PIT_0 channel 1 interrupt
 *     (INTC vector 227): 10000 cycles of the PIT clock, 250 us at the
 *     40 MHz the model runs it at until the clock modules are modelled;
 *   - header pin J1-2 (PA3, GPIO[3] by MSCR[SSS] 0) follows J1-4 (PA4),
 *     an input with its pull-down on (SCH-29333 E1 sheet 10);
 *   - the green LED (PC12) is lit while the potentiometer (ADC1_AN6) is
 *     above half scale;
 *   - SW2 (PF13) ends the program: main() returns 0, which devkit_crt0.S
 *     passes to the test device as QEMU's exit status.
 * The LEDs are lit by a low level and the buttons are high when pressed,
 * as on the board.
 *
 * It builds as Book E code for e200z446n3 and e200z760n3 and as VLE code
 * for the e200z4251n3; the interrupt entry is devkit_crt0.S's.
 *
 * Register layouts cite MPC5744PRM Rev. 6: SIUL2 16.2.3-16.2.14, INTC
 * 21.5, PIT 44.3, ADC 36.4 (devkit.h).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "devkit.h"

#define LED_RED     PAD('C', 11)
#define LED_GREEN   PAD('C', 12)
#define LED_BLUE    PAD('C', 13)
#define SW1         PAD('F', 12)
#define SW2         PAD('F', 13)
#define J1_2        PAD('A', 3)
#define J1_4        PAD('A', 4)
#define J1_6        PAD('A', 5)
#define POT_CHANNEL 6

#define SW1_REQ     30
#define HEARTBEAT_CH    1
#define HEARTBEAT_LDVAL 9999

#define HALF_SCALE  2048

/* The state of the blue LED, which the SW1 handler toggles */
static volatile int blue_lit;

static void led(int pad, int lit)
{
    REG8(GPDO(pad)) = !lit;
}

static uint32_t convert(int channel)
{
    uint32_t cdr;

    REG32(ADC_MCR) = ADC_MCR_ADCLKSEL | ADC_MCR_NSTART;
    do {
        cdr = REG32(ADC_CDR(channel));
    } while (!(cdr & CDR_VALID));
    return cdr & CDR_CDATA;
}

static void sw1_isr(void)
{
    REG32(SIUL2_DISR0) = EIRQ_BIT(SW1_REQ);     /* w1c (16.2.3) */
    blue_lit = !blue_lit;
    led(LED_BLUE, blue_lit);
}

static void heartbeat_isr(void)
{
    REG32(PIT_TFLG(HEARTBEAT_CH)) = PIT_TFLG_TIF;
    REG8(GPDO(J1_6)) = !REG8(GPDO(J1_6));
}

int main(void)
{
    /* The LEDs dark before the pads drive them */
    led(LED_RED, 0);
    led(LED_GREEN, 0);
    led(LED_BLUE, 0);
    REG32(MSCR(LED_RED)) = MSCR_OBE;
    REG32(MSCR(LED_GREEN)) = MSCR_OBE;
    REG32(MSCR(LED_BLUE)) = MSCR_OBE;
    REG32(MSCR(SW1)) = MSCR_IBE;
    REG32(MSCR(SW2)) = MSCR_IBE;
    REG8(GPDO(J1_2)) = 0;
    REG32(MSCR(J1_2)) = MSCR_OBE;
    REG32(MSCR(J1_4)) = MSCR_IBE | MSCR_PUE;
    REG8(GPDO(J1_6)) = 0;
    REG32(MSCR(J1_6)) = MSCR_OBE;

    /* SW1 as REQ30, rising edge, to the INTC */
    REG32(IMCR(IMCR_REQ(SW1_REQ))) = 1;
    REG32(SIUL2_IREER0) = EIRQ_BIT(SW1_REQ);
    REG32(SIUL2_DISR0) = EIRQ_BIT(SW1_REQ);
    intc_install(VEC_SIUL2(SW1_REQ / 8), sw1_isr, 5);
    REG32(SIUL2_DIRER0) = EIRQ_BIT(SW1_REQ);

    /* The heartbeat: PIT_0 out of MDIS, channel 1 */
    intc_install(VEC_PIT0_CH(HEARTBEAT_CH), heartbeat_isr, 4);
    REG32(PIT_MCR) = 0;
    REG32(PIT_LDVAL(HEARTBEAT_CH)) = HEARTBEAT_LDVAL;
    REG32(PIT_TCTRL(HEARTBEAT_CH)) = PIT_TCTRL_TIE | PIT_TCTRL_TEN;

    /* One-shot conversions of the potentiometer, out of power down */
    REG32(ADC_NCMR0) = 1u << POT_CHANNEL;
    REG32(ADC_MCR) = ADC_MCR_ADCLKSEL;

    irq_enable();
    while (!REG8(GPDI(SW2))) {
        led(LED_RED, REG8(GPDI(SW1)));
        REG8(GPDO(J1_2)) = REG8(GPDI(J1_4));
        led(LED_GREEN, convert(POT_CHANNEL) > HALF_SCALE);
    }
    irq_disable();
    return 0;
}
