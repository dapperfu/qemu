/*
 * NXP MPC5744P system on chip
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, D6.
 *
 * The SoC owns the core, the memories of MPC5744PRM Tables 5-1 and 5-4,
 * the modelled peripherals and an unimplemented-device slot for every other
 * module of Table 5-1. The core is e200z4251n3 on the real chip; the
 * e200z446n3 and e200z760n3 run the same SoC as what-if variants.
 *
 * Memories:
 *   UTEST 0x00400000 (16 KB), data flash 0x00800000 (96 KB) and code flash
 *   0x00F98000-0x011FFFFF are ROM, erased (0xFF) until an image is loaded;
 *   program and erase come with the flash controller (plan Q10). The code
 *   flash mirror at 0x08F98000 is an alias. SRAM 0x40000000 (384 KB) and
 *   DMEM 0x50800000 (64 KB) are RAM.
 *
 * Boot (MPC5744PRM 56.4.5, done at every reset once all devices and ROM
 * images are reset): the eight boot locations of Table 5-4 are searched,
 * lowest first, for a reset configuration halfword (RCHW) whose BOOT_ID
 * (low byte) is 0x5A; the core starts at the word at offset 4 and
 * SSCM_STATUS/SSCM_PSA report the result. Without a valid sector:
 *   - with -kernel, the core starts at the ELF entry point, as a debugger
 *     would start a RAM image (an emulator convenience);
 *   - otherwise the chip is in static mode (55.4.2.2): the BAM firmware,
 *     not emulated, would put the core in wait. Here the core halts and
 *     the SWT is stopped by the same register writes a program would use,
 *     so that the run does not reset every 16 ms.
 *
 * On the MMU cores the boot also writes TLB1: with boot-tlb-map=on (the
 * default) five entries map flash, SRAM, DMEM and the two peripheral
 * bridge windows; with boot-tlb-map=off only the e200z4RM 10.6.7 entry 0
 * is written (the 4 KB page of the start address, cache-inhibited). The
 * VLE bit of the flash (or boot page) entry follows the RCHW VLE flag.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "cpu.h"
#include "hw/ppc/mpc5744p_soc.h"
#include "hw/ppc/ppc.h"
#include "hw/core/qdev-clock.h"
#include "hw/core/qdev-properties.h"
#include "hw/misc/unimp.h"
#include "system/address-spaces.h"
#include "system/memory.h"

/* Boot locations, lowest first (MPC5744PRM Table 5-4) */
static const hwaddr mpc5744p_boot_locations[] = {
    0x00F98000, 0x00F9C000, 0x00FA0000, 0x00FB0000,
    0x01000000, 0x01040000, 0x01080000, 0x010C0000,
};

/* RCHW (56.4.5.2): bit 7 VLE, bits 8-15 BOOT_ID */
#define RCHW_VLE        0x0100
#define RCHW_BOOT_ID    0x00FF
#define RCHW_BOOT_ID_OK 0x5A

/* SWT_0 registers the static-mode stop writes (MPC5744PRM 43.3) */
#define SWT_CR          0x00
#define SWT_SR          0x10
#define SWT_CR_WEN      0x00000001u

/* Book E time base frequency on the MMU cores: the reset system clock */
#define MPC5744P_TB_HZ  MPC5744P_IRCOSC_HZ

typedef struct {
    const char *name;
    hwaddr base;
    hwaddr size;
} MPC5744PSlot;

/*
 * Every Table 5-1 slot without a model yet. Bridges and modules run
 * from the plan's Q6-Q10; a slot moves to a real device when one exists.
 */
