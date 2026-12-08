/*
 * e200 board nets: what an MCU's pads are wired to on a development board
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * The board gives this device a description generated from its netlist
 * (plans/devkit-*-nets.tsv, transcribed from the schematic): the nets,
 * which pad and which connector pins are on each, the LEDs, buttons,
 * potentiometers, transceivers and UART bridges on them, the jumpers and
 * the links (jumper positions, level translators) that join nets. The
 * links that conduct with the jumpers as they are join nets into nodes,
 * and each node is resolved from what is on it:
 *
 *   class 0  a rail, a fault that sticks or shorts the net
 *   class 1  a pad's push-pull or peripheral driver, a pressed button, a
 *            transceiver or UART bridge receiver output, the harness
 *   class 2  a potentiometer wiper
 *   class 3  pull resistors: the pad's internal pull, the board's
 *
 * The lowest class present decides. Sources of that class that disagree
 * make the node CONFLICT; class 0 and class 1 sources that disagree are
 * reported as contention. A node with no source FLOATs. A pad is told the
 * level of its node, or that the level is undefined (FLOAT, CONFLICT,
 * PERIPH, BETWEEN: a voltage between VIL and VIH), so the SIUL2 decides
 * what the firmware reads.
 *
 * Simplifications, which the documentation lists: drivers are ideal
 * within their class (no output impedance, no voltage drop); an analog
 * voltage reads as 0 below 35% and as 1 above 65% of the I/O supply, the
 * MPC57xx data sheet thresholds not being among the reference documents;
 * an LED is a load that lights while its node is driven to the active
 * level and adds no level of its own (its leakage through the series
 * resistor is not modelled); level translators conduct both ways with no
 * delay, and their output drive and 5 V option are not modelled; a module
 * that owns a pad (DRIVE_PERIPH) has no modelled level unless it gives
 * the board the level of that output (e200_board_set_periph_output).
 *
 * Module outputs: a module that models its pins (the DSPI) registers each
 * output by the names of the chip's pin table, "DSPI2" and "SCK", and
 * sets its level. A pad whose MSCR hands its output buffer to a module
 * (DRIVE_PERIPH) carries that level, as a class 1 driver, only while the
 * MSCR routes that very output; a pad routed to an output the module
 * does not model stays PERIPH. So the firmware's pin multiplexing alone
 * decides whether a module's signal reaches a net.
 *
 * Part drivers: lab devices that are not in the netlist (an I2C target,
 * an SPI peripheral, their pull-up resistors) put class 1 or class 3
 * sources on nets through drivers of their own, so that they and the
 * harness never overwrite each other.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/gpio/mpc57xx_siul2.h"
#include "hw/misc/e200_board.h"
#include "migration/vmstate.h"
#include "trace.h"

enum {
    CLASS_IDEAL,
    CLASS_STRONG,
    CLASS_MEDIUM,
    CLASS_WEAK,
    CLASS_NONE,
};

/* A source on a node: a digital level, an analog voltage or a peripheral */
typedef struct Source {
    int cls;
    bool periph;
    bool analog;
    int value;
    int64_t uv;
} Source;

static const char * const value_names[] = {
    [E200_BOARD_LOW] = "low",
    [E200_BOARD_HIGH] = "high",
    [E200_BOARD_FLOAT] = "float",
    [E200_BOARD_CONFLICT] = "conflict",
    [E200_BOARD_PERIPH] = "periph",
    [E200_BOARD_BETWEEN] = "between",
};

static const char * const cause_names[] = {
    [E200_BOARD_CAUSE_RESET] = "reset",
    [E200_BOARD_CAUSE_PAD] = "mcu",
    [E200_BOARD_CAUSE_EXTERNAL] = "harness",
    [E200_BOARD_CAUSE_PART] = "part",
    [E200_BOARD_CAUSE_FAULT] = "fault",
    [E200_BOARD_CAUSE_CONFIG] = "config",
};

static const char * const fault_names[] = {
    [E200_BOARD_FAULT_NONE] = "none",
    [E200_BOARD_FAULT_STUCK_LOW] = "stuck_low",
    [E200_BOARD_FAULT_STUCK_HIGH] = "stuck_high",
    [E200_BOARD_FAULT_SHORT_GND] = "short_gnd",
    [E200_BOARD_FAULT_SHORT_SUPPLY] = "short_supply",
    [E200_BOARD_FAULT_OPEN] = "open",
    [E200_BOARD_FAULT_CONTENTION] = "contention",
};

const char *e200_board_value_name(E200BoardValue v)
{
    return value_names[v];
}

const char *e200_board_cause_name(E200BoardCause c)
{
    return cause_names[c];
}

const char *e200_board_fault_name(E200BoardFault f)
{
    return fault_names[f];
}

bool e200_board_parse_fault(const char *name, E200BoardFault *f)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(fault_names); i++) {
        if (!strcmp(name, fault_names[i])) {
            *f = i;
            return true;
        }
    }
    return false;
}

static int num_nets(E200BoardState *s)
{
    return s->desc->num_nets;
}

