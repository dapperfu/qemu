/*
 * NXP MPC5744P system on chip
 *
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 * Plan: plans/qemu-mpc5744p.md, D6 and Q2.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_PPC_MPC5744P_SOC_H
#define HW_PPC_MPC5744P_SOC_H

#include "qemu/units.h"
#include "hw/core/sysbus.h"
#include "hw/core/clock.h"
#include "hw/adc/mpc5744p_adc.h"
#include "hw/char/mpc5744p_linflexd.h"
#include "hw/gpio/mpc57xx_siul2.h"
#include "hw/intc/mpc5744p_intc.h"
#include "hw/misc/e200_testdev.h"
#include "hw/misc/mpc5744p_cgm.h"
#include "hw/misc/mpc5744p_sscm.h"
#include "hw/net/mpc5744p_flexcan.h"
#include "hw/ssi/mpc57xx_dspi.h"
#include "hw/timer/mpc5744p_flexpwm.h"
#include "hw/timer/mpc5744p_pit.h"
#include "hw/watchdog/mpc5744p_swt.h"
#include "target/ppc/cpu-qom.h"
#include "qom/object.h"

#define TYPE_MPC5744P_SOC "mpc5744p-soc"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5744PSoCState, MPC5744P_SOC)

/* Memories (MPC5744PRM Tables 5-1 and 5-4) */
#define MPC5744P_UTEST_BASE         0x00400000
#define MPC5744P_UTEST_SIZE         (16 * KiB)
#define MPC5744P_DFLASH_BASE        0x00800000
#define MPC5744P_DFLASH_SIZE        (96 * KiB)
#define MPC5744P_CFLASH_BASE        0x00F98000
#define MPC5744P_CFLASH_SIZE        0x00268000  /* to 0x011FFFFF */
#define MPC5744P_CFLASH_MIRROR      0x08F98000
#define MPC5744P_SRAM_BASE          0x40000000
#define MPC5744P_SRAM_SIZE          (384 * KiB)
#define MPC5744P_DMEM_BASE          0x50800000
#define MPC5744P_DMEM_SIZE          (64 * KiB)

/* Peripheral bridge windows */
#define MPC5744P_PBRIDGE1_BASE      0xF8000000
#define MPC5744P_PBRIDGE0_BASE      0xFC000000
#define MPC5744P_PBRIDGE_SIZE       (64 * MiB)

/* Modelled peripherals */
#define MPC5744P_LINFLEXD0_BASE     0xFBE84000
#define MPC5744P_LINFLEXD1_BASE     0xFFE90000
#define MPC5744P_FLEXPWM0_BASE      0xFBC00000
#define MPC5744P_INTC_BASE          0xFC040000
#define MPC5744P_SWT0_BASE          0xFC050000
#define MPC5744P_ADC1_BASE          0xFFE04000
#define MPC5744P_DSPI0_BASE         0xFFE70000
#define MPC5744P_DSPI1_BASE         0xFFE74000
#define MPC5744P_DSPI2_BASE         0xFBE70000
#define MPC5744P_DSPI3_BASE         0xFBE74000
#define MPC5744P_CAN0_BASE          0xFFEC0000
#define MPC5744P_CAN_STRIDE         0x4000
#define MPC5744P_FLEXPWM1_BASE      0xFFC04000
#define MPC5744P_PIT0_BASE          0xFFF84000
#define MPC5744P_CGM_BASE           0xFFFB0000
#define MPC5744P_SIUL2_BASE         0xFFFC0000
#define MPC5744P_SSCM_BASE          0xFFFF8000
#define MPC5744P_BAM_BASE           0xFFFFC000
/* Emulator-only test device, in a slot Table 5-1 lists as reserved */
#define MPC5744P_TESTDEV_BASE       0xFFF70000

#define MPC5744P_IRCOSC_HZ          16000000

#define MPC5744P_NUM_LINFLEXD       2
#define MPC5744P_NUM_FLEXCAN        3
#define MPC5744P_NUM_FLEXPWM        2
#define MPC5744P_NUM_DSPI           4

/* INTC vectors (MPC5744PRM Table 7-16) */
#define MPC5744P_IRQ_PIT0_CH0       226
#define MPC5744P_IRQ_SIUL2_EIRQ0     243
#define MPC5744P_IRQ_DSPI0          259
#define MPC5744P_IRQ_DSPI_STRIDE    9
#define MPC5744P_IRQ_LINFLEXD0      376
#define MPC5744P_IRQ_LINFLEXD_STRIDE 4
#define MPC5744P_IRQ_ADC1_EOC        500
#define MPC5744P_IRQ_CAN0           520
#define MPC5744P_IRQ_CAN_STRIDE     13
#define MPC5744P_IRQ_FLEXPWM0       655
#define MPC5744P_IRQ_FLEXPWM1       670
#define MPC5744P_NO_KERNEL_ENTRY    UINT64_MAX

struct MPC5744PSoCState {
    SysBusDevice parent_obj;

    /* Properties */
    char *cpu_type;
    bool test_device;
    bool boot_tlb_map;

    /*
     * Start address used when no boot sector holds a valid RCHW, set by
     * the board from -kernel (MPC5744P_NO_KERNEL_ENTRY when none).
     */
    uint64_t kernel_entry;

    PowerPCCPU *cpu;
    Clock *ircosc;

    MemoryRegion utest;
    MemoryRegion dflash;
    MemoryRegion cflash;
    MemoryRegion cflash_mirror;
    MemoryRegion sram;
    MemoryRegion dmem;

    MPC5744PLinFlexDState linflexd[MPC5744P_NUM_LINFLEXD];
    MPC5744PSWTState swt;
    MPC5744PINTCState intc;
    MPC5744PPITState pit;
    MPC5744PFlexCANState flexcan[MPC5744P_NUM_FLEXCAN];
    MPC57xxDSPIState dspi[MPC5744P_NUM_DSPI];
    MPC5744PADCState adc1;
    MPC5744PFlexPWMState flexpwm[MPC5744P_NUM_FLEXPWM];
    MPC5744PCGMState cgm;
    MPC57xxSIUL2State siul2;
    MPC5744PSSCMState sscm;
    E200TestDevState testdev;
};

#endif