static const MPC5744PSlot mpc5744p_unimplemented[] = {
    { "pbridge_1",  0xF8000000, 16 * KiB },
    { "ctu_0",      0xFBC10000, 16 * KiB },
    { "etimer_0",   0xFBC20000, 16 * KiB },
    { "etimer_2",   0xFBC28000, 16 * KiB },
    { "sgen_0",     0xFBC40000, 16 * KiB },
    { "adc_0",      0xFBE00000, 16 * KiB },
    { "adc_2",      0xFBE08000, 16 * KiB },
    { "srx_1",      0xFBE5C000, 16 * KiB },
    { "fccu",       0xFBF58000, 16 * KiB },
    { "dmamux_1",   0xFBF6C000, 16 * KiB },
    { "cmu",        0xFBFB0200, 0x140 },        /* CMU_0-4 */
    { "pbridge_0",  0xFC000000, 16 * KiB },
    { "xbar_0",     0xFC004000, 16 * KiB },
    { "smpu_0",     0xFC010000, 16 * KiB },
    { "xbic_0",     0xFC018000, 16 * KiB },
    { "pram",       0xFC020000, 16 * KiB },
    { "pcm",        0xFC028000, 16 * KiB },
    { "pflash",     0xFC030000, 16 * KiB },
    { "xbic_1",     0xFC034000, 16 * KiB },
    { "stm_0",      0xFC068000, 16 * KiB },
    { "eim",        0xFC07C000, 16 * KiB },
    { "dma_0",      0xFC0A0000, 16 * KiB },
    { "enet_0",     0xFC0B0000, 16 * KiB },
    { "dcl_ips0",   0xFFC00104, 4 },
    { "gcr",        0xFFC0C000, 8 },            /* GCR, RCCU_STAT */
    { "ctu_1",      0xFFC14000, 16 * KiB },
    { "etimer_1",   0xFFC24000, 16 * KiB },
    { "adc_3",      0xFFE0C000, 16 * KiB },
    { "flexray_0",  0xFFE50000, 16 * KiB },
    { "srx_0",      0xFFE5C000, 16 * KiB },
    { "stcu2",      0xFFF44000, 16 * KiB },
    { "memu",       0xFFF50000, 16 * KiB },
    { "crc_0",      0xFFF64000, 16 * KiB },
    { "dmamux_0",   0xFFF6C000, 16 * KiB },
    { "wkpu",       0xFFF98000, 16 * KiB },
    { "mc_pcu",     0xFFFA0000, 16 * KiB },     /* with PMC at +0x400 */
    { "mc_rgm",     0xFFFA8000, 16 * KiB },
    /* With IRCOSC, XOSC, PLLDIG; the MC_CGM registers are modelled */
    { "mc_cgm",     0xFFFB0000, 16 * KiB },
    { "mc_me",      0xFFFB8000, 16 * KiB },
    { "sipi_0",     0xFFFD0000, 16 * KiB },
    { "lfast_0",    0xFFFD8000, 16 * KiB },
    { "c55fmc",     0xFFFE0000, 16 * KiB },
    { "bam",        MPC5744P_BAM_BASE, 16 * KiB },
};

/* The INTC input of a peripheral vector (vectors 0-31 are software) */
static qemu_irq mpc5744p_intc_in(MPC5744PSoCState *s, int vector)
{
    return qdev_get_gpio_in(DEVICE(&s->intc), vector - MPC5744P_INTC_NUM_SW);
}

static uint32_t mpc5744p_ldl(hwaddr addr)
{
    return address_space_ldl_be(&address_space_memory, addr,
                                MEMTXATTRS_UNSPECIFIED, NULL);
}

static void mpc5744p_stl(hwaddr addr, uint32_t val)
{
    address_space_stl_be(&address_space_memory, addr, val,
                         MEMTXATTRS_UNSPECIFIED, NULL);
}

/* One IPROT TLB1 entry, identity-mapped; size a power of 2 >= 1 KB */
static void mpc5744p_set_tlb1(CPUPPCState *env, int entry, hwaddr base,
                              uint64_t size, uint32_t mas2_attr,
                              uint32_t mas3_perm)
{
    ppcmas_tlb_t *tlb = booke206_get_tlbm(env, 1, 0, entry);
    int tsize = ctz64(size / KiB);

    tlb->mas1 = MAS1_VALID | MAS1_IPROT | (tsize << MAS1_TSIZE_SHIFT);
    tlb->mas2 = (base & ~(size - 1)) | mas2_attr;
    tlb->mas7_3 = (base & ~(size - 1)) | mas3_perm;
}

