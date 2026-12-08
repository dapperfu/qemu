/*
 * e200-test: a minimal machine for running bare-metal test programs on the
 * e200 cores (e200z446n3, e200z760n3, e200z4251n3, e200z4204n3, e200z210n3).
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5xxx-spc5.md.
 *
 * Memory map:
 *   0x00000000  RAM (-m, default 64 MiB)
 *   0xF0000000  16550 UART (byte registers, regshift 0) on serial0,
 *               interrupt on the core's external input
 *   0xF0001000  test device (hw/misc/e200_testdev.c): write the exit
 *               status at +0, read "E200" at +4
 *
 * Boot: -kernel loads a big-endian ELF and starts at its entry point. At
 * every reset the machine writes two TLB1 entries, as an emulator
 * convenience in place of the reset TLB entry 0 of e200z4RM 10.6.7:
 *   entry 0: RAM, identity, all permissions, IPROT
 *   entry 1: the I/O window, identity, read/write, cache-inhibited, guarded
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "cpu.h"
#include "elf.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/char/serial-mm.h"
#include "hw/misc/e200_testdev.h"
#include "hw/ppc/ppc.h"
#include "system/address-spaces.h"
#include "system/kvm.h"
#include "system/reset.h"
#include "system/system.h"

#define TYPE_E200_TEST_MACHINE MACHINE_TYPE_NAME("e200-test")

#define E200_TEST_IO_BASE       0xF0000000ULL
#define E200_TEST_IO_SIZE       (1 * MiB)
#define E200_TEST_UART_BASE     (E200_TEST_IO_BASE + 0x0000)
#define E200_TEST_CTL_BASE      (E200_TEST_IO_BASE + 0x1000)
#define E200_TEST_TB_FREQ       (100 * 1000 * 1000)
#define E200_TEST_UART_BAUDBASE 115200

typedef struct E200TestMachineState {
    MachineState parent_obj;

    PowerPCCPU *cpu;
    E200TestDevState testdev;
    uint64_t entry;
    /* e200 fork: OR MAS2[VLE] into the RAM TLB1 entry (MMU cores) */
    bool force_vle;
} E200TestMachineState;

DECLARE_INSTANCE_CHECKER(E200TestMachineState, E200_TEST_MACHINE,
                         TYPE_E200_TEST_MACHINE)

/* TLB1 entry covering [base, base + size), size a power of 2 >= 1 KB */
static void e200_test_set_tlb1(CPUPPCState *env, int entry, hwaddr base,
                               uint64_t size, uint32_t mas2_attr,
                               uint32_t mas3_perm)
{
    ppcmas_tlb_t *tlb = booke206_get_tlbm(env, 1, 0, entry);
    int tsize = ctz64(size / KiB);

    tlb->mas1 = MAS1_VALID | MAS1_IPROT | (tsize << MAS1_TSIZE_SHIFT);
    tlb->mas2 = (base & ~(size - 1)) | mas2_attr;
    tlb->mas7_3 = (base & ~(size - 1)) | mas3_perm;
}

static void e200_test_reset(void *opaque)
{
    E200TestMachineState *ems = opaque;
    MachineState *ms = MACHINE(ems);
    PowerPCCPU *cpu = ems->cpu;
    CPUPPCState *env = &cpu->env;

    /* cpu_reset() also empties QEMU's TLB, so the entries below apply */
    cpu_reset(CPU(cpu));
    CPU(cpu)->halted = 0;
    env->nip = ems->entry;

    if (env->mmu_model == POWERPC_MMU_BOOKE206) {
        uint32_t ram_mas2 = ems->force_vle ? MAS2_VLE : 0;

        e200_test_set_tlb1(env, 0, 0, pow2ceil(ms->ram_size), ram_mas2,
                           MAS3_SR | MAS3_SW | MAS3_SX |
                           MAS3_UR | MAS3_UW | MAS3_UX);
        e200_test_set_tlb1(env, 1, E200_TEST_IO_BASE, E200_TEST_IO_SIZE,
                           MAS2_I | MAS2_G,
                           MAS3_SR | MAS3_SW | MAS3_UR | MAS3_UW);
    }
}

