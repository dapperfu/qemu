/*
 * MPC5748G Interrupt Controller (INTC), three processors
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst). Plan: plans/qemu-mpc5744p.md,
 * Phase 11. Reference: MPC5748GRM Rev. 7.1 chapter 23.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_INTC_MPC5748G_INTC_H
#define HW_INTC_MPC5748G_INTC_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_MPC5748G_INTC "mpc5748g-intc"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5748GINTCState, MPC5748G_INTC)

#define MPC5748G_INTC_MMIO_SIZE     0x4000
/* 23.6.13: PSR0-1023; 23.6.12: SSCIR0-23; vectors 32-1023 are inputs */
#define MPC5748G_INTC_NUM_VECTORS   1024
#define MPC5748G_INTC_NUM_SSCIR     24
#define MPC5748G_INTC_FIRST_PERIPH  32
#define MPC5748G_INTC_NUM_PRC       3
/* 23.8.8: the LIFO is as deep as there are priorities (16) */
#define MPC5748G_INTC_LIFO_DEPTH    16

struct MPC5748GINTCState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq[MPC5748G_INTC_NUM_PRC];    /* to each core's INT input */

    uint32_t bcr;
    uint32_t mprot;
    uint32_t cpr[MPC5748G_INTC_NUM_PRC];
    uint32_t iackr[MPC5748G_INTC_NUM_PRC];
    uint8_t lifo[MPC5748G_INTC_NUM_PRC][MPC5748G_INTC_LIFO_DEPTH];
    uint32_t lifo_depth[MPC5748G_INTC_NUM_PRC];
    uint16_t psr[MPC5748G_INTC_NUM_VECTORS];
    uint8_t level[MPC5748G_INTC_NUM_VECTORS];   /* request lines, flags */
};

#endif
