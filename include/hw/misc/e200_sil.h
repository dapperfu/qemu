/*
 * e200 software-in-the-loop I/O bridge
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_E200_SIL_H
#define HW_MISC_E200_SIL_H

#include "chardev/char-fe.h"
#include "hw/core/sysbus.h"
#include "qemu/queue.h"
#include "qemu/timer.h"
#include "qom/object.h"

#define TYPE_E200_SIL "e200-sil-bridge"
OBJECT_DECLARE_SIMPLE_TYPE(E200SILState, E200_SIL)

/* The version of the protocol, the "v" of every message */
#define E200_SIL_VERSION        1

/*
 * GPIO lines, one for each pin in the order of e200_sil_add_pin():
 * "pin-in" takes the level of the pin from the pin controller, and the
 * unnamed output passes it on to whatever the board has on the pin.
 */
#define E200_SIL_PIN_IN         "pin-in"

typedef struct E200SILPin {
    char *name;
    char *net;
    qemu_irq drive;
    qemu_irq out;
    bool level;
    /* What the client asked for: 0, 1 or -1 while it leaves the pin alone */
    int8_t driven;
} E200SILPin;

typedef struct E200SILAnalog {
    char *name;
    char *net;
    Object *obj;
    char *prop;
    unsigned bits;
    unsigned vref_mv;
} E200SILAnalog;

typedef struct E200SILDeferred E200SILDeferred;

struct E200SILState {
    SysBusDevice parent_obj;

    CharFrontend chr;
    char *machine;

    GArray *pins;
    GArray *analogs;

    bool connected;
    char *session;
    GString *line;
    bool overflow;
    int64_t last_seq;
    uint64_t out_seq;
    uint32_t rejected;

    /* Requests with a time_ns still to come, by time and then by seq */
    QTAILQ_HEAD(, E200SILDeferred) deferred;
    QEMUTimer deferred_timer;

    /* advance_time and run_until */
    bool deterministic;
    bool run_pending;
    int64_t run_seq;
    int64_t run_target;
    QEMUTimer run_timer;
    VMChangeStateEntry *vmstate;
};

/*
 * Both are called before the bridge is realized. @drive is the line that
 * puts a level on the pin (a negative level lets go of it) and @level is
 * the level the pin has now. @net names what the board has there, or is
 * NULL. The return value is the number of the pin's GPIO lines.
 */
int e200_sil_add_pin(E200SILState *s, const char *name, const char *net,
                     qemu_irq drive, bool level);

/*
 * An analog input: the uint property @prop of @obj takes the conversion
 * result, @bits wide, that @vref_mv millivolts would give.
 */
void e200_sil_add_analog(E200SILState *s, const char *name, const char *net,
                         Object *obj, const char *prop, unsigned bits,
                         unsigned vref_mv);

#endif
