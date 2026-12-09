/*
 * e200 software-in-the-loop harness interface, protocol version 2
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * A test harness outside QEMU (a plant model, a test runner) talks to this
 * device over a chardev, usually a Unix socket. It plays what is plugged
 * into the board: it drives and samples the board's nets at the connector
 * boundary, presses the buttons, turns the potentiometer, injects faults,
 * and steps virtual time in lock with the machine. It never touches guest
 * memory or the chip's registers: what it drives reaches the firmware
 * through the board nets (hw/misc/e200_board.c) and the SIUL2, so the pin
 * muxing and the pad configuration decide what the firmware sees.
 *
 * docs/system/ppc/e200-sil.rst is the reference for the protocol. In
 * short: one message per frame, JSON Lines by default (the codec is
 * behind E200SILCodec), each with "v", "type", "seq" and, from QEMU, the
 * virtual time "t" in nanoseconds of QEMU_CLOCK_VIRTUAL. The harness
 * sends HELLO, RESET, DRIVE, SAMPLE, FAULT, WAVE, CANCEL, CONTINUE; QEMU
 * answers with READY, RESET_DONE, SAMPLE_RESULT, ACK or ERROR and
 * reports OBSERVE, EDGE_BATCH, SYNC and DIAG.
 *
 * In lockstep mode the machine stops at each boundary, reports what
 * changed and a SYNC, and runs to the next boundary only when the harness
 * says CONTINUE, so with -icount a run is the same every time. In strict
 * mode the machine does not start before the harness has said HELLO with
 * the right netlist hash and its first CONTINUE, and it stops when the
 * harness goes away: no run goes on with values nobody put on the pins.
 *
 * A connected harness blocks migration and snapshots: its session is a
 * live connection. Without one, the little the bridge keeps across
 * sessions is in its VMState (see sil_vmstate).
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qemu/uuid.h"
#include "qapi/error.h"
#include <math.h>
#include "qobject/qbool.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qlist.h"
#include "qobject/qnum.h"
#include "qobject/qnull.h"
#include "qobject/qstring.h"
#include "exec/icount.h"
#include "hw/core/cpu.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/qdev-properties-system.h"
#include "hw/gpio/mpc57xx_siul2.h"
#include "hw/misc/e200_sil.h"
#include "migration/blocker.h"
#include "migration/vmstate.h"
#include "system/cpus.h"
#include "system/runstate.h"
#include "system/system.h"

typedef enum {
    SIG_CONN,
    SIG_NET,
    SIG_PAD,
    SIG_BUTTON,
    SIG_POT,
    SIG_LED,
} SigKind;

typedef struct Signal {
    SigKind kind;
    int index;
    int net;
} Signal;

typedef enum {
    DEFER_DRIVE,
    DEFER_FAULT,
    DEFER_SAMPLE,
} DeferKind;

struct E200SILDeferred {
    QTAILQ_ENTRY(E200SILDeferred) next;
    int64_t t;
    int64_t seq;
    DeferKind kind;
    QDict *req;
};

static const char * const sil_features[] = {
    "drive", "sample", "fault", "reset", "lockstep", "free", "edge_batch",
    "diag", "wave", "on_disconnect", "pads", "cancel", "batch_split",
    "reset_generation", "vmstate",
};

static const char * const sil_defer_names[] = {
    [DEFER_DRIVE] = "DRIVE",
    [DEFER_FAULT] = "FAULT",
    [DEFER_SAMPLE] = "SAMPLE",
};

static const char * const sil_wave_names[] = {
    [E200_SIL_WAVE_SQUARE] = "square",
    [E200_SIL_WAVE_SINE] = "sine",
    [E200_SIL_WAVE_TRIANGLE] = "triangle",
    [E200_SIL_WAVE_SAWTOOTH] = "sawtooth",
    [E200_SIL_WAVE_RAMP] = "ramp",
};

static void sil_frame(E200SILState *s, QDict *req, const char *error);

static int64_t sil_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* JSON Lines: one object on a line, at most E200_SIL_MAX_LINE bytes */
static void json_lines_receive(E200SILState *s, const uint8_t *buf, int size,
                               void (*frame)(E200SILState *s, QDict *msg,
                                             const char *error))
{
    int i;

    for (i = 0; i < size; i++) {
        if (buf[i] != '\n') {
            if (s->line->len < E200_SIL_MAX_LINE - 1) {
                g_string_append_c(s->line, buf[i]);
            } else {
                s->overflow = true;
            }
            continue;
        }
        if (s->overflow) {
            frame(s, NULL, "line_too_long");
        } else if (!g_utf8_validate(s->line->str, s->line->len, NULL)) {
            /* Not UTF-8, or a NUL that would cut the frame short */
            frame(s, NULL, "bad_utf8");
        } else if (s->line->str[strspn(s->line->str, " \t\r")]) {
            QObject *obj = qobject_from_json(s->line->str, NULL);
            QDict *msg = qobject_to(QDict, obj);

            if (msg) {
                frame(s, msg, NULL);
            } else {
                frame(s, NULL, "bad_json");
            }
            qobject_unref(obj);
        }
        g_string_truncate(s->line, 0);
        s->overflow = false;
    }
}

static void json_lines_encode(QDict *msg, GString *out)
{
    GString *line = qobject_to_json(QOBJECT(msg));

    g_string_append_len(out, line->str, line->len);
    g_string_append_c(out, '\n');
    g_string_free(line, true);
}

const E200SILCodec e200_sil_json_lines = {
    .name = "json-lines",
    .receive = json_lines_receive,
    .encode = json_lines_encode,
};

static QDict *sil_msg(E200SILState *s, const char *type)
{
    QDict *msg = qdict_new();

    qdict_put_int(msg, "v", E200_SIL_VERSION);
    qdict_put_str(msg, "type", type);
    qdict_put_int(msg, "seq", s->out_seq++);
    qdict_put_int(msg, "t", sil_now());
    return msg;
}

/* An answer to request @seq, or to a frame that had no usable seq */
static QDict *sil_reply(E200SILState *s, const char *type, int64_t seq)
{
    QDict *msg = sil_msg(s, type);

    if (seq >= 0) {
        qdict_put_int(msg, "ref", seq);
    } else {
        qdict_put_null(msg, "ref");
    }
    return msg;
}

static void sil_send(E200SILState *s, QDict *msg)
{
    if (s->connected) {
        g_autoptr(GString) out = g_string_new(NULL);

        s->codec->encode(msg, out);
        /* A harness that reads slowly holds the machine up, nothing drops */
        qemu_chr_fe_write_all(&s->chr, (const uint8_t *)out->str, out->len);
    }
    qobject_unref(msg);
}

static void G_GNUC_PRINTF(4, 5) sil_error(E200SILState *s, int64_t seq,
                                          const char *code,
                                          const char *fmt, ...)
{
    QDict *msg = sil_reply(s, "ERROR", seq);
    g_autofree char *text = NULL;
    va_list ap;

    va_start(ap, fmt);
    text = g_strdup_vprintf(fmt, ap);
    va_end(ap);

    s->rejected++;
    qdict_put_str(msg, "code", code);
    qdict_put_str(msg, "message", text);
    qdict_put_int(msg, "rejected", s->rejected);
    sil_send(s, msg);
}

static bool sil_get_int(const QDict *req, const char *key, int64_t *val)
{
    QNum *num = qobject_to(QNum, qdict_get(req, key));

    return num && qnum_get_try_int(num, val);
}

/*
 * The string @key of @req, NULL when it is left out. Returns false after
 * the error when it is there but not a string: a field of the wrong type
 * is refused, never taken for its default.
 */
static bool sil_opt_str(E200SILState *s, const QDict *req, int64_t seq,
                        const char *key, const char **val)
{
    QObject *obj = qdict_get(req, key);

    *val = NULL;
    if (!obj) {
        return true;
    }
    if (qobject_type(obj) != QTYPE_QSTRING) {
        sil_error(s, seq, "bad_request", "%s is not a string", key);
        return false;
    }
    *val = qstring_get_str(qobject_to(QString, obj));
    return true;
}

static bool sil_opt_bool(E200SILState *s, const QDict *req, int64_t seq,
                         const char *key, bool *val)
{
    QObject *obj = qdict_get(req, key);

    if (!obj) {
        return true;
    }
    if (qobject_type(obj) != QTYPE_QBOOL) {
        sil_error(s, seq, "bad_request", "%s is not true or false", key);
        return false;
    }
    *val = qbool_get_bool(qobject_to(QBool, obj));
    return true;
}

static QList *sil_str_list(const char * const *str, size_t n)
{
    QList *list = qlist_new();
    size_t i;

    for (i = 0; i < n; i++) {
        if (str[i]) {
            qlist_append_str(list, str[i]);
        }
    }
    return list;
}

static void G_GNUC_PRINTF(3, 4) sil_put_fmt(QDict *msg, const char *key,
                                           const char *fmt, ...)
{
    va_list ap;
    char *text;

    va_start(ap, fmt);
    text = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    qdict_put(msg, key, qstring_from_str(text));
    g_free(text);
}

static int64_t sil_io_uv(E200SILState *s)
{
    return (int64_t)s->board->io_mv * 1000;
}