E200BoardFault e200_board_fault(E200BoardState *s, int net)
{
    return s->fault[net];
}

int e200_board_pad_net(E200BoardState *s, int pad)
{
    int i;

    for (i = 0; i < num_nets(s); i++) {
        if (s->desc->nets[i].pad == pad) {
            return i;
        }
    }
    return -1;
}

static int find_pad_net(E200BoardState *s, const char *name)
{
    int i;

    for (i = 0; i < num_nets(s); i++) {
        int pad = s->desc->nets[i].pad;

        if (pad >= 0 && !strcmp(e200_board_pad_name(s, pad), name)) {
            return i;
        }
    }
    return -1;
}

int e200_board_find_signal(E200BoardState *s, const char *name)
{
    int conn;

    if (g_str_has_prefix(name, "net:")) {
        return e200_board_find_net(s, name + 4);
    }
    if (g_str_has_prefix(name, "pad:")) {
        return find_pad_net(s, name + 4);
    }
    if (g_str_has_prefix(name, "conn:")) {
        conn = e200_board_find_conn(s, name + 5);
        return conn < 0 ? -1 : s->desc->conns[conn].net;
    }
    conn = e200_board_find_conn(s, name);
    if (conn >= 0) {
        return s->desc->conns[conn].net;
    }
    if (e200_board_find_net(s, name) >= 0) {
        return e200_board_find_net(s, name);
    }
    return find_pad_net(s, name);
}

E200BoardState *e200_board_get(void)
{
    return E200_BOARD(object_resolve_path_type("", TYPE_E200_BOARD, NULL));
}

int e200_board_find_net(E200BoardState *s, const char *name)
{
    int i;

    for (i = 0; i < num_nets(s); i++) {
        if (!strcmp(s->desc->nets[i].name, name)) {
            return i;
        }
    }
    return -1;
}

int e200_board_find_conn(E200BoardState *s, const char *name)
{
    int i;

    for (i = 0; i < s->desc->num_conns; i++) {
        if (!strcmp(s->desc->conns[i].name, name)) {
            return i;
        }
    }
    return -1;
}

const char *e200_board_net_name(E200BoardState *s, int net)
{
    return s->desc->nets[net].name;
}

char *e200_board_net_conns(E200BoardState *s, int net)
{
    GString *out = g_string_new(NULL);
    int i;

    for (i = 0; i < s->desc->num_conns; i++) {
        if (s->desc->conns[i].net == net) {
            if (out->len) {
                g_string_append_c(out, ' ');
            }
            g_string_append(out, s->desc->conns[i].name);
        }
    }
    return g_string_free(out, false);
}

const char *e200_board_pad_name(E200BoardState *s, int pad)
{
    return s->pad_ops.name ? s->pad_ops.name(s->pad_ops.opaque, pad) : "";
}

uint16_t e200_board_pad_lqfp(E200BoardState *s, int pad)
{
    return s->pad_ops.lqfp ? s->pad_ops.lqfp(s->pad_ops.opaque, pad) : 0;
}

const char *e200_board_pad_ball(E200BoardState *s, int pad)
{
    const char *ball;

    if (!s->pad_ops.ball) {
        return NULL;
    }
    ball = s->pad_ops.ball(s->pad_ops.opaque, pad);
    if (!ball || !ball[0] || !strcmp(ball, "-")) {
        return NULL;
    }
    return ball;
}

char *e200_board_pad_function(E200BoardState *s, int pad)
{
    char buf[64] = "";

    if (s->pad_ops.function) {
        s->pad_ops.function(s->pad_ops.opaque, pad, buf, sizeof(buf));
    }
    return g_strdup(buf);
}

int e200_board_pad_line(E200BoardState *s, int pad)
{
    int i, line = 0;

    for (i = 0; i < num_nets(s); i++) {
        if (s->desc->nets[i].pad == pad) {
            return line;
        }
        line += s->desc->nets[i].pad >= 0;
    }
    return -1;
}

static int line_net(E200BoardState *s, int line)
{
    int i;

    for (i = 0; i < num_nets(s); i++) {
        if (s->desc->nets[i].pad >= 0 && line-- == 0) {
            return i;
        }
    }
    g_assert_not_reached();
}

/* The position @name names among the jumper's positions, or -1 */
static int jumper_position(const E200BoardJumper *j, const char *name)
{
    g_auto(GStrv) pos = g_strsplit(j->positions, "|", -1);
    int i;

    for (i = 0; pos[i]; i++) {
        if (!strcmp(pos[i], name)) {
            return i;
        }
    }
    return -1;
}

static const char *jumper_name_of(E200BoardState *s, int j)
{
    return s->desc->jumpers[j].name;
}

static bool link_conducts(E200BoardState *s, const E200BoardLink *l)
{
    const E200BoardJumper *j;

    if (l->jumper < 0) {
        return true;
    }
    j = &s->desc->jumpers[l->jumper];
    return s->jumper_pos[l->jumper] == jumper_position(j, l->on);
}

