/*
 * NXP DEVKIT-MPC5744P development board
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, D6,
 * and plans/sil-harness.md.
 *
 * The board is Rev. E1, wired as its schematic SCH-29333 Rev. E1 (23 May
 * 2019) says. Its netlist is plans/devkit-mpc5744p-nets.tsv; the tables in
 * devkit_mpc5744p_nets.c.inc are generated from it, and the board nets
 * (hw/misc/e200_board.c) sit between the SIUL2 pads and everything on the
 * board. Rev. B has no schematic among the reference documents and is
 * refused. On Rev. E1:
 *   serial0  LINFlexD_0 (PB2 TX / PB3 RX), the USB virtual COM port of the
 *            OpenSDA interface (sheet 8, U12 and U14)
 *   serial1  LINFlexD_1 (PD9 TX / PD12 RX) on the LIN transceiver of the
 *            MC33FS6522 SBC through J175 (sheet 11). The transceiver only
 *            shifts levels, so the LIN connector carries what the UART
 *            sends and receives: the backend of serial1 stands for that
 *            wire, byte for byte. The SBC runs from the 12 V input
 *            (ext-12v); without it, or with J175 moved to the headers,
 *            serial1 is not connected
 *   canbus0  FlexCAN_0 (PB0 TX / PB1 RX) on the SBC's CAN transceiver
 *            through J174, under the same conditions. canbus1 and canbus2
 *            are CAN_1 and CAN_2, which the board brings to its headers
 *            without a transceiver: a can-bus there stands for one the
 *            harness wires to those pins. Each bus takes
 *            can-host-socketcan (if=can0 or if=vcan0) and can-host-candump
 *            (a candump log); see docs/system/devices/can.rst
 *   RGB LED  D7, PC11 red, PC12 green, PC13 blue, cathodes through 270 ohm,
 *            common anode on 3V3_SR2: lit while the pad is driven low. The
 *            read-only properties led-red, led-green and led-blue
 *   SW1, SW2 to 3V3_SR2 on PF12 and PF13, 10 kohm to ground, high while
 *            pressed. The properties sw1 and sw2 press and release them
 *   RV1      5 kohm between VDD_AREF and ground, wiper on PE12, ADC1_AN6.
 *            The property potentiometer is its travel, 0 to 4095
 *   reset    the reset button is system_reset
 *   sil      with sil=<chardev>, a test harness on that chardev drives
 *            and watches the board's nets (hw/misc/e200_sil.c,
 *            docs/system/ppc/e200-sil.rst)
 * The headers J1 to J6 and the level translators, jumpers and transceiver
 * routes are in the netlist; docs/system/ppc/devkit-mpc5744p.rst has the
 * pin map. The 40 MHz XOSC comes with the clock modules.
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
 *   rev=E1             the board revision; E1 is the only one modelled
 *   jumpers=J=POS,...  jumper positions other than the defaults of the
 *                      schematic, for example jumpers=J174=3-5+4-6
 *   ext-12v=on|off     12 V at the barrel jack, which feeds the SBC and
 *                      its CAN and LIN transceivers (on by default)
 *   test-device=on     map the e200 test device (exit status at
 *                      0xFFF70000, see hw/misc/e200_testdev.c); off by
 *                      default, since no such device exists on the chip
 *   boot-tlb-map=off   on the MMU cores, write only the reset TLB entry of
 *                      e200z4RM 10.6.7 instead of mapping the whole chip
 *   sil=<chardev>      put the harness interface on that chardev
 *   sil-strict=on      hold the machine until a harness has said HELLO
 *                      with this netlist's hash, and run in lockstep only
 *   sil-sync-timeout-ms=N
 *                      report an ERROR when the harness leaves a SYNC
 *                      unanswered this long (the machine stays stopped)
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
#include "hw/core/irq.h"
#include "hw/core/qdev-properties-system.h"
#include "chardev/char.h"
#include "hw/misc/e200_board.h"
#include "hw/misc/e200_sil.h"
#include "hw/misc/led.h"
#include "hw/ppc/mpc5744p_soc.h"
#include "system/block-backend.h"
#include "system/blockdev.h"
#include "system/kvm.h"
#include "system/system.h"

#define TYPE_DEVKIT_MPC5744P_MACHINE MACHINE_TYPE_NAME("devkit-mpc5744p")

#include "devkit_mpc5744p_nets.c.inc"

typedef struct DevkitMPC5744PMachineState {
    MachineState parent_obj;

    MPC5744PSoCState soc;
    E200BoardState board;
    LEDState *led[3];
    bool test_device;
    bool boot_tlb_map;
    bool ext_12v;
    bool sw[2];
    uint32_t pot;
    char *rev;
    char *jumpers;
    char *sil_chardev;
    bool sil_strict;
    uint32_t sil_sync_timeout_ms;
    bool built;
    CanBusState *canbus[MPC5744P_NUM_FLEXCAN];
} DevkitMPC5744PMachineState;

DECLARE_INSTANCE_CHECKER(DevkitMPC5744PMachineState, DEVKIT_MPC5744P_MACHINE,
                         TYPE_DEVKIT_MPC5744P_MACHINE)

#define PAD(port, n)        MPC57XX_SIUL2_PAD(port, n)

/* The RGB LED D7 (sheet 9): the machine property, its LED part, colour */
static const struct {
    const char *prop;
    const char *part;
    LEDColor color;
} devkit_leds[] = {
    { "led-red",   "D7-red",   LED_COLOR_RED },
    { "led-green", "D7-green", LED_COLOR_GREEN },
    { "led-blue",  "D7-blue",  LED_COLOR_BLUE },
};