/* The signal an id names: "J1-2", "net:LED_RED", "pad:PC11", ... */
static bool sil_signal(E200SILState *s, const char *id, Signal *sig)
{
    E200BoardState *b = s->board;
    const E200BoardDesc *d = b->desc;
    int i;

    if (g_str_has_prefix(id, "net:")) {
        sig->kind = SIG_NET;
        sig->net = sig->index = e200_board_find_net(b, id + 4);
        return sig->net >= 0;
    }
    if (g_str_has_prefix(id, "pad:")) {
        for (i = 0; i < d->num_nets; i++) {
            if (d->nets[i].pad >= 0 &&
                !strcmp(e200_board_pad_name(b, d->nets[i].pad), id + 4)) {
                sig->kind = SIG_PAD;
                sig->index = d->nets[i].pad;
                sig->net = i;
                return true;
            }
        }
        return false;
    }
    if (g_str_has_prefix(id, "part:")) {
        for (i = 0; i < d->num_buttons; i++) {
            if (!strcmp(d->buttons[i].name, id + 5)) {
                *sig = (Signal) { SIG_BUTTON, i, d->buttons[i].net };
                return true;
            }
        }
        for (i = 0; i < d->num_pots; i++) {
            if (!strcmp(d->pots[i].name, id + 5)) {
                *sig = (Signal) { SIG_POT, i, d->pots[i].net };
                return true;
            }
        }
        return false;
    }
    if (g_str_has_prefix(id, "led:")) {
        for (i = 0; i < d->num_leds; i++) {
            if (!strcmp(d->leds[i].name, id + 4)) {
                *sig = (Signal) { SIG_LED, i, d->leds[i].net };
                return true;
            }
        }
        return false;
    }
    i = e200_board_find_conn(b, id);
    if (i < 0 || d->conns[i].net < 0) {
        return false;
    }
    *sig = (Signal) { SIG_CONN, i, d->conns[i].net };
    return true;
}

static const char *sil_direction(uint8_t drive)
{
    if (drive & MPC57XX_SIUL2_NULL_STATE) {
        return "null";
    }
    switch (drive & MPC57XX_SIUL2_DRIVE_MASK) {
    case MPC57XX_SIUL2_DRIVE_LOW:
    case MPC57XX_SIUL2_DRIVE_HIGH:
        return "out";
    case MPC57XX_SIUL2_DRIVE_PERIPH:
        return "periph";
    }
    return (drive & MPC57XX_SIUL2_IBE) ? "in" : "off";
}

static void sil_put_uv(QDict *msg, int64_t uv)
{
    if (uv >= 0) {
        qdict_put_int(msg, "uv", uv);
    } else {
        qdict_put_null(msg, "uv");
    }
}

/* What a net is: its value, its pad and the pad's function */
static void sil_put_net(E200SILState *s, QDict *msg, int net)
{
    E200BoardState *b = s->board;
    const E200BoardNet *n = &b->desc->nets[net];
    g_autofree char *conns = e200_board_net_conns(b, net);
    g_auto(GStrv) list = g_strsplit(conns, " ", -1);
    QList *ql = qlist_new();
    int i;

    for (i = 0; list[i] && *list[i]; i++) {
        qlist_append_str(ql, list[i]);
    }
    sil_put_fmt(msg, "id", "net:%s", n->name);
    qdict_put_str(msg, "net", n->name);
    qdict_put(msg, "conns", ql);
    qdict_put_str(msg, "value",
                  e200_board_value_name(e200_board_value(b, net)));
    sil_put_uv(msg, e200_board_uv(b, net));
    if (e200_board_contention(b, net)) {
        qdict_put_bool(msg, "contention", true);
    }
    if (n->pad >= 0) {
        g_autofree char *fn = e200_board_pad_function(b, n->pad);

        qdict_put_str(msg, "pad", e200_board_pad_name(b, n->pad));
        qdict_put_str(msg, "function", fn);
        qdict_put_str(msg, "direction", sil_direction(b->pad_drive[net]));
    }
    if (b->fault[net] != E200_BOARD_FAULT_NONE) {
        qdict_put_str(msg, "fault", e200_board_fault_name(b->fault[net]));
    }
}

/*
 * Send the edges batched so far as one EDGE_BATCH. @more says that the
 * quantum has more of them to come before its SYNC.
 */
static void sil_flush_batch(E200SILState *s, bool more)
{
    QList *edges = qlist_new();
    QDict *msg;
    int i;

    msg = sil_msg(s, "EDGE_BATCH");
    for (i = 0; i < s->batched->len; i++) {
        qlist_append(edges, g_array_index(s->batched, QDict *, i));
    }
    g_array_set_size(s->batched, 0);
    s->batched_bytes = 0;
    qdict_put(msg, "edges", edges);
    qdict_put_bool(msg, "more", more);
    sil_send(s, msg);
}

/* Edges of a quantum the harness will not see: it has gone */
static void sil_drop_batch(E200SILState *s)
{
    int i;

    for (i = 0; i < s->batched->len; i++) {
        qobject_unref(g_array_index(s->batched, QDict *, i));
    }
    g_array_set_size(s->batched, 0);
    s->batched_bytes = 0;
    s->events = 0;
}

static void sil_emit(E200SILState *s, QDict *msg)
{
    s->events++;
    if (s->batch) {
        g_autoptr(GString) out = g_string_new(NULL);

        /*
         * A batch that would grow past the longest frame goes out now,
         * marked "more", and a new one starts: memory stays bounded, no
         * frame is too long for the harness, and no edge is dropped or
         * reordered.
         */
        s->codec->encode(msg, out);
        /* In the list, ", " between edges takes the place of the "\n" */
        if (s->batched->len && s->batched_bytes + out->len + 1 +
            E200_SIL_BATCH_OVERHEAD > E200_SIL_MAX_LINE) {
            /*
             * The batch goes out before this edge, so it takes the edge's
             * seq, the last one given, and the edge the next: seq grows
             * in the order the harness gets the messages.
             */
            g_assert(qdict_get_int(msg, "seq") == s->out_seq - 1);
            s->out_seq--;
            sil_flush_batch(s, true);
            qdict_put_int(msg, "seq", s->out_seq++);
        }
        g_array_append_val(s->batched, msg);
        s->batched_bytes += out->len + 1;
    } else {
        sil_send(s, msg);
    }
}

static void sil_board_event(void *opaque, const E200BoardEvent *ev)
{
    E200SILState *s = opaque;
    QDict *msg;

    if (!s->ready) {
        return;
    }
    msg = sil_msg(s, "OBSERVE");
    sil_put_net(s, msg, ev->net);
    qdict_put_str(msg, "cause", e200_board_cause_name(ev->cause));
    sil_emit(s, msg);
}

/* The LEDs are parts, not nets: they are polled after every change */
static void sil_led_event(void *opaque, const E200BoardEvent *ev)
{
    E200SILState *s = opaque;
    const E200BoardDesc *d = s->board->desc;
    int i;

    for (i = 0; i < d->num_leds; i++) {
        bool lit = e200_board_led(s->board, i);
        QDict *msg;

        if (lit == s->leds[i]) {
            continue;
        }
        s->leds[i] = lit;
        if (!s->ready) {
            continue;
        }
        msg = sil_msg(s, "OBSERVE");
        sil_put_fmt(msg, "id", "led:%s", d->leds[i].name);
        qdict_put_str(msg, "net", d->nets[d->leds[i].net].name);
        qdict_put_str(msg, "value", lit ? "on" : "off");
        qdict_put_str(msg, "color", d->leds[i].color);
        qdict_put_str(msg, "cause", e200_board_cause_name(ev->cause));
        sil_emit(s, msg);
    }
}

static void sil_undefined_read(void *opaque, unsigned pad)
{
    E200SILState *s = opaque;
    int line = e200_board_pad_line(s->board, pad);
    QDict *msg;

    if (!s->ready) {
        return;
    }
    msg = sil_msg(s, "DIAG");
    qdict_put_str(msg, "code", "undefined_read");
    qdict_put_str(msg, "pad", e200_board_pad_name(s->board, pad));
    if (line >= 0) {
        int i, net = -1;

        for (i = 0; i < s->board->desc->num_nets && net < 0; i++) {
            if (s->board->desc->nets[i].pad == (int)pad) {
                net = i;
            }
        }
        sil_put_net(s, msg, net);
    }
    qdict_put_str(msg, "message", "the firmware read a pad whose level is "
                  "undefined; it read 0, which the hardware does not "
                  "promise");
    sil_emit(s, msg);
}

void e200_sil_attach_siul2(E200SILState *s, MPC57xxSIUL2State *siul2)
{
    mpc57xx_siul2_set_undefined_read(siul2, sil_undefined_read, s);
}

static void sil_do_drive(E200SILState *s, const QDict *req, int64_t seq,
                         bool reply);
static void sil_do_fault(E200SILState *s, const QDict *req, int64_t seq,
                         bool reply);
static void sil_do_sample(E200SILState *s, const QDict *req, int64_t seq);
static int64_t sil_wave_due(const E200SILWave *w);
static void sil_wave_step(E200SILState *s, E200SILWave *w, int64_t t);

/* The wave that is due first, ties broken by seq, or NULL */
static E200SILWave *sil_next_wave(E200SILState *s, int64_t *due)
{
    E200SILWave *next = NULL;
    int i;

    for (i = 0; i < s->board->desc->num_nets; i++) {
        E200SILWave *w = &s->waves[i];
        int64_t t = sil_wave_due(w);

        if (t < 0) {
            continue;
        }
        if (!next || t < *due || (t == *due && w->seq < next->seq)) {
            next = w;
            *due = t;
        }
    }
    return next;
}

static bool sil_waves_active(E200SILState *s)
{
    int64_t due;

    return sil_next_wave(s, &due) != NULL;
}

static void sil_plant_rearm(E200SILState *s)
{
    E200SILDeferred *d = QTAILQ_FIRST(&s->deferred);
    int64_t next = -1, due;

    if (d) {
        next = d->t;
    }
    if (sil_next_wave(s, &due) && (next < 0 || due < next)) {
        next = due;
    }
    if (next >= 0) {
        timer_mod_ns(&s->plant_timer, next);
    } else {
        timer_del(&s->plant_timer);
    }
}

