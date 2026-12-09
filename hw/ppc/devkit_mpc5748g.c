/*
 * NXP DEVKIT-MPC5748G development board
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst). Plan: plans/qemu-mpc5744p.md,
 * Phase 11, and plans/sil-harness.md.
 *
 * The board is wired as its schematic SCH-29030 says, Rev. D (3 Apr 2018)
 * by default or Rev. B (27 Jun 2016) with rev=B. The netlist is
 * plans/devkit-mpc5748g-nets.tsv; the tables in devkit_mpc5748g_nets.c.inc
 * are generated from it, and the board nets (hw/misc/e200_board.c) sit
 * between the SIUL2 pads and everything on the board:
 *   serial0  LINFlexD_2 (PC8 TX / PC9 RX), the USB virtual COM port of
 *            the OpenSDA interface (sheet 10)
 *   serial1  LINFlexD_0 (PB2 TX / PB3 RX) on the LIN transceiver U1
 *            (sheet 9). U1 is supplied from P3 pin 3 (LIN0-VSUP), which
 *            the board does not feed: with lin-vsup=on the harness
 *            supplies it and serial1 is the LIN wire, byte for byte, with
 *            what the UART sends read back as on the bus; otherwise
 *            serial1 is not connected
 *   canbus0  FlexCAN_0 (PB0 TX / PB1 RX) on the CAN transceiver U20
 *            (MC33901 on Rev. B, TJA1044 on Rev. D), which 5V0_SR supplies
 *   LEDs     USR_LED1 to USR_LED8 (DS9, DS10, DS4, DS11, DS5, DS7, DS6,
 *            DS8; sheet 14), lit while their pad is driven low. The
 *            read-only properties led1 to led8
 *   SW1, SW2 the buttons silk-screened SW1_PA3 and SW2_PE12 (parts SW4
 *            and SW2, sheet 14), high while pressed. The properties sw1
 *            and sw2 press and release them
 *   RV1      5 kohm between PER_HVA and ground, wiper on PB4 (ADC1_P[0]).
 *            The property potentiometer is its travel, 0 to 4095. No ADC
 *            is modelled yet: the level is on the net, for the harness
 *   reset    the reset button SW1 is system_reset
 *   sil      with sil=<chardev>, a test harness on that chardev drives
 *            and watches the board's nets (hw/misc/e200_sil.c,
 *            docs/system/ppc/e200-sil.rst)
 * The headers J2 to J4 and J12 to J14, the jumpers J11 and (Rev. D) J16
 * and the transceiver routes are in the netlist.
 *
 * The cores are those of the chip, two e200z4204n3 and an e200z210n3;
 * -cpu cannot change them.
 *
 * Images:
 *   -kernel x.elf                     load an ELF (its segments' physical
 *                                     addresses); boot from its boot
 *                                     header, else start core 0 at its
 *                                     entry point
 *   -drive if=pflash,format=raw,file=x.bin
 *                                     raw flash image: offset 0 is
 *                                     0x00F8C000, at most 5968 KB
 *   -device loader,file=x.bin,addr=A,force-raw=on
 *                                     raw image at any address
 *
 * Machine properties:
 *   rev=B|D            the board revision (D by default)
 *   jumpers=J=POS,...  jumper positions other than the schematic's
 *   lin-vsup=on        12 V on P3 pin 3, the LIN transceiver's supply
 *   test-device=on     map the e200 test device at 0xFFF70000
 *   boot-tlb-map=off   write only the start page into TLB1 of the Z4 cores
 *   sil=<chardev>      put the harness interface on that chardev
 *   sil-strict=on      hold the machine until a harness has said HELLO
 *                      with this netlist's hash, and run in lockstep only
 *   sil-sync-timeout-ms=N
 *                      report an ERROR when the harness leaves a SYNC
 *                      unanswered this long
 *   netlist-hash       the hash of the netlist (read-only), which the
 *                      harness gives in HELLO
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "qapi/qapi-builtin-type-infos.h"
#include "qapi/visitor.h"
#include "cpu.h"
#include "elf.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "chardev/char.h"
#include "hw/misc/e200_board.h"
#include "hw/misc/e200_sil.h"
#include "hw/ppc/mpc5748g_soc.h"
#include "net/can_emu.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "system/kvm.h"
#include "system/system.h"

#define TYPE_DEVKIT_MPC5748G_MACHINE MACHINE_TYPE_NAME("devkit-mpc5748g")

#include "devkit_mpc5748g_nets.c.inc"

#define DEVKIT_NUM_LEDS     8
#define DEVKIT_LIN_VSUP_UV  12000000

typedef struct DevkitMPC5748GMachineState {
    MachineState parent_obj;

    MPC5748GSoCState soc;
    E200BoardState board;
    bool test_device;
    bool boot_tlb_map;
    bool lin_vsup;
    bool sw[2];
    uint32_t pot;
    char *rev;
    char *jumpers;
    char *sil_chardev;
    bool sil_strict;
    uint32_t sil_sync_timeout_ms;
    bool built;
    CanBusState *canbus0;
} DevkitMPC5748GMachineState;

DECLARE_INSTANCE_CHECKER(DevkitMPC5748GMachineState, DEVKIT_MPC5748G_MACHINE,
                         TYPE_DEVKIT_MPC5748G_MACHINE)

/* USR_LED1 to USR_LED8 (sheet 14), by their LED part */
static const char * const devkit_leds[DEVKIT_NUM_LEDS] = {
    "DS9", "DS10", "DS4", "DS11", "DS5", "DS7", "DS6", "DS8",
};

