/*
 * MPC5744P Analog-to-Digital Converter (ADC)
 *
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 * Reference: MPC5744PRM Rev. 6 chapter 36.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_ADC_MPC5744P_ADC_H
#define HW_ADC_MPC5744P_ADC_H

#include "hw/core/sysbus.h"
#include "qemu/timer.h"
#include "qom/object.h"

#define TYPE_MPC5744P_ADC "mpc5744p-adc"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5744PADCState, MPC5744P_ADC)

#define MPC5744P_ADC_MMIO_SIZE      0x4000
#define MPC5744P_ADC_NUM_REGS       (0x400 / 4)
#define MPC5744P_ADC_NUM_CHANNELS   16

struct MPC5744PADCState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq;                   /* ADC_EOC */
    QEMUTimer timer;

    /* Property: the bus clock, which MCR[ADCLKSEL] halves or not */
    uint32_t freq_hz;

    uint32_t regs[MPC5744P_ADC_NUM_REGS];
    /* VALID, OVERW, RESULT and the right-aligned result of each channel */
    uint32_t cdr[MPC5744P_ADC_NUM_CHANNELS];
    /* The analog inputs as 12-bit results: QOM properties "input[n]" */
    uint16_t input[MPC5744P_ADC_NUM_CHANNELS];

    /* The normal and the injected chain: running, channels, position */
    bool n_active;
    bool j_active;
    uint16_t n_mask;
    uint16_t j_mask;
    uint8_t n_ch;
    uint8_t j_ch;
    /* When the conversion under way ends, in virtual time */
    int64_t conv_end;
    bool calibrated;
};

#endif