static void sil_run_deferred(E200SILState *s, E200SILDeferred *d)
{
    switch (d->kind) {
    case DEFER_DRIVE:
        sil_do_drive(s, d->req, d->seq, false);
        break;
    case DEFER_FAULT:
        sil_do_fault(s, d->req, d->seq, false);
        break;
    case DEFER_SAMPLE:
        sil_do_sample(s, d->req, d->seq);
        break;
    }
}

/*
 * Everything that is due by now, deferred requests and wave steps alike,
 * in the order of its time and then of the seq of its request. This
 * order is the same in every run, whatever order the timers of QEMU
 * would fire in.
 */
static void sil_plant_timer(void *opaque)
{
    E200SILState *s = opaque;
    int64_t now = sil_now();

    for (;;) {
        E200SILDeferred *d = QTAILQ_FIRST(&s->deferred);
        int64_t due = 0;
        E200SILWave *w = sil_next_wave(s, &due);

        if (d && d->t > now) {
            d = NULL;
        }
        if (w && due > now) {
            w = NULL;
        }
        if (d && w) {
            if (d->t < due || (d->t == due && d->seq < w->seq)) {
                w = NULL;
            } else {
                d = NULL;
            }
        }
        if (w) {
            sil_wave_step(s, w, due);
        } else if (d) {
            QTAILQ_REMOVE(&s->deferred, d, next);
            s->num_deferred--;
            sil_run_deferred(s, d);
            qobject_unref(d->req);
            g_free(d);
        } else {
            break;
        }
    }
    sil_plant_rearm(s);
}

static void sil_drop_deferred(E200SILState *s)
{
    E200SILDeferred *q, *next;

    QTAILQ_FOREACH_SAFE(q, &s->deferred, next, next) {
        QTAILQ_REMOVE(&s->deferred, q, next);
        qobject_unref(q->req);
        g_free(q);
    }
    s->num_deferred = 0;
}

/* Requests for the same time take effect in the order of their seq */
static bool sil_defer(E200SILState *s, const QDict *req, int64_t seq,
                      int64_t t, DeferKind kind)
{
    E200SILDeferred *d, *pos;

    if (s->num_deferred >= E200_SIL_MAX_DEFERRED) {
        sil_error(s, seq, "queue_full", "%u requests wait for their time "
                  "already; this one has no effect", s->num_deferred);
        return false;
    }
    d = g_new0(E200SILDeferred, 1);
    d->t = t;
    d->seq = seq;
    d->kind = kind;
    d->req = qdict_clone_shallow(req);
    QTAILQ_FOREACH(pos, &s->deferred, next) {
        if (pos->t > t) {
            break;
        }
    }
    if (pos) {
        QTAILQ_INSERT_BEFORE(pos, d, next);
    } else {
        QTAILQ_INSERT_TAIL(&s->deferred, d, next);
    }
    s->num_deferred++;
    sil_plant_rearm(s);
    return true;
}

/*
 * The "t" of a request that can wait for its time: -1 for now. Returns
 * false after sending the error for a time that is past.
 */
static bool sil_when(E200SILState *s, const QDict *req, int64_t seq,
                     int64_t *t)
{
    int64_t now = sil_now();

    *t = -1;
    if (!qdict_haskey(req, "t")) {
        return true;
    }
    if (!sil_get_int(req, "t", t)) {
        sil_error(s, seq, "bad_request", "t is not an integer");
        return false;
    }
    if (*t < now) {
        sil_error(s, seq, "late", "t %" PRId64 " is before now, %" PRId64,
                  *t, now);
        return false;
    }
    if (*t == now) {
        *t = -1;
    }
    return true;
}

static bool sil_find(E200SILState *s, const QDict *req, int64_t seq,
                     Signal *sig)
{
    const char *id = qdict_get_try_str(req, "id");

    if (!id) {
        sil_error(s, seq, "bad_request", "the request names no id");
        return false;
    }
    if (!sil_signal(s, id, sig)) {
        sil_error(s, seq, "unknown_signal", "no signal \"%s\" on %s Rev. %s",
                  id, s->board->desc->board, s->board->desc->rev);
        return false;
    }
    return true;
}

/* Checks a DRIVE and works out what it puts on the net */
static bool sil_parse_drive(E200SILState *s, const QDict *req, int64_t seq,
                            Signal *sig, E200BoardDrive *drv)
{
    QObject *value = qdict_get(req, "value");
    const char *mode;
    int64_t v;

    if (!sil_find(s, req, seq, sig) ||
        !sil_opt_str(s, req, seq, "mode", &mode)) {
        return false;
    }
    if (sig->kind == SIG_PAD || sig->kind == SIG_LED) {
        sil_error(s, seq, "not_drivable", "%s is driven through its board "
                  "net, not directly", qdict_get_str(req, "id"));
        return false;
    }
    if (sig->kind == SIG_CONN &&
        s->board->desc->conns[sig->index].role != E200_BOARD_CONN_SIGNAL) {
        sil_error(s, seq, "not_drivable", "%s is not a signal pin",
                  qdict_get_str(req, "id"));
        return false;
    }
    if (sig->kind == SIG_BUTTON) {
        if (!sil_get_int(req, "value", &v) || v < 0 || v > 1) {
            sil_error(s, seq, "bad_value", "a button takes value 0 "
                      "(released) or 1 (pressed)");
            return false;
        }
        drv->value = v;
        return true;
    }
    if (sig->kind == SIG_POT) {
        if (!sil_get_int(req, "value", &v) || v < 0 || v > 4095) {
            sil_error(s, seq, "bad_value", "a potentiometer takes value 0 "
                      "to 4095 (its travel)");
            return false;
        }
        drv->value = v;
        return true;
    }
    if (!mode) {
        mode = value && qobject_type(value) == QTYPE_QNULL ? "release" :
               "strong";
    }
    if (!strcmp(mode, "release")) {
        drv->kind = E200_BOARD_DRIVE_NONE;
        return true;
    }
    if (!strcmp(mode, "analog")) {
        int64_t mv, uv;

        if (sil_get_int(req, "uv", &uv)) {
            /* microvolts as given */
        } else if (sil_get_int(req, "mv", &mv)) {
            uv = mv > sil_io_uv(s) || mv < 0 ? -1 : mv * 1000;
        } else {
            sil_error(s, seq, "bad_value", "an analog drive takes mv or uv");
            return false;
        }
        if (uv < 0 || uv > sil_io_uv(s)) {
            sil_error(s, seq, "out_of_range", "%" PRId64 " uV is outside 0 "
                      "to %" PRId64 " uV, the I/O supply; inject it as the "
                      "fault analog_out_of_range", uv, sil_io_uv(s));
            return false;
        }
        drv->kind = E200_BOARD_DRIVE_ANALOG;
        drv->uv = uv;
        return true;
    }
    if (strcmp(mode, "strong") && strcmp(mode, "weak")) {
        sil_error(s, seq, "bad_value", "mode is strong, weak, analog or "
                  "release");
        return false;
    }
    if (!sil_get_int(req, "value", &v) || v < 0 || v > 1) {
        sil_error(s, seq, "bad_value", "a digital drive takes value 0 or 1");
        return false;
    }
    drv->kind = strcmp(mode, "weak") ? E200_BOARD_DRIVE_STRONG :
                E200_BOARD_DRIVE_WEAK;
    drv->value = v;
    return true;
}

static void sil_do_drive(E200SILState *s, const QDict *req, int64_t seq,
                         bool reply)
{
    E200BoardDrive drv = { 0 };
    Signal sig;
    QDict *msg;

    if (!sil_parse_drive(s, req, seq, &sig, &drv)) {
        return;
    }
    switch (sig.kind) {
    case SIG_BUTTON:
        e200_board_press(s->board, sig.index, drv.value);
        break;
    case SIG_POT:
        e200_board_set_pot(s->board, sig.index, drv.value);
        break;
    default:
        e200_board_drive(s->board, sig.net, &drv);
        break;
    }
    if (reply) {
        msg = sil_reply(s, "ACK", seq);
        if (e200_board_contention(s->board, sig.net)) {
            qdict_put_bool(msg, "contention", true);
        }
        sil_send(s, msg);
    } else if (e200_board_contention(s->board, sig.net)) {
        msg = sil_msg(s, "DIAG");
        qdict_put_str(msg, "code", "contention");
        qdict_put_int(msg, "ref", seq);
        sil_put_net(s, msg, sig.net);
        sil_emit(s, msg);
    }
}

/* Checks a FAULT and works out what it does */
static bool sil_parse_fault(E200SILState *s, const QDict *req, int64_t seq,
                            Signal *sig, E200BoardFault *f, bool *oor,
                            int64_t *mv)
{
    const char *name;

    *oor = false;
    if (!sil_find(s, req, seq, sig) ||
        !sil_opt_str(s, req, seq, "fault", &name)) {
        return false;
    }
    if (sig->kind == SIG_LED || sig->kind == SIG_BUTTON ||
        sig->kind == SIG_POT) {
        sil_error(s, seq, "bad_request", "faults go on nets, connector pins "
                  "and pads");
        return false;
    }
    if (name && !strcmp(name, "analog_out_of_range")) {
        /* Any voltage a harness can mean, so that mv * 1000 fits */
        if (!sil_get_int(req, "mv", mv) || *mv > 1000000000 ||
            *mv < -1000000000) {
            sil_error(s, seq, "bad_value", "analog_out_of_range takes mv, "
                      "within +/- 1000000000");
            return false;
        }
        *oor = true;
        return true;
    }
    if (!name || !e200_board_parse_fault(name, f)) {
        sil_error(s, seq, "bad_value", "fault is none, stuck_low, "
                  "stuck_high, short_gnd, short_supply, open, contention or "
                  "analog_out_of_range");
        return false;
    }
    if (*f == E200_BOARD_FAULT_OPEN &&
        s->board->desc->nets[sig->net].pad < 0) {
        sil_error(s, seq, "bad_request", "open cuts a pad from its net; "
                  "this net has no pad");
        return false;
    }
    return true;
}

