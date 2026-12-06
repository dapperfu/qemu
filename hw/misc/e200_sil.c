/*
 * e200 software-in-the-loop I/O bridge: lets a test harness outside QEMU
 * drive the pins and the analog inputs of an emulated board, watch its
 * pins, and step virtual time. Emulator-only: no such device exists on
 * any chip.
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * The harness talks to the "chardev" backend, usually a Unix or a TCP
 * socket. The protocol is one JSON object on a line in each direction;
 * docs/system/ppc/e200-sil.rst describes it and is the reference. It is
 * apart from QMP, which keeps managing the machine, and from qtest, which
 * stays the tool for testing the device models themselves.
 *
 * The bridge knows no chip. The board gives it its pins and its analog
 * inputs (e200_sil_add_pin(), e200_sil_add_analog()) and puts it between
 * the pin controller and whatever it had wired to a pin. A pin is driven
 * through the line the board uses for a level from outside, so the pin
 * controller decides what the chip sees: a level on a pin that the
 * firmware drives changes nothing, and the harness is told about it. An
 * analog level goes to the converter's input as the result it would
 * give; the firmware still has to start a conversion to see it.
 *
 * The state of the bridge is not migrated.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/module.h"
#include "qemu/uuid.h"
#include "qapi/error.h"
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
#include "hw/misc/e200_sil.h"
#include "migration/vmstate.h"
#include "system/cpus.h"
#include "system/runstate.h"

#define SIL_MAX_LINE        65536
#define SIL_MAX_DEFERRED    65536

typedef enum {
    SIL_OP_GPIO,
    SIL_OP_ANALOG,
    SIL_OP_RESET,
} E200SILOp;

struct E200SILDeferred {
    QTAILQ_ENTRY(E200SILDeferred) next;
    int64_t time_ns;
    int64_t seq;
    E200SILOp op;
    unsigned index;
    int64_t value;
};

static const char * const sil_ops[] = {
    "hello", "capabilities", "read_gpio", "drive_gpio", "drive_analog",
    "advance_time", "run_until", "reset",
};

/* Known to the protocol, not done by this version of the bridge */
static const char * const sil_unsupported[] = {
    "uart_rx", "uart_tx", "can_rx", "can_tx", "pwm_edge", "interrupt",
    "watchdog_reset",
};

static const char * const sil_events[] = {
    "ack", "error", "gpio_changed", "contention", "stopped", "reset",
};

static E200SILPin *sil_pin(E200SILState *s, unsigned n)
{
    return &g_array_index(s->pins, E200SILPin, n);
}

static E200SILAnalog *sil_analog(E200SILState *s, unsigned n)
{
    return &g_array_index(s->analogs, E200SILAnalog, n);
}

static int64_t sil_now(void)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static QDict *sil_msg(E200SILState *s, const char *event)
{
    QDict *msg = qdict_new();

    qdict_put_int(msg, "v", E200_SIL_VERSION);
    qdict_put_str(msg, "session", s->session);
    qdict_put_int(msg, "seq", s->out_seq++);
    qdict_put_int(msg, "time_ns", sil_now());
    qdict_put_str(msg, "event", event);
    return msg;
}

/* An answer to request @seq, or to a line that had no usable seq */
static QDict *sil_reply(E200SILState *s, const char *event, int64_t seq)
{
    QDict *msg = sil_msg(s, event);

    if (seq >= 0) {
        qdict_put_int(msg, "reply_to", seq);
    } else {
        qdict_put_null(msg, "reply_to");
    }
    return msg;
}

static void sil_send(E200SILState *s, QDict *msg)
{
    if (s->connected) {
        GString *line = qobject_to_json(QOBJECT(msg));

        g_string_append_c(line, '\n');
        qemu_chr_fe_write_all(&s->chr, (const uint8_t *)line->str, line->len);
        g_string_free(line, true);
    }
    qobject_unref(msg);
}