static void e200_test_init(MachineState *machine)
{
    E200TestMachineState *ems = E200_TEST_MACHINE(machine);
    PowerPCCPU *cpu;
    CPUPPCState *env;
    MemoryRegion *sysmem = get_system_memory();

    if (kvm_enabled()) {
        error_report("machine %s does not support the KVM accelerator",
                     MACHINE_GET_CLASS(machine)->name);
        exit(EXIT_FAILURE);
    }
    if (machine->ram_size > 2 * GiB) {
        error_report("e200-test supports at most 2 GiB of RAM");
        exit(EXIT_FAILURE);
    }

    cpu = POWERPC_CPU(cpu_create(machine->cpu_type));
    env = &cpu->env;
    ems->cpu = cpu;

    /* Book E time base on MMU cores (e200z4RM 2.4.8); VLE-only / MPU cores
     * have no DEC/TCR (MPC5744PRM Table 7-2). */
    if (env->mmu_model == POWERPC_MMU_BOOKE206) {
        ppc_booke_timers_init(cpu, E200_TEST_TB_FREQ, PPC_TIMER_E500);
    }

    memory_region_add_subregion(sysmem, 0, machine->ram);

    serial_mm_init(sysmem, E200_TEST_UART_BASE, 0,
                   qdev_get_gpio_in(DEVICE(cpu), PPCE500_INPUT_INT),
                   E200_TEST_UART_BAUDBASE, serial_hd(0), DEVICE_BIG_ENDIAN);

    object_initialize_child(OBJECT(ems), "testdev", &ems->testdev,
                            TYPE_E200_TESTDEV);
    sysbus_realize(SYS_BUS_DEVICE(&ems->testdev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(&ems->testdev), 0, E200_TEST_CTL_BASE);

    if (machine->kernel_filename) {
        uint64_t entry;
        ssize_t size = load_elf(machine->kernel_filename, NULL, NULL, NULL,
                                &entry, NULL, NULL, NULL, ELFDATA2MSB,
                                PPC_ELF_MACHINE, 0, 0);

        if (size < 0) {
            error_report("e200-test: could not load ELF image '%s'",
                         machine->kernel_filename);
            exit(EXIT_FAILURE);
        }
        ems->entry = entry;
    }

    qemu_register_reset(e200_test_reset, ems);
}

static bool e200_test_get_force_vle(Object *obj, Error **errp)
{
    return E200_TEST_MACHINE(obj)->force_vle;
}

static void e200_test_set_force_vle(Object *obj, bool value, Error **errp)
{
    E200_TEST_MACHINE(obj)->force_vle = value;
}

static void e200_test_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    static const char * const valid_cpu_types[] = {
        POWERPC_CPU_TYPE_NAME("e200z446n3"),
        POWERPC_CPU_TYPE_NAME("e200z760n3"),
        POWERPC_CPU_TYPE_NAME("e200z4251n3"),
        POWERPC_CPU_TYPE_NAME("e200z4204n3"),
        POWERPC_CPU_TYPE_NAME("e200z210n3"),
        NULL,
    };

    mc->desc = "e200 test machine (RAM, UART, exit device; e200 fork)";
    mc->init = e200_test_init;
    mc->default_cpu_type = POWERPC_CPU_TYPE_NAME("e200z446n3");
    mc->valid_cpu_types = valid_cpu_types;
    mc->default_ram_id = "e200-test.ram";
    mc->default_ram_size = 64 * MiB;
    mc->max_cpus = 1;

    object_class_property_add_bool(oc, "force-vle",
                                   e200_test_get_force_vle,
                                   e200_test_set_force_vle);
    object_class_property_set_description(oc, "force-vle",
        "Set MAS2[VLE] on the identity RAM TLB1 entry (MMU e200 cores)");
}

static const TypeInfo e200_test_machine_info = {
    .name          = TYPE_E200_TEST_MACHINE,
    .parent        = TYPE_MACHINE,
    .instance_size = sizeof(E200TestMachineState),
    .class_init    = e200_test_class_init,
};

static void e200_test_register_types(void)
{
    type_register_static(&e200_test_machine_info);
}

type_init(e200_test_register_types)
