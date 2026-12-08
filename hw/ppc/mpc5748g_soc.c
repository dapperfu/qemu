/*
 * NXP MPC5748G system on chip
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst). Plan: plans/qemu-mpc5744p.md,
 * Phase 11.
 *
 * Reference: MPC5748GRM Rev. 7.1.
 *
 * Cores (Table 57-7, chapter 58): CPU0 and CPU1 are e200z4204n3 (Z4a and
 * Z4b), CPU2 is e200z210n3 (Z2). They are cores 1, 2 and 3 of MC_ME,
 * processors 0, 1 and 2 of the INTC, and XBAR masters 0, 1 and 2 (Table
 * 21-1). The core types are fixed: this is the chip, not a what-if.
 *
 * Memories (Tables 3-1, 3-2 and 3-4): UTEST 0x00400000 (16 KB), HSM data
 * 0x00F80000 (32 KB) and the flash from the small HSM code block at
 * 0x00F8C000 to the end of the large blocks at 0x0157FFFF are ROM, erased
 * (0xFF) until an image is loaded; SRAM 0x40000000 (768 KB) is RAM. The
 * BAF ROM at 0x00404000 is not modelled: what it does is done below.
 *
 * Boot (57.1.3, done at every reset once all devices and ROM images are
 * reset): the boot header locations of Table 57-3 are searched in that
 * order for a header whose first halfword is 0x005A (Table 57-4). Its
 * configuration word enables CPU0 (bit 30), CPU1 (bit 28) and CPU2 (bit
 * 31), with their reset vectors at +0x10, +0x14 and +0x04 (Table 57-5).
 * As the BAF does, the SoC sets MC_ME_CCTLn[DRUN] and MC_ME_CADDRn of the
 * enabled cores and requests DRUN; MC_ME then starts them. The search
 * includes 0x00F8C000, which Table 57-3 searches when no HSM firmware
 * owns that block; there is no HSM here. Without a valid header:
 *   - with -kernel, core 0 starts at the ELF entry point, as a debugger
 *     would start a RAM image (an emulator convenience);
 *   - otherwise every core stays halted, as the BAF would leave them.
 *
 * Each core starts and stops only when MC_ME says so (chapter 38): at
 * reset every core is halted, and its INTC request is held off while it
 * does not run. The SoC properties "coreN-running" and "coreN-start" say
 * what MC_ME last did with core N.
 *
 * On the Z4 cores the boot also writes TLB1, as on the MPC5744P SoC: with
 * boot-tlb-map=on (the default) four entries map the flash, SRAM and the
 * two peripheral bridge windows; with boot-tlb-map=off only a 4 KB page of
 * the start address. The boot header has no VLE flag; the MPC5748G runs
 * VLE code, so the flash entry is a VLE page.
 *
 * Shared peripherals: INTC, SEMA42, MC_ME, SIUL2, PIT (four of its
 * channels), LINFlexD_0-2 and FlexCAN_0. The LINFlexD, PIT and FlexCAN
 * models are those of the MPC5744P, which have the same register layout;
 * the MPC5748G's FlexCAN has 96 message buffers, of which the model has
 * 64. Every other module of Tables 3-5 and 3-6 is an unimplemented-device
 * slot.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/units.h"
#include "qapi/error.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "qapi/visitor.h"
#include "cpu.h"
#include "hw/ppc/mpc5748g_soc.h"
#include "hw/ppc/ppc.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/misc/unimp.h"
#include "system/address-spaces.h"
#include "system/cpus.h"
#include "system/memory.h"

/* Boot header locations, in search order (MPC5748GRM Table 57-3) */
static const hwaddr mpc5748g_boot_headers[] = {
    0x00F8C000, 0x00FC0000, 0x00FD8000, 0x00FE0000, 0x00F90000,
    0x00F94000, 0x00F98000, 0x00F9C000, 0x00FA0000, 0x00FA4000,
    0x00FA8000,
};

/* Boot header (Tables 57-4 and 57-5) */
#define BH_ID           0x005A
#define BH_CPU2_VECTOR  0x04
#define BH_CPU0_VECTOR  0x10
#define BH_CPU1_VECTOR  0x14
#define BH_CPU0_EN      0x00000002u     /* bit 30 */
#define BH_CPU1_EN      0x00000008u     /* bit 28 */
#define BH_CPU2_EN      0x00000001u     /* bit 31 */

/* Book E time base of the Z4 cores: the reset system clock, FIRC */
#define MPC5748G_TB_HZ  MPC5748G_FIRC_HZ