/* The silk-screen SW1_PA3 and SW2_PE12 are the parts SW4 and SW2 */
static const char * const devkit_buttons[] = { "SW4", "SW2" };

static const E200BoardDesc *devkit_desc(DevkitMPC5748GMachineState *dms)
{
    if (!strcmp(dms->rev, "D")) {
        return &devkit_mpc5748g_rev_d;
    }
    if (!strcmp(dms->rev, "B")) {
        return &devkit_mpc5748g_rev_b;
    }
    return NULL;
}

static int devkit_net(DevkitMPC5748GMachineState *dms, const char *name)
{
    int net = e200_board_find_net(&dms->board, name);

    assert(net >= 0);
    return net;
}

/* -drive if=pflash: a raw image of the flash from 0x00F8C000 */
static void devkit_load_pflash(DevkitMPC5748GMachineState *dms)
{
    DriveInfo *dinfo = drive_get(IF_PFLASH, 0, 0);
    BlockBackend *blk;
    g_autofree uint8_t *data = NULL;
    int64_t len;

    if (!dinfo) {
        return;
    }
    blk = blk_by_legacy_dinfo(dinfo);
    if (blk_attach_dev(blk, DEVICE(&dms->soc)) < 0 ||
        blk_set_perm(blk, BLK_PERM_CONSISTENT_READ, BLK_PERM_ALL,
                     &error_fatal) < 0) {
        error_report("devkit-mpc5748g: cannot use the pflash drive");
        exit(EXIT_FAILURE);
    }
    len = blk_getlength(blk);
    if (len <= 0 || len > MPC5748G_FLASH_SIZE) {
        error_report("devkit-mpc5748g: the pflash image must hold 1 to %d "
                     "bytes of flash from 0x%08x",
                     MPC5748G_FLASH_SIZE, MPC5748G_FLASH_BASE);
        exit(EXIT_FAILURE);
    }
    data = g_malloc(len);
    if (blk_pread(blk, 0, len, data, 0) < 0) {
        error_report("devkit-mpc5748g: cannot read the pflash image");
        exit(EXIT_FAILURE);
    }
    rom_add_blob_fixed("mpc5748g.flash-image", data, len,
                       MPC5748G_FLASH_BASE);
}

static void devkit_create_sil(DevkitMPC5748GMachineState *dms)
{
    Chardev *chr = qemu_chr_find(dms->sil_chardev);
    DeviceState *dev;

    if (!chr) {
        error_report("devkit-mpc5748g: sil: no chardev '%s'",
                     dms->sil_chardev);
        exit(EXIT_FAILURE);
    }
    dev = qdev_new(TYPE_E200_SIL);
    object_property_add_child(OBJECT(dms), "sil-bridge", OBJECT(dev));
    qdev_prop_set_chr(dev, "chardev", chr);
    object_property_set_link(OBJECT(dev), "board", OBJECT(&dms->board),
                             &error_fatal);
    qdev_prop_set_string(dev, "soc", "MPC5748G");
    qdev_prop_set_string(dev, "machine", MACHINE_GET_CLASS(dms)->name);
    qdev_prop_set_string(dev, "map-hash", DEVKIT_MPC5748G_NETS_HASH);
    qdev_prop_set_bit(dev, "strict", dms->sil_strict);
    qdev_prop_set_uint32(dev, "sync-timeout-ms", dms->sil_sync_timeout_ms);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    e200_sil_attach_siul2(E200_SIL(dev), &dms->soc.siul2);
}