static void G_GNUC_PRINTF(4, 5) sil_error(E200SILState *s, int64_t seq,
                                          const char *code,
                                          const char *fmt, ...)
{
    QDict *msg = sil_reply(s, "error", seq);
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

static QList *sil_str_list(const char * const *str, size_t n)
{
    QList *list = qlist_new();
    size_t i;

    for (i = 0; i < n; i++) {
        qlist_append_str(list, str[i]);
    }
    return list;
}

static void sil_put_pin(QDict *msg, const E200SILPin *p)
{
    qdict_put_str(msg, "name", p->name);
    if (p->net) {
        qdict_put_str(msg, "net", p->net);
    }
    qdict_put_int(msg, "level", p->level);
    if (p->driven >= 0) {
        qdict_put_int(msg, "driven", p->driven);
    }
}

static void sil_put_capabilities(E200SILState *s, QDict *msg)
{
    QList *pins = qlist_new();
    QList *analogs = qlist_new();
    QList *modes = qlist_new();
    unsigned i;

    for (i = 0; i < s->pins->len; i++) {
        E200SILPin *p = sil_pin(s, i);
        QDict *pin = qdict_new();

        sil_put_pin(pin, p);
        qlist_append(pins, pin);
    }
    for (i = 0; i < s->analogs->len; i++) {
        E200SILAnalog *a = sil_analog(s, i);
        QDict *pin = qdict_new();

        qdict_put_str(pin, "name", a->name);
        if (a->net) {
            qdict_put_str(pin, "net", a->net);
        }
        qdict_put_int(pin, "bits", a->bits);
        qdict_put_int(pin, "vref_mv", a->vref_mv);
        qlist_append(analogs, pin);
    }
    qlist_append_str(modes, "realtime");
    qlist_append_str(modes, "deterministic");

    qdict_put_str(msg, "protocol", "e200-sil");
    qdict_put_str(msg, "machine", s->machine ?: "");
    qdict_put(msg, "time_modes", modes);
    qdict_put_str(msg, "time_mode",
                  s->deterministic ? "deterministic" : "realtime");
    /* Without -icount, virtual time follows the host between two stops */
    qdict_put_bool(msg, "icount", icount_enabled());
    qdict_put(msg, "ops", sil_str_list(sil_ops, ARRAY_SIZE(sil_ops)));
    qdict_put(msg, "events",
              sil_str_list(sil_events, ARRAY_SIZE(sil_events)));
    qdict_put(msg, "unsupported",
              sil_str_list(sil_unsupported, ARRAY_SIZE(sil_unsupported)));
    qdict_put(msg, "pins", pins);
    qdict_put(msg, "analog", analogs);
}

/* The level of a pin, from the pin controller */
static void sil_pin_in(void *opaque, int n, int level)
{
    E200SILState *s = opaque;
    E200SILPin *p = sil_pin(s, n);

    level = !!level;
    if (level == p->level) {
        return;
    }
    p->level = level;
    qemu_set_irq(p->out, level);
    if (s->connected) {
        QDict *msg = sil_msg(s, "gpio_changed");

        qdict_put_str(msg, "pin", p->name);
        if (p->net) {
            qdict_put_str(msg, "net", p->net);
        }
        qdict_put_int(msg, "level", level);
        sil_send(s, msg);
    }
}

/* Returns true if the pin did not take the level: something else drives it */
static bool sil_apply_gpio(E200SILState *s, unsigned n, int level)
{
    E200SILPin *p = sil_pin(s, n);

    p->driven = level;
    qemu_set_irq(p->drive, level);
    return level >= 0 && p->level != level;
}

/* Returns true if the level is outside what the converter can tell apart */
static bool sil_apply_analog(E200SILState *s, unsigned n, int64_t mv)
{
    E200SILAnalog *a = sil_analog(s, n);
    uint64_t max = (1ull << a->bits) - 1;
    uint64_t code = 0;

    if (mv > 0) {
        code = MIN((uint64_t)mv, a->vref_mv) * (max + 1) / a->vref_mv;
    }
    object_property_set_uint(a->obj, a->prop, MIN(code, max), &error_abort);
    return mv < 0 || mv > a->vref_mv;
}

static void sil_deferred_rearm(E200SILState *s)
{
    E200SILDeferred *d = QTAILQ_FIRST(&s->deferred);

    if (d) {
        timer_mod_ns(&s->deferred_timer, d->time_ns);
    } else {
        timer_del(&s->deferred_timer);
    }
}

static void sil_deferred_timer(void *opaque)
{
    E200SILState *s = opaque;
    int64_t now = sil_now();
    E200SILDeferred *d;

    while ((d = QTAILQ_FIRST(&s->deferred)) && d->time_ns <= now) {
        QTAILQ_REMOVE(&s->deferred, d, next);
        switch (d->op) {
        case SIL_OP_GPIO:
            if (sil_apply_gpio(s, d->index, d->value) && s->connected) {
                QDict *msg = sil_msg(s, "contention");

                qdict_put_str(msg, "pin", sil_pin(s, d->index)->name);
                sil_send(s, msg);
            }
            break;
        case SIL_OP_ANALOG:
            sil_apply_analog(s, d->index, d->value);
            break;
        case SIL_OP_RESET:
            qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_QMP_SYSTEM_RESET);
            break;
        }
        g_free(d);
    }
    sil_deferred_rearm(s);
}