static const char * const devkit_buttons[] = { "SW1", "SW2" };

/* The pads of ADC_1's channels (MPC5744PRM Table 4-7) */
static const struct {
    int channel;
    int pad;
} devkit_adc1[] = {
    { 0, PAD('B', 13) }, { 1, PAD('B', 14) }, { 2, PAD('B', 15) },
    { 3, PAD('C', 0) },  { 4, PAD('E', 11) }, { 5, PAD('E', 0) },
    { 6, PAD('E', 12) }, { 7, PAD('E', 9) },  { 8, PAD('E', 10) },
    { 11, PAD('B', 9) }, { 12, PAD('B', 10) }, { 13, PAD('B', 11) },
    { 14, PAD('B', 12) },
};

static int devkit_net(DevkitMPC5744PMachineState *dms, const char *name)
{
    int net = e200_board_find_net(&dms->board, name);

    assert(net >= 0);
    return net;
}

/* The net that @pad is on, or -1 */
static int devkit_pad_net(DevkitMPC5744PMachineState *dms, int pad)
{
    const E200BoardDesc *d = dms->board.desc;
    int net;

    for (net = 0; net < d->num_nets; net++) {
        if (d->nets[net].pad == pad) {
            return net;
        }
    }
    return -1;
}

/* Whether jumper @j joins the MCU to the SBC and the SBC has its 12 V */
static bool devkit_on_sbc(DevkitMPC5744PMachineState *dms, const char *j)
{
    return dms->ext_12v &&
           !strcmp(e200_board_jumper(&dms->board, j), "1-3+2-4");
}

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

/* The LED devices follow the LED parts of the board, for their traces */
static void devkit_led_observer(void *opaque, const E200BoardEvent *ev)
{
    DevkitMPC5744PMachineState *dms = opaque;
    int i;

    for (i = 0; i < ARRAY_SIZE(devkit_leds); i++) {
        int led = e200_board_find_led(&dms->board, devkit_leds[i].part);

        led_set_state(dms->led[i], e200_board_led(&dms->board, led));
    }
}