static void sil_do_fault(E200SILState *s, const QDict *req, int64_t seq,
                         bool reply)
{
    E200BoardFault f = E200_BOARD_FAULT_NONE;
    bool oor;
    int64_t mv = 0;
    Signal sig;

    if (!sil_parse_fault(s, req, seq, &sig, &f, &oor, &mv)) {
        return;
    }
    if (oor) {
        E200BoardDrive drv = {
            .kind = E200_BOARD_DRIVE_ANALOG,
            .uv = mv * 1000,
        };

        e200_board_drive(s->board, sig.net, &drv);
    } else {
        e200_board_set_fault(s->board, sig.net, f);
    }
    if (reply) {
        sil_send(s, sil_reply(s, "ACK", seq));
    }
}

static void sil_do_sample(E200SILState *s, const QDict *req, int64_t seq)
{
    E200BoardState *b = s->board;
    QList *adc = qlist_new();
    QDict *msg;
    Signal sig;
    int i;

    if (!sil_find(s, req, seq, &sig)) {
        qobject_unref(adc);
        return;
    }
    msg = sil_reply(s, "SAMPLE_RESULT", seq);
    sil_put_net(s, msg, sig.net);
    qdict_put_str(msg, "id", qdict_get_str(req, "id"));
    if (sig.kind == SIG_LED) {
        qdict_put_str(msg, "led", e200_board_led(b, sig.index) ? "on" : "off");
    }
    for (i = 0; i < b->analog_sinks->len; i++) {
        E200BoardAnalogSink *a = &g_array_index(b->analog_sinks,
                                                E200BoardAnalogSink, i);
        int64_t uv = b->uv[a->net], ref = b->rail_uv[a->vref];
        uint64_t max = (1ull << a->bits) - 1, code = 0;
        QDict *one;

        if (!e200_board_joined(b, a->net, sig.net)) {
            continue;
        }
        if (uv > 0 && ref > 0) {
            code = MIN((uint64_t)uv * (max + 1) / ref, max);
        }
        one = qdict_new();
        qdict_put_str(one, "input", a->prop);
        qdict_put_int(one, "code", code);
        qdict_put_int(one, "bits", a->bits);
        qdict_put_int(one, "vref_uv", ref);
        if (uv < 0) {
            qdict_put_bool(one, "undefined", true);
        }
        qlist_append(adc, one);
    }
    qdict_put(msg, "adc", adc);
    sil_send(s, msg);
}

static void sil_op_timed(E200SILState *s, const QDict *req, int64_t seq,
                         DeferKind kind)
{
    E200BoardDrive drv;
    E200BoardFault f;
    bool oor;
    int64_t t, mv;
    Signal sig;

    if (!sil_when(s, req, seq, &t)) {
        return;
    }
    if (t < 0) {
        switch (kind) {
        case DEFER_DRIVE:
            sil_do_drive(s, req, seq, true);
            break;
        case DEFER_FAULT:
            sil_do_fault(s, req, seq, true);
            break;
        case DEFER_SAMPLE:
            sil_do_sample(s, req, seq);
            break;
        }
        return;
    }
    /* Check now what can be checked, so the error comes with the request */
    if (kind == DEFER_DRIVE && !sil_parse_drive(s, req, seq, &sig, &drv)) {
        return;
    }
    if (kind == DEFER_FAULT &&
        !sil_parse_fault(s, req, seq, &sig, &f, &oor, &mv)) {
        return;
    }
    if (kind == DEFER_SAMPLE && !sil_find(s, req, seq, &sig)) {
        return;
    }
    if (sil_defer(s, req, seq, t, kind) && kind != DEFER_SAMPLE) {
        QDict *msg = sil_reply(s, "ACK", seq);

        qdict_put_bool(msg, "scheduled", true);
        sil_send(s, msg);
    }
}

/*
 * How closely the model follows a net, as the model knows it (the
 * fidelity classes of docs/system/ppc/e200-sil.rst):
 *   rail    a supply or ground; its level comes from the machine
 *   route   a bus line to a transceiver or the OpenSDA bridge: its route,
 *           supply and idle level only, the traffic goes to a host
 *           interface of its own
 *   analog  digital levels as "edge", and an ideal converter reads its
 *           voltage
 *   edge    digital levels resolved at the virtual time of each change,
 *           ideal drivers (no rise time, no impedance)
 */
static const char *sil_net_fidelity(E200SILState *s, int net)
{
    const E200BoardDesc *d = s->board->desc;
    int i;

    if (d->nets[net].mv >= 0) {
        return "rail";
    }
    for (i = 0; i < d->num_xcvrs; i++) {
        if (d->xcvrs[i].net == net) {
            return "route";
        }
    }
    for (i = 0; i < d->num_uarts; i++) {
        if (d->uarts[i].net == net) {
            return "route";
        }
    }
    for (i = 0; i < s->board->analog_sinks->len; i++) {
        if (g_array_index(s->board->analog_sinks, E200BoardAnalogSink,
                          i).net == net) {
            return "analog";
        }
    }
    return "edge";
}

static const char *sil_conn_fidelity(E200SILState *s, int conn)
{
    const E200BoardConn *c = &s->board->desc->conns[conn];

    switch (c->role) {
    case E200_BOARD_CONN_SIGNAL:
        return c->net >= 0 ? sil_net_fidelity(s, c->net) : "none";
    case E200_BOARD_CONN_POWER:
    case E200_BOARD_CONN_GND:
        return "rail";
    case E200_BOARD_CONN_BUS:
        return "route";
    default:
        return "none";
    }
}

/* The bus lines of the board: transceivers and UART bridges */
static QList *sil_buses(E200SILState *s)
{
    const E200BoardDesc *d = s->board->desc;
    static const char * const kinds[] = {
        [E200_BOARD_BUS_CAN] = "can",
        [E200_BOARD_BUS_LIN] = "lin",
        [E200_BOARD_BUS_FLEXRAY] = "flexray",
    };
    QList *buses = qlist_new();
    int i;

    for (i = 0; i < d->num_xcvrs; i++) {
        const E200BoardXcvr *x = &d->xcvrs[i];
        QDict *b = qdict_new();

        qdict_put_str(b, "part", x->name);
        qdict_put_str(b, "kind", kinds[x->bus]);
        qdict_put_str(b, "net", d->nets[x->net].name);
        qdict_put_str(b, "pin", x->pin);
        if (x->chip) {
            qdict_put_str(b, "chip", x->chip);
        }
        if (x->needs >= 0) {
            qdict_put_str(b, "supply", d->nets[x->needs].name);
        }
        qlist_append(buses, b);
    }
    for (i = 0; i < d->num_uarts; i++) {
        QDict *b = qdict_new();

        qdict_put_str(b, "part", d->uarts[i].name);
        qdict_put_str(b, "kind", "uart");
        qdict_put_str(b, "net", d->nets[d->uarts[i].net].name);
        qdict_put_str(b, "direction", d->uarts[i].to_host ? "to_host" :
                      "to_mcu");
        qlist_append(buses, b);
    }
    return buses;
}

static void sil_put_signals(E200SILState *s, QDict *msg)
{
    const E200BoardDesc *d = s->board->desc;
    static const char * const roles[] = {
        [E200_BOARD_CONN_SIGNAL] = "signal",
        [E200_BOARD_CONN_POWER] = "power",
        [E200_BOARD_CONN_GND] = "gnd",
        [E200_BOARD_CONN_NC] = "nc",
        [E200_BOARD_CONN_BUS] = "bus",
        [E200_BOARD_CONN_UNRESOLVED] = "unresolved",
    };
    QList *conns = qlist_new(), *nets = qlist_new(), *parts = qlist_new();
    QList *pads = qlist_new();
    int i;

    for (i = 0; i < d->num_conns; i++) {
        QDict *c = qdict_new();

        qdict_put_str(c, "id", d->conns[i].name);
        qdict_put_str(c, "role", roles[d->conns[i].role]);
        if (d->conns[i].net >= 0) {
            qdict_put_str(c, "net", d->nets[d->conns[i].net].name);
        }
        qdict_put_str(c, "fidelity", sil_conn_fidelity(s, i));
        qlist_append(conns, c);
    }
    for (i = 0; i < d->num_nets; i++) {
        qlist_append_str(nets, d->nets[i].name);
        if (d->nets[i].pad >= 0) {
            QDict *p = qdict_new();
            uint16_t lqfp = e200_board_pad_lqfp(s->board, d->nets[i].pad);
            const char *ball = e200_board_pad_ball(s->board, d->nets[i].pad);

            qdict_put_str(p, "pad", e200_board_pad_name(s->board,
                                                        d->nets[i].pad));
            qdict_put_str(p, "net", d->nets[i].name);
            if (lqfp) {
                qdict_put_int(p, "lqfp", lqfp);
            }
            if (ball) {
                qdict_put_str(p, "ball", ball);
            }
            qdict_put_str(p, "fidelity", sil_net_fidelity(s, i));
            qlist_append(pads, p);
        }
    }
    for (i = 0; i < d->num_buttons; i++) {
        QDict *p = qdict_new();

        sil_put_fmt(p, "id", "part:%s", d->buttons[i].name);
        qdict_put_str(p, "kind", "button");
        qdict_put_str(p, "net", d->nets[d->buttons[i].net].name);
        qlist_append(parts, p);
    }
    for (i = 0; i < d->num_pots; i++) {
        QDict *p = qdict_new();

        sil_put_fmt(p, "id", "part:%s", d->pots[i].name);
        qdict_put_str(p, "kind", "pot");
        qdict_put_str(p, "net", d->nets[d->pots[i].net].name);
        qlist_append(parts, p);
    }
    for (i = 0; i < d->num_leds; i++) {
        QDict *p = qdict_new();

        sil_put_fmt(p, "id", "led:%s", d->leds[i].name);
        qdict_put_str(p, "kind", "led");
        qdict_put_str(p, "net", d->nets[d->leds[i].net].name);
        qdict_put_str(p, "color", d->leds[i].color);
        qlist_append(parts, p);
    }
    qdict_put(msg, "conns", conns);
    qdict_put(msg, "nets", nets);
    qdict_put(msg, "parts", parts);
    qdict_put(msg, "pads", pads);
    qdict_put(msg, "buses", sil_buses(s));
}

