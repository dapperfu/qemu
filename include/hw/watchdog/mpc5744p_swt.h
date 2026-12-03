/*
 * MPC5744P Software Watchdog Timer (SWT)
 *
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 * Plan: plans/qemu-mpc5744p.md, Q2. Reference: MPC5744PRM Rev. 6
 * chapter 43, chip configuration 7.9.2.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_WATCHDOG_MPC5744P_SWT_H
#define HW_WATCHDOG_MPC5744P_SWT_H

#include "hw/core/sysbus.h"
#include "hw/core/ptimer.h"
#include "qom/object.h"

#define TYPE_MPC5744P_SWT "mpc5744p-swt"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5744PSWTState, MPC5744P_SWT)

/* Size of the SWT slot in the memory map (MPC5744PRM Table 5-1) */
#define MPC5744P_SWT_MMIO_SIZE  0x4000

struct MPC5744PSWTState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq;
    Clock *clk;
    ptimer_state *timer;
    const char *name;

    uint32_t cr;
    uint32_t ir;
    uint32_t to;
    uint32_t wn;
    uint32_t sk;
    bool unlock_armed;      /* 0xC520 seen, 0xD928 completes the unlock */
    bool service_armed;     /* first half of a service sequence seen */
    bool timed_out;         /* first time-out taken with CR[ITR] = 1 */
};

#endif
