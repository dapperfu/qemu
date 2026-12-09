/*
 * e200 laboratory I2C target on two board nets
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * A programmable I2C target (a sensor, an EEPROM, a GPIO expander...) that
 * a harness plugs onto two nets of the board:
 *
 *   -device e200-lab-i2c,sda=J1-4,scl=J1-6,address=0x48,
 *           regs=0x00=0x19/0x00,0x01=0x80
 *
 * It sees only the levels of SDA and SCL as the board resolves them and
 * answers by pulling SDA (and, to stretch the clock, SCL) low, as an open
 * drain part; with pull-up=on (the default) it brings the two pull-up
 * resistors of its breakout board. So a controller reaches it only
 * through pads that the firmware has routed and configured (a hardware
 * I2C module, or GPIO with open drain), and a fault on either net acts
 * on the transfer as it would on the bench. The MPC5744P has no I2C
 * module (MPC5744PRM Rev. 6 lists none): its firmware bit-bangs GPIO.
 *
 * Reference: MPC5748GRM Rev. 7.1 44.3.6 (bus conditions), 44.6.2
 * (protocol: START, 7-bit address and R/W, ACK on the ninth clock, data
 * MSB first and stable while SCL is high, a receiver that does not
 * acknowledge leaves SDA high, STOP, repeated START), 44.6.4.2 (clock
 * stretching). Only 7-bit addressing: the 10-bit format is not in the
 * reference documents (the I2C-bus specification, UM10204, is missing).
 *
 * The register map: after the address with W, the first byte is the
 * register pointer and the next bytes are written from there on; after
 * the address with R, the bytes are read from the pointer. The pointer
 * advances after each byte and wraps at num-regs.
 *
 * Properties:
 *   sda, scl       the nets (a net, connector pin or pad name)
 *   address        the 7-bit target address
 *   regs, num-regs the register map (hw/misc/e200_lab.h)
 *   stretch-ns     SCL held low this long after each acknowledge
 *   available-ns   no answer (NACK) for this long after each reset
 *   events         scheduled register changes (hw/misc/e200_lab.h)
 *   fault          none, nack-address, nack-data, bad-data (inverted
 *                  read data), hold-sda, hold-scl (the part pulls the line
 *                  low for good), disconnect (it does nothing at all)
 *   pull-up        bring pull-ups for SDA and SCL
 *   log            read-only: what the device saw, "S" START, "@48w+"
 *                  address 0x48 write acknowledged, "w12+" byte written,
 *                  "r34-" byte read and not acknowledged, "P" STOP
 *
 * Fidelity: edge-resolved and fault-coupled; set-up and hold times are
 * not checked (an SDA change while SCL is high is a START or STOP).
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/resettable.h"
#include "hw/misc/e200_lab.h"
#include "migration/vmstate.h"
#include "system/reset.h"

OBJECT_DECLARE_SIMPLE_TYPE(E200LabI2CState, E200_LAB_I2C)

typedef enum {
    I2C_IDLE,       /* not addressed: wait for START */
    I2C_ADDR,       /* the address byte comes in */
    I2C_WRITE,      /* a data byte comes in */
    I2C_ACK_WAIT,   /* a byte is in: answer at SCL low */
    I2C_ACK,        /* our ACK on SDA, through the ninth clock */
    I2C_READ,       /* a data byte goes out */
    I2C_MACK_WAIT,  /* our byte is out: let go of SDA at SCL low */
    I2C_MACK,       /* the controller's ACK comes in */
    I2C_MACK_DONE,  /* acknowledged: the next byte at SCL low */
} I2CPhase;

enum {
    FAULT_NONE,
    FAULT_NACK_ADDRESS,
    FAULT_NACK_DATA,
    FAULT_BAD_DATA,
    FAULT_HOLD_SDA,
    FAULT_HOLD_SCL,
    FAULT_DISCONNECT,
};

static const char *const fault_names[] = {
    [FAULT_NONE] = "none",
    [FAULT_NACK_ADDRESS] = "nack-address",
    [FAULT_NACK_DATA] = "nack-data",
    [FAULT_BAD_DATA] = "bad-data",
    [FAULT_HOLD_SDA] = "hold-sda",
    [FAULT_HOLD_SCL] = "hold-scl",
    [FAULT_DISCONNECT] = "disconnect",
};

struct E200LabI2CState {
    DeviceState parent_obj;

    /* Properties */
    char *sda_name;
    char *scl_name;
    uint8_t address;
    char *regs_spec;
    uint32_t num_regs;
    uint32_t stretch_ns;
    uint32_t available_ns;
    char *events_spec;
    bool pull_up;