static void devkit_mpc5748g_init(MachineState *machine)
{
    DevkitMPC5748GMachineState *dms = DEVKIT_MPC5748G_MACHINE(machine);
    const E200BoardDesc *desc = devkit_desc(dms);
    DeviceState *soc;
    int i;

    if (kvm_enabled()) {
        error_report("machine %s does not support the KVM accelerator",
                     MACHINE_GET_CLASS(machine)->name);
        exit(EXIT_FAILURE);
    }
    if (!desc) {
        error_report("devkit-mpc5748g: rev=%s is not modelled: the "
                     "schematics are those of Rev. B and Rev. D "
                     "(SCH-29030)", dms->rev);
        exit(EXIT_FAILURE);
    }

    object_initialize_child(OBJECT(machine), "soc", &dms->soc,
                            TYPE_MPC5748G_SOC);
    soc = DEVICE(&dms->soc);
    qdev_prop_set_bit(soc, "test-device", dms->test_device);
    qdev_prop_set_bit(soc, "boot-tlb-map", dms->boot_tlb_map);

    object_initialize_child(OBJECT(machine), "board", &dms->board,
                            TYPE_E200_BOARD);
    e200_board_init_siul2(&dms->board, desc, &dms->soc.siul2);
    if (dms->jumpers) {
        qdev_prop_set_string(DEVICE(&dms->board), "jumpers", dms->jumpers);
    }
    sysbus_realize(SYS_BUS_DEVICE(&dms->board), &error_fatal);
    if (dms->lin_vsup) {
        e200_board_set_rail(&dms->board, devkit_net(dms, "LIN0-VSUP"),
                            DEVKIT_LIN_VSUP_UV);
    }

    /* serial0 is the OpenSDA virtual COM port, LINFlexD_2 (sheet 10) */
    qdev_prop_set_chr(DEVICE(&dms->soc.linflexd[2]), "chardev",
                      serial_hd(0));
    /* serial1 is the LIN bus, LINFlexD_0 through U1 (sheet 9) */
    if (dms->lin_vsup) {
        qdev_prop_set_chr(DEVICE(&dms->soc.linflexd[0]), "chardev",
                          serial_hd(1));
        qdev_prop_set_bit(DEVICE(&dms->soc.linflexd[0]), "echo", true);
    } else if (serial_hd(1)) {
        warn_report("devkit-mpc5748g: the LIN transceiver U1 has no supply "
                    "(lin-vsup=off): serial1 is not connected");
    }
    if (dms->canbus0) {
        object_property_set_link(OBJECT(&dms->soc.flexcan0), "canbus",
                                 OBJECT(dms->canbus0), &error_fatal);
    }
    sysbus_realize(SYS_BUS_DEVICE(soc), &error_fatal);
    e200_board_wire_siul2(&dms->board, &dms->soc.siul2);

    dms->built = true;
    for (i = 0; i < ARRAY_SIZE(devkit_buttons); i++) {
        e200_board_press(&dms->board,
                         e200_board_find_button(&dms->board,
                                                devkit_buttons[i]),
                         dms->sw[i]);
    }
    e200_board_set_pot(&dms->board, 0, dms->pot);
    if (dms->sil_chardev) {
        devkit_create_sil(dms);
    }

    devkit_load_pflash(dms);

    if (machine->kernel_filename) {
        uint64_t entry;
        ssize_t size = load_elf(machine->kernel_filename, NULL, NULL, NULL,
                                &entry, NULL, NULL, NULL, ELFDATA2MSB,
                                PPC_ELF_MACHINE, 0, 0);

        if (size < 0) {
            error_report("devkit-mpc5748g: could not load ELF image '%s' "
                         "(raw images: -drive if=pflash or -device loader)",
                         machine->kernel_filename);
            exit(EXIT_FAILURE);
        }
        dms->soc.kernel_entry = entry;
    }
}

static bool devkit_get_test_device(Object *obj, Error **errp)
{
    return DEVKIT_MPC5748G_MACHINE(obj)->test_device;
}

static void devkit_set_test_device(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5748G_MACHINE(obj)->test_device = value;
}

static bool devkit_get_lin_vsup(Object *obj, Error **errp)
{
    return DEVKIT_MPC5748G_MACHINE(obj)->lin_vsup;
}

static void devkit_set_lin_vsup(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5748G_MACHINE(obj)->lin_vsup = value;
}

static bool devkit_get_boot_tlb_map(Object *obj, Error **errp)
{
    return DEVKIT_MPC5748G_MACHINE(obj)->boot_tlb_map;
}

static void devkit_set_boot_tlb_map(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5748G_MACHINE(obj)->boot_tlb_map = value;
}

