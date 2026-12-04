/*
 * NXP DEVKIT-MPC5744P development board
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, D6.
 *
 * The board is an MPC5744P (hw/ppc/mpc5744p_soc.c) with:
 *   serial0  LINFlexD_1, the USB virtual COM port of the OpenSDA
 *            interface (PD9 TX / PD12 RX)
 *   serial1  LINFlexD_0, wired to the motherboard LIN PHY (PB2 / PB3)
 * The 40 MHz XOSC, the LED, the buttons and CAN come with plan Q6-Q8.
 *
 * The default core is e200z4251n3, the DEVKIT's core. e200z446n3 and
 * e200z760n3 run the same SoC with a core that also executes Book E code
 * and SPE (SPE2 on z760n3); no such chip exists.
 *
 * Images:
 *   -kernel x.elf                     load an ELF (its segments' physical
 *                                     addresses); boot from its RCHW
 *   -drive if=pflash,format=raw,file=x.bin
 *                                     raw code flash image: offset 0 is
 *                                     0x00F98000, at most 2464 KB
 *   -device loader,file=x.bin,addr=A,force-raw=on
 *                                     raw image at any address
 * S19 and Intel HEX images go through `objcopy -O binary` first.
 *
 * Machine properties:
 *   test-device=on     map the e200 test device (exit status at
 *                      0xFFF70000, see hw/misc/e200_testdev.c); off by
 *                      default, since no such device exists on the chip
 *   boot-tlb-map=off   on the MMU cores, write only the reset TLB entry of
 *                      e200z4RM 10.6.7 instead of mapping the whole chip
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "cpu.h"
#include "elf.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/ppc/mpc5744p_soc.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "system/kvm.h"
#include "system/system.h"

#define TYPE_DEVKIT_MPC5744P_MACHINE MACHINE_TYPE_NAME("devkit-mpc5744p")

typedef struct DevkitMPC5744PMachineState {
    MachineState parent_obj;

    MPC5744PSoCState soc;
    bool test_device;
    bool boot_tlb_map;
    CanBusState *canbus[MPC5744P_NUM_FLEXCAN];
} DevkitMPC5744PMachineState;

DECLARE_INSTANCE_CHECKER(DevkitMPC5744PMachineState, DEVKIT_MPC5744P_MACHINE,
                         TYPE_DEVKIT_MPC5744P_MACHINE)

/* -drive if=pflash: a raw image of the code flash from 0x00F98000 */
static void devkit_load_pflash(DevkitMPC5744PMachineState *dms)
{
    DriveInfo *dinfo = drive_get(IF_PFLASH, 0, 0);
    BlockBackend *blk;
    g_autofree uint8_t *data = NULL;
    int64_t len;

    if (!dinfo) {
        return;
    }
    blk = blk_by_legacy_dinfo(dinfo);
    /* The SoC owns the flash, so it claims the drive */
    if (blk_attach_dev(blk, DEVICE(&dms->soc)) < 0 ||
        blk_set_perm(blk, BLK_PERM_CONSISTENT_READ, BLK_PERM_ALL,
                     &error_fatal) < 0) {
        error_report("devkit-mpc5744p: cannot use the pflash drive");
        exit(EXIT_FAILURE);
    }
    len = blk_getlength(blk);
    if (len <= 0 || len > MPC5744P_CFLASH_SIZE) {
        error_report("devkit-mpc5744p: the pflash image must hold 1 to %d "
                     "bytes of code flash from 0x%08x",
                     MPC5744P_CFLASH_SIZE, MPC5744P_CFLASH_BASE);
        exit(EXIT_FAILURE);
    }
    data = g_malloc(len);
    if (blk_pread(blk, 0, len, data, 0) < 0) {
        error_report("devkit-mpc5744p: cannot read the pflash image");
        exit(EXIT_FAILURE);
    }
    rom_add_blob_fixed("mpc5744p.cflash-image", data, len,
                       MPC5744P_CFLASH_BASE);
}