    E200BoardState *board;
    int sda;
    int scl;
    int drv_sda;
    int drv_scl;
    int pull_sda;
    int pull_scl;
    E200LabRegs regs;
    E200LabSchedule sched;
    QEMUTimer *stretch_timer;
    GString *log;

    int fault;
    int sda_level;
    int scl_level;
    bool busy;              /* between START and STOP */
    I2CPhase phase;
    I2CPhase after_ack;
    bool ack;
    uint8_t shift;
    uint8_t bits;
    uint8_t ptr;
    uint8_t sent;           /* the byte being read, as sent */
    bool ptr_set;
    bool holding_sda;
    bool stretching;
    int64_t available_at;
};

static void i2c_drive(E200LabI2CState *s, int drv, bool low)
{
    E200BoardDrive d = { .kind = E200_BOARD_DRIVE_NONE };

    if (low) {
        d = (E200BoardDrive) { .kind = E200_BOARD_DRIVE_STRONG, .value = 0 };
    }
    e200_board_part_drive(s->board, drv, &d);
}

static void i2c_sda(E200LabI2CState *s, bool low)
{
    s->holding_sda = low;
    i2c_drive(s, s->drv_sda, low || s->fault == FAULT_HOLD_SDA);
}

static void i2c_apply_fault(E200LabI2CState *s)
{
    if (s->fault == FAULT_DISCONNECT) {
        s->phase = I2C_IDLE;
        s->holding_sda = false;
        s->stretching = false;
        timer_del(s->stretch_timer);
    }
    i2c_drive(s, s->drv_sda, s->holding_sda || s->fault == FAULT_HOLD_SDA);
    i2c_drive(s, s->drv_scl, s->stretching || s->fault == FAULT_HOLD_SCL);
}

static void i2c_stretch_end(void *opaque)
{
    E200LabI2CState *s = opaque;

    s->stretching = false;
    i2c_apply_fault(s);
}

static void i2c_event(E200LabI2CState *s, E200LabBusEventKind kind,
                      uint32_t addr, uint32_t data, bool read, bool ack)
{
    E200LabBusEvent ev = {
        .kind = kind, .addr = addr, .data = data, .read = read, .ack = ack,
        .bits = 8,
    };

    e200_lab_bus_event(OBJECT(s), &ev);
}

/* The next byte to send, from the pointer */
static void i2c_load(E200LabI2CState *s)
{
    s->shift = e200_lab_regs_read(&s->regs, s->ptr);
    if (s->fault == FAULT_BAD_DATA) {
        s->shift = ~s->shift;
    }
    s->sent = s->shift;
    s->ptr = (s->ptr + 1) % s->regs.num;
    s->bits = 0;
    s->phase = I2C_READ;
    i2c_sda(s, !(s->shift & 0x80));
}

/* A byte is in (the eighth SCL rising edge): decide the ninth clock */
static void i2c_byte_in(E200LabI2CState *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (s->phase == I2C_ADDR) {
        bool read = s->shift & 1;
        bool me = (s->shift >> 1) == s->address;

        s->ack = me && now >= s->available_at &&
                 s->fault != FAULT_NACK_ADDRESS;
        if (me) {
            e200_lab_log(s->log, "@%02x%c%c", s->address, read ? 'r' : 'w',
                         s->ack ? '+' : '-');
            i2c_event(s, E200_LAB_BUS_ADDRESS, s->address, 0, read, s->ack);
        }
        if (!me) {
            /* Another target's address: wait for the next START */
            s->phase = I2C_IDLE;
            return;
        }
        s->ptr_set = s->ptr_set && read;
        s->after_ack = read ? I2C_READ : I2C_WRITE;
    } else {
        s->ack = s->fault != FAULT_NACK_DATA;
        if (!s->ptr_set) {
            if (s->ack) {
                s->ptr = s->shift % s->regs.num;
                s->ptr_set = true;
            }
        } else if (s->ack) {
            e200_lab_regs_write(&s->regs, s->ptr, s->shift);
            s->ptr = (s->ptr + 1) % s->regs.num;
        }
        e200_lab_log(s->log, "w%02x%c", s->shift, s->ack ? '+' : '-');
        i2c_event(s, E200_LAB_BUS_DATA, s->address, s->shift, false, s->ack);
        s->after_ack = I2C_WRITE;
    }
    s->phase = I2C_ACK_WAIT;
}

static void i2c_scl_rise(E200LabI2CState *s)
{
    switch (s->phase) {
    case I2C_ADDR:
    case I2C_WRITE:
        s->shift = (s->shift << 1) | (s->sda_level == 1);
        if (++s->bits == 8) {
            i2c_byte_in(s);
        }
        break;
    case I2C_READ:
        if (++s->bits == 8) {
            s->phase = I2C_MACK_WAIT;
        }
        break;
    case I2C_MACK: {
        bool ack = s->sda_level == 0;

        e200_lab_log(s->log, "r%02x%c", s->sent, ack ? '+' : '-');
        i2c_event(s, E200_LAB_BUS_DATA, s->address, s->sent, true, ack);
        /* Not acknowledged: the end of the data (44.6.2.7) */
        s->phase = ack ? I2C_MACK_DONE : I2C_IDLE;
        break;
    }
    default:
        break;
    }
}

