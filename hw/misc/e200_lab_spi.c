/*
 * e200 laboratory SPI peripheral on board nets
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * A programmable SPI peripheral (a sensor, an ADC, a motor driver, a
 * system basis chip, a shift register...) that a harness plugs onto four
 * nets of the board:
 *
 *   -device e200-lab-spi,sck=J5-1,mosi=J5-3,miso=J5-5,cs=J1-2,mode=1,
 *           bits=16,regs=0x00=0x1234/0x0000
 *
 * It sees only the levels of SCK, MOSI and CS as the board resolves them
 * and drives MISO while it is selected (Hi-Z otherwise). So a controller
 * reaches it only through pads that the firmware routed, a hardware SPI
 * or bit-banged GPIO alike, and faults on the nets act on the transfer.
 *
 * Mode: CPOL is the level of SCK at rest; with CPHA = 0 the data is
 * sampled on the leading edge and changes on the trailing edge, the first
 * bit being out as soon as CS is asserted; with CPHA = 1 it changes on
 * the leading edge and is sampled on the trailing edge (MPC5744PRM Rev. 6
 * 49.4.4.1 and 49.4.4.2, Figures 49-6 and 49-7).
 *
 * Protocols:
 *   regmap  the first frame after CS is a command: its MSB set reads
 *           (read-high=on), clear writes; the other bits are the
 *           register address. The peripheral answers the command frame
 *           with "status". The next frames read registers from that
 *           address on, or write them, the address advancing each frame.
 *   shift   a shift register: each frame answers with the frame before
 *           it, as daisy-chained parts do.
 *
 * Properties:
 *   sck, mosi, miso, cs    the nets
 *   mode           0 to 3 (CPOL = mode >> 1, CPHA = mode & 1)
 *   bits           frame width, 4 to 32
 *   lsb-first, cs-active-high
 *   protocol, read-high, status
 *   regs, num-regs, events (hw/misc/e200_lab.h)
 *   latency-ns     MISO stays Hi-Z this long after CS is asserted
 *   available-ns   the part answers nothing for this long after reset
 *   fault          none, bad-data (inverted answers), disconnect
 *   log            read-only: "<" select, "MOSI/MISO" in hex for each
 *                  frame, ">" deselect, ">+N" with N bits left over
 *
 * Fidelity: edge-resolved and fault-coupled; there is no set-up, hold or
 * output delay: data changes at the instant of the edge that changes it.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/misc/e200_lab.h"
#include "migration/vmstate.h"
#include "system/reset.h"

OBJECT_DECLARE_SIMPLE_TYPE(E200LabSPIState, E200_LAB_SPI)

enum {
    FAULT_NONE,
    FAULT_BAD_DATA,
    FAULT_DISCONNECT,
};

static const char *const fault_names[] = {
    [FAULT_NONE] = "none",
    [FAULT_BAD_DATA] = "bad-data",
    [FAULT_DISCONNECT] = "disconnect",
};

struct E200LabSPIState {
    DeviceState parent_obj;

    /* Properties */
    char *sck_name;
    char *mosi_name;
    char *miso_name;
    char *cs_name;
    uint8_t mode;
    uint8_t bits;
    bool lsb_first;
    bool cs_active_high;
    char *protocol;
    bool read_high;
    uint32_t status;
    char *regs_spec;
    uint32_t num_regs;
    char *events_spec;
    uint32_t latency_ns;
    uint32_t available_ns;

    E200BoardState *board;
    int sck;
    int mosi;
    int miso;
    int cs;
    int drv_miso;
    E200LabRegs regs;
    E200LabSchedule sched;
    GString *log;
    bool shift_protocol;

    int fault;
    int sck_level;
    bool selected;
    uint32_t rx;
    uint32_t tx;
    uint8_t count;          /* bits of the frame shifted so far */
    uint32_t frame;         /* frames since CS was asserted */
    bool read;
    uint32_t ptr;
    int64_t selected_at;
    int64_t available_at;
};

static uint32_t spi_mask(E200LabSPIState *s)
{
    return MAKE_64BIT_MASK(0, s->bits);
}

/* Put bit s->count of the answer on MISO, or Hi-Z while not ready */
static void spi_drive_miso(E200LabSPIState *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    E200BoardDrive d = { .kind = E200_BOARD_DRIVE_NONE };

    if (s->selected && s->fault != FAULT_DISCONNECT &&
        now >= s->available_at && now >= s->selected_at + s->latency_ns) {
        unsigned k = s->count % s->bits;

        d.kind = E200_BOARD_DRIVE_STRONG;
        d.value = extract32(s->tx, s->lsb_first ? k : s->bits - 1 - k, 1);
    }
    e200_board_part_drive(s->board, s->drv_miso, &d);
}

static uint32_t spi_answer(E200LabSPIState *s, uint32_t val)
{
    return (s->fault == FAULT_BAD_DATA ? ~val : val) & spi_mask(s);
}

