/*
 * MPC5744P Analog-to-Digital Converter (ADC), register stub
 *
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 * Plan: plans/qemu-mpc5744p.md, Q9. Reference: MPC5744PRM Rev. 6
 * chapter 31.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_ADC_MPC5744P_ADC_H
#define HW_ADC_MPC5744P_ADC_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_MPC5744P_ADC "mpc5744p-adc"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5744PADCState, MPC5744P_ADC)

#define MPC5744P_ADC_MMIO_SIZE      0x4000
#define MPC5744P_ADC_NUM_REGS       (0x400 / 4)
#define MPC5744P_ADC_NUM_CHANNELS   16

struct MPC5744PADCState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    uint32_t regs[MPC5744P_ADC_NUM_REGS];
    /* The analog inputs as 12-bit results: QOM properties "input[n]" */
    uint16_t input[MPC5744P_ADC_NUM_CHANNELS];
};

#endif
