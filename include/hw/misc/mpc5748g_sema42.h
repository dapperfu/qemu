/*
 * MPC5748G hardware semaphores (SEMA42)
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst). Plan: plans/qemu-mpc5744p.md,
 * Phase 11. Reference: MPC5748GRM Rev. 7.1 chapter 19.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_MPC5748G_SEMA42_H
#define HW_MISC_MPC5748G_SEMA42_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_MPC5748G_SEMA42 "mpc5748g-sema42"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5748GSEMA42State, MPC5748G_SEMA42)

#define MPC5748G_SEMA42_MMIO_SIZE   0x4000
#define MPC5748G_SEMA42_NUM_GATES   16

struct MPC5748GSEMA42State {
    SysBusDevice parent_obj;

    MemoryRegion mmio;

    uint8_t gate[MPC5748G_SEMA42_NUM_GATES];
    uint8_t rst_state;      /* RSTGSM: 1 after the first write (E2h) */
    uint8_t rst_master;     /* RSTGMS */
    uint8_t rst_gate;       /* RSTGTN */
};

#endif