static void sil_send_sync(E200SILState *s, const char *stopped)
{
    QDict *msg;

    if (s->batch && s->batched->len) {
        sil_flush_batch(s, false);
    }
    msg = sil_msg(s, "SYNC");
    s->sync_seq = qdict_get_int(msg, "seq");
    qdict_put_int(msg, "boundary", s->boundary_count);
    qdict_put_int(msg, "events", s->events);
    if (stopped) {
        qdict_put_str(msg, "stopped", stopped);
    }
    s->events = 0;
    sil_send(s, msg);
    if (s->sync_timeout_ms) {
        timer_mod(&s->sync_timeout,
                  qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + s->sync_timeout_ms);
    }
}

static void sil_sync_timeout(void *opaque)
{
    E200SILState *s = opaque;

    /* The machine stays stopped: lockstep never goes on by itself */
    sil_error(s, s->sync_seq, "timeout", "no CONTINUE for SYNC %" PRId64
              " in %u ms; the machine stays stopped", s->sync_seq,
              s->sync_timeout_ms);
}

static void sil_stop_waves(E200SILState *s)
{
    const E200BoardDesc *d = s->board->desc;
    int i;

    if (!s->waves) {
        return;
    }
    for (i = 0; i < d->num_nets; i++) {
        s->waves[i].active = false;
    }
}

/* What the harness scheduled and has not happened yet is forgotten */
static void sil_drop_schedule(E200SILState *s)
{
    sil_drop_deferred(s);
    sil_stop_waves(s);
    timer_del(&s->plant_timer);
}

static void sil_release_plant(E200SILState *s)
{
    const E200BoardDesc *d = s->board->desc;
    E200BoardDrive none = { .kind = E200_BOARD_DRIVE_NONE };
    int i;

    sil_drop_schedule(s);
    for (i = 0; i < d->num_nets; i++) {
        if (s->board->ext[i].kind != E200_BOARD_DRIVE_NONE) {
            e200_board_drive(s->board, i, &none);
        }
        if (s->board->fault[i] != E200_BOARD_FAULT_NONE) {
            e200_board_set_fault(s->board, i, E200_BOARD_FAULT_NONE);
        }
    }
}

/* The CPU model of each core, from its QOM type */
static QList *sil_cores(void)
{
    /* The suffix of the ppc CPU types (target/ppc/cpu-qom.h) */
    static const char suffix[] = "-powerpc-cpu";
    QList *cores = qlist_new();
    CPUState *cpu;

    CPU_FOREACH(cpu) {
        const char *type = object_get_typename(OBJECT(cpu));
        QDict *c = qdict_new();

        qdict_put_int(c, "index", cpu->cpu_index);
        if (g_str_has_suffix(type, suffix)) {
            g_autofree char *model = g_strndup(type, strlen(type) -
                                               strlen(suffix));

            qdict_put_str(c, "model", model);
        } else {
            qdict_put_str(c, "model", type);
        }
        qdict_put_str(c, "type", type);
        qlist_append(cores, c);
    }
    return cores;
}

/*
 * Why the machine cannot be migrated or saved now, as far as the harness
 * interface and the board nets go
 */
static QDict *sil_migration(E200SILState *s)
{
    const VMStateDescription *board = DEVICE_GET_CLASS(s->board)->vmsd;
    QList *reasons = qlist_new();
    QDict *m = qdict_new();

    if (s->migration_blocker) {
        qlist_append_str(reasons, error_get_pretty(s->migration_blocker));
    }
    if (!board || board->unmigratable) {
        qlist_append_str(reasons, "the board nets (" TYPE_E200_BOARD ") "
                         "have no migratable state");
    }
    qdict_put_bool(m, "while_attached", false);
    qdict_put_bool(m, "when_detached", board && !board->unmigratable);
    qdict_put(m, "reasons", reasons);
    return m;
}

/* What the model knows and can do, beyond the signals */
static void sil_put_caps(E200SILState *s, QDict *msg)
{
    QList *faults = qlist_new();
    QDict *q = qdict_new(), *r = qdict_new();
    E200BoardFault f;

    qdict_put_int(msg, "version", E200_SIL_VERSION);
    qdict_put(msg, "cores", sil_cores());

    for (f = E200_BOARD_FAULT_NONE; f <= E200_BOARD_FAULT_CONTENTION; f++) {
        qlist_append_str(faults, e200_board_fault_name(f));
    }
    qlist_append_str(faults, "analog_out_of_range");
    qdict_put(msg, "faults", faults);
    qdict_put(msg, "waves", sil_str_list(sil_wave_names,
                                         ARRAY_SIZE(sil_wave_names)));

    qdict_put_int(q, "line", E200_SIL_MAX_LINE);
    qdict_put_int(q, "deferred", E200_SIL_MAX_DEFERRED);
    qdict_put_int(q, "deferred_used", s->num_deferred);
    /* One wave per net; a new WAVE on a net replaces the one it has */
    qdict_put_int(q, "waves", s->board->desc->num_nets);
    qdict_put_int(q, "edge_batch_bytes", E200_SIL_MAX_LINE);
    qdict_put(msg, "queues", q);

    qdict_put_int(r, "generation", s->reset_generation);
    qdict_put_str(r, "on_harness_reset", "release");
    qdict_put_str(r, "on_machine_reset", "keep");
    qdict_put(msg, "reset", r);
    qdict_put(msg, "migration", sil_migration(s));
}