static int node_find(E200BoardState *s, int net)
{
    while (s->node[net] != net) {
        s->node[net] = s->node[s->node[net]];
        net = s->node[net];
    }
    return net;
}

static void compute_nodes(E200BoardState *s)
{
    int i;

    for (i = 0; i < num_nets(s); i++) {
        s->node[i] = i;
    }
    for (i = 0; i < s->desc->num_links; i++) {
        const E200BoardLink *l = &s->desc->links[i];

        if (link_conducts(s, l)) {
            int a = node_find(s, l->a), b = node_find(s, l->b);

            if (a != b) {
                s->node[MAX(a, b)] = MIN(a, b);
            }
        }
    }
    for (i = 0; i < num_nets(s); i++) {
        node_find(s, i);
    }
}

bool e200_board_joined(E200BoardState *s, int a, int b)
{
    return s->node[a] == s->node[b];
}

bool e200_board_rail_on(E200BoardState *s, int net)
{
    return s->rail_uv[net] >= 0;
}

static int digital(E200BoardState *s, int64_t uv)
{
    int64_t io = (int64_t)s->io_mv * 1000;

    if (uv <= io * 35 / 100) {
        return 0;
    }
    if (uv >= io * 65 / 100) {
        return 1;
    }
    return -1;
}

static void add_digital(GArray *src, int cls, int value)
{
    Source x = { .cls = cls, .value = value };

    g_array_append_val(src, x);
}

static void add_analog(E200BoardState *s, GArray *src, int cls, int64_t uv)
{
    Source x = { .cls = cls, .analog = true, .uv = uv,
                 .value = digital(s, uv) };

    g_array_append_val(src, x);
}

/* The registered module output that the MSCR of @pad routes, or -1 */
static int routed_output(E200BoardState *s, int pad)
{
    const char *module, *signal;
    int i;

    if (!s->pad_ops.periph ||
        !s->pad_ops.periph(s->pad_ops.opaque, pad, &module, &signal)) {
        return -1;
    }
    for (i = 0; i < s->periph_outputs->len; i++) {
        E200BoardPeriphOutput *o = &g_array_index(s->periph_outputs,
                                                  E200BoardPeriphOutput, i);

        if (!strcmp(o->module, module) && !strcmp(o->signal, signal)) {
            return i;
        }
    }
    return -1;
}

/* What the module that owns @pad puts on it: 0, 1 or E200_BOARD_PERIPH_* */
static int periph_level(E200BoardState *s, int pad)
{
    int out = routed_output(s, pad);

    if (out < 0) {
        return E200_BOARD_PERIPH_UNKNOWN;
    }
    return g_array_index(s->periph_outputs, E200BoardPeriphOutput,
                         out).level;
}