static void devkit_create_sil(DevkitMPC5744PMachineState *dms)
{
    Chardev *chr = qemu_chr_find(dms->sil_chardev);
    DeviceState *dev;

    if (!chr) {
        error_report("devkit-mpc5744p: sil: no chardev '%s'",
                     dms->sil_chardev);
        exit(EXIT_FAILURE);
    }
    dev = qdev_new(TYPE_E200_SIL);
    object_property_add_child(OBJECT(dms), "sil-bridge", OBJECT(dev));
    qdev_prop_set_chr(dev, "chardev", chr);
    object_property_set_link(OBJECT(dev), "board", OBJECT(&dms->board),
                             &error_fatal);
    qdev_prop_set_string(dev, "soc", "MPC5744P");
    qdev_prop_set_string(dev, "machine", MACHINE_GET_CLASS(dms)->name);
    qdev_prop_set_string(dev, "map-hash", DEVKIT_MPC5744P_NETS_HASH);
    qdev_prop_set_bit(dev, "strict", dms->sil_strict);
    qdev_prop_set_uint32(dev, "sync-timeout-ms", dms->sil_sync_timeout_ms);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    e200_sil_attach_siul2(E200_SIL(dev), &dms->soc.siul2);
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
    if (strcmp(dms->rev, "E1")) {
        error_report("devkit-mpc5744p: rev=%s is not modelled: only the "
                     "Rev. E1 schematic (SCH-29333 E1) is among the "
                     "reference documents", dms->rev);
        exit(EXIT_FAILURE);
    }

    object_initialize_child(OBJECT(machine), "soc", &dms->soc,
                            TYPE_MPC5744P_SOC);
    soc = DEVICE(&dms->soc);
    qdev_prop_set_string(soc, "cpu-type", machine->cpu_type);
    qdev_prop_set_bit(soc, "test-device", dms->test_device);
    qdev_prop_set_bit(soc, "boot-tlb-map", dms->boot_tlb_map);

    /* The board's nets, with the jumpers as the command line sets them */
    object_initialize_child(OBJECT(machine), "board", &dms->board,
                            TYPE_E200_BOARD);
    e200_board_init_siul2(&dms->board, &devkit_mpc5744p_rev_e1,
                          &dms->soc.siul2);
    if (dms->jumpers) {
        qdev_prop_set_string(DEVICE(&dms->board), "jumpers", dms->jumpers);
    }
    sysbus_realize(SYS_BUS_DEVICE(&dms->board), &error_fatal);
    if (!dms->ext_12v) {
        e200_board_set_rail(&dms->board, devkit_net(dms, "EXT_PWR"), -1);
        e200_board_set_rail(&dms->board, devkit_net(dms, "VSUP3"), -1);
        /* J45 at 2-3 runs the MCU from the SBC (sheet 3) */
        if (!strcmp(e200_board_jumper(&dms->board, "J45"), "2-3")) {
            error_report("devkit-mpc5744p: J45 at 2-3 supplies the MCU "
                         "from the SBC, which has no 12 V (ext-12v=off)");
            exit(EXIT_FAILURE);
        }
    }

    /* serial0 is the OpenSDA virtual COM port, LINFlexD_0 (sheet 8) */
    qdev_prop_set_chr(DEVICE(&dms->soc.linflexd[0]), "chardev",
                      serial_hd(0));
    /*
     * serial1 is the LIN bus, LINFlexD_1 through J175 to the SBC's
     * transceiver, which puts what TXD sends on RXD as well.
     */
    if (devkit_on_sbc(dms, "J175")) {
        qdev_prop_set_chr(DEVICE(&dms->soc.linflexd[1]), "chardev",
                          serial_hd(1));
        qdev_prop_set_bit(DEVICE(&dms->soc.linflexd[1]), "echo", true);
    } else if (serial_hd(1)) {
        warn_report("devkit-mpc5744p: LINFlexD_1 is not on a powered LIN "
                    "transceiver (J175 %s, ext-12v %s): serial1 is not "
                    "connected", e200_board_jumper(&dms->board, "J175"),
                    dms->ext_12v ? "on" : "off");
    }
    for (i = 0; i < MPC5744P_NUM_FLEXCAN; i++) {
        if (i == 0 && !devkit_on_sbc(dms, "J174")) {
            if (dms->canbus[0]) {
                warn_report("devkit-mpc5744p: FlexCAN_0 is not on a powered "
                            "CAN transceiver (J174 %s, ext-12v %s): canbus0 "
                            "is not connected",
                            e200_board_jumper(&dms->board, "J174"),
                            dms->ext_12v ? "on" : "off");
            }
            continue;
        }
        object_property_set_link(OBJECT(&dms->soc.flexcan[i]), "canbus",
                                 OBJECT(dms->canbus[i]), &error_fatal);
    }
    sysbus_realize(SYS_BUS_DEVICE(soc), &error_fatal);
    e200_board_wire_siul2(&dms->board, &dms->soc.siul2);

    for (i = 0; i < ARRAY_SIZE(devkit_adc1); i++) {
        g_autofree char *prop = g_strdup_printf("input[%d]",
                                                devkit_adc1[i].channel);
        int net = devkit_pad_net(dms, devkit_adc1[i].pad);

        if (net >= 0) {
            e200_board_add_analog_sink(&dms->board, net,
                                       OBJECT(&dms->soc.adc1), prop, 12,
                                       devkit_net(dms, "VDD_AREF"));
        }
    }
    for (i = 0; i < ARRAY_SIZE(devkit_leds); i++) {
        dms->led[i] = led_create_simple(OBJECT(machine),
                                        GPIO_POLARITY_ACTIVE_HIGH,
                                        devkit_leds[i].color,
                                        devkit_leds[i].part);
    }
    e200_board_add_observer(&dms->board, devkit_led_observer, dms);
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

static bool devkit_get_ext_12v(Object *obj, Error **errp)
{
    return DEVKIT_MPC5744P_MACHINE(obj)->ext_12v;
}

static void devkit_set_ext_12v(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5744P_MACHINE(obj)->ext_12v = value;
}

static bool devkit_get_boot_tlb_map(Object *obj, Error **errp)
{
    return DEVKIT_MPC5744P_MACHINE(obj)->boot_tlb_map;
}

static void devkit_set_boot_tlb_map(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5744P_MACHINE(obj)->boot_tlb_map = value;
}

static bool devkit_get_sil_strict(Object *obj, Error **errp)
{
    return DEVKIT_MPC5744P_MACHINE(obj)->sil_strict;
}

static void devkit_set_sil_strict(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5744P_MACHINE(obj)->sil_strict = value;
}

static char *devkit_get_sil(Object *obj, Error **errp)
{
    return g_strdup(DEVKIT_MPC5744P_MACHINE(obj)->sil_chardev);
}

static void devkit_set_sil(Object *obj, const char *value, Error **errp)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);

    g_free(dms->sil_chardev);
    dms->sil_chardev = g_strdup(value);
}