/* A whole frame is in: act on it and choose the next answer */
static void spi_frame(E200LabSPIState *s)
{
    uint32_t rx = s->rx & spi_mask(s), next;
    E200LabBusEvent ev = {
        .kind = E200_LAB_BUS_FRAME, .data = rx, .resp = s->tx,
        .bits = s->bits,
    };

    if (s->shift_protocol) {
        next = rx;
    } else if (s->frame == 0) {
        s->read = extract32(rx, s->bits - 1, 1) == s->read_high;
        s->ptr = rx & MAKE_64BIT_MASK(0, s->bits - 1);
        next = s->read ? e200_lab_regs_read(&s->regs, s->ptr++) : s->status;
    } else if (s->read) {
        next = e200_lab_regs_read(&s->regs, s->ptr++);
    } else {
        e200_lab_regs_write(&s->regs, s->ptr++, rx);
        next = s->status;
    }
    ev.addr = s->ptr;
    ev.read = s->read;
    e200_lab_log(s->log, "%0*x/%0*x", (s->bits + 3) / 4, rx,
                 (s->bits + 3) / 4, s->tx);
    e200_lab_bus_event(OBJECT(s), &ev);
    s->tx = spi_answer(s, next);
    s->rx = 0;
    s->frame++;
}

static void spi_select(E200LabSPIState *s, bool on)
{
    E200LabBusEvent ev = { .bits = s->bits };

    if (on == s->selected) {
        return;
    }
    s->selected = on;
    if (on) {
        s->selected_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        s->count = 0;
        s->frame = 0;
        s->rx = 0;
        if (!s->shift_protocol) {
            s->tx = spi_answer(s, s->status);
        }
        e200_lab_log(s->log, "<");
        ev.kind = E200_LAB_BUS_SELECT;
    } else {
        if (s->count % s->bits) {
            e200_lab_log(s->log, ">+%u", s->count % s->bits);
        } else {
            e200_lab_log(s->log, ">");
        }
        ev.kind = E200_LAB_BUS_DESELECT;
        ev.bits = s->count % s->bits;
    }
    e200_lab_bus_event(OBJECT(s), &ev);
    /* CPHA = 0: the first bit is out at the assertion of CS */
    spi_drive_miso(s);
}

static void spi_edge(E200LabSPIState *s, int level)
{
    bool cpol = s->mode & 2, cpha = s->mode & 1;
    bool leading = level != cpol;

    if (leading == !cpha) {
        int in = e200_lab_level(e200_board_value(s->board, s->mosi));

        if (in < 0) {
            qemu_log_mask(LOG_GUEST_ERROR, "e200-lab-spi: MOSI has no "
                          "level at a sample edge; read as 0\n");
            in = 0;
        }
        s->rx = deposit32(s->rx, s->lsb_first ? s->count % s->bits :
                          s->bits - 1 - s->count % s->bits, 1, in);
        s->count++;
        if (s->count % s->bits == 0) {
            s->count = 0;
            spi_frame(s);
        }
    } else {
        spi_drive_miso(s);
    }
}

static void spi_board_event(void *opaque, const E200BoardEvent *ev)
{
    E200LabSPIState *s = opaque;
    int level;

    if (s->fault == FAULT_DISCONNECT ||
        (ev->net != s->cs && ev->net != s->sck)) {
        return;
    }
    if (ev->net == s->cs) {
        level = e200_lab_level(ev->value);
        spi_select(s, level == s->cs_active_high &&
                   qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) >= s->available_at);
        return;
    }
    level = e200_lab_level(ev->value);
    if (level < 0 || level == s->sck_level) {
        return;
    }
    s->sck_level = level;
    if (s->selected) {
        spi_edge(s, level);
    }
}

static void spi_reset_hold(Object *obj, ResetType type)
{
    E200LabSPIState *s = E200_LAB_SPI(obj);

    e200_lab_regs_reset(&s->regs);
    e200_lab_schedule_reset(&s->sched);
    s->available_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + s->available_ns;
    s->selected = false;
    s->count = 0;
    s->frame = 0;
    s->rx = 0;
    s->tx = 0;
    g_string_truncate(s->log, 0);
    s->sck_level = e200_lab_level(e200_board_value(s->board, s->sck));
    spi_drive_miso(s);
}

static char *spi_get_fault(Object *obj, Error **errp)
{
    return g_strdup(fault_names[E200_LAB_SPI(obj)->fault]);
}

static void spi_set_fault(Object *obj, const char *value, Error **errp)
{
    E200LabSPIState *s = E200_LAB_SPI(obj);
    int i;

    for (i = 0; i < ARRAY_SIZE(fault_names); i++) {
        if (!strcmp(value, fault_names[i])) {
            s->fault = i;
            if (s->board) {
                spi_drive_miso(s);
            }
            return;
        }
    }
    error_setg(errp, "fault: \"%s\" is none of none, bad-data, disconnect",
               value);
}

static char *spi_get_log(Object *obj, Error **errp)
{
    return g_strdup(E200_LAB_SPI(obj)->log->str);
}