/* Everything on the nets of node @root */
static void collect(E200BoardState *s, int root, GArray *src)
{
    const E200BoardDesc *d = s->desc;
    int64_t io = (int64_t)s->io_mv * 1000;
    int i;

    for (i = 0; i < num_nets(s); i++) {
        uint8_t drive;

        if (s->node[i] != root) {
            continue;
        }
        if (d->nets[i].mv >= 0 && s->rail_uv[i] >= 0) {
            add_analog(s, src, CLASS_IDEAL, s->rail_uv[i]);
        }
        switch (s->fault[i]) {
        case E200_BOARD_FAULT_STUCK_LOW:
        case E200_BOARD_FAULT_SHORT_GND:
            add_analog(s, src, CLASS_IDEAL, 0);
            break;
        case E200_BOARD_FAULT_STUCK_HIGH:
        case E200_BOARD_FAULT_SHORT_SUPPLY:
            add_analog(s, src, CLASS_IDEAL, io);
            break;
        default:
            break;
        }
        if (d->nets[i].pad >= 0 && s->fault[i] != E200_BOARD_FAULT_OPEN) {
            drive = s->pad_drive[i];
            switch (drive & MPC57XX_SIUL2_DRIVE_MASK) {
            case MPC57XX_SIUL2_DRIVE_LOW:
                add_digital(src, CLASS_STRONG, 0);
                break;
            case MPC57XX_SIUL2_DRIVE_HIGH:
                add_digital(src, CLASS_STRONG, 1);
                break;
            case MPC57XX_SIUL2_DRIVE_PERIPH: {
                Source x = { .cls = CLASS_STRONG, .periph = true,
                             .value = -1 };
                int level = periph_level(s, d->nets[i].pad);

                if (level >= 0) {
                    add_digital(src, CLASS_STRONG, level);
                } else if (level == E200_BOARD_PERIPH_UNKNOWN) {
                    g_array_append_val(src, x);
                }
                break;
            }
            }
            if (drive & MPC57XX_SIUL2_PULL_UP) {
                add_digital(src, CLASS_WEAK, 1);
            } else if (drive & MPC57XX_SIUL2_PULL_DOWN) {
                add_digital(src, CLASS_WEAK, 0);
            }
        }
        switch (s->ext[i].kind) {
        case E200_BOARD_DRIVE_STRONG:
            add_digital(src, CLASS_STRONG, s->ext[i].value);
            break;
        case E200_BOARD_DRIVE_WEAK:
            add_digital(src, CLASS_WEAK, s->ext[i].value);
            break;
        case E200_BOARD_DRIVE_ANALOG:
            add_analog(s, src, CLASS_STRONG, s->ext[i].uv);
            break;
        default:
            break;
        }
    }
    for (i = 0; i < s->part_drives->len; i++) {
        E200BoardPartDrive *p = &g_array_index(s->part_drives,
                                               E200BoardPartDrive, i);

        if (s->node[p->net] != root) {
            continue;
        }
        switch (p->drive.kind) {
        case E200_BOARD_DRIVE_STRONG:
            add_digital(src, CLASS_STRONG, p->drive.value);
            break;
        case E200_BOARD_DRIVE_WEAK:
            add_digital(src, CLASS_WEAK, p->drive.value);
            break;
        case E200_BOARD_DRIVE_ANALOG:
            add_analog(s, src, CLASS_STRONG, p->drive.uv);
            break;
        default:
            break;
        }
    }
    for (i = 0; i < d->num_buttons; i++) {
        const E200BoardButton *b = &d->buttons[i];

        if (s->node[b->net] != root) {
            continue;
        }
        if (s->pressed[i]) {
            int64_t uv = MAX(s->rail_uv[b->supply], 0);

            add_analog(s, src, CLASS_STRONG, b->active_high ? uv : 0);
        }
        if (b->pull_ohm) {
            add_digital(src, CLASS_WEAK, b->pull_down ? 0 : 1);
        }
    }
    for (i = 0; i < d->num_pots; i++) {
        const E200BoardPot *p = &d->pots[i];

        if (s->node[p->net] == root && s->rail_uv[p->hi] >= 0) {
            add_analog(s, src, CLASS_MEDIUM,
                       s->rail_uv[p->hi] * s->pot_pos[i] / 4095);
        }
    }
    for (i = 0; i < d->num_xcvrs; i++) {
        const E200BoardXcvr *x = &d->xcvrs[i];

        /* A receiver output idles recessive while the part has power */
        if (s->node[x->net] == root && g_str_has_prefix(x->pin, "RX") &&
            s->rail_uv[x->needs] > 0 && s->xcvr_idle[i]) {
            add_digital(src, CLASS_STRONG, 1);
        }
    }
    for (i = 0; i < d->num_uarts; i++) {
        /* The bridge's transmitter idles at the mark level */
        if (s->node[d->uarts[i].net] == root && !d->uarts[i].to_host) {
            add_digital(src, CLASS_STRONG, 1);
        }
    }
}

static int64_t source_uv(E200BoardState *s, const Source *x)
{
    if (x->periph) {
        return -1;
    }
    return x->analog ? x->uv : x->value ? (int64_t)s->io_mv * 1000 : 0;
}

static void resolve_node(E200BoardState *s, int root, E200BoardValue *value,
                         int64_t *uv, bool *contention)
{
    g_autoptr(GArray) src = g_array_new(false, false, sizeof(Source));
    int best = CLASS_NONE, i, level = -2;
    bool periph = false, conflict = false;
    int64_t volts = -1;

    collect(s, root, src);
    for (i = 0; i < src->len; i++) {
        best = MIN(best, g_array_index(src, Source, i).cls);
    }
    *contention = false;
    if (best == CLASS_NONE) {
        *value = E200_BOARD_FLOAT;
        *uv = -1;
        return;
    }
    for (i = 0; i < src->len; i++) {
        Source *x = &g_array_index(src, Source, i);
        int64_t xv = source_uv(s, x);

        /* Class 0 and class 1 sources that fight are contention */
        if (x->cls <= CLASS_STRONG && best <= CLASS_STRONG &&
            x->cls != best && !x->periph) {
            Source *w = NULL;
            int j;

            for (j = 0; j < src->len && !w; j++) {
                if (g_array_index(src, Source, j).cls == best) {
                    w = &g_array_index(src, Source, j);
                }
            }
            if (w && !w->periph && w->value != x->value) {
                *contention = true;
            }
        }
        if (x->cls != best) {
            continue;
        }
        if (x->periph) {
            periph = true;
            continue;
        }
        if (level == -2) {
            level = x->value;
            volts = xv;
        } else if (level != x->value || (x->analog && volts != xv)) {
            conflict = true;
        }
    }
    if (periph && level != -2) {
        conflict = true;
    }
    if (conflict) {
        *value = E200_BOARD_CONFLICT;
        *uv = -1;
        *contention = *contention || best <= CLASS_STRONG;
    } else if (periph) {
        *value = E200_BOARD_PERIPH;
        *uv = -1;
    } else if (level < 0) {
        /* A voltage between VIL and VIH: no level, but a voltage */
        *value = E200_BOARD_BETWEEN;
        *uv = volts;
    } else {
        *value = level ? E200_BOARD_HIGH : E200_BOARD_LOW;
        *uv = volts;
    }
}