static void sil_op_hello(E200SILState *s, const QDict *req, int64_t seq)
{
    const E200BoardDesc *d = s->board->desc;
    const char *mode, *observe, *str, *disc;
    int64_t quantum = 1000000, ver;
    QDict *msg, *tb;
    QList *unsupported;

    if (s->running) {
        sil_error(s, seq, "busy", "the machine runs to a boundary");
        return;
    }
    if (!sil_get_int(req, "version", &ver) || ver != E200_SIL_VERSION) {
        sil_error(s, seq, "version_mismatch", "this QEMU speaks protocol "
                  "version %d", E200_SIL_VERSION);
        return;
    }
    if (!sil_opt_str(s, req, seq, "board", &str)) {
        return;
    }
    if (str && strcmp(str, d->board)) {
        sil_error(s, seq, "board_mismatch", "this is %s, not %s", d->board,
                  str);
        return;
    }
    if (!sil_opt_str(s, req, seq, "rev", &str)) {
        return;
    }
    if (str && strcmp(str, d->rev)) {
        sil_error(s, seq, "board_mismatch", "this is Rev. %s, not %s",
                  d->rev, str);
        return;
    }
    if (!sil_opt_str(s, req, seq, "soc", &str)) {
        return;
    }
    if (str && strcmp(str, s->soc)) {
        sil_error(s, seq, "board_mismatch", "this is %s, not %s", s->soc,
                  str);
        return;
    }
    if (!sil_opt_str(s, req, seq, "map_hash", &str)) {
        return;
    }
    if (str ? strcmp(str, s->map_hash) : s->strict) {
        sil_error(s, seq, "map_mismatch", "the netlist of this board has "
                  "hash %s%s", s->map_hash, str ? "" :
                  "; strict mode needs map_hash");
        return;
    }
    if (!sil_opt_str(s, req, seq, "mode", &mode) ||
        !sil_opt_str(s, req, seq, "observe", &observe) ||
        !sil_opt_str(s, req, seq, "on_disconnect", &disc)) {
        return;
    }
    if (!mode) {
        mode = s->strict ? "lockstep" : "free";
    }
    if (strcmp(mode, "lockstep") && strcmp(mode, "free")) {
        sil_error(s, seq, "bad_request", "mode is lockstep or free");
        return;
    }
    if (s->strict && strcmp(mode, "lockstep")) {
        sil_error(s, seq, "bad_request", "strict mode runs in lockstep only");
        return;
    }
    if (qdict_haskey(req, "quantum_ns") &&
        (!sil_get_int(req, "quantum_ns", &quantum) || quantum <= 0)) {
        sil_error(s, seq, "bad_request", "quantum_ns is above 0");
        return;
    }
    if (observe && strcmp(observe, "events") && strcmp(observe, "batch")) {
        sil_error(s, seq, "bad_request", "observe is events or batch");
        return;
    }
    if (observe && !strcmp(observe, "batch") && strcmp(mode, "lockstep")) {
        sil_error(s, seq, "bad_request", "EDGE_BATCH comes before each SYNC, "
                  "so batch needs lockstep");
        return;
    }
    if (disc && strcmp(disc, "release") && strcmp(disc, "hold")) {
        sil_error(s, seq, "bad_request", "on_disconnect is release or hold");
        return;
    }

    s->on_disconnect = disc && !strcmp(disc, "hold") ?
                       E200_SIL_DISCONNECT_HOLD : E200_SIL_DISCONNECT_RELEASE;

    s->mode = strcmp(mode, "lockstep") ? E200_SIL_FREE : E200_SIL_LOCKSTEP;
    s->quantum_ns = quantum;
    s->batch = observe && !strcmp(observe, "batch");
    s->ready = true;
    if (s->mode == E200_SIL_LOCKSTEP && runstate_is_running()) {
        vm_stop(RUN_STATE_PAUSED);
    }

    msg = sil_reply(s, "READY", seq);
    qdict_put_str(msg, "session", s->session);
    qdict_put_str(msg, "soc", s->soc);
    qdict_put_str(msg, "machine", s->machine ?: "");
    qdict_put_str(msg, "board", d->board);
    qdict_put_str(msg, "rev", d->rev);
    qdict_put_str(msg, "source", d->source);
    qdict_put_str(msg, "map_hash", s->map_hash);
    qdict_put_str(msg, "codec", s->codec->name);
    qdict_put_str(msg, "mode", mode);
    qdict_put_int(msg, "quantum_ns", quantum);
    qdict_put_bool(msg, "strict", s->strict);
    qdict_put_str(msg, "observe", s->batch ? "batch" : "events");
    qdict_put_str(msg, "on_disconnect",
                  s->on_disconnect == E200_SIL_DISCONNECT_HOLD ?
                  "hold" : "release");
    tb = qdict_new();
    qdict_put_str(tb, "unit", "ns");
    qdict_put_str(tb, "clock", "virtual");
    qdict_put_bool(tb, "icount", icount_enabled());
    if (icount_enabled()) {
        qdict_put_int(tb, "ns_per_insn", icount_to_ns(1));
    }
    qdict_put_int(tb, "resolution_ns", 1);
    qdict_put_int(tb, "default_quantum_ns", 1000000);
    qdict_put_int(tb, "sync_timeout_ms", s->sync_timeout_ms);
    qdict_put_str(tb, "order", "t,seq");
    qdict_put(msg, "timebase", tb);
    qdict_put_int(msg, "io_mv", s->board->io_mv);
    qdict_put_int(msg, "max_line", E200_SIL_MAX_LINE);
    qdict_put_int(msg, "max_deferred", E200_SIL_MAX_DEFERRED);
    qdict_put(msg, "features",
              sil_str_list(sil_features, ARRAY_SIZE(sil_features)));
    unsupported = qlist_new();
    {
        QDict *u = qdict_new();

        /*
         * FlexPWM drives SIUL2-routed pads (see mpc5744p_flexpwm.c). The
         * harness has no PWM_CONFIG opcode: lab PWM uses WAVE or expanded
         * DRIVE; firmware PWM appears as OBSERVE edges on the pad.
         * Implements: SRS039
         */
        qdict_put_str(u, "type", "PWM_CONFIG");
        qdict_put_str(u, "reason", "no harness PWM_CONFIG opcode; firmware "
                      "FlexPWM is modelled at the pads, and the laboratory "
                      "uses WAVE or timed DRIVE for stimuli");
        qlist_append(unsupported, u);
    }
    qdict_put(msg, "unsupported", unsupported);
    sil_put_caps(s, msg);
    sil_put_signals(s, msg);
    sil_send(s, msg);

    if (s->mode == E200_SIL_LOCKSTEP) {
        s->boundary = sil_now();
        sil_send_sync(s, NULL);
    } else if (!runstate_is_running() && runstate_check(RUN_STATE_PRELAUNCH)) {
        vm_start();
    }
}

static int64_t sil_wave_sample_uv(const E200SILWave *w, int64_t phase_ns)
{
    double angle, tri, saw;

    switch (w->shape) {
    case E200_SIL_WAVE_SINE:
        angle = 2.0 * M_PI * (double)phase_ns / (double)w->period_ns;
        return w->offset_uv + llrint(w->amplitude_uv * sin(angle));
    case E200_SIL_WAVE_TRIANGLE:
        if (phase_ns <= w->period_ns / 2) {
            tri = w->period_ns / 2
                ? -1.0 + 2.0 * (double)phase_ns / (double)(w->period_ns / 2)
                : 0.0;
        } else {
            tri = w->period_ns / 2
                ? 1.0 - 2.0 * (double)(phase_ns - w->period_ns / 2)
                      / (double)(w->period_ns / 2)
                : 0.0;
        }
        return w->offset_uv + llrint(w->amplitude_uv * tri);
    case E200_SIL_WAVE_SAWTOOTH:
        saw = w->period_ns
            ? -1.0 + 2.0 * (double)phase_ns / (double)w->period_ns
            : 0.0;
        return w->offset_uv + llrint(w->amplitude_uv * saw);
    case E200_SIL_WAVE_RAMP:
        if (w->duration_ns <= 0) {
            return w->to_uv;
        }
        return w->from_uv
            + (w->to_uv - w->from_uv) * phase_ns / w->duration_ns;
    default:
        return 0;
    }
}

static void sil_wave_apply(E200SILState *s, E200SILWave *w, int64_t now)
{
    E200BoardDrive drv = { 0 };
    int64_t phase;

    if (w->shape == E200_SIL_WAVE_SQUARE) {
        drv.kind = E200_BOARD_DRIVE_STRONG;
        drv.value = w->level ? 1 : 0;
        e200_board_drive(s->board, w->net, &drv);
        return;
    }
    if (w->shape == E200_SIL_WAVE_RAMP) {
        phase = now - w->start_ns;
        if (phase < 0) {
            phase = 0;
        }
        if (phase > w->duration_ns) {
            phase = w->duration_ns;
        }
    } else {
        phase = (now - w->start_ns) % w->period_ns;
        if (phase < 0) {
            phase += w->period_ns;
        }
    }
    drv.kind = E200_BOARD_DRIVE_ANALOG;
    drv.uv = sil_wave_sample_uv(w, phase);
    e200_board_drive(s->board, w->net, &drv);
}

/* When @w does something next, or -1 when it has ended */
static int64_t sil_wave_due(const E200SILWave *w)
{
    int64_t base;

    if (!w->active) {
        return -1;
    }
    if (!w->started) {
        return w->start_ns;
    }
    if (w->shape != E200_SIL_WAVE_SQUARE) {
        return w->start_ns + (int64_t)w->index * w->step_ns;
    }
    base = w->start_ns + (int64_t)w->index * w->period_ns;
    if (w->level && w->high_ns < w->period_ns) {
        return base + w->high_ns;
    }
    return base + w->period_ns;
}

static void sil_wave_end(E200SILState *s, E200SILWave *w)
{
    w->active = false;
    if (w->release) {
        E200BoardDrive none = { .kind = E200_BOARD_DRIVE_NONE };

        e200_board_drive(s->board, w->net, &none);
    }
}

/* The step of @w that is due at @t */
static void sil_wave_step(E200SILState *s, E200SILWave *w, int64_t t)
{
    w->started = true;
    if (w->shape == E200_SIL_WAVE_SQUARE) {
        int64_t elapsed = t - w->start_ns;
        uint64_t periods = elapsed / w->period_ns;
        int64_t in = elapsed % w->period_ns;

        if (periods >= w->count) {
            sil_wave_end(s, w);
            return;
        }
        w->level = w->high_ns >= w->period_ns ||
                   (w->high_ns > 0 && in < w->high_ns);
        w->index = periods;
        sil_wave_apply(s, w, t);
        return;
    }
    if (w->shape == E200_SIL_WAVE_RAMP ?
        (int64_t)w->index * w->step_ns > w->duration_ns :
        w->index >= w->period_ns / w->step_ns * w->count) {
        sil_wave_end(s, w);
        return;
    }
    sil_wave_apply(s, w, w->start_ns + (int64_t)w->index * w->step_ns);
    w->index++;
}