typedef struct {
    const char *name;
    hwaddr base;
    hwaddr size;
} MPC5748GSlot;

/* Modules of Tables 3-5 and 3-6 that have no model yet */
static const MPC5748GSlot mpc5748g_unimplemented[] = {
    { "adc_1",      0xFBE00000, 16 * KiB },
    { "linflexd_3", 0xFBE90000, 16 * KiB },
    { "linflexd_5", 0xFBE94000, 16 * KiB },
    { "linflexd_7", 0xFBE98000, 16 * KiB },
    { "linflexd_9", 0xFBE9C000, 16 * KiB },
    { "linflexd_11", 0xFBEA0000, 16 * KiB },
    { "linflexd_13", 0xFBEA4000, 16 * KiB },
    { "linflexd_15", 0xFBEA8000, 16 * KiB },
    { "linflexd_17", 0xFBEAC000, 16 * KiB },
    { "flexcan_1",  0xFBEC0000, 16 * KiB },
    { "flexcan_3",  0xFBEC4000, 16 * KiB },
    { "flexcan_5",  0xFBEC8000, 16 * KiB },
    { "flexcan_7",  0xFBECC000, 16 * KiB },
    { "pbridge_a",  0xFC000000, 16 * KiB },
    { "xbar",       0xFC004000, 16 * KiB },
    { "smpu",       0xFC010000, 16 * KiB },
    { "pram",       0xFC020000, 16 * KiB },
    { "pflash",     0xFC030000, 16 * KiB },
    { "swt_0",      0xFC050000, 16 * KiB },
    { "swt_1",      0xFC054000, 16 * KiB },
    { "swt_2",      0xFC058000, 16 * KiB },
    { "stm_0",      0xFC068000, 16 * KiB },
    { "stm_1",      0xFC06C000, 16 * KiB },
    { "stm_2",      0xFC070000, 16 * KiB },
    { "edma",       0xFC0A0000, 16 * KiB },
    { "adc_0",      0xFFE00000, 16 * KiB },
    { "linflexd_4", 0xFFE94000, 16 * KiB },
    { "linflexd_6", 0xFFE98000, 16 * KiB },
    { "linflexd_8", 0xFFE9C000, 16 * KiB },
    { "linflexd_10", 0xFFEA0000, 16 * KiB },
    { "linflexd_12", 0xFFEA4000, 16 * KiB },
    { "linflexd_14", 0xFFEA8000, 16 * KiB },
    { "linflexd_16", 0xFFEAC000, 16 * KiB },
    { "flexcan_2",  0xFFEC4000, 16 * KiB },
    { "flexcan_4",  0xFFEC8000, 16 * KiB },
    { "flexcan_6",  0xFFECC000, 16 * KiB },
    { "mc_rgm",     0xFFFA8000, 16 * KiB },
    { "mc_cgm",     0xFFFB0000, 16 * KiB },
    { "sscm",       0xFFFF8000, 16 * KiB },
};

static qemu_irq mpc5748g_intc_in(MPC5748GSoCState *s, int vector)
{
    return qdev_get_gpio_in(DEVICE(&s->intc),
                            vector - MPC5748G_INTC_FIRST_PERIPH);
}

static uint32_t mpc5748g_ldl(hwaddr addr)
{
    return address_space_ldl_be(&address_space_memory, addr,
                                MEMTXATTRS_UNSPECIFIED, NULL);
}