static bool devkit_get_sil_strict(Object *obj, Error **errp)
{
    return DEVKIT_MPC5748G_MACHINE(obj)->sil_strict;
}

static void devkit_set_sil_strict(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5748G_MACHINE(obj)->sil_strict = value;
}

static char *devkit_get_sil(Object *obj, Error **errp)
{
    return g_strdup(DEVKIT_MPC5748G_MACHINE(obj)->sil_chardev);
}

static void devkit_set_sil(Object *obj, const char *value, Error **errp)
{
    DevkitMPC5748GMachineState *dms = DEVKIT_MPC5748G_MACHINE(obj);

    g_free(dms->sil_chardev);
    dms->sil_chardev = g_strdup(value);
}

static char *devkit_get_rev(Object *obj, Error **errp)
{
    return g_strdup(DEVKIT_MPC5748G_MACHINE(obj)->rev);
}

static void devkit_set_rev(Object *obj, const char *value, Error **errp)
{
    DevkitMPC5748GMachineState *dms = DEVKIT_MPC5748G_MACHINE(obj);

    g_free(dms->rev);
    dms->rev = g_strdup(value);
}

static char *devkit_get_jumpers(Object *obj, Error **errp)
{
    return g_strdup(DEVKIT_MPC5748G_MACHINE(obj)->jumpers);
}

static void devkit_set_jumpers(Object *obj, const char *value, Error **errp)
{
    DevkitMPC5748GMachineState *dms = DEVKIT_MPC5748G_MACHINE(obj);

    g_free(dms->jumpers);
    dms->jumpers = g_strdup(value);
}

static char *devkit_get_netlist_hash(Object *obj, Error **errp)
{
    return g_strdup(DEVKIT_MPC5748G_NETS_HASH);
}

static void devkit_get_led(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    DevkitMPC5748GMachineState *dms = DEVKIT_MPC5748G_MACHINE(obj);
    bool lit = false;

    if (dms->built) {
        lit = e200_board_led(&dms->board,
                             e200_board_find_led(&dms->board,
                                devkit_leds[(uintptr_t)opaque]));
    }
    visit_type_bool(v, name, &lit, errp);
}

static void devkit_get_sw(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    DevkitMPC5748GMachineState *dms = DEVKIT_MPC5748G_MACHINE(obj);
    bool pressed = dms->sw[(uintptr_t)opaque];

    visit_type_bool(v, name, &pressed, errp);
}

static void devkit_set_sw(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    DevkitMPC5748GMachineState *dms = DEVKIT_MPC5748G_MACHINE(obj);
    int n = (uintptr_t)opaque;
    bool pressed;

    if (!visit_type_bool(v, name, &pressed, errp)) {
        return;
    }
    dms->sw[n] = pressed;
    if (dms->built) {
        e200_board_press(&dms->board,
                         e200_board_find_button(&dms->board,
                                                devkit_buttons[n]),
                         pressed);
    }
}

static void devkit_get_pot(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    visit_type_uint32(v, name, &DEVKIT_MPC5748G_MACHINE(obj)->pot, errp);
}

static void devkit_set_pot(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    DevkitMPC5748GMachineState *dms = DEVKIT_MPC5748G_MACHINE(obj);
    uint32_t pos;

    if (!visit_type_uint32(v, name, &pos, errp)) {
        return;
    }
    if (pos > 4095) {
        error_setg(errp, "the potentiometer's travel is 0 to 4095");
        return;
    }
    dms->pot = pos;
    if (dms->built) {
        e200_board_set_pot(&dms->board, 0, pos);
    }
}

static void devkit_mpc5748g_instance_init(Object *obj)
{
    DevkitMPC5748GMachineState *dms = DEVKIT_MPC5748G_MACHINE(obj);

    dms->boot_tlb_map = true;
    dms->rev = g_strdup("D");
    object_property_add_uint32_ptr(obj, "sil-sync-timeout-ms",
                                   &dms->sil_sync_timeout_ms,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "sil-sync-timeout-ms",
        "Report an ERROR when the harness leaves a SYNC unanswered this "
        "long, in milliseconds of host time (0: never)");
    object_property_add_link(obj, "canbus0", TYPE_CAN_BUS,
                             (Object **)&dms->canbus0,
                             object_property_allow_set_link, 0);
    object_property_set_description(obj, "canbus0",
        "CAN bus of FlexCAN_0, on the board's transceiver U20. Host "
        "endpoints are can-host-socketcan and can-host-candump");
}