static void notify(E200BoardState *s, int net, int pad, uint8_t drive)
{
    E200BoardEvent ev = {
        .net = net,
        .value = s->value[net],
        .uv = s->uv[net],
        .cause = s->cause,
        .pad = pad,
        .pad_drive = drive,
        .contention = s->contention[net],
    };
    int i;

    trace_e200_board_net(s->desc->nets[net].name,
                         value_names[s->value[net]], s->uv[net],
                         cause_names[s->cause]);
    for (i = 0; i < s->num_observers; i++) {
        s->observer[i](s->observer_opaque[i], &ev);
    }
}

static gint cmp_int(gconstpointer a, gconstpointer b)
{
    return *(const int *)a - *(const int *)b;
}

static void update_analog(E200BoardState *s)
{
    int i;

    for (i = 0; i < s->analog_sinks->len; i++) {
        E200BoardAnalogSink *a = &g_array_index(s->analog_sinks,
                                                E200BoardAnalogSink, i);
        int64_t uv = s->uv[a->net], ref = s->rail_uv[a->vref];
        uint64_t max = (1ull << a->bits) - 1, code = 0;

        if (uv > 0 && ref > 0) {
            code = MIN((uint64_t)uv * (max + 1) / ref, max);
        }
        object_property_set_uint(a->obj, a->prop, code, &error_abort);
    }
}

/*
 * Resolve every node and tell the pads, the analog inputs and the
 * observers. A pad that hears a new level can change what it drives at
 * once; that asks for another pass instead of nesting.
 */
static void resolve(E200BoardState *s)
{
    const E200BoardDesc *d = s->desc;
    int i, net, line;

    if (s->resolving) {
        s->resolve_again = true;
        return;
    }
    s->resolving = true;
    do {
        g_autoptr(GArray) changed = g_array_new(false, false, sizeof(int));

        s->resolve_again = false;
        for (net = 0; net < num_nets(s); net++) {
            E200BoardValue v;
            int64_t uv;
            bool cont;

            if (s->node[net] != net) {
                continue;
            }
            resolve_node(s, net, &v, &uv, &cont);
            for (i = net; i < num_nets(s); i++) {
                if (s->node[i] != net) {
                    continue;
                }
                if (s->value[i] != v || s->uv[i] != uv ||
                    s->contention[i] != cont) {
                    s->value[i] = v;
                    s->uv[i] = uv;
                    s->contention[i] = cont;
                    g_array_append_val(changed, i);
                }
            }
        }
        for (i = 0; i < d->num_leds; i++) {
            const E200BoardLed *l = &d->leds[i];
            bool lit = s->rail_uv[l->supply] > 0 &&
                s->value[l->net] == (l->active_low ? E200_BOARD_LOW :
                                     E200_BOARD_HIGH);

            /* A LED can change with its supply alone */
            if (lit != s->led_lit[i]) {
                int led_net = l->net;

                s->led_lit[i] = lit;
                g_array_append_val(changed, led_net);
            }
        }
        update_analog(s);
        g_array_sort(changed, cmp_int);
        for (i = 0; i < changed->len; i++) {
            net = g_array_index(changed, int, i);
            if (i && net == g_array_index(changed, int, i - 1)) {
                continue;
            }
            notify(s, net, d->nets[net].pad >= 0 ? d->nets[net].pad :
                   s->cause_pad,
                   d->nets[net].pad >= 0 ? s->pad_drive[net] : 0);
        }
        line = 0;
        for (net = 0; net < num_nets(s); net++) {
            int level;

            if (d->nets[net].pad < 0) {
                continue;
            }
            if (s->fault[net] == E200_BOARD_FAULT_OPEN) {
                /* The pad hears nothing but its own pull */
                level = -1;
            } else if (s->value[net] == E200_BOARD_LOW ||
                       s->value[net] == E200_BOARD_HIGH) {
                level = s->value[net] == E200_BOARD_HIGH;
            } else {
                level = MPC57XX_SIUL2_LEVEL_UNDEFINED;
            }
            /* The SIUL2 hears a level once, not at every pass */
            if (s->pad_in_level[line] != level) {
                s->pad_in_level[line] = level;
                qemu_set_irq(s->pad_in[line], level);
            }
            line++;
        }
    } while (s->resolve_again);
    s->resolving = false;
}

static void with_cause(E200BoardState *s, E200BoardCause cause, int pad)
{
    s->cause = cause;
    s->cause_pad = pad;
    resolve(s);
}

static void board_pad_drive(void *opaque, int line, int drive)
{
    E200BoardState *s = opaque;
    int net = line_net(s, line);

    if (s->pad_drive[net] != drive) {
        s->pad_drive[net] = drive;
        with_cause(s, E200_BOARD_CAUSE_PAD, s->desc->nets[net].pad);
    }
}

void e200_board_set_rail(E200BoardState *s, int net, int64_t uv)
{
    assert(s->desc->nets[net].mv >= 0);
    s->rail_uv[net] = uv;
    if (qdev_is_realized(DEVICE(s))) {
        with_cause(s, E200_BOARD_CAUSE_CONFIG, -1);
    }
}

