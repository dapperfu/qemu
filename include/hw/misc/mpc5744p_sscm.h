/*
 * MPC5744P System Status and Configuration Module (SSCM)
 *
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 * Plan: plans/qemu-mpc5744p.md, Q2. Reference: MPC5744PRM Rev. 6
 * chapter 56, Addendum Rev. 2 2.4.11.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_MPC5744P_SSCM_H
#define HW_MISC_MPC5744P_SSCM_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_MPC5744P_SSCM "mpc5744p-sscm"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5744PSSCMState, MPC5744P_SSCM)

#define MPC5744P_SSCM_MMIO_SIZE 0x4000

/* SSCM_STATUS[BMODE] (56.3.1) */
#define MPC5744P_SSCM_BMODE_CAN     1
#define MPC5744P_SSCM_BMODE_SCI     2
#define MPC5744P_SSCM_BMODE_SC      3   /* single chip: boot from flash */

struct MPC5744PSSCMState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;

    uint16_t error;
    uint16_t debugport;

    /* Set by the boot logic at every reset (56.4.5) */
    uint8_t bmode;
    bool vle;
    uint32_t psa;
};

/*
 * Record the result of the boot sector search: the boot mode, the VLE flag
 * of the boot sector's RCHW, and the processor start address (SSCM_PSA).
 */
void mpc5744p_sscm_set_boot(MPC5744PSSCMState *s, unsigned bmode, bool vle,
                            uint32_t psa);

#endif