static void i2c_scl_fall(E200LabI2CState *s)
{
    switch (s->phase) {
    case I2C_ACK_WAIT:
        /* ACK: SDA low through the ninth clock; NACK: SDA left high */
        if (s->ack) {
            i2c_sda(s, true);
            s->phase = I2C_ACK;
        } else {
            s->phase = I2C_IDLE;
        }
        break;
    case I2C_ACK:
        /* The end of the ninth clock: SDA free, or the first read bit */
        i2c_sda(s, false);
        if (s->stretch_ns) {
            s->stretching = true;
            i2c_apply_fault(s);
            timer_mod(s->stretch_timer,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + s->stretch_ns);
        }
        if (s->after_ack == I2C_READ) {
            i2c_load(s);
        } else {
            s->phase = I2C_WRITE;
            s->bits = 0;
            s->shift = 0;
        }
        break;
    case I2C_READ:
        i2c_sda(s, !((s->shift << s->bits) & 0x80));
        break;
    case I2C_MACK_WAIT:
        i2c_sda(s, false);
        s->phase = I2C_MACK;
        break;
    case I2C_MACK_DONE:
        i2c_load(s);
        break;
    default:
        break;
    }
}

static void i2c_board_event(void *opaque, const E200BoardEvent *ev)
{
    E200LabI2CState *s = opaque;
    int level;

    if ((ev->net != s->sda && ev->net != s->scl) ||
        s->fault == FAULT_DISCONNECT) {
        return;
    }
    level = e200_lab_level(ev->value);
    if (level < 0) {
        return;
    }
    if (ev->net == s->sda) {
        if (level == s->sda_level) {
            return;
        }
        s->sda_level = level;
        if (s->scl_level != 1) {
            return;
        }
        if (!level) {
            /* START, or a repeated START (44.3.6) */
            e200_lab_log(s->log, "S");
            i2c_event(s, E200_LAB_BUS_START, 0, 0, false, false);
            s->busy = true;
            s->phase = I2C_ADDR;
            s->bits = 0;
            s->shift = 0;
            if (s->holding_sda) {
                i2c_sda(s, false);
            }
        } else {
            e200_lab_log(s->log, "P");
            i2c_event(s, E200_LAB_BUS_STOP, 0, 0, false, false);
            s->busy = false;
            s->phase = I2C_IDLE;
            s->ptr_set = false;
        }
        return;
    }
    if (level == s->scl_level) {
        return;
    }
    s->scl_level = level;
    if (level) {
        i2c_scl_rise(s);
    } else {
        i2c_scl_fall(s);
    }
}

static void i2c_reset_hold(Object *obj, ResetType type)
{
    E200LabI2CState *s = E200_LAB_I2C(obj);

    e200_lab_regs_reset(&s->regs);
    e200_lab_schedule_reset(&s->sched);
    timer_del(s->stretch_timer);
    s->phase = I2C_IDLE;
    s->busy = false;
    s->ptr = 0;
    s->ptr_set = false;
    s->holding_sda = false;
    s->stretching = false;
    s->available_at = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + s->available_ns;
    g_string_truncate(s->log, 0);
    i2c_apply_fault(s);
    s->sda_level = e200_lab_level(e200_board_value(s->board, s->sda));
    s->scl_level = e200_lab_level(e200_board_value(s->board, s->scl));
}

static bool i2c_parse_fault(const char *name, int *fault, Error **errp)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(fault_names); i++) {
        if (!strcmp(name, fault_names[i])) {
            *fault = i;
            return true;
        }
    }
    error_setg(errp, "fault: \"%s\" is none of none, nack-address, "
               "nack-data, bad-data, hold-sda, hold-scl, disconnect", name);
    return false;
}

static char *i2c_get_fault(Object *obj, Error **errp)
{
    return g_strdup(fault_names[E200_LAB_I2C(obj)->fault]);
}

static void i2c_set_fault(Object *obj, const char *value, Error **errp)
{
    E200LabI2CState *s = E200_LAB_I2C(obj);

    if (i2c_parse_fault(value, &s->fault, errp) && s->board) {
        i2c_apply_fault(s);
    }
}

static char *i2c_get_log(Object *obj, Error **errp)
{
    return g_strdup(E200_LAB_I2C(obj)->log->str);
}