bool e200_board_set_jumper(E200BoardState *s, const char *name,
                           const char *position, Error **errp)
{
    int i, pos;

    for (i = 0; i < s->desc->num_jumpers; i++) {
        const E200BoardJumper *j = &s->desc->jumpers[i];

        if (strcmp(j->name, name)) {
            continue;
        }
        pos = jumper_position(j, position);
        if (pos < 0) {
            error_setg(errp, "%s Rev. %s: jumper %s has the positions %s, "
                       "not %s", s->desc->board, s->desc->rev, name,
                       j->positions, position);
            return false;
        }
        s->jumper_pos[i] = pos;
        if (qdev_is_realized(DEVICE(s))) {
            compute_nodes(s);
            with_cause(s, E200_BOARD_CAUSE_CONFIG, -1);
        }
        return true;
    }
    error_setg(errp, "%s Rev. %s has no jumper %s", s->desc->board,
               s->desc->rev, name);
    return false;
}

const char *e200_board_jumper(E200BoardState *s, const char *name)
{
    int i;

    for (i = 0; i < s->desc->num_jumpers; i++) {
        if (!strcmp(jumper_name_of(s, i), name)) {
            g_auto(GStrv) pos = g_strsplit(s->desc->jumpers[i].positions,
                                           "|", -1);
            static char buf[32];

            g_strlcpy(buf, pos[s->jumper_pos[i]], sizeof(buf));
            return buf;
        }
    }
    return NULL;
}

void e200_board_press(E200BoardState *s, int button, bool pressed)
{
    s->pressed[button] = pressed;
    with_cause(s, E200_BOARD_CAUSE_PART, -1);
}

void e200_board_set_pot(E200BoardState *s, int pot, uint32_t pos)
{
    s->pot_pos[pot] = MIN(pos, 4095);
    with_cause(s, E200_BOARD_CAUSE_PART, -1);
}

void e200_board_drive(E200BoardState *s, int net, const E200BoardDrive *d)
{
    s->ext[net] = *d;
    with_cause(s, E200_BOARD_CAUSE_EXTERNAL, -1);
}

void e200_board_set_fault(E200BoardState *s, int net, E200BoardFault f)
{
    s->fault[net] = f;
    if (f == E200_BOARD_FAULT_CONTENTION) {
        /* An outside driver fighting the level the net has now */
        s->ext[net] = (E200BoardDrive) {
            .kind = E200_BOARD_DRIVE_STRONG,
            .value = s->value[net] != E200_BOARD_HIGH,
        };
    }
    with_cause(s, E200_BOARD_CAUSE_FAULT, -1);
}

void e200_board_set_xcvr_idle(E200BoardState *s, int xcvr, bool idle)
{
    s->xcvr_idle[xcvr] = idle;
    with_cause(s, E200_BOARD_CAUSE_CONFIG, -1);
}

int e200_board_add_periph_output(E200BoardState *s, const char *module,
                                 const char *signal)
{
    E200BoardPeriphOutput o = {
        .module = g_strdup(module),
        .signal = g_strdup(signal),
        .level = E200_BOARD_PERIPH_UNKNOWN,
    };
    int i;

    for (i = 0; i < s->periph_outputs->len; i++) {
        E200BoardPeriphOutput *x = &g_array_index(s->periph_outputs,
                                                  E200BoardPeriphOutput, i);

        if (!strcmp(x->module, module) && !strcmp(x->signal, signal)) {
            g_free(o.module);
            g_free(o.signal);
            return i;
        }
    }
    g_array_append_val(s->periph_outputs, o);
    return s->periph_outputs->len - 1;
}

void e200_board_set_periph_output(E200BoardState *s, int out, int level)
{
    E200BoardPeriphOutput *o = &g_array_index(s->periph_outputs,
                                              E200BoardPeriphOutput, out);

    if (o->level != level) {
        o->level = level;
        with_cause(s, E200_BOARD_CAUSE_PAD, -1);
    }
}

int e200_board_periph_net(E200BoardState *s, int out)
{
    int net;

    for (net = 0; net < num_nets(s); net++) {
        int pad = s->desc->nets[net].pad;

        if (pad >= 0 && s->fault[net] != E200_BOARD_FAULT_OPEN &&
            (s->pad_drive[net] & MPC57XX_SIUL2_DRIVE_MASK) ==
            MPC57XX_SIUL2_DRIVE_PERIPH && routed_output(s, pad) == out) {
            return net;
        }
    }
    return -1;
}

int e200_board_add_part_drive(E200BoardState *s, int net, const char *owner)
{
    E200BoardPartDrive p = { .net = net, .owner = g_strdup(owner) };

    assert(net >= 0 && net < num_nets(s));
    g_array_append_val(s->part_drives, p);
    return s->part_drives->len - 1;
}

void e200_board_part_drive(E200BoardState *s, int drv,
                           const E200BoardDrive *d)
{
    E200BoardPartDrive *p = &g_array_index(s->part_drives,
                                           E200BoardPartDrive, drv);

    if (p->drive.kind == d->kind && p->drive.value == d->value &&
        p->drive.uv == d->uv) {
        return;
    }
    p->drive = *d;
    with_cause(s, E200_BOARD_CAUSE_PART, -1);
}