static char *spi_get_regs(Object *obj, Error **errp)
{
    return e200_lab_regs_dump(&E200_LAB_SPI(obj)->regs);
}

static void spi_realize(DeviceState *dev, Error **errp)
{
    E200LabSPIState *s = E200_LAB_SPI(dev);
    g_autofree char *path = object_get_canonical_path(OBJECT(dev));

    s->board = e200_board_get();
    if (!s->board) {
        error_setg(errp, "e200-lab-spi: the machine has no board nets");
        return;
    }
    if (s->mode > 3) {
        error_setg(errp, "e200-lab-spi: mode is 0 to 3");
        return;
    }
    if (s->bits < 4 || s->bits > 32) {
        error_setg(errp, "e200-lab-spi: bits is 4 to 32");
        return;
    }
    if (!s->protocol || !strcmp(s->protocol, "regmap")) {
        s->shift_protocol = false;
    } else if (!strcmp(s->protocol, "shift")) {
        s->shift_protocol = true;
    } else {
        error_setg(errp, "e200-lab-spi: protocol is regmap or shift");
        return;
    }
    s->sck = e200_lab_find_net(s->board, "sck", s->sck_name, errp);
    if (s->sck < 0) {
        return;
    }
    s->mosi = e200_lab_find_net(s->board, "mosi", s->mosi_name, errp);
    if (s->mosi < 0) {
        return;
    }
    s->miso = e200_lab_find_net(s->board, "miso", s->miso_name, errp);
    if (s->miso < 0) {
        return;
    }
    s->cs = e200_lab_find_net(s->board, "cs", s->cs_name, errp);
    if (s->cs < 0) {
        return;
    }
    if (!e200_lab_regs_init(&s->regs, s->num_regs, s->bits, s->regs_spec,
                            errp) ||
        !e200_lab_schedule_init(&s->sched, &s->regs, s->events_spec, errp)) {
        return;
    }
    s->drv_miso = e200_board_add_part_drive(s->board, s->miso, path);
    e200_board_add_observer(s->board, spi_board_event, s);
    qemu_register_resettable(OBJECT(s));
    spi_reset_hold(OBJECT(s), RESET_TYPE_COLD);
}

static void spi_init(Object *obj)
{
    E200LabSPIState *s = E200_LAB_SPI(obj);

    s->log = g_string_new(NULL);
    object_property_add_str(obj, "fault", spi_get_fault, spi_set_fault);
    object_property_add_str(obj, "log", spi_get_log, NULL);
    object_property_add_str(obj, "reg-values", spi_get_regs, NULL);
}

static const VMStateDescription spi_vmstate = {
    .name = TYPE_E200_LAB_SPI,
    /* Its driver lives in the board, which does not migrate either */
    .unmigratable = 1,
};

static const Property spi_properties[] = {
    DEFINE_PROP_STRING("sck", E200LabSPIState, sck_name),
    DEFINE_PROP_STRING("mosi", E200LabSPIState, mosi_name),
    DEFINE_PROP_STRING("miso", E200LabSPIState, miso_name),
    DEFINE_PROP_STRING("cs", E200LabSPIState, cs_name),
    DEFINE_PROP_UINT8("mode", E200LabSPIState, mode, 0),
    DEFINE_PROP_UINT8("bits", E200LabSPIState, bits, 8),
    DEFINE_PROP_BOOL("lsb-first", E200LabSPIState, lsb_first, false),
    DEFINE_PROP_BOOL("cs-active-high", E200LabSPIState, cs_active_high,
                     false),
    DEFINE_PROP_STRING("protocol", E200LabSPIState, protocol),
    DEFINE_PROP_BOOL("read-high", E200LabSPIState, read_high, true),
    DEFINE_PROP_UINT32("status", E200LabSPIState, status, 0),
    DEFINE_PROP_STRING("regs", E200LabSPIState, regs_spec),
    DEFINE_PROP_UINT32("num-regs", E200LabSPIState, num_regs, 128),
    DEFINE_PROP_STRING("events", E200LabSPIState, events_spec),
    DEFINE_PROP_UINT32("latency-ns", E200LabSPIState, latency_ns, 0),
    DEFINE_PROP_UINT32("available-ns", E200LabSPIState, available_ns, 0),
};

static void spi_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "e200 lab SPI peripheral on board nets (e200 fork)";
    dc->realize = spi_realize;
    dc->vmsd = &spi_vmstate;
    rc->phases.hold = spi_reset_hold;
    device_class_set_props(dc, spi_properties);
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
}

static const TypeInfo spi_info = {
    .name          = TYPE_E200_LAB_SPI,
    .parent        = TYPE_DEVICE,
    .instance_size = sizeof(E200LabSPIState),
    .instance_init = spi_init,
    .class_init    = spi_class_init,
};

static void spi_register_types(void)
{
    type_register_static(&spi_info);
}

type_init(spi_register_types)