static void devkit_mpc5744p_init(MachineState *machine)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(machine);
    DeviceState *soc;
    int i;

    if (kvm_enabled()) {
        error_report("machine %s does not support the KVM accelerator",
                     MACHINE_GET_CLASS(machine)->name);
        exit(EXIT_FAILURE);
    }

    object_initialize_child(OBJECT(machine), "soc", &dms->soc,
                            TYPE_MPC5744P_SOC);
    soc = DEVICE(&dms->soc);
    qdev_prop_set_string(soc, "cpu-type", machine->cpu_type);
    qdev_prop_set_bit(soc, "test-device", dms->test_device);
    qdev_prop_set_bit(soc, "boot-tlb-map", dms->boot_tlb_map);
    /* serial0 is the USB virtual COM port, LINFlexD_1 */
    qdev_prop_set_chr(DEVICE(&dms->soc.linflexd[1]), "chardev",
                      serial_hd(0));
    qdev_prop_set_chr(DEVICE(&dms->soc.linflexd[0]), "chardev",
                      serial_hd(1));
    for (i = 0; i < MPC5744P_NUM_FLEXCAN; i++) {
        object_property_set_link(OBJECT(&dms->soc.flexcan[i]), "canbus",
                                 OBJECT(dms->canbus[i]), &error_fatal);
    }
    sysbus_realize(SYS_BUS_DEVICE(soc), &error_fatal);

    devkit_load_pflash(dms);

    if (machine->kernel_filename) {
        uint64_t entry;
        ssize_t size = load_elf(machine->kernel_filename, NULL, NULL, NULL,
                                &entry, NULL, NULL, NULL, ELFDATA2MSB,
                                PPC_ELF_MACHINE, 0, 0);

        if (size < 0) {
            error_report("devkit-mpc5744p: could not load ELF image '%s' "
                         "(raw images: -drive if=pflash or -device loader)",
                         machine->kernel_filename);
            exit(EXIT_FAILURE);
        }
        dms->soc.kernel_entry = entry;
    }
}

static bool devkit_get_test_device(Object *obj, Error **errp)
{
    return DEVKIT_MPC5744P_MACHINE(obj)->test_device;
}

static void devkit_set_test_device(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5744P_MACHINE(obj)->test_device = value;
}

static bool devkit_get_boot_tlb_map(Object *obj, Error **errp)
{
    return DEVKIT_MPC5744P_MACHINE(obj)->boot_tlb_map;
}

static void devkit_set_boot_tlb_map(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5744P_MACHINE(obj)->boot_tlb_map = value;
}

static void devkit_mpc5744p_instance_init(Object *obj)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);
    int i;

    dms->boot_tlb_map = true;
    /* canbus0 is FlexCAN_0, on the board's transceiver: -object can-bus */
    for (i = 0; i < MPC5744P_NUM_FLEXCAN; i++) {
        g_autofree char *name = g_strdup_printf("canbus%d", i);

        object_property_add_link(obj, name, TYPE_CAN_BUS,
                                 (Object **)&dms->canbus[i],
                                 object_property_allow_set_link, 0);
    }
}

static void devkit_mpc5744p_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    static const char * const valid_cpu_types[] = {
        POWERPC_CPU_TYPE_NAME("e200z4251n3"),
        POWERPC_CPU_TYPE_NAME("e200z446n3"),
        POWERPC_CPU_TYPE_NAME("e200z760n3"),
        NULL,
    };

    mc->desc = "NXP DEVKIT-MPC5744P (e200z4251n3; z446n3/z760n3 are "
               "what-if cores; e200 fork)";
    mc->init = devkit_mpc5744p_init;
    mc->default_cpu_type = POWERPC_CPU_TYPE_NAME("e200z4251n3");
    mc->valid_cpu_types = valid_cpu_types;
    mc->max_cpus = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
    mc->no_parallel = 1;

    object_class_property_add_bool(oc, "test-device", devkit_get_test_device,
                                   devkit_set_test_device);
    object_class_property_set_description(oc, "test-device",
        "Map the e200 test exit device at 0xFFF70000 (emulator only)");
    object_class_property_add_bool(oc, "boot-tlb-map",
                                   devkit_get_boot_tlb_map,
                                   devkit_set_boot_tlb_map);
    object_class_property_set_description(oc, "boot-tlb-map",
        "On MMU cores, map flash, SRAM, DMEM and the peripheral windows in "
        "TLB1 at reset (off: only the e200z4RM 10.6.7 entry 0)");
}

static const TypeInfo devkit_mpc5744p_machine_info = {
    .name          = TYPE_DEVKIT_MPC5744P_MACHINE,
    .parent        = TYPE_MACHINE,
    .instance_size = sizeof(DevkitMPC5744PMachineState),
    .instance_init = devkit_mpc5744p_instance_init,
    .class_init    = devkit_mpc5744p_class_init,
};

static void devkit_mpc5744p_register_types(void)
{
    type_register_static(&devkit_mpc5744p_machine_info);
}

type_init(devkit_mpc5744p_register_types)