#define PERM_ALL    (MAS3_SR | MAS3_SW | MAS3_SX | MAS3_UR | MAS3_UW | MAS3_UX)
#define PERM_IO     (MAS3_SR | MAS3_SW | MAS3_UR | MAS3_UW)

static void mpc5744p_boot_tlb(MPC5744PSoCState *s, uint32_t start, bool vle)
{
    CPUPPCState *env = &s->cpu->env;
    uint32_t vle_attr = vle ? MAS2_VLE : 0;

    if (!s->boot_tlb_map) {
        /* e200z4RM Table 10-7: 4 KB page of p_rstbase, WIMG = 0100 */
        mpc5744p_set_tlb1(env, 0, start & ~0xfffu, 4 * KiB,
                          MAS2_I | vle_attr, PERM_ALL);
        return;
    }
    /* Emulator convenience: the whole map, documented above */
    mpc5744p_set_tlb1(env, 0, 0x00000000, 32 * MiB, vle_attr, PERM_ALL);
    mpc5744p_set_tlb1(env, 1, MPC5744P_SRAM_BASE, 512 * KiB, 0, PERM_ALL);
    mpc5744p_set_tlb1(env, 2, MPC5744P_DMEM_BASE, MPC5744P_DMEM_SIZE, 0,
                      PERM_ALL);
    mpc5744p_set_tlb1(env, 3, MPC5744P_PBRIDGE1_BASE, MPC5744P_PBRIDGE_SIZE,
                      MAS2_I | MAS2_G, PERM_IO);
    mpc5744p_set_tlb1(env, 4, MPC5744P_PBRIDGE0_BASE, MPC5744P_PBRIDGE_SIZE,
                      MAS2_I | MAS2_G, PERM_IO);
}

static void mpc5744p_soc_boot(MPC5744PSoCState *s)
{
    PowerPCCPU *cpu = s->cpu;
    CPUPPCState *env = &cpu->env;
    CPUState *cs = CPU(cpu);
    bool vle_only = env->insns_flags2 & PPC2_VLE_ONLY;
    uint32_t start = 0;
    bool found = false;
    bool vle = false;
    int i;

    /* cpu_reset() also empties QEMU's TLB, so the entries below apply */
    cpu_reset(cs);

    for (i = 0; i < ARRAY_SIZE(mpc5744p_boot_locations); i++) {
        hwaddr loc = mpc5744p_boot_locations[i];
        uint16_t rchw = mpc5744p_ldl(loc) >> 16;

        if ((rchw & RCHW_BOOT_ID) == RCHW_BOOT_ID_OK) {
            found = true;
            vle = rchw & RCHW_VLE;
            start = mpc5744p_ldl(loc + 4);
            break;
        }
    }

    if (found) {
        if (vle_only && !vle) {
            warn_report_once("mpc5744p: the boot sector at 0x%" HWADDR_PRIx
                             " has RCHW[VLE] = 0, but %s executes VLE code "
                             "only (MPC5744PRM 56.4.5.2)",
                             mpc5744p_boot_locations[i], s->cpu_type);
        }
        mpc5744p_sscm_set_boot(&s->sscm, MPC5744P_SSCM_BMODE_SC, vle, start);
    } else if (s->kernel_entry != MPC5744P_NO_KERNEL_ENTRY) {
        start = s->kernel_entry;
        vle = vle_only;
        warn_report_once("mpc5744p: no boot sector holds a valid RCHW; "
                         "starting at the -kernel entry point 0x%08" PRIx32,
                         start);
        mpc5744p_sscm_set_boot(&s->sscm, MPC5744P_SSCM_BMODE_SC, vle, start);
    } else {
        warn_report_once("mpc5744p: no boot sector holds a valid RCHW: "
                         "static mode, the core stays halted "
                         "(MPC5744PRM 55.4.2.2)");
        mpc5744p_sscm_set_boot(&s->sscm, MPC5744P_SSCM_BMODE_SC, false,
                               MPC5744P_BAM_BASE);
        /* What the BAM would do: unlock and disable SWT_0 */
        mpc5744p_stl(MPC5744P_SWT0_BASE + SWT_SR, 0xC520);
        mpc5744p_stl(MPC5744P_SWT0_BASE + SWT_SR, 0xD928);
        mpc5744p_stl(MPC5744P_SWT0_BASE + SWT_CR,
                     mpc5744p_ldl(MPC5744P_SWT0_BASE + SWT_CR) & ~SWT_CR_WEN);
        cs->halted = 1;
        return;
    }

    env->nip = start;
    cs->halted = 0;
    if (env->mmu_model == POWERPC_MMU_BOOKE206) {
        mpc5744p_boot_tlb(s, start, vle);
    }
}