static void sil_op_wave(E200SILState *s, const QDict *req, int64_t seq)
{
    const char *shape;
    Signal sig;
    E200SILWave wave = { 0 };
    int64_t t, period, high, step, offset, amp, from, to, duration, count;
    int64_t span;
    bool release = false;

    if (!sil_find(s, req, seq, &sig)) {
        return;
    }
    if (sig.kind == SIG_PAD || sig.kind == SIG_LED || sig.kind == SIG_BUTTON
        || sig.kind == SIG_POT) {
        sil_error(s, seq, "not_drivable", "WAVE drives a board net or "
                  "connector pin");
        return;
    }
    if (sig.kind == SIG_CONN &&
        s->board->desc->conns[sig.index].role != E200_BOARD_CONN_SIGNAL) {
        sil_error(s, seq, "not_drivable", "%s is not a signal pin",
                  qdict_get_str(req, "id"));
        return;
    }
    if (!sil_when(s, req, seq, &t)) {
        return;
    }
    if (!sil_opt_str(s, req, seq, "shape", &shape) ||
        !sil_opt_bool(s, req, seq, "release", &release)) {
        return;
    }
    if (!shape) {
        sil_error(s, seq, "bad_request", "WAVE needs shape");
        return;
    }
    wave.net = sig.net;
    wave.seq = seq;
    wave.release = release;
    wave.start_ns = t < 0 ? sil_now() : t;
    wave.active = true;

    if (!strcmp(shape, "square")) {
        if (!sil_get_int(req, "period_ns", &period) || period <= 0
            || !sil_get_int(req, "high_ns", &high) || high < 0
            || high > period
            || !sil_get_int(req, "count", &count) || count <= 0) {
            sil_error(s, seq, "bad_request",
                      "square needs period_ns, high_ns and count > 0");
            return;
        }
        wave.shape = E200_SIL_WAVE_SQUARE;
        wave.period_ns = period;
        wave.high_ns = high;
        wave.count = count;
        span = period;
    } else if (!strcmp(shape, "sine") || !strcmp(shape, "triangle")
               || !strcmp(shape, "sawtooth")) {
        if (!sil_get_int(req, "period_ns", &period) || period <= 0
            || !sil_get_int(req, "step_ns", &step) || step <= 0
            || step > period
            || !sil_get_int(req, "offset_uv", &offset)
            || !sil_get_int(req, "amplitude_uv", &amp)
            || !sil_get_int(req, "count", &count) || count <= 0) {
            sil_error(s, seq, "bad_request",
                      "%s needs period_ns, step_ns, offset_uv, "
                      "amplitude_uv and count", shape);
            return;
        }
        if (!strcmp(shape, "sine")) {
            wave.shape = E200_SIL_WAVE_SINE;
        } else if (!strcmp(shape, "triangle")) {
            wave.shape = E200_SIL_WAVE_TRIANGLE;
        } else {
            wave.shape = E200_SIL_WAVE_SAWTOOTH;
        }
        wave.period_ns = period;
        wave.step_ns = step;
        wave.offset_uv = offset;
        wave.amplitude_uv = amp;
        wave.count = count;
        span = period;
    } else if (!strcmp(shape, "ramp")) {
        if (!sil_get_int(req, "from_uv", &from)
            || !sil_get_int(req, "to_uv", &to)
            || !sil_get_int(req, "duration_ns", &duration) || duration <= 0
            || !sil_get_int(req, "step_ns", &step) || step <= 0) {
            sil_error(s, seq, "bad_request",
                      "ramp needs from_uv, to_uv, duration_ns and step_ns");
            return;
        }
        wave.shape = E200_SIL_WAVE_RAMP;
        wave.from_uv = from;
        wave.to_uv = to;
        wave.duration_ns = duration;
        wave.step_ns = step;
        wave.count = duration / step + 1;
        count = 1;
        span = duration + step;
    } else {
        sil_error(s, seq, "bad_request",
                  "shape is square, sine, triangle, sawtooth or ramp");
        return;
    }
    /* Every step of the wave has a time that fits in 64 bits */
    if (span < 0 || span > (INT64_MAX - wave.start_ns) / count) {
        sil_error(s, seq, "out_of_range", "the wave would end after the "
                  "last time there is, %" PRId64 " ns", INT64_MAX);
        return;
    }

    /* A new wave on the net takes the place of the one it had */
    s->waves[sig.net] = wave;
    if (t < 0) {
        sil_wave_step(s, &s->waves[sig.net], wave.start_ns);
        sil_send(s, sil_reply(s, "ACK", seq));
    } else {
        QDict *msg = sil_reply(s, "ACK", seq);

        qdict_put_bool(msg, "scheduled", true);
        sil_send(s, msg);
    }
    sil_plant_rearm(s);
}

/*
 * Forget a DRIVE, FAULT or SAMPLE whose time has not come, or stop a WAVE.
 * A wave that plays ends as if it had run out: the net keeps the level it
 * has, or is let go when the wave said release.
 */
static void sil_op_cancel(E200SILState *s, const QDict *req, int64_t seq)
{
    E200SILDeferred *d;
    int64_t ref;
    QDict *msg;
    int i;

    if (qdict_haskey(req, "t")) {
        sil_error(s, seq, "bad_request", "CANCEL applies at once");
        return;
    }
    if (!sil_get_int(req, "ref", &ref)) {
        sil_error(s, seq, "bad_request", "CANCEL names the seq of a request "
                  "in ref");
        return;
    }
    QTAILQ_FOREACH(d, &s->deferred, next) {
        if (d->seq == ref) {
            QTAILQ_REMOVE(&s->deferred, d, next);
            s->num_deferred--;
            msg = sil_reply(s, "ACK", seq);
            qdict_put_str(msg, "cancelled", sil_defer_names[d->kind]);
            qdict_put_int(msg, "at", d->t);
            qobject_unref(d->req);
            g_free(d);
            sil_send(s, msg);
            sil_plant_rearm(s);
            return;
        }
    }
    for (i = 0; i < s->board->desc->num_nets; i++) {
        E200SILWave *w = &s->waves[i];

        if (w->active && w->seq == ref) {
            bool started = w->started;

            /* A wave that has not started has driven nothing to let go */
            if (started) {
                sil_wave_end(s, w);
            } else {
                w->active = false;
            }
            msg = sil_reply(s, "ACK", seq);
            qdict_put_str(msg, "cancelled", "WAVE");
            qdict_put_bool(msg, "started", started);
            sil_send(s, msg);
            sil_plant_rearm(s);
            return;
        }
    }
    sil_error(s, seq, "bad_ref", "nothing scheduled or playing has seq %"
              PRId64 "; it took effect, ended or was refused", ref);
}

static void sil_op_reset(E200SILState *s, const QDict *req, int64_t seq)
{
    if (qdict_haskey(req, "t")) {
        sil_error(s, seq, "bad_request", "RESET applies at once, at a "
                  "boundary in lockstep");
        return;
    }
    if (s->running || s->reset_pending) {
        sil_error(s, seq, "busy", "the machine runs to a boundary or resets");
        return;
    }
    /* The plant goes back to nothing plugged in, then the board resets */
    sil_release_plant(s);
    s->reset_pending = true;
    s->reset_seq = seq;
    qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_QMP_SYSTEM_RESET);
}

static void sil_op_continue(E200SILState *s, const QDict *req, int64_t seq)
{
    int64_t now = sil_now(), ref, target;

    if (s->mode != E200_SIL_LOCKSTEP) {
        sil_error(s, seq, "wrong_mode", "CONTINUE is for lockstep mode");
        return;
    }
    if (s->running) {
        sil_error(s, seq, "busy", "the machine runs to a boundary");
        return;
    }
    if (!sil_get_int(req, "ref", &ref) || ref != s->sync_seq) {
        sil_error(s, seq, "bad_ref", "CONTINUE answers SYNC %" PRId64,
                  s->sync_seq);
        return;
    }
    /* The last time there is stops a run that would go past it */
    target = s->quantum_ns > INT64_MAX - now ? INT64_MAX : now + s->quantum_ns;
    if (qdict_haskey(req, "until") &&
        (!sil_get_int(req, "until", &target) || target < now)) {
        sil_error(s, seq, "late", "until is not a time from now, %" PRId64,
                  now);
        return;
    }
    timer_del(&s->sync_timeout);
    s->boundary = target;
    s->boundary_count++;
    if (target == now) {
        sil_send_sync(s, NULL);
        return;
    }
    s->running = true;
    timer_mod_ns(&s->run_timer, target);
    vm_start();
}

static void sil_run_timer(void *opaque)
{
    CPUState *cpu;

    /*
     * vm_stop() waits for the timers of the virtual clock to be done, so
     * it is not for a timer of that clock: the main loop stops the machine
     * instead, and no instruction may run until it does. With -icount
     * this timer runs in the CPU's thread at the instruction the time is
     * reached, and the CPU leaves its loop at once; while the CPU sleeps
     * it runs in the main loop, where another timer for the same time can
     * wake the CPU up, so the CPUs are paused here. The SYNC goes once the
     * machine has stopped: sil_vm_state().
     */
    CPU_FOREACH(cpu) {
        cpu_pause(cpu);
    }
    qemu_system_vmstop_request_prepare();
    qemu_system_vmstop_request(RUN_STATE_PAUSED);
    cpu_stop_current();
}

static void sil_vm_state(void *opaque, bool running, RunState state)
{
    E200SILState *s = opaque;

    if (running || !s->running) {
        return;
    }
    s->running = false;
    timer_del(&s->run_timer);
    if (sil_now() >= s->boundary) {
        sil_send_sync(s, NULL);
    } else {
        /* Something else stopped the machine first */
        s->boundary = sil_now();
        sil_send_sync(s, RunState_str(state));
    }
}

static void sil_frame(E200SILState *s, QDict *req, const char *error)
{
    const char *type;
    int64_t v, seq;

    if (!req) {
        if (!strcmp(error, "line_too_long")) {
            sil_error(s, -1, error, "a frame has at most %d bytes",
                      E200_SIL_MAX_LINE);
        } else if (!strcmp(error, "bad_utf8")) {
            sil_error(s, -1, "bad_json", "the frame is not UTF-8 text");
        } else {
            sil_error(s, -1, error, "the frame is not a JSON object");
        }
        return;
    }
    if (!sil_get_int(req, "seq", &seq) || seq < 0) {
        sil_error(s, -1, "bad_request", "seq is not an integer from 0 up");
        return;
    }
    if (seq <= s->last_seq) {
        sil_error(s, seq, "bad_seq", "seq %" PRId64 " does not follow %"
                  PRId64, seq, s->last_seq);
        return;
    }
    s->last_seq = seq;
    if (!sil_get_int(req, "v", &v) || v != E200_SIL_VERSION) {
        sil_error(s, seq, "version_mismatch", "this QEMU speaks protocol "
                  "version %d", E200_SIL_VERSION);
        return;
    }
    type = qdict_get_try_str(req, "type");
    if (!type) {
        sil_error(s, seq, "bad_request", "the request has no type");
        return;
    }
    if (!strcmp(type, "HELLO")) {
        sil_op_hello(s, req, seq);
        return;
    }
    if (!s->ready) {
        sil_error(s, seq, "not_ready", "say HELLO first");
        return;
    }
    if (!strcmp(type, "DRIVE")) {
        sil_op_timed(s, req, seq, DEFER_DRIVE);
    } else if (!strcmp(type, "FAULT")) {
        sil_op_timed(s, req, seq, DEFER_FAULT);
    } else if (!strcmp(type, "SAMPLE")) {
        sil_op_timed(s, req, seq, DEFER_SAMPLE);
    } else if (!strcmp(type, "RESET")) {
        sil_op_reset(s, req, seq);
    } else if (!strcmp(type, "CONTINUE")) {
        sil_op_continue(s, req, seq);
    } else if (!strcmp(type, "WAVE")) {
        sil_op_wave(s, req, seq);
    } else if (!strcmp(type, "CANCEL")) {
        sil_op_cancel(s, req, seq);
    } else if (!strcmp(type, "PWM_CONFIG") || !strcmp(type, "EDGE_BATCH")) {
        /* Implements: SRS039 — FlexPWM at pads; no harness PWM_CONFIG. */
        sil_error(s, seq, "unsupported",
                  "%s is not a harness request; observe FlexPWM pad edges "
                  "or use WAVE / timed DRIVE for laboratory PWM", type);
    } else {
        sil_error(s, seq, "unknown_type", "no message type \"%s\"", type);
    }
}

