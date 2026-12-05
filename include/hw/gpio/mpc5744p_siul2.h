/*
 * MPC5744P System Integration Unit Lite2 (SIUL2)
 *
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 * Reference: MPC5744PRM Rev. 6 chapter 16 and Table 4-7.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_GPIO_MPC5744P_SIUL2_H
#define HW_GPIO_MPC5744P_SIUL2_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_MPC5744P_SIUL2 "mpc5744p-siul2"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5744PSIUL2State, MPC5744P_SIUL2)

#define MPC5744P_SIUL2_MMIO_SIZE    0x4000

/* Pads A[0] to J[10]: MSCR0 to MSCR154 */
#define MPC5744P_SIUL2_NUM_PADS     155
#define MPC5744P_SIUL2_NUM_PORTS    10
/* IMCR32 to IMCR233 are implemented */
#define MPC5744P_SIUL2_IMCR_FIRST   32
#define MPC5744P_SIUL2_NUM_IMCR     202
#define MPC5744P_SIUL2_NUM_EIRQ     32
/* One request to the INTC for each group of eight REQ pins */
#define MPC5744P_SIUL2_NUM_IRQS     4

/* The pad number of port pin P[n], for example PAD('C', 11) for PC11 */
#define MPC5744P_SIUL2_PAD(port, n) (((port) - 'A') * 16 + (n))

/* GPIO lines, one for each pad */
#define MPC5744P_SIUL2_PAD_IN       "pad-in"    /* level put on the pad */
#define MPC5744P_SIUL2_PAD_OUT      "pad-out"   /* level of the pad */

struct MPC5744PSIUL2State {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq[MPC5744P_SIUL2_NUM_IRQS];
    qemu_irq pad_out[MPC5744P_SIUL2_NUM_PADS];

    /* Properties */
    uint32_t midr1;
    uint32_t midr2;

    uint32_t disr;
    uint32_t direr;
    uint32_t dirsr;
    uint32_t ireer;
    uint32_t ifeer;
    uint32_t ifer;
    uint32_t ifmcr[MPC5744P_SIUL2_NUM_EIRQ];
    uint32_t ifcpr;
    uint32_t mscr[MPC5744P_SIUL2_NUM_PADS];
    uint32_t imcr[MPC5744P_SIUL2_NUM_IMCR];
    /* PDO, one byte for each eight pads, pad 8n in bit 7 as in PGPDO */
    uint8_t pdo[MPC5744P_SIUL2_NUM_PORTS * 2];

    /* What the board puts on each pad; kept over a reset */
    uint8_t ext[MPC5744P_SIUL2_NUM_PADS];
    /* The level of each pad, as last sent on pad-out */
    uint8_t level[MPC5744P_SIUL2_NUM_PADS];
    /* The REQ inputs after the IMCR selection, for the edge detection */
    uint32_t req;
};

/* The level of a pad: what GPDI would read with the input buffer on */
bool mpc5744p_siul2_pad_level(MPC5744PSIUL2State *s, unsigned pad);

#endif