E200BoardValue e200_board_value(E200BoardState *s, int net)
{
    return s->value[net];
}

int64_t e200_board_uv(E200BoardState *s, int net)
{
    return s->uv[net];
}

bool e200_board_contention(E200BoardState *s, int net)
{
    return s->contention[net];
}

bool e200_board_led(E200BoardState *s, int led)
{
    return s->led_lit[led];
}

void e200_board_add_analog_sink(E200BoardState *s, int net, Object *obj,
                                const char *prop, unsigned bits, int vref)
{
    E200BoardAnalogSink a = {
        .net = net, .obj = obj, .prop = g_strdup(prop), .bits = bits,
        .vref = vref,
    };

    g_array_append_val(s->analog_sinks, a);
}

void e200_board_add_observer(E200BoardState *s, E200BoardObserver *cb,
                             void *opaque)
{
    assert(s->num_observers < E200_BOARD_MAX_OBSERVERS);
    s->observer[s->num_observers] = cb;
    s->observer_opaque[s->num_observers++] = opaque;
}

void e200_board_set_desc(E200BoardState *s, const E200BoardDesc *desc,
                         const E200BoardPadOps *ops)
{
    int i, n, pads = 0;

    assert(!s->desc);
    s->desc = desc;
    s->pad_ops = *ops;
    n = desc->num_nets;
    s->jumper_pos = g_new0(int, MAX(desc->num_jumpers, 1));
    s->node = g_new0(int, n);
    s->rail_uv = g_new(int64_t, n);
    s->pad_drive = g_new0(uint8_t, n);
    s->ext = g_new0(E200BoardDrive, n);
    s->fault = g_new0(E200BoardFault, n);
    s->pressed = g_new0(bool, MAX(desc->num_buttons, 1));
    s->pot_pos = g_new0(uint32_t, MAX(desc->num_pots, 1));
    s->xcvr_idle = g_new0(bool, MAX(desc->num_xcvrs, 1));
    s->value = g_new(E200BoardValue, n);
    s->uv = g_new(int64_t, n);
    s->contention = g_new0(bool, n);
    s->led_lit = g_new0(bool, MAX(desc->num_leds, 1));
    for (i = 0; i < n; i++) {
        /* A rail of 0 mV other than ground is a supply nothing feeds */
        s->rail_uv[i] = desc->nets[i].mv > 0 ? desc->nets[i].mv * 1000 :
            !strcmp(desc->nets[i].name, "GND") ? 0 : -1;
        s->value[i] = E200_BOARD_FLOAT;
        s->uv[i] = -1;
        pads += desc->nets[i].pad >= 0;
    }
    for (i = 0; i < desc->num_jumpers; i++) {
        s->jumper_pos[i] = jumper_position(&desc->jumpers[i],
                                           desc->jumpers[i].dflt);
        assert(s->jumper_pos[i] >= 0);
    }
    for (i = 0; i < desc->num_xcvrs; i++) {
        s->xcvr_idle[i] = true;
    }
    s->pad_in = g_new0(qemu_irq, MAX(pads, 1));
    s->pad_in_level = g_new(int, MAX(pads, 1));
    for (i = 0; i < pads; i++) {
        s->pad_in_level[i] = INT_MIN;
    }
    qdev_init_gpio_in_named(DEVICE(s), board_pad_drive, E200_BOARD_PAD_DRIVE,
                            pads);
    qdev_init_gpio_out_named(DEVICE(s), s->pad_in, E200_BOARD_PAD_LEVEL,
                             pads);
}

static const char *siul2_pad_name(void *opaque, int pad)
{
    MPC57xxPadInfo info;

    mpc57xx_siul2_pad_info(opaque, pad, &info);
    return info.pad ? info.pad->name : "?";
}

static bool siul2_pad_periph(void *opaque, int pad, const char **module,
                             const char **signal)
{
    MPC57xxPadInfo info;

    mpc57xx_siul2_pad_info(opaque, pad, &info);
    if (!info.function || (info.drive & MPC57XX_SIUL2_NULL_STATE) ||
        (info.drive & MPC57XX_SIUL2_DRIVE_MASK) !=
        MPC57XX_SIUL2_DRIVE_PERIPH) {
        return false;
    }
    *module = info.function->module;
    *signal = info.function->signal;
    return true;
}

static void siul2_pad_function(void *opaque, int pad, char *buf, size_t len)
{
    MPC57xxPadInfo info;

    mpc57xx_siul2_pad_info(opaque, pad, &info);
    if (info.drive & MPC57XX_SIUL2_NULL_STATE) {
        snprintf(buf, len, "reserved SSS %u (null state)",
                 info.mscr & 0xf);
    } else if (info.function) {
        snprintf(buf, len, "%s (%s)", info.function->signal,
                 info.function->module);
    } else if (info.pad && info.pad->input_only) {
        snprintf(buf, len, "GPI (input only)");
    } else {
        snprintf(buf, len, "reserved");
    }
}