static char *i2c_get_regs(Object *obj, Error **errp)
{
    return e200_lab_regs_dump(&E200_LAB_I2C(obj)->regs);
}

static bool i2c_get_busy(Object *obj, Error **errp)
{
    return E200_LAB_I2C(obj)->busy;
}

static void i2c_realize(DeviceState *dev, Error **errp)
{
    E200LabI2CState *s = E200_LAB_I2C(dev);
    g_autofree char *path = object_get_canonical_path(OBJECT(dev));
    E200BoardDrive pull = { .kind = E200_BOARD_DRIVE_WEAK, .value = 1 };

    s->board = e200_board_get();
    if (!s->board) {
        error_setg(errp, "e200-lab-i2c: the machine has no board nets");
        return;
    }
    if (!s->num_regs || s->num_regs > 256) {
        error_setg(errp, "e200-lab-i2c: num-regs must be 1 to 256 (an "
                   "8-bit register pointer)");
        return;
    }
    if (s->address > 0x7f) {
        error_setg(errp, "e200-lab-i2c: address 0x%x is not a 7-bit "
                   "address (10-bit addressing is not modelled)", s->address);
        return;
    }
    s->sda = e200_lab_find_net(s->board, "sda", s->sda_name, errp);
    if (s->sda < 0) {
        return;
    }
    s->scl = e200_lab_find_net(s->board, "scl", s->scl_name, errp);
    if (s->scl < 0) {
        return;
    }
    if (s->scl == s->sda) {
        error_setg(errp, "e200-lab-i2c: sda and scl are the same net");
        return;
    }
    if (!e200_lab_regs_init(&s->regs, s->num_regs, 8, s->regs_spec, errp) ||
        !e200_lab_schedule_init(&s->sched, &s->regs, s->events_spec, errp)) {
        return;
    }
    s->drv_sda = e200_board_add_part_drive(s->board, s->sda, path);
    s->drv_scl = e200_board_add_part_drive(s->board, s->scl, path);
    s->pull_sda = e200_board_add_part_drive(s->board, s->sda, path);
    s->pull_scl = e200_board_add_part_drive(s->board, s->scl, path);
    if (s->pull_up) {
        e200_board_part_drive(s->board, s->pull_sda, &pull);
        e200_board_part_drive(s->board, s->pull_scl, &pull);
    }
    s->stretch_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, i2c_stretch_end, s);
    e200_board_add_observer(s->board, i2c_board_event, s);
    qemu_register_resettable(OBJECT(s));
    i2c_reset_hold(OBJECT(s), RESET_TYPE_COLD);
}

static void i2c_init(Object *obj)
{
    E200LabI2CState *s = E200_LAB_I2C(obj);

    s->log = g_string_new(NULL);
    object_property_add_str(obj, "fault", i2c_get_fault, i2c_set_fault);
    object_property_add_str(obj, "log", i2c_get_log, NULL);
    object_property_add_str(obj, "reg-values", i2c_get_regs, NULL);
    object_property_add_bool(obj, "busy", i2c_get_busy, NULL);
}

static const VMStateDescription i2c_vmstate = {
    .name = TYPE_E200_LAB_I2C,
    /* Its drivers live in the board, which does not migrate either */
    .unmigratable = 1,
};

static const Property i2c_properties[] = {
    DEFINE_PROP_STRING("sda", E200LabI2CState, sda_name),
    DEFINE_PROP_STRING("scl", E200LabI2CState, scl_name),
    DEFINE_PROP_UINT8("address", E200LabI2CState, address, 0x50),
    DEFINE_PROP_STRING("regs", E200LabI2CState, regs_spec),
    DEFINE_PROP_UINT32("num-regs", E200LabI2CState, num_regs, 256),
    DEFINE_PROP_UINT32("stretch-ns", E200LabI2CState, stretch_ns, 0),
    DEFINE_PROP_UINT32("available-ns", E200LabI2CState, available_ns, 0),
    DEFINE_PROP_STRING("events", E200LabI2CState, events_spec),
    DEFINE_PROP_BOOL("pull-up", E200LabI2CState, pull_up, true),
};

static void i2c_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "e200 lab I2C target on board nets (e200 fork)";
    dc->realize = i2c_realize;
    dc->vmsd = &i2c_vmstate;
    rc->phases.hold = i2c_reset_hold;
    device_class_set_props(dc, i2c_properties);
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
}

static const TypeInfo i2c_info = {
    .name          = TYPE_E200_LAB_I2C,
    .parent        = TYPE_DEVICE,
    .instance_size = sizeof(E200LabI2CState),
    .instance_init = i2c_init,
    .class_init    = i2c_class_init,
};

static void i2c_register_types(void)
{
    type_register_static(&i2c_info);
}

type_init(i2c_register_types)