static bool sil_defer(E200SILState *s, int64_t seq, int64_t when,
                      E200SILOp op, unsigned index, int64_t value)
{
    E200SILDeferred *d, *pos;
    unsigned count = 0;

    QTAILQ_FOREACH(pos, &s->deferred, next) {
        count++;
    }
    if (count >= SIL_MAX_DEFERRED) {
        sil_error(s, seq, "queue_full", "%u requests are waiting for their "
                  "time already", count);
        return false;
    }

    d = g_new0(E200SILDeferred, 1);
    d->time_ns = when;
    d->seq = seq;
    d->op = op;
    d->index = index;
    d->value = value;
    /* Requests for the same time are applied in the order they came */
    QTAILQ_FOREACH(pos, &s->deferred, next) {
        if (pos->time_ns > when) {
            break;
        }
    }
    if (pos) {
        QTAILQ_INSERT_BEFORE(pos, d, next);
    } else {
        QTAILQ_INSERT_TAIL(&s->deferred, d, next);
    }
    sil_deferred_rearm(s);
    return true;
}

/*
 * The time_ns of a request that can wait for its time. Sets @when to that
 * time, or to -1 for a request to apply at once. Returns false after
 * sending the error for a time that is past.
 */
static bool sil_when(E200SILState *s, const QDict *req, int64_t seq,
                     int64_t *when)
{
    int64_t now = sil_now();

    *when = -1;
    if (!qdict_haskey(req, "time_ns")) {
        return true;
    }
    if (!sil_get_int(req, "time_ns", when)) {
        sil_error(s, seq, "bad_request", "time_ns is not an integer");
        return false;
    }
    if (*when < now) {
        sil_error(s, seq, "late", "time_ns %" PRId64 " is before now, %"
                  PRId64, *when, now);
        return false;
    }
    if (*when == now) {
        *when = -1;
    }
    return true;
}

static void sil_op_hello(E200SILState *s, const QDict *req, int64_t seq)
{
    const char *mode = qdict_get_try_str(req, "time_mode");
    bool deterministic = s->deterministic;
    QDict *msg;

    if (qdict_haskey(req, "time_mode")) {
        if (mode && !strcmp(mode, "deterministic")) {
            deterministic = true;
        } else if (mode && !strcmp(mode, "realtime")) {
            deterministic = false;
        } else {
            sil_error(s, seq, "bad_request", "time_mode is neither "
                      "\"realtime\" nor \"deterministic\"");
            return;
        }
    }
    if (s->run_pending) {
        sil_error(s, seq, "busy", "request %" PRId64 " is still running",
                  s->run_seq);
        return;
    }
    if (deterministic && runstate_is_running()) {
        vm_stop(RUN_STATE_PAUSED);
    } else if (!deterministic && s->deterministic) {
        vm_start();
    }
    s->deterministic = deterministic;

    msg = sil_reply(s, "ack", seq);
    sil_put_capabilities(s, msg);
    sil_send(s, msg);
}

/*
 * The pin that a request names, by its name or by its net. Returns false
 * after sending the error if there is none.
 */
static bool sil_find_pin(E200SILState *s, const QDict *req, int64_t seq,
                         unsigned *n)
{
    const char *name = qdict_get_try_str(req, "pin");

    if (!name) {
        sil_error(s, seq, "bad_request", "the request names no pin");
        return false;
    }
    for (*n = 0; *n < s->pins->len; (*n)++) {
        E200SILPin *p = sil_pin(s, *n);

        if (!strcmp(name, p->name) || (p->net && !strcmp(name, p->net))) {
            return true;
        }
    }
    sil_error(s, seq, "unknown_pin", "no pin \"%s\"", name);
    return false;
}

static void sil_op_read_gpio(E200SILState *s, const QDict *req, int64_t seq)
{
    QDict *msg;
    unsigned n;

    if (!sil_find_pin(s, req, seq, &n)) {
        return;
    }
    msg = sil_reply(s, "ack", seq);
    sil_put_pin(msg, sil_pin(s, n));
    sil_send(s, msg);
}

