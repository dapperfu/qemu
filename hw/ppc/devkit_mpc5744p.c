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
 *   serial1  LINFlexD_0 (PB2 TX / PB3 RX), which the board takes to its
 *            LIN transceiver. The transceiver only shifts levels, so the
 *            LIN connector carries what the UART sends and receives: the
 *            backend of serial1 stands for that wire, byte for byte
 *   canbus0  FlexCAN_0 (PB0 TX / PB1 RX) behind the CAN transceiver;
 *            canbus1 and canbus2 are CAN_1 and CAN_2, which the board
 *            brings to its headers without a transceiver
 *   RGB LED  PC11 red, PC12 green, PC13 blue, lit while the pad is driven
 *            low. The read-only properties led-red, led-green and
 *            led-blue tell whether each one is lit
 *   SW1, SW2 on PF12 and PF13 (REQ30 and REQ31), high while pressed. The
 *            properties sw1 and sw2 press and release them (qom-set)
 *   potentiometer
 *            on PE12, ADC1_AN6. The property potentiometer is its
 *            position as the 12-bit conversion result, 0 to 4095
 *   reset    the reset button is system_reset
 *   sil      with sil=<chardev>, a test harness on that chardev drives
 *            and watches the pads and sets the analog inputs in
 *            millivolts (hw/misc/e200_sil.c, docs/system/ppc/e200-sil.rst)
 * The pin numbers are those the NXP examples for the board use; its
 * schematic is not among the fork's reference documents. The other pads
 * go to the board's headers: they are the pad-in and pad-out GPIO lines of
 * /machine/soc/siul2. The 40 MHz XOSC comes with the clock modules.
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
 *   sil=<chardev>      put the software-in-the-loop bridge on that chardev
 *   adc-vref-mv=<mV>   the ADC reference the bridge converts millivolts
 *                      with. 3300 by default, which is an assumption: the
 *                      board can run its I/O from 3.3 V or 5 V, and its
 *                      schematic is not among the reference documents
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "cpu.h"
#include "elf.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties-system.h"
#include "chardev/char.h"
#include "hw/misc/e200_sil.h"
#include "hw/misc/led.h"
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
    bool lin_transceiver;
    bool sw[2];
    bool built;
    char *sil_chardev;
    uint32_t adc_vref_mv;
    CanBusState *canbus[MPC5744P_NUM_FLEXCAN];
} DevkitMPC5744PMachineState;

#define PAD(port, n)        MPC5744P_SIUL2_PAD(port, n)

/* The RGB LED: each cathode on a pad, the anodes on the supply */
static const struct {
    const char *name;       /* the machine property */
    const char *desc;       /* the LED device */
    LEDColor color;
    int pad;
} devkit_leds[] = {
    { "led-red",   "rgb-red",   LED_COLOR_RED,   PAD('C', 11) },
    { "led-green", "rgb-green", LED_COLOR_GREEN, PAD('C', 12) },
    { "led-blue",  "rgb-blue",  LED_COLOR_BLUE,  PAD('C', 13) },
};

/* SW1 and SW2: to the supply while pressed, pulled down otherwise */
static const int devkit_sw_pad[] = { PAD('F', 12), PAD('F', 13) };

/* The potentiometer is on PE12, channel 6 of ADC_1 */
#define DEVKIT_POT_INPUT    "input[6]"

DECLARE_INSTANCE_CHECKER(DevkitMPC5744PMachineState, DEVKIT_MPC5744P_MACHINE,
                         TYPE_DEVKIT_MPC5744P_MACHINE)

/* What the board has on a pad, by the name of its machine property */
static const char *devkit_pad_net(int pad)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(devkit_leds); i++) {
        if (devkit_leds[i].pad == pad) {
            return devkit_leds[i].name;
        }
    }
    for (i = 0; i < ARRAY_SIZE(devkit_sw_pad); i++) {
        if (devkit_sw_pad[i] == pad) {
            return i ? "sw2" : "sw1";
        }
    }
    return NULL;
}

/*
 * The software-in-the-loop bridge sees every pad, under its port name,
 * and the sixteen inputs of ADC_1. It sits on the pad-out lines, so what
 * the board has on a pad is wired to the bridge instead: the LEDs in
 * @led, one for each entry of devkit_leds.
 */