/*
 * The boot runs in the exit phase: by then every device has taken its
 * reset values and the ROM loader has filled the flash.
 */
static void mpc5744p_soc_reset_exit(Object *obj, ResetType type)
{
    MPC5744PSoCState *s = MPC5744P_SOC(obj);

    if (s->cpu) {
        mpc5744p_soc_boot(s);
    }
}

static void mpc5744p_soc_init(Object *obj)
{
    MPC5744PSoCState *s = MPC5744P_SOC(obj);
    int i;

    s->kernel_entry = MPC5744P_NO_KERNEL_ENTRY;
    s->ircosc = clock_new(obj, "ircosc");

    for (i = 0; i < MPC5744P_NUM_LINFLEXD; i++) {
        g_autofree char *name = g_strdup_printf("linflexd_%d", i);

        object_initialize_child(obj, name, &s->linflexd[i],
                                TYPE_MPC5744P_LINFLEXD);
    }
    object_initialize_child(obj, "swt_0", &s->swt, TYPE_MPC5744P_SWT);
    object_initialize_child(obj, "sscm", &s->sscm, TYPE_MPC5744P_SSCM);
    object_initialize_child(obj, "intc_0", &s->intc, TYPE_MPC5744P_INTC);
    object_initialize_child(obj, "pit_0", &s->pit, TYPE_MPC5744P_PIT);
    for (i = 0; i < MPC5744P_NUM_FLEXCAN; i++) {
        g_autofree char *name = g_strdup_printf("can_%d", i);

        object_initialize_child(obj, name, &s->flexcan[i],
                                TYPE_MPC5744P_FLEXCAN);
    }
    object_initialize_child(obj, "adc_1", &s->adc1, TYPE_MPC5744P_ADC);
    for (i = 0; i < MPC5744P_NUM_FLEXPWM; i++) {
        g_autofree char *name = g_strdup_printf("flexpwm_%d", i);

        object_initialize_child(obj, name, &s->flexpwm[i],
                                TYPE_MPC5744P_FLEXPWM);
    }
    object_initialize_child(obj, "mc_cgm", &s->cgm, TYPE_MPC5744P_CGM);
    object_initialize_child(obj, "siul2", &s->siul2, TYPE_MPC5744P_SIUL2);
    for (i = 0; i < MPC5744P_NUM_DSPI; i++) {
        g_autofree char *name = g_strdup_printf("dspi_%d", i);

        object_initialize_child(obj, name, &s->dspi[i], TYPE_MPC57XX_DSPI);
    }
}

/*
 * Connect the output @line[@n] of @dev to the SIUL2 port of @signal of
 * @module, and the "routed" answer to @routed when the device takes it
 */
static void mpc5744p_pad_out(MPC5744PSoCState *s, DeviceState *dev,
                             const char *line, int n, const char *routed,
                             const char *module, const char *signal)
{
    DeviceState *siul2 = DEVICE(&s->siul2);
    int k = mpc57xx_siul2_module_out(&s->siul2, module, signal);

    if (k < 0) {
        return;     /* no pad of this package carries it */
    }
    qdev_connect_gpio_out_named(dev, line, n,
        qdev_get_gpio_in_named(siul2, MPC57XX_SIUL2_MODULE_OUT, k));
    if (routed) {
        qdev_connect_gpio_out_named(siul2, MPC57XX_SIUL2_MODULE_OUT_ROUTED, k,
                                    qdev_get_gpio_in_named(dev, routed, 0));
    }
}