static void sil_op_drive_gpio(E200SILState *s, const QDict *req, int64_t seq)
{
    QObject *value = qdict_get(req, "level");
    int64_t level, when;
    unsigned n;
    QDict *msg;

    if (!sil_find_pin(s, req, seq, &n)) {
        return;
    }
    /* null lets go of the pin */
    if (value && qobject_type(value) == QTYPE_QNULL) {
        level = -1;
    } else if (!sil_get_int(req, "level", &level) || level < 0 || level > 1) {
        sil_error(s, seq, "bad_request", "level is not 0, 1 or null");
        return;
    }
    if (!sil_when(s, req, seq, &when)) {
        return;
    }

    if (when >= 0) {
        if (!sil_defer(s, seq, when, SIL_OP_GPIO, n, level)) {
            return;
        }
        msg = sil_reply(s, "ack", seq);
        qdict_put_bool(msg, "scheduled", true);
    } else {
        bool contention = sil_apply_gpio(s, n, level);

        msg = sil_reply(s, "ack", seq);
        if (contention) {
            qdict_put_bool(msg, "contention", true);
        }
    }
    sil_send(s, msg);
}

static void sil_op_drive_analog(E200SILState *s, const QDict *req,
                                int64_t seq)
{
    const char *name = qdict_get_try_str(req, "pin");
    int64_t mv, when;
    unsigned n;
    QDict *msg;

    if (!name) {
        sil_error(s, seq, "bad_request", "drive_analog needs a pin");
        return;
    }
    for (n = 0; n < s->analogs->len; n++) {
        E200SILAnalog *a = sil_analog(s, n);

        if (!strcmp(name, a->name) || (a->net && !strcmp(name, a->net))) {
            break;
        }
    }
    if (n == s->analogs->len) {
        sil_error(s, seq, "unknown_pin", "no analog input \"%s\"", name);
        return;
    }
    if (!sil_get_int(req, "millivolts", &mv)) {
        sil_error(s, seq, "bad_request", "millivolts is not an integer");
        return;
    }
    if (!sil_when(s, req, seq, &when)) {
        return;
    }

    if (when >= 0) {
        if (!sil_defer(s, seq, when, SIL_OP_ANALOG, n, mv)) {
            return;
        }
        msg = sil_reply(s, "ack", seq);
        qdict_put_bool(msg, "scheduled", true);
    } else {
        bool clipped = sil_apply_analog(s, n, mv);

        msg = sil_reply(s, "ack", seq);
        if (clipped) {
            qdict_put_bool(msg, "clipped", true);
        }
    }
    sil_send(s, msg);
}

static void sil_op_reset(E200SILState *s, const QDict *req, int64_t seq)
{
    int64_t when;
    QDict *msg;

    if (!sil_when(s, req, seq, &when)) {
        return;
    }
    if (when >= 0) {
        if (!sil_defer(s, seq, when, SIL_OP_RESET, 0, 0)) {
            return;
        }
        msg = sil_reply(s, "ack", seq);
        qdict_put_bool(msg, "scheduled", true);
    } else {
        qemu_system_reset_request(SHUTDOWN_CAUSE_HOST_QMP_SYSTEM_RESET);
        msg = sil_reply(s, "ack", seq);
    }
    sil_send(s, msg);
}

/* advance_time and run_until: answered when the machine has stopped again */
static void sil_op_run(E200SILState *s, const QDict *req, int64_t seq,
                       bool until)
{
    int64_t now = sil_now();
    int64_t target;

    if (!s->deterministic) {
        sil_error(s, seq, "wrong_mode", "virtual time is stepped in the "
                  "deterministic time mode only");
        return;
    }
    if (s->run_pending) {
        sil_error(s, seq, "busy", "request %" PRId64 " is still running",
                  s->run_seq);
        return;
    }
    if (until) {
        if (!sil_get_int(req, "until_ns", &target)) {
            sil_error(s, seq, "bad_request", "until_ns is not an integer");
            return;
        }
        if (target < now) {
            sil_error(s, seq, "late", "until_ns %" PRId64 " is before now, %"
                      PRId64, target, now);
            return;
        }
    } else {
        if (!sil_get_int(req, "delta_ns", &target) || target < 0 ||
            target > INT64_MAX - now) {
            sil_error(s, seq, "bad_request", "delta_ns is not an integer "
                      "from 0 up");
            return;
        }
        target += now;
    }

    s->run_pending = true;
    s->run_seq = seq;
    s->run_target = target;
    timer_mod_ns(&s->run_timer, target);
    vm_start();
}