static char *devkit_get_rev(Object *obj, Error **errp)
{
    return g_strdup(DEVKIT_MPC5744P_MACHINE(obj)->rev);
}

static void devkit_set_rev(Object *obj, const char *value, Error **errp)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);

    g_free(dms->rev);
    dms->rev = g_strdup(value);
}

static char *devkit_get_jumpers(Object *obj, Error **errp)
{
    return g_strdup(DEVKIT_MPC5744P_MACHINE(obj)->jumpers);
}

static void devkit_set_jumpers(Object *obj, const char *value, Error **errp)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);

    g_free(dms->jumpers);
    dms->jumpers = g_strdup(value);
}

static void devkit_get_led(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);
    bool lit = false;

    if (dms->built) {
        lit = e200_board_led(&dms->board,
                             e200_board_find_led(&dms->board,
                                devkit_leds[(uintptr_t)opaque].part));
    }
    visit_type_bool(v, name, &lit, errp);
}

static void devkit_get_sw(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);
    bool pressed = dms->sw[(uintptr_t)opaque];

    visit_type_bool(v, name, &pressed, errp);
}

static void devkit_set_sw(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);
    int n = (uintptr_t)opaque;
    bool pressed;

    if (!visit_type_bool(v, name, &pressed, errp)) {
        return;
    }
    dms->sw[n] = pressed;
    /* Before the machine is built the value waits in dms->sw */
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
    visit_type_uint32(v, name, &DEVKIT_MPC5744P_MACHINE(obj)->pot, errp);
}