/* The same for the module input @signal, through its IMCR */
static void mpc5744p_pad_in(MPC5744PSoCState *s, DeviceState *dev,
                            const char *line, int n, const char *routed,
                            const char *module, const char *signal)
{
    DeviceState *siul2 = DEVICE(&s->siul2);
    int k = mpc57xx_siul2_module_in(&s->siul2, module, signal);

    if (k < 0) {
        return;
    }
    if (line) {
        qdev_connect_gpio_out_named(siul2, MPC57XX_SIUL2_MODULE_IN, k,
                                    qdev_get_gpio_in_named(dev, line, n));
    }
    if (routed) {
        qdev_connect_gpio_out_named(siul2, MPC57XX_SIUL2_MODULE_IN_ROUTED, k,
                                    qdev_get_gpio_in_named(dev, routed, 0));
    }
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 16.2.11 MSCR, 16.2.12 IMCR, 4.3.6
 * Table: 4-7 (pin muxing), 4-9 (peripheral muxing)
 * Implementation notes: the modelled modules reach the pins only through
 * the SIUL2. The pin table names the signals: TXD/RXD of LIN0-1 and
 * CAN0-2, A0-3, B0-3, X0-3, FAULT0-3 and EXT_SYNC of FlexPWM_0-1.
 */
static void mpc5744p_soc_wire_pads(MPC5744PSoCState *s)
{
    int i, n;

    for (i = 0; i < MPC5744P_NUM_LINFLEXD; i++) {
        DeviceState *dev = DEVICE(&s->linflexd[i]);
        g_autofree char *module = g_strdup_printf("LIN%d", i);

        mpc5744p_pad_out(s, dev, MPC5744P_LINFLEXD_TXD, 0,
                         MPC5744P_LINFLEXD_TXD_ROUTED, module, "TXD");
        mpc5744p_pad_in(s, dev, NULL, 0, MPC5744P_LINFLEXD_RXD_ROUTED,
                        module, "RXD");
    }
    for (i = 0; i < MPC5744P_NUM_FLEXCAN; i++) {
        DeviceState *dev = DEVICE(&s->flexcan[i]);
        g_autofree char *module = g_strdup_printf("CAN%d", i);

        mpc5744p_pad_out(s, dev, MPC5744P_FLEXCAN_TX, 0,
                         MPC5744P_FLEXCAN_TX_ROUTED, module, "TXD");
        mpc5744p_pad_in(s, dev, NULL, 0, MPC5744P_FLEXCAN_RX_ROUTED,
                        module, "RXD");
    }
    for (i = 0; i < MPC5744P_NUM_FLEXPWM; i++) {
        DeviceState *dev = DEVICE(&s->flexpwm[i]);
        g_autofree char *module = g_strdup_printf("FlexPWM_%d", i);
        static const char *const line[MPC5744P_FLEXPWM_NUM_OUTS] = {
            MPC5744P_FLEXPWM_PWMA, MPC5744P_FLEXPWM_PWMB,
            MPC5744P_FLEXPWM_PWMX,
        };

        for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
            g_autofree char *x = g_strdup_printf("X%d", n);
            int o;

            for (o = 0; o < MPC5744P_FLEXPWM_NUM_OUTS; o++) {
                g_autofree char *signal = g_strdup_printf("%c%d", "ABX"[o], n);

                mpc5744p_pad_out(s, dev, line[o], n, NULL, module, signal);
            }
            /* PWMX is an input as well, read in OCTRL[PWMX_IN] */
            mpc5744p_pad_in(s, dev, MPC5744P_FLEXPWM_PWMX_IN, n, NULL,
                            module, x);
        }
        for (n = 0; n < MPC5744P_FLEXPWM_NUM_FAULTS; n++) {
            g_autofree char *signal = g_strdup_printf("FAULT%d", n);

            mpc5744p_pad_in(s, dev, MPC5744P_FLEXPWM_FAULT, n, NULL,
                            module, signal);
        }
    }
    mpc5744p_pad_in(s, DEVICE(&s->flexpwm[0]), MPC5744P_FLEXPWM_EXT_SYNC, 0,
                    NULL, "FlexPWM_0", "EXT_SYNC");
}