static uint16_t siul2_pad_lqfp(void *opaque, int pad)
{
    MPC57xxPadInfo info;

    mpc57xx_siul2_pad_info(opaque, pad, &info);
    return info.pad ? info.pad->lqfp : 0;
}

static const char *siul2_pad_ball(void *opaque, int pad)
{
    MPC57xxPadInfo info;

    mpc57xx_siul2_pad_info(opaque, pad, &info);
    return info.pad ? info.pad->ball : NULL;
}

void e200_board_init_siul2(E200BoardState *s, const E200BoardDesc *desc,
                           MPC57xxSIUL2State *siul2)
{
    E200BoardPadOps ops = {
        .name = siul2_pad_name,
        .function = siul2_pad_function,
        .lqfp = siul2_pad_lqfp,
        .ball = siul2_pad_ball,
        .periph = siul2_pad_periph,
        .opaque = siul2,
    };

    e200_board_set_desc(s, desc, &ops);
}

void e200_board_wire_siul2(E200BoardState *s, MPC57xxSIUL2State *siul2)
{
    DeviceState *board = DEVICE(s), *chip = DEVICE(siul2);
    int net, line = 0;

    for (net = 0; net < num_nets(s); net++) {
        int pad = s->desc->nets[net].pad;

        if (pad < 0) {
            continue;
        }
        qdev_connect_gpio_out_named(chip, MPC57XX_SIUL2_PAD_DRIVE, pad,
                                    qdev_get_gpio_in_named(board,
                                        E200_BOARD_PAD_DRIVE, line));
        qdev_connect_gpio_out_named(board, E200_BOARD_PAD_LEVEL, line,
                                    qdev_get_gpio_in_named(chip,
                                        MPC57XX_SIUL2_PAD_IN, pad));
        s->pad_drive[net] = siul2->drive[pad];
        line++;
    }
    /* The chip's modules find the board that their pads are on here */
    object_property_add_const_link(OBJECT(siul2), "e200-board", OBJECT(s));
    with_cause(s, E200_BOARD_CAUSE_CONFIG, -1);
}

int e200_board_find_led(E200BoardState *s, const char *name)
{
    int i;

    for (i = 0; i < s->desc->num_leds; i++) {
        if (!strcmp(s->desc->leds[i].name, name)) {
            return i;
        }
    }
    return -1;
}

int e200_board_find_button(E200BoardState *s, const char *name)
{
    int i;

    for (i = 0; i < s->desc->num_buttons; i++) {
        if (!strcmp(s->desc->buttons[i].name, name)) {
            return i;
        }
    }
    return -1;
}

static void board_realize(DeviceState *dev, Error **errp)
{
    E200BoardState *s = E200_BOARD(dev);
    g_auto(GStrv) items = NULL;
    int i;

    if (!s->desc) {
        error_setg(errp, "e200-board: the board gives no description");
        return;
    }
    if (s->jumper_config && *s->jumper_config) {
        items = g_strsplit(s->jumper_config, ",", -1);
        for (i = 0; items[i]; i++) {
            g_auto(GStrv) kv = g_strsplit(items[i], "=", 2);

            if (!kv[0] || !kv[1]) {
                error_setg(errp, "jumpers: \"%s\" is not JUMPER=POSITION",
                           items[i]);
                return;
            }
            if (!e200_board_set_jumper(s, kv[0], kv[1], errp)) {
                return;
            }
        }
    }
    compute_nodes(s);
}

static void board_reset_hold(Object *obj, ResetType type)
{
    E200BoardState *s = E200_BOARD(obj);

    /* The board's wiring and what is outside it are not reset */
    if (s->desc) {
        with_cause(s, E200_BOARD_CAUSE_RESET, -1);
    }
}

static void board_init(Object *obj)
{
    E200BoardState *s = E200_BOARD(obj);

    s->analog_sinks = g_array_new(false, true, sizeof(E200BoardAnalogSink));
    s->periph_outputs = g_array_new(false, true,
                                    sizeof(E200BoardPeriphOutput));
    s->part_drives = g_array_new(false, true, sizeof(E200BoardPartDrive));
}

static const VMStateDescription board_vmstate = {
    .name = TYPE_E200_BOARD,
    .unmigratable = 1,
};

static const Property board_properties[] = {
    DEFINE_PROP_STRING("jumpers", E200BoardState, jumper_config),
    DEFINE_PROP_UINT32("io-mv", E200BoardState, io_mv, 3300),
};

static void board_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "e200 development board nets (e200 fork)";
    dc->realize = board_realize;
    dc->vmsd = &board_vmstate;
    /* The board builds it: it has to be given the netlist */
    dc->user_creatable = false;
    rc->phases.hold = board_reset_hold;
    device_class_set_props(dc, board_properties);
}

static const TypeInfo board_info = {
    .name          = TYPE_E200_BOARD,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(E200BoardState),
    .instance_init = board_init,
    .class_init    = board_class_init,
};

static void board_register_types(void)
{
    type_register_static(&board_info);
}

type_init(board_register_types)