static void devkit_create_sil(DevkitMPC5744PMachineState *dms, LEDState **led)
{
    DeviceState *siul2 = DEVICE(&dms->soc.siul2);
    Chardev *chr = qemu_chr_find(dms->sil_chardev);
    DeviceState *dev;
    E200SILState *sil;
    int i;

    if (!chr) {
        error_report("devkit-mpc5744p: sil: no chardev '%s'",
                     dms->sil_chardev);
        exit(EXIT_FAILURE);
    }
    dev = qdev_new(TYPE_E200_SIL);
    sil = E200_SIL(dev);
    object_property_add_child(OBJECT(dms), "sil-bridge", OBJECT(dev));
    qdev_prop_set_chr(dev, "chardev", chr);
    qdev_prop_set_string(dev, "machine",
                         MACHINE_GET_CLASS(dms)->name);

    for (i = 0; i < MPC5744P_SIUL2_NUM_PADS; i++) {
        g_autofree char *name = g_strdup_printf("P%c%d", 'A' + i / 16,
                                                i % 16);

        e200_sil_add_pin(sil, name, devkit_pad_net(i),
                         qdev_get_gpio_in_named(siul2, MPC5744P_SIUL2_PAD_IN,
                                                i),
                         mpc5744p_siul2_pad_level(&dms->soc.siul2, i));
    }
    for (i = 0; i < MPC5744P_ADC_NUM_CHANNELS; i++) {
        g_autofree char *name = g_strdup_printf("ADC1_AN%d", i);
        g_autofree char *prop = g_strdup_printf("input[%d]", i);

        e200_sil_add_analog(sil, name,
                            strcmp(prop, DEVKIT_POT_INPUT) ? NULL :
                            "potentiometer",
                            OBJECT(&dms->soc.adc1), prop, 12,
                            dms->adc_vref_mv);
    }
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);

    for (i = 0; i < MPC5744P_SIUL2_NUM_PADS; i++) {
        qdev_connect_gpio_out_named(siul2, MPC5744P_SIUL2_PAD_OUT, i,
                                    qdev_get_gpio_in_named(dev,
                                                           E200_SIL_PIN_IN,
                                                           i));
    }
    for (i = 0; i < ARRAY_SIZE(devkit_leds); i++) {
        qdev_connect_gpio_out(dev, devkit_leds[i].pad,
                              qdev_get_gpio_in(DEVICE(led[i]), 0));
    }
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

static void devkit_set_sw(DevkitMPC5744PMachineState *dms, int n, bool pressed)
{
    dms->sw[n] = pressed;
    /* Before the machine is built the value waits in dms->sw */
    if (dms->built) {
        qemu_set_irq(qdev_get_gpio_in_named(DEVICE(&dms->soc.siul2),
                                            MPC5744P_SIUL2_PAD_IN,
                                            devkit_sw_pad[n]), pressed);
    }
}

