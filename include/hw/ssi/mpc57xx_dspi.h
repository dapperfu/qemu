/*
 * MPC57xx Serial Peripheral Interface (DSPI/SPI)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * Reference: MPC5744PRM Rev. 6 chapter 49; MPC5744P RM Addendum Rev. 2,
 * 2.4.9 (instances) and Table 7-16 (interrupt vectors).
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_SSI_MPC57XX_DSPI_H
#define HW_SSI_MPC57XX_DSPI_H

#include "hw/core/sysbus.h"
#include "hw/core/clock.h"
#include "hw/ssi/ssi.h"
#include "qom/object.h"

#define TYPE_MPC57XX_DSPI "mpc57xx-dspi"
OBJECT_DECLARE_SIMPLE_TYPE(MPC57xxDSPIState, MPC57XX_DSPI)

#define MPC57XX_DSPI_MMIO_SIZE      0x4000
#define MPC57XX_DSPI_MAX_FIFO       5
#define MPC57XX_DSPI_MAX_CTAR       4
#define MPC57XX_DSPI_MAX_PCS        8
#define MPC57XX_DSPI_MAX_EVENTS     160

/*
 * Interrupt requests, in the order of their vectors (MPC5744P RM Addendum
 * Table 7-16): TFUF or RFOF, EOQF, TFFF, TCF, RFDF.
 */
enum {
    MPC57XX_DSPI_IRQ_TFUF_RFOF,
    MPC57XX_DSPI_IRQ_EOQF,
    MPC57XX_DSPI_IRQ_TFFF,
    MPC57XX_DSPI_IRQ_TCF,
    MPC57XX_DSPI_IRQ_RFDF,
    MPC57XX_DSPI_NUM_IRQS,
};

/*
 * GPIO outputs:
 *   "dma-tx"  the TFFF DMA request (RSER[TFFF_DIRS] = 1)
 *   "dma-rx"  the RFDF DMA request (RSER[RFDF_DIRS] = 1)
 *   "pcs"     PCS0 to PCSn-1 at their electrical level, for a machine
 *             without a board model
 */
#define MPC57XX_DSPI_DMA_TX     "dma-tx"
#define MPC57XX_DSPI_DMA_RX     "dma-rx"
#define MPC57XX_DSPI_PCS        "pcs"

/* What a frame does at one instant: see dspi_plan_frame() */
typedef struct MPC57xxDSPIEvent {
    int64_t t;              /* ns after the start of the frame */
    uint8_t kind;
    uint8_t arg;
} MPC57xxDSPIEvent;

typedef struct MPC57xxSIUL2State MPC57xxSIUL2State;
typedef struct E200BoardState E200BoardState;

struct MPC57xxDSPIState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    qemu_irq irq[MPC57XX_DSPI_NUM_IRQS];
    qemu_irq dma_tx;
    qemu_irq dma_rx;
    qemu_irq pcs_out[MPC57XX_DSPI_MAX_PCS];
    Clock *clk;
    QEMUTimer *timer;
    SSIBus *ssi;

    /* Properties */
    uint8_t instance;       /* n of DSPI_n: the pin table's "DSPIn" */
    uint8_t num_pcs;
    uint8_t fifo_depth;
    MPC57xxSIUL2State *siul2;

    /* Registers */
    uint32_t mcr;
    uint32_t tcr;
    uint32_t ctar[MPC57XX_DSPI_MAX_CTAR];
    uint32_t sr;            /* the flags; counters and pointers are below */
    uint32_t rser;
    uint32_t pushr;         /* the last PUSHR write */
    uint32_t txfifo[MPC57XX_DSPI_MAX_FIFO];
    uint8_t tx_count;
    uint8_t tx_next;
    uint32_t rxfifo[MPC57XX_DSPI_MAX_FIFO];
    uint8_t rx_count;
    uint8_t rx_next;
    uint32_t rx_shift;      /* a frame waiting for room in the RX FIFO */
    bool rx_shift_full;

    /* The frame in progress */
    bool busy;
    uint32_t cmd;           /* its TX FIFO entry */
    uint32_t rx_data;
    uint32_t ssi_resp;      /* what the SSI peripherals answered */
    bool ssi_active;
    int64_t frame_start;    /* QEMU_CLOCK_VIRTUAL ns */
    int64_t next_frame;     /* not before: the delay after transfer */
    uint32_t num_events;
    uint32_t cur_event;
    MPC57xxDSPIEvent events[MPC57XX_DSPI_MAX_EVENTS];

    /* The levels of the outputs */
    uint8_t pcs_level;      /* bit n: PCSn */
    uint8_t pcs_held;       /* PCS asserted from a CONT frame */
    uint8_t sck_level;
    uint8_t sout_level;
    uint8_t last_ctar;

    /* Not migrated: found again from the SIUL2 */
    E200BoardState *board;
    int out_sck;
    int out_sout;
    int out_pcs[MPC57XX_DSPI_MAX_PCS];
    int *miso_drive;        /* by net: driver for the SSI peripherals */
    int miso_net;           /* the net they drive now, or -1 */
    char module[8];         /* "DSPI2" */
};

#endif
