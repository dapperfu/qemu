/*
 * A firmware for the software-in-the-loop bridge of devkit-mpc5744p
 * (docs/system/ppc/e200-sil.rst): it does what a small application on
 * the DEVKIT-MPC5744P would, and sil_harness.py plays the board's
 * buttons and potentiometer and watches the LEDs.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 *   - the red LED (PC11) is lit while SW1 (PF12) is pressed;
 *   - header pin J1-2 (PA3, GPIO[3] by MSCR[SSS] 0) follows J1-4 (PA4),
 *     an input with its pull-down on (SCH-29333 E1 sheet 10);
 *   - the green LED (PC12) is lit while the potentiometer (ADC1_AN6) is
 *     above half scale;
 *   - SW2 (PF13) ends the program: main() returns 0, which devkit_crt0.S
 *     passes to the test device as QEMU's exit status.
 * The LEDs are lit by a low level and the buttons are high when pressed,
 * as on the board. Everything is polled: devkit_crt0.S has no interrupt
 * handlers.
 *
 * Register layouts cite MPC5744PRM Rev. 6: SIUL2 16.2.11 (MSCR), 16.2.13
 * (GPDO) and 16.2.14 (GPDI); ADC 36.3 (MCR, NCMR0, CDRn).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define REG8(a)  (*(volatile uint8_t *)(uintptr_t)(a))

/* Base addresses, Table 5-1 */
#define SIUL2       0xFFFC0000u
#define ADC_1       0xFFE04000u

#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define GPDO(n)     (SIUL2 + 0x1300 + (n))
#define GPDI(n)     (SIUL2 + 0x1500 + (n))
#define MSCR_OBE    0x02000000u
#define MSCR_IBE    0x00080000u
#define MSCR_PUE    0x00010000u

#define ADC_MCR     (ADC_1 + 0x000)
#define ADC_NCMR0   (ADC_1 + 0x0A4)
#define ADC_CDR(n)  (ADC_1 + 0x100 + 4 * (n))
#define ADC_MCR_NSTART      0x01000000u
#define ADC_MCR_ADCLKSEL    0x00000100u
#define CDR_VALID   0x00080000u
#define CDR_CDATA   0x00000fffu

/* The pad of port pin P[n] */
#define PAD(port, n)    (((port) - 'A') * 16 + (n))
#define LED_RED     PAD('C', 11)
#define LED_GREEN   PAD('C', 12)
#define SW1         PAD('F', 12)
#define SW2         PAD('F', 13)
#define J1_2        PAD('A', 3)
#define J1_4        PAD('A', 4)
#define POT_CHANNEL 6

#define HALF_SCALE  2048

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

int main(void)
{
    /* Both LEDs dark before the pads drive them */
    led(LED_RED, 0);
    led(LED_GREEN, 0);
    REG32(MSCR(LED_RED)) = MSCR_OBE;
    REG32(MSCR(LED_GREEN)) = MSCR_OBE;
    REG32(MSCR(SW1)) = MSCR_IBE;
    REG32(MSCR(SW2)) = MSCR_IBE;
    REG8(GPDO(J1_2)) = 0;
    REG32(MSCR(J1_2)) = MSCR_OBE;
    REG32(MSCR(J1_4)) = MSCR_IBE | MSCR_PUE;

    /* One-shot conversions of the potentiometer, out of power down */
    REG32(ADC_NCMR0) = 1u << POT_CHANNEL;
    REG32(ADC_MCR) = ADC_MCR_ADCLKSEL;

    while (!REG8(GPDI(SW2))) {
        led(LED_RED, REG8(GPDI(SW1)));
        REG8(GPDO(J1_2)) = REG8(GPDI(J1_4));
        led(LED_GREEN, convert(POT_CHANNEL) > HALF_SCALE);
    }
    return 0;
}