static void devkit_set_pot(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);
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

static void devkit_mpc5744p_instance_init(Object *obj)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);
    int i;

    dms->boot_tlb_map = true;
    dms->ext_12v = true;
    dms->rev = g_strdup("E1");
    object_property_add_uint32_ptr(obj, "sil-sync-timeout-ms",
                                   &dms->sil_sync_timeout_ms,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "sil-sync-timeout-ms",
        "Report an ERROR when the harness leaves a SYNC unanswered this "
        "long, in milliseconds of host time (0: never)");
    /* canbus0 is FlexCAN_0, on the board's transceiver: -object can-bus */
    for (i = 0; i < MPC5744P_NUM_FLEXCAN; i++) {
        g_autofree char *name = g_strdup_printf("canbus%d", i);

        object_property_add_link(obj, name, TYPE_CAN_BUS,
                                 (Object **)&dms->canbus[i],
                                 object_property_allow_set_link, 0);
        object_property_set_description(obj, name,
            "CAN bus for this FlexCAN. Host endpoints are "
            "can-host-socketcan (if=can0 or if=vcan0) and "
            "can-host-candump (a candump log)");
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
    int i;

    mc->desc = "NXP DEVKIT-MPC5744P Rev. E1 (e200z4251n3; z446n3/z760n3 "
               "are what-if cores; e200 fork)";
    mc->init = devkit_mpc5744p_init;
    mc->default_cpu_type = POWERPC_CPU_TYPE_NAME("e200z4251n3");
    mc->valid_cpu_types = valid_cpu_types;
    mc->max_cpus = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
    mc->no_parallel = 1;

    object_class_property_add_str(oc, "rev", devkit_get_rev, devkit_set_rev);
    object_class_property_set_description(oc, "rev",
        "Board revision: E1 (SCH-29333 E1); Rev. B has no schematic here");
    object_class_property_add_str(oc, "jumpers", devkit_get_jumpers,
                                  devkit_set_jumpers);
    object_class_property_set_description(oc, "jumpers",
        "Jumper positions other than the schematic's defaults, "
        "JUMPER=POSITION,... (docs/system/ppc/devkit-mpc5744p.rst)");
    object_class_property_add_bool(oc, "ext-12v", devkit_get_ext_12v,
                                   devkit_set_ext_12v);
    object_class_property_set_description(oc, "ext-12v",
        "12 V at the barrel jack: the SBC and its CAN and LIN transceivers "
        "have power");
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
    object_class_property_add_str(oc, "sil", devkit_get_sil, devkit_set_sil);
    object_class_property_set_description(oc, "sil",
        "The chardev of the harness interface: a test harness drives and "
        "watches the board's nets there (docs/system/ppc/e200-sil.rst)");
    object_class_property_add_bool(oc, "sil-strict", devkit_get_sil_strict,
                                   devkit_set_sil_strict);
    object_class_property_set_description(oc, "sil-strict",
        "Hold the machine until the harness says HELLO with this netlist's "
        "hash; lockstep only; stop when the harness goes away");

    for (i = 0; i < ARRAY_SIZE(devkit_leds); i++) {
        object_class_property_add(oc, devkit_leds[i].prop, "bool",
                                  &bool_type_info, devkit_get_led, NULL, NULL,
                                  (void *)(uintptr_t)i);
        object_class_property_set_description(oc, devkit_leds[i].prop,
            "Whether this colour of the RGB LED is lit (read-only)");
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
        "Travel of the potentiometer RV1, 0 (ground) to 4095 (VDD_AREF)");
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
