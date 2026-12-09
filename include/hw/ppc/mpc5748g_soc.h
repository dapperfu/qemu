/*
 * NXP MPC5748G system on chip
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst). Plan: plans/qemu-mpc5744p.md,
 * Phase 11.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_PPC_MPC5748G_SOC_H
#define HW_PPC_MPC5748G_SOC_H

#include "qemu/units.h"
#include "hw/core/sysbus.h"
#include "hw/core/clock.h"
#include "hw/char/mpc5744p_linflexd.h"
#include "hw/core/or-irq.h"
#include "hw/gpio/mpc57xx_siul2.h"
#include "hw/intc/mpc5748g_intc.h"
#include "hw/misc/e200_testdev.h"
#include "hw/misc/mpc5748g_mc_me.h"
#include "hw/misc/mpc5748g_sema42.h"
#include "hw/net/mpc5744p_flexcan.h"
#include "hw/timer/mpc5744p_pit.h"
#include "target/ppc/cpu-qom.h"
#include "qom/object.h"

#define TYPE_MPC5748G_SOC "mpc5748g-soc"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5748GSoCState, MPC5748G_SOC)

/* Cores (MPC5748GRM Table 57-7): CPU0 Z4a, CPU1 Z4b, CPU2 Z2 */
#define MPC5748G_NUM_CORES          3
#define MPC5748G_CPU_Z4             POWERPC_CPU_TYPE_NAME("e200z4204n3")
#define MPC5748G_CPU_Z2             POWERPC_CPU_TYPE_NAME("e200z210n3")

/* Memories (MPC5748GRM Tables 3-1, 3-2 and 3-4) */
#define MPC5748G_UTEST_BASE         0x00400000
#define MPC5748G_UTEST_SIZE         (16 * KiB)
#define MPC5748G_HSM_DATA_BASE      0x00F80000
#define MPC5748G_HSM_DATA_SIZE      (32 * KiB)
/* Small HSM code, small and medium blocks, then the large blocks */
#define MPC5748G_FLASH_BASE         0x00F8C000
#define MPC5748G_FLASH_SIZE         (0x01580000 - MPC5748G_FLASH_BASE)
#define MPC5748G_SRAM_BASE          0x40000000
#define MPC5748G_SRAM_SIZE          (768 * KiB)

/* Peripheral bridge windows (Table 3-1) */
#define MPC5748G_PBRIDGEB_BASE      0xF8000000
#define MPC5748G_PBRIDGEA_BASE      0xFC000000
#define MPC5748G_PBRIDGE_SIZE       (64 * MiB)

/* Modelled peripherals (Tables 3-5 and 3-6) */
#define MPC5748G_SEMA42_BASE        0xFC03C000
#define MPC5748G_INTC_BASE          0xFC040000
#define MPC5748G_LINFLEXD0_BASE     0xFFE8C000
#define MPC5748G_LINFLEXD1_BASE     0xFBE8C000
#define MPC5748G_LINFLEXD2_BASE     0xFFE90000
#define MPC5748G_CAN0_BASE          0xFFEC0000
#define MPC5748G_PIT_BASE           0xFFF84000
#define MPC5748G_MC_ME_BASE         0xFFFB8000
#define MPC5748G_SIUL2_BASE         0xFFFC0000
/* Emulator-only test device, in a slot Table 3-6 lists as reserved */
#define MPC5748G_TESTDEV_BASE       0xFFF70000

#define MPC5748G_FIRC_HZ            16000000

#define MPC5748G_NUM_LINFLEXD       3

/* INTC vectors (MPC5748GRM Table 23-1, the interrupt vector table) */
#define MPC5748G_IRQ_PIT_CH0        226
#define MPC5748G_IRQ_SIUL2_EIRQ0    243
#define MPC5748G_IRQ_LINFLEXD0      376
#define MPC5748G_IRQ_LINFLEXD_STRIDE 3
#define MPC5748G_IRQ_CAN0_ERR       566
#define MPC5748G_NO_KERNEL_ENTRY    UINT64_MAX

struct MPC5748GSoCState {
    SysBusDevice parent_obj;

    /* Properties */
    bool test_device;
    bool boot_tlb_map;

    /*
     * Start address of core 0 when no boot header is valid, set by the
     * board from -kernel (MPC5748G_NO_KERNEL_ENTRY when none).
     */
    uint64_t kernel_entry;

    PowerPCCPU *cpu[MPC5748G_NUM_CORES];
    qemu_irq cpu_int[MPC5748G_NUM_CORES];
    bool int_level[MPC5748G_NUM_CORES];
    /* What MC_ME last told each core: running, and where it started */
    bool core_on[MPC5748G_NUM_CORES];
    uint32_t core_start[MPC5748G_NUM_CORES];
    uint32_t core_starts[MPC5748G_NUM_CORES];
    bool booting;
    Clock *firc;

    MemoryRegion utest;
    MemoryRegion hsm_data;
    MemoryRegion flash;
    MemoryRegion sram;

    MPC5744PLinFlexDState linflexd[MPC5748G_NUM_LINFLEXD];
    MPC5748GINTCState intc;
    MPC5748GMCMEState mc_me;
    MPC5748GSEMA42State sema42;
    MPC5744PPITState pit;
    MPC5744PFlexCANState flexcan0;
    OrIRQState can0_mb32_63;
    MPC57xxSIUL2State siul2;
    E200TestDevState testdev;
};

#endif
