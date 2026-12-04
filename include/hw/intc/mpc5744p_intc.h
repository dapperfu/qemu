/*
 * MPC5744P Interrupt Controller (INTC)
 *
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 * Plan: plans/qemu-mpc5744p.md, Q7. Reference: MPC5744PRM Rev. 6
 * chapter 22.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_INTC_MPC5744P_INTC_H
#define HW_INTC_MPC5744P_INTC_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_MPC5744P_INTC "mpc5744p-intc"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5744PINTCState, MPC5744P_INTC)

#define MPC5744P_INTC_MMIO_SIZE     0x4000
/* Vectors 0-31 are the software interrupts, the rest are GPIO inputs */
#define MPC5744P_INTC_NUM_VECTORS   754
#define MPC5744P_INTC_NUM_SW        32
#define MPC5744P_INTC_LIFO_DEPTH    32

struct MPC5744PINTCState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq;           /* to the core's external interrupt input */

    uint32_t bcr;
    uint32_t cpr;
    uint32_t iackr;         /* VTBA and the last acknowledged vector */
    uint16_t psr[MPC5744P_INTC_NUM_VECTORS];
    uint8_t level[MPC5744P_INTC_NUM_VECTORS];   /* request lines and flags */
    uint8_t lifo[MPC5744P_INTC_LIFO_DEPTH];
    uint32_t lifo_depth;
};

#endif
