/*
 * MPC5744P Clock Generation Module (MC_CGM), auxiliary clock 0
 *
 * e200 fork only; not an upstream QEMU file, and never to be submitted
 * there (docs/devel/code-provenance.rst).
 * Reference: MPC5744PRM Rev. 6 chapter 27 and 13.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_MPC5744P_CGM_H
#define HW_MISC_MPC5744P_CGM_H

#include "hw/core/sysbus.h"
#include "hw/core/clock.h"
#include "qom/object.h"

#define TYPE_MPC5744P_CGM "mpc5744p-cgm"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5744PCGMState, MPC5744P_CGM)

/*
 * The device covers the MC_CGM registers, 0x700-0x9FF of the 16 KB
 * slot at 0xFFFB0000 (MPC5744PRM 27.3); IRCOSC, XOSC and PLLDIG below
 * 0x700 are not part of it.
 */
#define MPC5744P_CGM_OFFSET     0x700
#define MPC5744P_CGM_MMIO_SIZE  0x300

/*
 * Clocks:
 *   "ircosc"   (in)  the 16 MHz IRCOSC
 *   "motc-clk" (out) MOTC_CLK, auxiliary clock 0 divider 0 (Table 13-1)
 *   "sgen-clk" (out) SGEN_CLK, divider 1
 *   "adc-clk"  (out) ADC_CLK, divider 2
 */
#define MPC5744P_CGM_AC0_NUM_DIV 3

struct MPC5744PCGMState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    Clock *ircosc;
    Clock *ac0[MPC5744P_CGM_AC0_NUM_DIV];

    uint32_t regs[MPC5744P_CGM_MMIO_SIZE / 4];
};

#endif