static bool mpc5744p_soc_init_rom(MPC5744PSoCState *s, MemoryRegion *mr,
                                  const char *name, hwaddr base,
                                  uint64_t size, Error **errp)
{
    if (!memory_region_init_rom(mr, OBJECT(s), name, size, errp)) {
        return false;
    }
    /* Erased flash reads as all ones */
    memset(memory_region_get_ram_ptr(mr), 0xff, size);
    memory_region_add_subregion(get_system_memory(), base, mr);
    return true;
}

static void mpc5744p_soc_realize(DeviceState *dev, Error **errp)
{
    MPC5744PSoCState *s = MPC5744P_SOC(dev);
    MemoryRegion *sysmem = get_system_memory();
    static const hwaddr linflexd_base[MPC5744P_NUM_LINFLEXD] = {
        MPC5744P_LINFLEXD0_BASE, MPC5744P_LINFLEXD1_BASE,
    };
    Object *cpuobj;
    int i;

    if (!s->cpu_type) {
        error_setg(errp, "%s: cpu-type must be set", TYPE_MPC5744P_SOC);
        return;
    }

    /* Core */
    cpuobj = object_new(s->cpu_type);
    object_property_add_child(OBJECT(s), "cpu", cpuobj);
    object_unref(cpuobj);
    if (!qdev_realize(DEVICE(cpuobj), NULL, errp)) {
        return;
    }
    s->cpu = POWERPC_CPU(cpuobj);
    if (s->cpu->env.mmu_model == POWERPC_MMU_BOOKE206) {
        /* e200z4RM 2.4.8: time base, decrementer, FIT, watchdog */
        ppc_booke_timers_init(s->cpu, MPC5744P_TB_HZ, PPC_TIMER_E500);
    }

    /* Memories */
    if (!mpc5744p_soc_init_rom(s, &s->utest, "mpc5744p.utest",
                               MPC5744P_UTEST_BASE, MPC5744P_UTEST_SIZE,
                               errp) ||
        !mpc5744p_soc_init_rom(s, &s->dflash, "mpc5744p.dflash",
                               MPC5744P_DFLASH_BASE, MPC5744P_DFLASH_SIZE,
                               errp) ||
        !mpc5744p_soc_init_rom(s, &s->cflash, "mpc5744p.cflash",
                               MPC5744P_CFLASH_BASE, MPC5744P_CFLASH_SIZE,
                               errp)) {
        return;
    }
    memory_region_init_alias(&s->cflash_mirror, OBJECT(s),
                             "mpc5744p.cflash-mirror", &s->cflash, 0,
                             MPC5744P_CFLASH_SIZE);
    memory_region_add_subregion(sysmem, MPC5744P_CFLASH_MIRROR,
                                &s->cflash_mirror);

    if (!memory_region_init_ram(&s->sram, OBJECT(s), "mpc5744p.sram",
                                MPC5744P_SRAM_SIZE, errp)) {
        return;
    }
    memory_region_add_subregion(sysmem, MPC5744P_SRAM_BASE, &s->sram);
    if (!memory_region_init_ram(&s->dmem, OBJECT(s), "mpc5744p.dmem",
                                MPC5744P_DMEM_SIZE, errp)) {
        return;
    }
    memory_region_add_subregion(sysmem, MPC5744P_DMEM_BASE, &s->dmem);

    /*
     * Clocks: IRCOSC is fixed. MC_CGM gives the auxiliary clock 0 outputs
     * (MOTC_CLK for FlexPWM); XOSC and PLLDIG are not modelled yet.
     */
    clock_set_hz(s->ircosc, MPC5744P_IRCOSC_HZ);
    qdev_connect_clock_in(DEVICE(&s->cgm), "ircosc", s->ircosc);
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->cgm), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->cgm), 0,
                    MPC5744P_CGM_BASE + MPC5744P_CGM_OFFSET);

    /* Peripherals */
    for (i = 0; i < MPC5744P_NUM_LINFLEXD; i++) {
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->linflexd[i]), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->linflexd[i]), 0,
                        linflexd_base[i]);
    }

    qdev_connect_clock_in(DEVICE(&s->swt), "clk", s->ircosc);
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->swt), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->swt), 0, MPC5744P_SWT0_BASE);

    if (!sysbus_realize(SYS_BUS_DEVICE(&s->sscm), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->sscm), 0, MPC5744P_SSCM_BASE);

    /* INTC: its request goes to the core's external interrupt input */
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->intc), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->intc), 0, MPC5744P_INTC_BASE);
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->intc), 0,
                       qdev_get_gpio_in(DEVICE(s->cpu), PPCE500_INPUT_INT));

    /* LINFlexD: RXI, TXI and ERR, four vectors apart (Table 7-16) */
    for (i = 0; i < MPC5744P_NUM_LINFLEXD; i++) {
        int j;

        for (j = 0; j < MPC5744P_LINFLEXD_NUM_IRQS; j++) {
            sysbus_connect_irq(SYS_BUS_DEVICE(&s->linflexd[i]), j,
                mpc5744p_intc_in(s, MPC5744P_IRQ_LINFLEXD0 +
                                    i * MPC5744P_IRQ_LINFLEXD_STRIDE + j));
        }
    }

    if (!sysbus_realize(SYS_BUS_DEVICE(&s->pit), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->pit), 0, MPC5744P_PIT0_BASE);
    for (i = 0; i < MPC5744P_PIT_NUM_CHANNELS; i++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->pit), i,
                           mpc5744p_intc_in(s, MPC5744P_IRQ_PIT0_CH0 + i));
    }

    for (i = 0; i < MPC5744P_NUM_FLEXCAN; i++) {
        SysBusDevice *can = SYS_BUS_DEVICE(&s->flexcan[i]);
        int j;

        if (!sysbus_realize(can, errp)) {
            return;
        }
        sysbus_mmio_map(can, 0,
                        MPC5744P_CAN0_BASE + i * MPC5744P_CAN_STRIDE);
        for (j = 0; j < MPC5744P_FLEXCAN_NUM_IRQS; j++) {
            sysbus_connect_irq(can, j,
                mpc5744p_intc_in(s, MPC5744P_IRQ_CAN0 +
                                    i * MPC5744P_IRQ_CAN_STRIDE + j));
        }
    }

    if (!sysbus_realize(SYS_BUS_DEVICE(&s->adc1), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->adc1), 0, MPC5744P_ADC1_BASE);
    sysbus_connect_irq(SYS_BUS_DEVICE(&s->adc1), 0,
                       mpc5744p_intc_in(s, MPC5744P_IRQ_ADC1_EOC));

    /* FlexPWM: RF, COF and CAF of each submodule, FFLAG, REF (Table 7-16) */
    for (i = 0; i < MPC5744P_NUM_FLEXPWM; i++) {
        static const hwaddr base[MPC5744P_NUM_FLEXPWM] = {
            MPC5744P_FLEXPWM0_BASE, MPC5744P_FLEXPWM1_BASE,
        };
        static const int vector[MPC5744P_NUM_FLEXPWM] = {
            MPC5744P_IRQ_FLEXPWM0, MPC5744P_IRQ_FLEXPWM1,
        };
        SysBusDevice *pwm = SYS_BUS_DEVICE(&s->flexpwm[i]);
        int j;

        qdev_connect_clock_in(DEVICE(pwm), "clk",
                              qdev_get_clock_out(DEVICE(&s->cgm),
                                                 "motc-clk"));
        if (!sysbus_realize(pwm, errp)) {
            return;
        }
        sysbus_mmio_map(pwm, 0, base[i]);
        for (j = 0; j < MPC5744P_FLEXPWM_NUM_IRQS; j++) {
            sysbus_connect_irq(pwm, j, mpc5744p_intc_in(s, vector[i] + j));
        }
    }
    /* FlexPWM_0 master reload is the EXT_SYNC of FlexPWM_1 (Table 7-25) */
    qdev_connect_gpio_out_named(DEVICE(&s->flexpwm[0]),
        MPC5744P_FLEXPWM_MASTER_RELOAD, 0,
        qdev_get_gpio_in_named(DEVICE(&s->flexpwm[1]),
                               MPC5744P_FLEXPWM_EXT_SYNC, 0));

    /* SIUL2: one INTC vector for each eight REQ pins (Table 7-16) */
    if (!sysbus_realize(SYS_BUS_DEVICE(&s->siul2), errp)) {
        return;
    }
    sysbus_mmio_map(SYS_BUS_DEVICE(&s->siul2), 0, MPC5744P_SIUL2_BASE);
    for (i = 0; i < MPC57XX_SIUL2_NUM_IRQS; i++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(&s->siul2), i,
                           mpc5744p_intc_in(s, MPC5744P_IRQ_SIUL2_EIRQ0 + i));
    }

    /*
     * DSPI_0-3 (Addendum 2.4.9: 8, 8, 4 and 4 PCS), clocked by
     * PBRIDGEx_CLK (Figure 2-8), which is IRCOSC until MC_CGM is
     * modelled; five vectors each, nine apart (Table 7-16)
     */
    for (i = 0; i < MPC5744P_NUM_DSPI; i++) {
        static const hwaddr dspi_base[MPC5744P_NUM_DSPI] = {
            MPC5744P_DSPI0_BASE, MPC5744P_DSPI1_BASE,
            MPC5744P_DSPI2_BASE, MPC5744P_DSPI3_BASE,
        };
        SysBusDevice *spi = SYS_BUS_DEVICE(&s->dspi[i]);
        int j;

        qdev_prop_set_uint8(DEVICE(spi), "instance", i);
        qdev_prop_set_uint8(DEVICE(spi), "num-pcs", i < 2 ? 8 : 4);
        object_property_set_link(OBJECT(spi), "siul2", OBJECT(&s->siul2),
                                 &error_abort);
        qdev_connect_clock_in(DEVICE(spi), "clk", s->ircosc);
        if (!sysbus_realize(spi, errp)) {
            return;
        }
        sysbus_mmio_map(spi, 0, dspi_base[i]);
        for (j = 0; j < MPC57XX_DSPI_NUM_IRQS; j++) {
            sysbus_connect_irq(spi, j,
                mpc5744p_intc_in(s, MPC5744P_IRQ_DSPI0 +
                                    i * MPC5744P_IRQ_DSPI_STRIDE + j));
        }
    }

    mpc5744p_soc_wire_pads(s);

    if (s->test_device) {
        /* Created here: an unrealized child would fail qdev's checks */
        object_initialize_child(OBJECT(s), "testdev", &s->testdev,
                                TYPE_E200_TESTDEV);
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->testdev), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->testdev), 0,
                        MPC5744P_TESTDEV_BASE);
    }

    for (i = 0; i < ARRAY_SIZE(mpc5744p_unimplemented); i++) {
        g_autofree char *name =
            g_strdup_printf("mpc5744p.%s", mpc5744p_unimplemented[i].name);

        create_unimplemented_device(name, mpc5744p_unimplemented[i].base,
                                    mpc5744p_unimplemented[i].size);
    }
}

static const Property mpc5744p_soc_properties[] = {
    DEFINE_PROP_STRING("cpu-type", MPC5744PSoCState, cpu_type),
    DEFINE_PROP_BOOL("test-device", MPC5744PSoCState, test_device, false),
    DEFINE_PROP_BOOL("boot-tlb-map", MPC5744PSoCState, boot_tlb_map, true),
};

static void mpc5744p_soc_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "NXP MPC5744P (e200 fork)";
    dc->realize = mpc5744p_soc_realize;
    /* Owns the CPU and the system memory map: one per machine */
    dc->user_creatable = false;
    rc->phases.exit = mpc5744p_soc_reset_exit;
    device_class_set_props(dc, mpc5744p_soc_properties);
}

static const TypeInfo mpc5744p_soc_info = {
    .name          = TYPE_MPC5744P_SOC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5744PSoCState),
    .instance_init = mpc5744p_soc_init,
    .class_init    = mpc5744p_soc_class_init,
};

static void mpc5744p_soc_register_types(void)
{
    type_register_static(&mpc5744p_soc_info);
}

type_init(mpc5744p_soc_register_types)
