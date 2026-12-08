/*
 * MPC5748G Mode Entry Module (MC_ME)
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst). Plan: plans/qemu-mpc5744p.md,
 * Phase 11. Reference: MPC5748GRM Rev. 7.1 chapter 38.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_MPC5748G_MC_ME_H
#define HW_MISC_MPC5748G_MC_ME_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_MPC5748G_MC_ME "mpc5748g-mc-me"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5748GMCMEState, MPC5748G_MC_ME)

#define MPC5748G_MC_ME_MMIO_SIZE    0x4000

/* Cores 1-3 of MC_ME_CS/CCTL/CADDR: Z4a, Z4b and Z2 (Table 38-1) */
#define MPC5748G_MC_ME_NUM_CORES    3

/* Chip modes (38.3.1, S_CURRENT_MODE) */
#define MPC5748G_MODE_RESET         0x0
#define MPC5748G_MODE_SAFE          0x2
#define MPC5748G_MODE_DRUN          0x3
#define MPC5748G_MODE_RUN0          0x4
#define MPC5748G_MODE_RUN3          0x7
#define MPC5748G_MODE_STOP0         0xA
#define MPC5748G_MODE_STANDBY0      0xD
#define MPC5748G_MODE_RESET_DEST    0xF

/* MC_ME_CADDRn[RMC]: reset the core on the next mode change */
#define MPC5748G_MC_ME_CADDR_RMC    0x00000001u
#define MPC5748G_MC_ME_CADDR_ADDR   0xFFFFFFFCu

/*
 * Called at the end of a mode transition for each core: @run says
 * whether the core runs in the new mode; @start, when @run is set, that
 * it (re)starts at @addr, because it was off or CADDRn[RMC] is set.
 */
typedef void MPC5748GCoreControl(void *opaque, unsigned core, bool run,
                                 bool start, uint32_t addr);

struct MPC5748GMCMEState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;

    MPC5748GCoreControl *core_ctl;
    void *core_ctl_opaque;

    uint32_t gs;
    uint32_t mctl;
    uint32_t me;
    uint32_t is;
    uint32_t im;
    uint32_t imts;
    uint32_t dmts;
    uint32_t mc[16];        /* mode configurations, by mode number */
    uint32_t run_pc[8];
    uint32_t lp_pc[8];
    uint8_t pctl[128];
    uint32_t cs;
    uint16_t cctl[MPC5748G_MC_ME_NUM_CORES];
    uint32_t caddr[MPC5748G_MC_ME_NUM_CORES];
    bool key_ok;            /* the first MCTL write had KEY 0x5AF0 */
};

void mpc5748g_mc_me_set_core_control(MPC5748GMCMEState *s,
                                     MPC5748GCoreControl *cb, void *opaque);

/*
 * What the boot assist flash does before it gives control to the
 * application (MPC5748GRM 57.1.3): set the core controls and addresses
 * and request DRUN. @cores is a mask of cores 0-2 to run from DRUN.
 */
void mpc5748g_mc_me_boot(MPC5748GMCMEState *s, unsigned cores,
                         const uint32_t addr[MPC5748G_MC_ME_NUM_CORES]);

#endif