static void sil_run_timer(void *opaque)
{
    CPUState *cpu;

    /*
     * vm_stop() waits for the timers of the virtual clock to be done, so
     * it is not for a timer of that clock: the main loop stops the machine
     * instead. Until it gets there no instruction may run, or the machine
     * would stop past the time asked for. With -icount this timer runs in
     * the CPU's thread while the CPU executes, and the CPU leaves its loop
     * at once. While the CPU sleeps it runs in the main loop, where
     * another timer for the same time, the tick of an RTOS for one, can
     * wake the CPU up: so the CPUs are paused here.
     * The answer is sent once the machine has stopped: sil_vm_state().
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
    QDict *msg;

    if (running || !s->run_pending) {
        return;
    }
    s->run_pending = false;
    timer_del(&s->run_timer);
    if (sil_now() >= s->run_target) {
        msg = sil_reply(s, "ack", s->run_seq);
    } else {
        /* Something else stopped the machine first */
        msg = sil_reply(s, "stopped", s->run_seq);
        qdict_put_str(msg, "runstate", RunState_str(state));
    }
    sil_send(s, msg);
}

static void sil_handle_request(E200SILState *s, const QDict *req)
{
    const char *op, *session;
    int64_t v, seq;
    size_t i;

    if (!req) {
        sil_error(s, -1, "bad_json", "the line is not a JSON object");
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
        sil_error(s, seq, "bad_version", "this bridge speaks version %d",
                  E200_SIL_VERSION);
        return;
    }
    session = qdict_get_try_str(req, "session");
    if (qdict_haskey(req, "session") &&
        (!session || strcmp(session, s->session))) {
        sil_error(s, seq, "bad_session", "this session is \"%s\"",
                  s->session);
        return;
    }
    op = qdict_get_try_str(req, "op");
    if (!op) {
        sil_error(s, seq, "bad_request", "the request has no op");
        return;
    }

    if (!strcmp(op, "hello")) {
        sil_op_hello(s, req, seq);
    } else if (!strcmp(op, "capabilities")) {
        QDict *msg = sil_reply(s, "ack", seq);

        sil_put_capabilities(s, msg);
        sil_send(s, msg);
    } else if (!strcmp(op, "read_gpio")) {
        sil_op_read_gpio(s, req, seq);
    } else if (!strcmp(op, "drive_gpio")) {
        sil_op_drive_gpio(s, req, seq);
    } else if (!strcmp(op, "drive_analog")) {
        sil_op_drive_analog(s, req, seq);
    } else if (!strcmp(op, "advance_time")) {
        sil_op_run(s, req, seq, false);
    } else if (!strcmp(op, "run_until")) {
        sil_op_run(s, req, seq, true);
    } else if (!strcmp(op, "reset")) {
        sil_op_reset(s, req, seq);
    } else {
        for (i = 0; i < ARRAY_SIZE(sil_unsupported); i++) {
            if (!strcmp(op, sil_unsupported[i])) {
                sil_error(s, seq, "unsupported", "this bridge does not do "
                          "\"%s\"", op);
                return;
            }
        }
        sil_error(s, seq, "unknown_op", "no op \"%s\"", op);
    }
}

static void sil_handle_line(E200SILState *s, const char *line)
{
    QObject *obj;

    if (line[strspn(line, " \t\r")] == '\0') {
        return;
    }
    obj = qobject_from_json(line, NULL);
    sil_handle_request(s, qobject_to(QDict, obj));
    qobject_unref(obj);
}

static int sil_can_receive(void *opaque)
{
    return 4096;
}

static void sil_receive(void *opaque, const uint8_t *buf, int size)
{
    E200SILState *s = opaque;
    int i;

    for (i = 0; i < size; i++) {
        if (buf[i] != '\n') {
            if (s->line->len < SIL_MAX_LINE) {
                g_string_append_c(s->line, buf[i]);
            } else {
                s->overflow = true;
            }
            continue;
        }
        if (s->overflow) {
            sil_error(s, -1, "line_too_long", "a line has at most %d bytes",
                      SIL_MAX_LINE);
        } else {
            sil_handle_line(s, s->line->str);
        }
        g_string_truncate(s->line, 0);
        s->overflow = false;
    }
}