static void devkit_mpc5744p_init(MachineState *machine)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(machine);
    DeviceState *soc, *siul2;
    LEDState *led[ARRAY_SIZE(devkit_leds)];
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
    /*
     * serial1 is the LIN bus, LINFlexD_0 behind the LIN transceiver. The
     * transceiver puts what TXD sends on RXD as well, when it has its
     * supply: it runs from the 12 V input of the board, not from USB.
     */
    qdev_prop_set_chr(DEVICE(&dms->soc.linflexd[0]), "chardev",
                      serial_hd(1));
    qdev_prop_set_bit(DEVICE(&dms->soc.linflexd[0]), "echo",
                      dms->lin_transceiver);
    for (i = 0; i < MPC5744P_NUM_FLEXCAN; i++) {
        object_property_set_link(OBJECT(&dms->soc.flexcan[i]), "canbus",
                                 OBJECT(dms->canbus[i]), &error_fatal);
    }
    sysbus_realize(SYS_BUS_DEVICE(soc), &error_fatal);
    dms->built = true;
    object_property_add_alias(OBJECT(machine), "potentiometer",
                              OBJECT(&dms->soc.adc1), DEVKIT_POT_INPUT);
    object_property_set_description(OBJECT(machine), "potentiometer",
        "Position of the potentiometer as the ADC1_AN6 result, 0 to 4095");

    siul2 = DEVICE(&dms->soc.siul2);
    for (i = 0; i < ARRAY_SIZE(devkit_leds); i++) {
        led[i] = led_create_simple(OBJECT(machine), GPIO_POLARITY_ACTIVE_LOW,
                                   devkit_leds[i].color, devkit_leds[i].desc);

        /* An undriven pad sits at the supply, on the other side of the LED */
        qemu_irq_raise(qdev_get_gpio_in_named(siul2, MPC5744P_SIUL2_PAD_IN,
                                              devkit_leds[i].pad));
        if (!dms->sil_chardev) {
            qdev_connect_gpio_out_named(siul2, MPC5744P_SIUL2_PAD_OUT,
                                        devkit_leds[i].pad,
                                        qdev_get_gpio_in(DEVICE(led[i]), 0));
        }
    }
    for (i = 0; i < ARRAY_SIZE(devkit_sw_pad); i++) {
        devkit_set_sw(dms, i, dms->sw[i]);
    }
    if (dms->sil_chardev) {
        devkit_create_sil(dms, led);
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

static bool devkit_get_lin_transceiver(Object *obj, Error **errp)
{
    return DEVKIT_MPC5744P_MACHINE(obj)->lin_transceiver;
}

static void devkit_set_lin_transceiver(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5744P_MACHINE(obj)->lin_transceiver = value;
}

static bool devkit_get_boot_tlb_map(Object *obj, Error **errp)
{
    return DEVKIT_MPC5744P_MACHINE(obj)->boot_tlb_map;
}

static void devkit_set_boot_tlb_map(Object *obj, bool value, Error **errp)
{
    DEVKIT_MPC5744P_MACHINE(obj)->boot_tlb_map = value;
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

static void devkit_get_led(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);
    int pad = devkit_leds[(uintptr_t)opaque].pad;
    bool lit = dms->built && !mpc5744p_siul2_pad_level(&dms->soc.siul2, pad);

    visit_type_bool(v, name, &lit, errp);
}

static void devkit_get_sw(Object *obj, Visitor *v, const char *name,
                          void *opaque, Error **errp)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);
    bool pressed = dms->sw[(uintptr_t)opaque];

    visit_type_bool(v, name, &pressed, errp);
}

static void devkit_prop_set_sw(Object *obj, Visitor *v, const char *name,
                               void *opaque, Error **errp)
{
    bool pressed;

    if (visit_type_bool(v, name, &pressed, errp)) {
        devkit_set_sw(DEVKIT_MPC5744P_MACHINE(obj), (uintptr_t)opaque,
                      pressed);
    }
}

static void devkit_mpc5744p_instance_init(Object *obj)
{
    DevkitMPC5744PMachineState *dms = DEVKIT_MPC5744P_MACHINE(obj);
    int i;

    dms->boot_tlb_map = true;
    dms->lin_transceiver = true;
    dms->adc_vref_mv = 3300;
    object_property_add_uint32_ptr(obj, "adc-vref-mv", &dms->adc_vref_mv,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "adc-vref-mv",
        "The ADC reference in millivolts, for the analog inputs of the "
        "software-in-the-loop bridge");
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
    int i;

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
    object_class_property_add_bool(oc, "lin-transceiver",
                                   devkit_get_lin_transceiver,
                                   devkit_set_lin_transceiver);
    object_class_property_set_description(oc, "lin-transceiver",
        "The LIN transceiver has its 12 V supply, so LINFlexD_0 receives "
        "what it sends (off: the board on USB power alone)");
    object_class_property_add_str(oc, "sil", devkit_get_sil, devkit_set_sil);
    object_class_property_set_description(oc, "sil",
        "The chardev of the software-in-the-loop bridge: a test harness "
        "drives and watches the pads there (docs/system/ppc/e200-sil.rst)");

    for (i = 0; i < ARRAY_SIZE(devkit_leds); i++) {
        object_class_property_add(oc, devkit_leds[i].name, "bool",
                                  &bool_type_info,
                                  devkit_get_led, NULL, NULL,
                                  (void *)(uintptr_t)i);
        object_class_property_set_description(oc, devkit_leds[i].name,
            "Whether this colour of the RGB LED is lit (read-only)");
    }
    for (i = 0; i < ARRAY_SIZE(devkit_sw_pad); i++) {
        g_autofree char *name = g_strdup_printf("sw%d", i + 1);

        object_class_property_add(oc, name, "bool", &bool_type_info,
                                  devkit_get_sw,
                                  devkit_prop_set_sw, NULL,
                                  (void *)(uintptr_t)i);
        object_class_property_set_description(oc, name,
            "Push button: on while pressed");
    }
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