/* One IPROT TLB1 entry, identity-mapped; size a power of 2 >= 1 KB */
static void mpc5748g_set_tlb1(CPUPPCState *env, int entry, hwaddr base,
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

static void mpc5748g_boot_tlb(MPC5748GSoCState *s, CPUPPCState *env,
                              uint32_t start)
{
    if (!s->boot_tlb_map) {
        mpc5748g_set_tlb1(env, 0, start & ~0xfffu, 4 * KiB,
                          MAS2_I | MAS2_VLE, PERM_ALL);
        return;
    }
    /* Emulator convenience, as documented above */
    mpc5748g_set_tlb1(env, 0, 0x00000000, 32 * MiB, MAS2_VLE, PERM_ALL);
    mpc5748g_set_tlb1(env, 1, MPC5748G_SRAM_BASE, 1 * MiB, MAS2_VLE,
                      PERM_ALL);
    mpc5748g_set_tlb1(env, 2, MPC5748G_PBRIDGEB_BASE, MPC5748G_PBRIDGE_SIZE,
                      MAS2_I | MAS2_G, PERM_IO);
    mpc5748g_set_tlb1(env, 3, MPC5748G_PBRIDGEA_BASE, MPC5748G_PBRIDGE_SIZE,
                      MAS2_I | MAS2_G, PERM_IO);
}

/* The core's INTC request reaches it only while it runs */
static void mpc5748g_update_int(MPC5748GSoCState *s, int core)
{
    qemu_set_irq(s->cpu_int[core], s->int_level[core] && s->core_on[core]);
}

static void mpc5748g_core_irq(void *opaque, int core, int level)
{
    MPC5748GSoCState *s = opaque;

    s->int_level[core] = level;
    mpc5748g_update_int(s, core);
}

static void mpc5748g_core_apply(MPC5748GSoCState *s, int core, bool run,
                                bool start, uint32_t addr)
{
    PowerPCCPU *cpu = s->cpu[core];
    CPUState *cs = CPU(cpu);

    if (start) {
        /* cpu_reset() also empties QEMU's TLB, so the entries apply */
        cpu_reset(cs);
        cpu->env.nip = addr;
        if (cpu->env.mmu_model == POWERPC_MMU_BOOKE206) {
            mpc5748g_boot_tlb(s, &cpu->env, addr);
        }
    }
    cs->halted = !run;
}

typedef struct {
    MPC5748GSoCState *s;
    int core;
    bool run;
    bool start;
    uint32_t addr;
} MPC5748GCoreWork;

static void mpc5748g_core_work(CPUState *cs, run_on_cpu_data data)
{
    MPC5748GCoreWork *w = data.host_ptr;

    mpc5748g_core_apply(w->s, w->core, w->run, w->start, w->addr);
    g_free(w);
}

/* MC_ME's request for one core at the end of a mode change */
static void mpc5748g_core_control(void *opaque, unsigned core, bool run,
                                  bool start, uint32_t addr)
{
    MPC5748GSoCState *s = opaque;
    MPC5748GCoreWork *w;

    s->core_on[core] = run;
    if (start) {
        s->core_start[core] = addr;
        s->core_starts[core]++;
    }
    mpc5748g_update_int(s, core);

    if (s->booting) {
        mpc5748g_core_apply(s, core, run, start, addr);
        return;
    }
    /* From a running core: the target core changes on its own thread */
    w = g_new(MPC5748GCoreWork, 1);
    *w = (MPC5748GCoreWork) { s, core, run, start, addr };
    async_run_on_cpu(CPU(s->cpu[core]), mpc5748g_core_work,
                     RUN_ON_CPU_HOST_PTR(w));
}

static void mpc5748g_soc_boot(MPC5748GSoCState *s)
{
    uint32_t addr[MPC5748G_NUM_CORES] = { 0 };
    unsigned cores = 0;
    int i;

    for (i = 0; i < MPC5748G_NUM_CORES; i++) {
        cpu_reset(CPU(s->cpu[i]));
        CPU(s->cpu[i])->halted = 1;
        s->core_on[i] = false;
        s->core_starts[i] = 0;
        s->core_start[i] = 0;
    }

    for (i = 0; i < ARRAY_SIZE(mpc5748g_boot_headers); i++) {
        hwaddr loc = mpc5748g_boot_headers[i];
        uint32_t cfg = mpc5748g_ldl(loc);

        if (cfg >> 16 == BH_ID) {
            cores = (cfg & BH_CPU0_EN ? BIT(0) : 0) |
                    (cfg & BH_CPU1_EN ? BIT(1) : 0) |
                    (cfg & BH_CPU2_EN ? BIT(2) : 0);
            addr[0] = mpc5748g_ldl(loc + BH_CPU0_VECTOR);
            addr[1] = mpc5748g_ldl(loc + BH_CPU1_VECTOR);
            addr[2] = mpc5748g_ldl(loc + BH_CPU2_VECTOR);
            if (!cores) {
                warn_report_once("mpc5748g: the boot header at 0x%"
                                 HWADDR_PRIx " enables no core "
                                 "(MPC5748GRM Table 57-5)", loc);
            }
            break;
        }
    }
    if (i == ARRAY_SIZE(mpc5748g_boot_headers)) {
        if (s->kernel_entry != MPC5748G_NO_KERNEL_ENTRY) {
            warn_report_once("mpc5748g: no valid boot header; starting core "
                             "0 at the -kernel entry point 0x%08" PRIx64,
                             s->kernel_entry);
            cores = BIT(0);
            addr[0] = s->kernel_entry;
        } else {
            warn_report_once("mpc5748g: no valid boot header: every core "
                             "stays halted (MPC5748GRM 57.1.3)");
        }
    }

    s->booting = true;
    mpc5748g_mc_me_boot(&s->mc_me, cores, addr);
    s->booting = false;
}

/*
 * The boot runs in the exit phase: by then every device has taken its
 * reset values and the ROM loader has filled the flash.
 */
static void mpc5748g_soc_reset_exit(Object *obj, ResetType type)
{
    MPC5748GSoCState *s = MPC5748G_SOC(obj);

    if (s->cpu[0]) {
        mpc5748g_soc_boot(s);
    }
}

static void mpc5748g_get_core_running(Object *obj, Visitor *v,
                                      const char *name, void *opaque,
                                      Error **errp)
{
    bool on = MPC5748G_SOC(obj)->core_on[(uintptr_t)opaque];

    visit_type_bool(v, name, &on, errp);
}

static void mpc5748g_get_core_start(Object *obj, Visitor *v,
                                    const char *name, void *opaque,
                                    Error **errp)
{
    uint32_t addr = MPC5748G_SOC(obj)->core_start[(uintptr_t)opaque];

    visit_type_uint32(v, name, &addr, errp);
}

static void mpc5748g_get_core_starts(Object *obj, Visitor *v,
                                     const char *name, void *opaque,
                                     Error **errp)
{
    uint32_t n = MPC5748G_SOC(obj)->core_starts[(uintptr_t)opaque];

    visit_type_uint32(v, name, &n, errp);
}

static void mpc5748g_soc_init(Object *obj)
{
    MPC5748GSoCState *s = MPC5748G_SOC(obj);
    int i;

    s->kernel_entry = MPC5748G_NO_KERNEL_ENTRY;
    s->firc = clock_new(obj, "firc");

    for (i = 0; i < MPC5748G_NUM_LINFLEXD; i++) {
        g_autofree char *name = g_strdup_printf("linflexd_%d", i);

        object_initialize_child(obj, name, &s->linflexd[i],
                                TYPE_MPC5744P_LINFLEXD);
    }
    object_initialize_child(obj, "intc", &s->intc, TYPE_MPC5748G_INTC);
    object_initialize_child(obj, "mc_me", &s->mc_me, TYPE_MPC5748G_MC_ME);
    object_initialize_child(obj, "sema42", &s->sema42,
                            TYPE_MPC5748G_SEMA42);
    object_initialize_child(obj, "pit", &s->pit, TYPE_MPC5744P_PIT);
    object_initialize_child(obj, "can_0", &s->flexcan0,
                            TYPE_MPC5744P_FLEXCAN);
    object_initialize_child(obj, "can_0-mb32-63", &s->can0_mb32_63,
                            TYPE_OR_IRQ);
    object_initialize_child(obj, "siul2", &s->siul2, TYPE_MPC5748G_SIUL2);

    qdev_init_gpio_in_named(DEVICE(obj), mpc5748g_core_irq, "core-int",
                            MPC5748G_NUM_CORES);

    for (i = 0; i < MPC5748G_NUM_CORES; i++) {
        g_autofree char *run = g_strdup_printf("core%d-running", i);
        g_autofree char *start = g_strdup_printf("core%d-start", i);
        g_autofree char *starts = g_strdup_printf("core%d-starts", i);

        object_property_add(obj, run, "bool", &bool_type_info,
                            mpc5748g_get_core_running, NULL, NULL,
                            (void *)(uintptr_t)i);
        object_property_set_description(obj, run,
            "Whether MC_ME runs this core in the current mode (read-only)");
        object_property_add(obj, start, "uint32", &uint32_type_info,
                            mpc5748g_get_core_start, NULL, NULL,
                            (void *)(uintptr_t)i);
        object_property_set_description(obj, start,
            "Address MC_ME last started this core at (read-only)");
        object_property_add(obj, starts, "uint32", &uint32_type_info,
                            mpc5748g_get_core_starts, NULL, NULL,
                            (void *)(uintptr_t)i);
        object_property_set_description(obj, starts,
            "How often MC_ME started this core since reset (read-only)");
    }
}

static bool mpc5748g_soc_init_rom(MPC5748GSoCState *s, MemoryRegion *mr,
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

static bool mpc5748g_soc_realize_cpus(MPC5748GSoCState *s, Error **errp)
{
    int i;

    for (i = 0; i < MPC5748G_NUM_CORES; i++) {
        const char *type = i < 2 ? MPC5748G_CPU_Z4 : MPC5748G_CPU_Z2;
        g_autofree char *name = g_strdup_printf("cpu%d", i);
        Object *cpuobj = object_new(type);

        object_property_add_child(OBJECT(s), name, cpuobj);
        object_unref(cpuobj);
        if (!qdev_realize(DEVICE(cpuobj), NULL, errp)) {
            return false;
        }
        s->cpu[i] = POWERPC_CPU(cpuobj);
        if (s->cpu[i]->env.mmu_model == POWERPC_MMU_BOOKE206) {
            /* e200z4RM 2.4.8: time base, decrementer, FIT, watchdog */
            ppc_booke_timers_init(s->cpu[i], MPC5748G_TB_HZ,
                                  PPC_TIMER_E500);
        }
        s->cpu_int[i] = qdev_get_gpio_in(DEVICE(cpuobj), PPCE500_INPUT_INT);
    }
    return true;
}

static void mpc5748g_soc_realize(DeviceState *dev, Error **errp)
{
    MPC5748GSoCState *s = MPC5748G_SOC(dev);
    MemoryRegion *sysmem = get_system_memory();
    static const hwaddr linflexd_base[MPC5748G_NUM_LINFLEXD] = {
        MPC5748G_LINFLEXD0_BASE, MPC5748G_LINFLEXD1_BASE,
        MPC5748G_LINFLEXD2_BASE,
    };
    SysBusDevice *sbd;
    int i, j;

    if (!mpc5748g_soc_realize_cpus(s, errp)) {
        return;
    }

    /* Memories */
    if (!mpc5748g_soc_init_rom(s, &s->utest, "mpc5748g.utest",
                               MPC5748G_UTEST_BASE, MPC5748G_UTEST_SIZE,
                               errp) ||
        !mpc5748g_soc_init_rom(s, &s->hsm_data, "mpc5748g.hsm-data",
                               MPC5748G_HSM_DATA_BASE, MPC5748G_HSM_DATA_SIZE,
                               errp) ||
        !mpc5748g_soc_init_rom(s, &s->flash, "mpc5748g.flash",
                               MPC5748G_FLASH_BASE, MPC5748G_FLASH_SIZE,
                               errp)) {
        return;
    }
    if (!memory_region_init_ram(&s->sram, OBJECT(s), "mpc5748g.sram",
                                MPC5748G_SRAM_SIZE, errp)) {
        return;
    }
    memory_region_add_subregion(sysmem, MPC5748G_SRAM_BASE, &s->sram);

    /* Clocks: FIRC is fixed; MC_CGM and the PLL are not modelled */
    clock_set_hz(s->firc, MPC5748G_FIRC_HZ);

    /* INTC: processor n's request goes to core n while it runs */
    sbd = SYS_BUS_DEVICE(&s->intc);
    if (!sysbus_realize(sbd, errp)) {
        return;
    }
    sysbus_mmio_map(sbd, 0, MPC5748G_INTC_BASE);
    for (i = 0; i < MPC5748G_NUM_CORES; i++) {
        sysbus_connect_irq(sbd, i,
                           qdev_get_gpio_in_named(dev, "core-int", i));
    }

    sbd = SYS_BUS_DEVICE(&s->mc_me);
    if (!sysbus_realize(sbd, errp)) {
        return;
    }
    sysbus_mmio_map(sbd, 0, MPC5748G_MC_ME_BASE);
    mpc5748g_mc_me_set_core_control(&s->mc_me, mpc5748g_core_control, s);

    sbd = SYS_BUS_DEVICE(&s->sema42);
    if (!sysbus_realize(sbd, errp)) {
        return;
    }
    sysbus_mmio_map(sbd, 0, MPC5748G_SEMA42_BASE);

    /* LINFlexD_n: RXI, TXI and ERR at 376 + 3n (Table 23-1) */
    for (i = 0; i < MPC5748G_NUM_LINFLEXD; i++) {
        sbd = SYS_BUS_DEVICE(&s->linflexd[i]);
        if (!sysbus_realize(sbd, errp)) {
            return;
        }
        sysbus_mmio_map(sbd, 0, linflexd_base[i]);
        for (j = 0; j < MPC5744P_LINFLEXD_NUM_IRQS; j++) {
            sysbus_connect_irq(sbd, j,
                mpc5748g_intc_in(s, MPC5748G_IRQ_LINFLEXD0 +
                                    i * MPC5748G_IRQ_LINFLEXD_STRIDE + j));
        }
    }

    sbd = SYS_BUS_DEVICE(&s->pit);
    if (!sysbus_realize(sbd, errp)) {
        return;
    }
    sysbus_mmio_map(sbd, 0, MPC5748G_PIT_BASE);
    for (i = 0; i < MPC5744P_PIT_NUM_CHANNELS; i++) {
        sysbus_connect_irq(sbd, i,
                           mpc5748g_intc_in(s, MPC5748G_IRQ_PIT_CH0 + i));
    }

    /*
     * FlexCAN_0 (Table 23-1): ERR 566, BOFF 567, then one vector each for
     * buffers 0-3, 4-7, 8-11, 12-15, 16-31 and 32-63 (568-573). The
     * model's four outputs for buffers 32-63 share vector 573.
     */
    if (!object_property_set_int(OBJECT(&s->can0_mb32_63), "num-lines", 4,
                                 errp) ||
        !qdev_realize(DEVICE(&s->can0_mb32_63), NULL, errp)) {
        return;
    }
    qdev_connect_gpio_out(DEVICE(&s->can0_mb32_63), 0,
                          mpc5748g_intc_in(s, MPC5748G_IRQ_CAN0_ERR + 7));
    sbd = SYS_BUS_DEVICE(&s->flexcan0);
    if (!sysbus_realize(sbd, errp)) {
        return;
    }
    sysbus_mmio_map(sbd, 0, MPC5748G_CAN0_BASE);
    for (j = 0; j < MPC5744P_FLEXCAN_NUM_IRQS; j++) {
        qemu_irq irq = j < 7 ?
            mpc5748g_intc_in(s, MPC5748G_IRQ_CAN0_ERR + j) :
            qdev_get_gpio_in(DEVICE(&s->can0_mb32_63), j - 7);

        sysbus_connect_irq(sbd, j, irq);
    }

    /* SIUL2: one vector for each eight EIRQ pins (Table 23-1) */
    sbd = SYS_BUS_DEVICE(&s->siul2);
    if (!sysbus_realize(sbd, errp)) {
        return;
    }
    sysbus_mmio_map(sbd, 0, MPC5748G_SIUL2_BASE);
    for (i = 0; i < MPC57XX_SIUL2_NUM_IRQS; i++) {
        sysbus_connect_irq(sbd, i,
                           mpc5748g_intc_in(s, MPC5748G_IRQ_SIUL2_EIRQ0 + i));
    }

    if (s->test_device) {
        object_initialize_child(OBJECT(s), "testdev", &s->testdev,
                                TYPE_E200_TESTDEV);
        if (!sysbus_realize(SYS_BUS_DEVICE(&s->testdev), errp)) {
            return;
        }
        sysbus_mmio_map(SYS_BUS_DEVICE(&s->testdev), 0,
                        MPC5748G_TESTDEV_BASE);
    }

    for (i = 0; i < ARRAY_SIZE(mpc5748g_unimplemented); i++) {
        g_autofree char *name =
            g_strdup_printf("mpc5748g.%s", mpc5748g_unimplemented[i].name);

        create_unimplemented_device(name, mpc5748g_unimplemented[i].base,
                                    mpc5748g_unimplemented[i].size);
    }
}

static const Property mpc5748g_soc_properties[] = {
    DEFINE_PROP_BOOL("test-device", MPC5748GSoCState, test_device, false),
    DEFINE_PROP_BOOL("boot-tlb-map", MPC5748GSoCState, boot_tlb_map, true),
};

static void mpc5748g_soc_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->desc = "NXP MPC5748G (e200 fork)";
    dc->realize = mpc5748g_soc_realize;
    /* Owns the CPUs and the system memory map: one per machine */
    dc->user_creatable = false;
    rc->phases.exit = mpc5748g_soc_reset_exit;
    device_class_set_props(dc, mpc5748g_soc_properties);
}

static const TypeInfo mpc5748g_soc_info = {
    .name          = TYPE_MPC5748G_SOC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5748GSoCState),
    .instance_init = mpc5748g_soc_init,
    .class_init    = mpc5748g_soc_class_init,
};

static void mpc5748g_soc_register_types(void)
{
    type_register_static(&mpc5748g_soc_info);
}

type_init(mpc5748g_soc_register_types)