static void devkit_mpc5748g_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    static const char * const valid_cpu_types[] = {
        MPC5748G_CPU_Z4,
        NULL,
    };
    int i;

    mc->desc = "NXP DEVKIT-MPC5748G Rev. D or B (2x e200z4204n3, "
               "e200z210n3; e200 fork)";
    mc->init = devkit_mpc5748g_init;
    /* The SoC creates its three cores; -cpu cannot change them */
    mc->default_cpu_type = MPC5748G_CPU_Z4;
    mc->valid_cpu_types = valid_cpu_types;
    mc->min_cpus = MPC5748G_NUM_CORES;
    mc->max_cpus = MPC5748G_NUM_CORES;
    mc->default_cpus = MPC5748G_NUM_CORES;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
    mc->no_parallel = 1;

    object_class_property_add_str(oc, "rev", devkit_get_rev, devkit_set_rev);
    object_class_property_set_description(oc, "rev",
        "Board revision: D (SCH-29030 D, the default) or B");
    object_class_property_add_str(oc, "jumpers", devkit_get_jumpers,
                                  devkit_set_jumpers);
    object_class_property_set_description(oc, "jumpers",
        "Jumper positions other than the schematic's defaults, "
        "JUMPER=POSITION,...");
    object_class_property_add_bool(oc, "lin-vsup", devkit_get_lin_vsup,
                                   devkit_set_lin_vsup);
    object_class_property_set_description(oc, "lin-vsup",
        "12 V on P3 pin 3, the supply of the LIN transceiver U1");
    object_class_property_add_bool(oc, "test-device", devkit_get_test_device,
                                   devkit_set_test_device);
    object_class_property_set_description(oc, "test-device",
        "Map the e200 test exit device at 0xFFF70000 (emulator only)");
    object_class_property_add_bool(oc, "boot-tlb-map",
                                   devkit_get_boot_tlb_map,
                                   devkit_set_boot_tlb_map);
    object_class_property_set_description(oc, "boot-tlb-map",
        "Map flash, SRAM and the peripheral windows in TLB1 of the Z4 cores "
        "at reset (off: only the page of the start address)");
    object_class_property_add_str(oc, "sil", devkit_get_sil, devkit_set_sil);
    object_class_property_set_description(oc, "sil",
        "The chardev of the harness interface (docs/system/ppc/e200-sil.rst)");
    object_class_property_add_bool(oc, "sil-strict", devkit_get_sil_strict,
                                   devkit_set_sil_strict);
    object_class_property_set_description(oc, "sil-strict",
        "Hold the machine until the harness says HELLO with this netlist's "
        "hash; lockstep only; stop when the harness goes away");
    object_class_property_add_str(oc, "netlist-hash",
                                  devkit_get_netlist_hash, NULL);
    object_class_property_set_description(oc, "netlist-hash",
        "Hash of plans/devkit-mpc5748g-nets.tsv, as the harness gives it");

    for (i = 0; i < DEVKIT_NUM_LEDS; i++) {
        g_autofree char *name = g_strdup_printf("led%d", i + 1);

        object_class_property_add(oc, name, "bool", &bool_type_info,
                                  devkit_get_led, NULL, NULL,
                                  (void *)(uintptr_t)i);
        object_class_property_set_description(oc, name,
            "Whether this user LED is lit (read-only)");
    }
    for (i = 0; i < ARRAY_SIZE(devkit_buttons); i++) {
        g_autofree char *name = g_strdup_printf("sw%d", i + 1);

        object_class_property_add(oc, name, "bool", &bool_type_info,
                                  devkit_get_sw, devkit_set_sw, NULL,
                                  (void *)(uintptr_t)i);
        object_class_property_set_description(oc, name,
            "Push button: on while pressed");
    }
    object_class_property_add(oc, "potentiometer", "uint32",
                              &uint32_type_info, devkit_get_pot,
                              devkit_set_pot, NULL, NULL);
    object_class_property_set_description(oc, "potentiometer",
        "Travel of the potentiometer RV1, 0 (ground) to 4095 (PER_HVA)");
}

static const TypeInfo devkit_mpc5748g_machine_info = {
    .name          = TYPE_DEVKIT_MPC5748G_MACHINE,
    .parent        = TYPE_MACHINE,
    .instance_size = sizeof(DevkitMPC5748GMachineState),
    .instance_init = devkit_mpc5748g_instance_init,
    .class_init    = devkit_mpc5748g_class_init,
};

static void devkit_mpc5748g_register_types(void)
{
    type_register_static(&devkit_mpc5748g_machine_info);
}

type_init(devkit_mpc5748g_register_types)