static int sil_can_receive(void *opaque)
{
    return 4096;
}

static void sil_receive(void *opaque, const uint8_t *buf, int size)
{
    E200SILState *s = opaque;

    s->codec->receive(s, buf, size, sil_frame);
}

static void sil_event(void *opaque, QEMUChrEvent event)
{
    E200SILState *s = opaque;
    Error *err = NULL;
    QemuUUID uuid;

    switch (event) {
    case CHR_EVENT_OPENED:
        /*
         * The session is a live connection, with its sequence numbers and
         * what is scheduled for it: none of that can go to another QEMU.
         */
        if (!s->migration_blocker) {
            error_setg(&s->migration_blocker, TYPE_E200_SIL ": a harness "
                       "is attached; its session cannot be migrated or "
                       "saved. Disconnect it first (HELLO on_disconnect "
                       "hold keeps its drives and faults on the board)");
            if (migrate_add_blocker(&s->migration_blocker, &err) < 0) {
                /* A migration is under way: the harness has to wait */
                warn_report_err(err);
                qemu_chr_fe_disconnect(&s->chr);
                return;
            }
        }
        qemu_uuid_generate(&uuid);
        g_free(s->session);
        s->session = qemu_uuid_unparse_strdup(&uuid);
        s->last_seq = -1;
        s->out_seq = 0;
        g_string_truncate(s->line, 0);
        s->overflow = false;
        s->connected = true;
        s->ready = false;
        break;
    case CHR_EVENT_CLOSED:
        s->connected = false;
        s->ready = false;
        s->reset_pending = false;
        migrate_del_blocker(&s->migration_blocker);
        timer_del(&s->sync_timeout);
        /* A partial frame and the edges of an unfinished quantum go too */
        g_string_truncate(s->line, 0);
        s->overflow = false;
        sil_drop_batch(s);
        /*
         * Unplugging the harness: by default let go of everything it put
         * on the board. HELLO on_disconnect=hold keeps the drives. A
         * machine in lockstep or strict mode stays stopped until a
         * harness says HELLO again.
         */
        if (s->running) {
            s->running = false;
            timer_del(&s->run_timer);
        }
        if ((s->mode == E200_SIL_LOCKSTEP || s->strict) &&
            runstate_is_running()) {
            vm_stop(RUN_STATE_PAUSED);
        }
        if (s->on_disconnect == E200_SIL_DISCONNECT_HOLD) {
            /* Drop deferred requests and stop waves; keep net drives. */
            sil_drop_schedule(s);
        } else {
            sil_release_plant(s);
        }
        break;
    default:
        break;
    }
}

/* Every device has its reset values by now, and the nets are resolved */
static void sil_reset_exit(Object *obj, ResetType type)
{
    E200SILState *s = E200_SIL(obj);
    const E200BoardDesc *d;
    QList *sigs;
    QDict *msg;
    int i;

    /*
     * The plant is outside the board: a reset of the machine leaves what
     * the harness drives and schedules as it is. Only RESET from the
     * harness lets go of it, before the reset.
     */
    s->reset_generation++;
    if (!s->ready || !s->connected) {
        s->reset_pending = false;
        return;
    }
    msg = sil_reply(s, "RESET_DONE", s->reset_pending ? s->reset_seq : -1);
    qdict_put_str(msg, "cause", s->reset_pending ? "harness" : "machine");
    qdict_put_int(msg, "generation", s->reset_generation);
    s->reset_pending = false;
    d = s->board->desc;
    sigs = qlist_new();
    for (i = 0; i < d->num_nets; i++) {
        QDict *n = qdict_new();

        sil_put_net(s, n, i);
        qlist_append(sigs, n);
    }
    qdict_put(msg, "signals", sigs);
    sil_send(s, msg);
}

static void sil_realize(DeviceState *dev, Error **errp)
{
    E200SILState *s = E200_SIL(dev);

    if (!qemu_chr_fe_backend_connected(&s->chr)) {
        error_setg(errp, "e200-sil-bridge needs a chardev");
        return;
    }
    if (!s->board || !s->board->desc) {
        error_setg(errp, "e200-sil-bridge needs the board's nets");
        return;
    }
    s->num_leds = s->board->desc->num_leds;
    s->leds = g_new0(bool, MAX(s->num_leds, 1));
    s->waves = g_new0(E200SILWave, MAX(s->board->desc->num_nets, 1));
    e200_board_add_observer(s->board, sil_board_event, s);
    e200_board_add_observer(s->board, sil_led_event, s);
    timer_init_ns(&s->plant_timer, QEMU_CLOCK_VIRTUAL, sil_plant_timer, s);
    timer_init_ns(&s->run_timer, QEMU_CLOCK_VIRTUAL, sil_run_timer, s);
    timer_init_ms(&s->sync_timeout, QEMU_CLOCK_REALTIME, sil_sync_timeout, s);
    s->vmstate = qemu_add_vm_change_state_handler(sil_vm_state, s);
    if (s->strict) {
        /* No instruction runs before the harness says so */
        autostart = 0;
        s->mode = E200_SIL_LOCKSTEP;
    }
    qemu_chr_fe_set_handlers(&s->chr, sil_can_receive, sil_receive, sil_event,
                             NULL, s, NULL, true);
}

static void sil_init(Object *obj)
{
    E200SILState *s = E200_SIL(obj);

    s->codec = &e200_sil_json_lines;
    s->line = g_string_new(NULL);
    s->session = g_strdup("");
    s->last_seq = -1;
    s->sync_seq = -1;
    s->on_disconnect = E200_SIL_DISCONNECT_RELEASE;
    s->batched = g_array_new(false, false, sizeof(QDict *));
    QTAILQ_INIT(&s->deferred);
}

/*
 * What the bridge keeps across harness sessions. A connected harness
 * blocks migration (CHR_EVENT_OPENED), and a disconnect drops what was
 * scheduled (deferred requests, waves), the lockstep run, the batch and
 * the partial frame; so the session state is never saved: it belongs to
 * a connection, and the next HELLO starts a new one. What is left is the
 * count of boundaries, the count of resets and of refusals, and the LEDs
 * as they were last reported, so that a harness connecting to the
 * destination does not see a change that did not happen. The drives,
 * faults and levels on the nets are the board's (hw/misc/e200_board.c).
 */
static bool sil_pre_save(void *opaque, Error **errp)
{
    E200SILState *s = opaque;

    if (s->connected || s->running || s->num_deferred ||
        sil_waves_active(s)) {
        error_setg(errp, TYPE_E200_SIL ": a harness session is still "
                   "open or has left something scheduled");
        return false;
    }
    return true;
}

static const VMStateDescription sil_vmstate = {
    .name = TYPE_E200_SIL,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_save_errp = sil_pre_save,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT64(boundary_count, E200SILState),
        VMSTATE_UINT32(reset_generation, E200SILState),
        VMSTATE_UINT32(rejected, E200SILState),
        VMSTATE_UINT32_EQUAL(num_leds, E200SILState),
        VMSTATE_VARRAY_UINT32(leds, E200SILState, num_leds, 0,
                              vmstate_info_bool, bool),
        VMSTATE_END_OF_LIST()
    },
};

static const Property sil_properties[] = {
    DEFINE_PROP_CHR("chardev", E200SILState, chr),
    DEFINE_PROP_LINK("board", E200SILState, board, TYPE_E200_BOARD,
                     E200BoardState *),
    DEFINE_PROP_STRING("soc", E200SILState, soc),
    /* The name of the machine, for READY */
    DEFINE_PROP_STRING("machine", E200SILState, machine),
    DEFINE_PROP_STRING("map-hash", E200SILState, map_hash),
    DEFINE_PROP_BOOL("strict", E200SILState, strict, false),
    DEFINE_PROP_UINT32("sync-timeout-ms", E200SILState, sync_timeout_ms, 0),
    DEFINE_PROP_UINT32("rejected", E200SILState, rejected, 0),
};

static void sil_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "e200 software-in-the-loop harness interface (e200 fork)";
    dc->realize = sil_realize;
    dc->vmsd = &sil_vmstate;
    /* The board builds it: it has to be given the board's nets */
    dc->user_creatable = false;
    rc->phases.exit = sil_reset_exit;
    device_class_set_props(dc, sil_properties);
}

static const TypeInfo sil_info = {
    .name          = TYPE_E200_SIL,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(E200SILState),
    .instance_init = sil_init,
    .class_init    = sil_class_init,
};

static void sil_register_types(void)
{
    type_register_static(&sil_info);
}

type_init(sil_register_types)