static void sil_event(void *opaque, QEMUChrEvent event)
{
    E200SILState *s = opaque;
    QemuUUID uuid;

    switch (event) {
    case CHR_EVENT_OPENED:
        qemu_uuid_generate(&uuid);
        g_free(s->session);
        s->session = qemu_uuid_unparse_strdup(&uuid);
        s->last_seq = -1;
        s->out_seq = 0;
        g_string_truncate(s->line, 0);
        s->overflow = false;
        s->connected = true;
        break;
    case CHR_EVENT_CLOSED:
        s->connected = false;
        /*
         * What the harness put on the pins stays there, and so do the
         * requests that wait for their time. A run it started ends here.
         */
        if (s->run_pending) {
            s->run_pending = false;
            timer_del(&s->run_timer);
            vm_stop(RUN_STATE_PAUSED);
        }
        break;
    default:
        break;
    }
}

int e200_sil_add_pin(E200SILState *s, const char *name, const char *net,
                     qemu_irq drive, bool level)
{
    E200SILPin pin = {
        .name = g_strdup(name),
        .net = g_strdup(net),
        .drive = drive,
        .level = level,
        .driven = -1,
    };

    assert(!qdev_is_realized(DEVICE(s)));
    g_array_append_val(s->pins, pin);
    return s->pins->len - 1;
}

void e200_sil_add_analog(E200SILState *s, const char *name, const char *net,
                         Object *obj, const char *prop, unsigned bits,
                         unsigned vref_mv)
{
    E200SILAnalog analog = {
        .name = g_strdup(name),
        .net = g_strdup(net),
        .obj = obj,
        .prop = g_strdup(prop),
        .bits = bits,
        .vref_mv = vref_mv,
    };

    assert(!qdev_is_realized(DEVICE(s)));
    assert(bits > 0 && bits < 32 && vref_mv > 0);
    g_array_append_val(s->analogs, analog);
}

static void sil_reset_hold(Object *obj, ResetType type)
{
    E200SILState *s = E200_SIL(obj);

    /* The pins and the inputs are the outside world: they stay */
    if (s->connected) {
        sil_send(s, sil_msg(s, "reset"));
    }
}

static void sil_realize(DeviceState *dev, Error **errp)
{
    E200SILState *s = E200_SIL(dev);
    unsigned i;

    if (!qemu_chr_fe_backend_connected(&s->chr)) {
        error_setg(errp, "e200-sil-bridge needs a chardev");
        return;
    }
    /* The arrays do not grow any more, so the lines can point into them */
    qdev_init_gpio_in_named(dev, sil_pin_in, E200_SIL_PIN_IN, s->pins->len);
    for (i = 0; i < s->pins->len; i++) {
        qdev_init_gpio_out(dev, &sil_pin(s, i)->out, 1);
    }

    timer_init_ns(&s->deferred_timer, QEMU_CLOCK_VIRTUAL, sil_deferred_timer,
                  s);
    timer_init_ns(&s->run_timer, QEMU_CLOCK_VIRTUAL, sil_run_timer, s);
    s->vmstate = qemu_add_vm_change_state_handler(sil_vm_state, s);
    qemu_chr_fe_set_handlers(&s->chr, sil_can_receive, sil_receive, sil_event,
                             NULL, s, NULL, true);
}

static void sil_init(Object *obj)
{
    E200SILState *s = E200_SIL(obj);

    s->pins = g_array_new(false, true, sizeof(E200SILPin));
    s->analogs = g_array_new(false, true, sizeof(E200SILAnalog));
    s->line = g_string_new(NULL);
    s->session = g_strdup("");
    s->last_seq = -1;
    QTAILQ_INIT(&s->deferred);
}

static const VMStateDescription sil_vmstate = {
    .name = TYPE_E200_SIL,
    .unmigratable = 1,
};

static const Property sil_properties[] = {
    DEFINE_PROP_CHR("chardev", E200SILState, chr),
    /* The name of the machine, for the capabilities */
    DEFINE_PROP_STRING("machine", E200SILState, machine),
    DEFINE_PROP_UINT32("rejected", E200SILState, rejected, 0),
};

static void sil_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "e200 software-in-the-loop I/O bridge (e200 fork)";
    dc->realize = sil_realize;
    dc->vmsd = &sil_vmstate;
    /* The board builds it: it has to be told the pins */
    dc->user_creatable = false;
    rc->phases.hold = sil_reset_hold;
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
