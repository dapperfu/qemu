/*
 * e200 laboratory devices: register maps, schedules and bus events
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * What the I2C target (e200_lab_i2c.c) and the SPI peripheral
 * (e200_lab_spi.c) share: the register map that QOM properties describe,
 * the state changes scheduled in virtual time, and the hook through which
 * a harness bridge hears what the devices saw on their buses.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/cutils.h"
#include "qapi/error.h"
#include "hw/misc/e200_lab.h"

#define E200_LAB_MAX_OBSERVERS  4
#define E200_LAB_LOG_MAX        (64 * 1024)

typedef struct ScheduledChange {
    int64_t t;
    uint32_t addr;
    uint32_t val;
} ScheduledChange;

static E200LabBusObserver *bus_observer[E200_LAB_MAX_OBSERVERS];
static void *bus_observer_opaque[E200_LAB_MAX_OBSERVERS];
static int num_bus_observers;

static bool parse_u32(const char *s, uint32_t *v)
{
    uint64_t x;

    if (qemu_strtou64(s, NULL, 0, &x) || x > UINT32_MAX) {
        return false;
    }
    *v = x;
    return true;
}

bool e200_lab_regs_init(E200LabRegs *r, uint32_t num, unsigned width,
                        const char *spec, Error **errp)
{
    uint32_t mask = MAKE_64BIT_MASK(0, width);
    g_auto(GStrv) items = NULL;
    int i;

    if (!num || width < 1 || width > 32) {
        error_setg(errp, "a register map needs registers of 1 to 32 bits");
        return false;
    }
    r->num = num;
    r->width = width;
    r->reset = g_new0(uint32_t, num);
    r->wmask = g_new(uint32_t, num);
    r->val = g_new0(uint32_t, num);
    for (i = 0; i < num; i++) {
        r->wmask[i] = mask;
    }
    if (!spec || !*spec) {
        return true;
    }
    items = g_strsplit(spec, ",", -1);
    for (i = 0; items[i]; i++) {
        g_auto(GStrv) kv = g_strsplit(items[i], "=", 2);
        g_auto(GStrv) vm = NULL;
        uint32_t addr, val, wmask = mask;

        if (!kv[0] || !kv[1] || !parse_u32(kv[0], &addr) || addr >= num) {
            error_setg(errp, "regs: \"%s\" is not ADDR=VALUE[/WMASK] with "
                       "ADDR below %u", items[i], num);
            return false;
        }
        vm = g_strsplit(kv[1], "/", 2);
        if (!parse_u32(vm[0], &val) || (vm[1] && !parse_u32(vm[1], &wmask))) {
            error_setg(errp, "regs: bad value in \"%s\"", items[i]);
            return false;
        }
        r->reset[addr] = val & mask;
        r->wmask[addr] = wmask & mask;
    }
    return true;
}

void e200_lab_regs_reset(E200LabRegs *r)
{
    memcpy(r->val, r->reset, r->num * sizeof(uint32_t));
}

uint32_t e200_lab_regs_read(E200LabRegs *r, uint32_t addr)
{
    return r->val[addr % r->num];
}

void e200_lab_regs_write(E200LabRegs *r, uint32_t addr, uint32_t val)
{
    uint32_t *reg = &r->val[addr % r->num];
    uint32_t wmask = r->wmask[addr % r->num];

    *reg = (*reg & ~wmask) | (val & wmask);
}

char *e200_lab_regs_dump(E200LabRegs *r)
{
    GString *out = g_string_new(NULL);
    uint32_t i;

    for (i = 0; i < r->num; i++) {
        if (r->val[i]) {
            g_string_append_printf(out, "%s0x%02x=0x%02x", out->len ? "," : "",
                                   i, r->val[i]);
        }
    }
    return g_string_free(out, false);
}

static void schedule_fire(void *opaque)
{
    E200LabSchedule *sch = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    while (sch->next < sch->events->len) {
        ScheduledChange *c = &g_array_index(sch->events, ScheduledChange,
                                            sch->next);

        if (sch->base + c->t > now) {
            timer_mod(sch->timer, sch->base + c->t);
            return;
        }
        sch->regs->val[c->addr] = c->val & MAKE_64BIT_MASK(0,
                                                           sch->regs->width);
        sch->next++;
    }
}

static gint cmp_change(gconstpointer a, gconstpointer b)
{
    const ScheduledChange *x = a, *y = b;

    return x->t < y->t ? -1 : x->t > y->t;
}

bool e200_lab_schedule_init(E200LabSchedule *sch, E200LabRegs *regs,
                            const char *spec, Error **errp)
{
    g_auto(GStrv) items = NULL;
    int i;

    sch->regs = regs;
    sch->events = g_array_new(false, false, sizeof(ScheduledChange));
    sch->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, schedule_fire, sch);
    if (!spec || !*spec) {
        return true;
    }
    items = g_strsplit(spec, ",", -1);
    for (i = 0; items[i]; i++) {
        g_auto(GStrv) tr = g_strsplit(items[i], "@", 2);
        g_auto(GStrv) kv = NULL;
        ScheduledChange c;
        uint64_t t;

        if (!tr[0] || !tr[1] || qemu_strtou64(tr[0], NULL, 0, &t) ||
            t > INT64_MAX) {
            error_setg(errp, "events: \"%s\" is not NS@ADDR=VALUE", items[i]);
            return false;
        }
        kv = g_strsplit(tr[1], "=", 2);
        if (!kv[0] || !kv[1] || !parse_u32(kv[0], &c.addr) ||
            !parse_u32(kv[1], &c.val) || c.addr >= regs->num) {
            error_setg(errp, "events: \"%s\" is not NS@ADDR=VALUE with ADDR "
                       "below %u", items[i], regs->num);
            return false;
        }
        c.t = t;
        g_array_append_val(sch->events, c);
    }
    g_array_sort(sch->events, cmp_change);
    return true;
}

void e200_lab_schedule_reset(E200LabSchedule *sch)
{
    sch->base = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    sch->next = 0;
    timer_del(sch->timer);
    schedule_fire(sch);
}

void e200_lab_add_bus_observer(E200LabBusObserver *cb, void *opaque)
{
    assert(num_bus_observers < E200_LAB_MAX_OBSERVERS);
    bus_observer[num_bus_observers] = cb;
    bus_observer_opaque[num_bus_observers++] = opaque;
}

void e200_lab_bus_event(Object *dev, const E200LabBusEvent *ev)
{
    g_autofree char *path = object_get_canonical_path(dev);
    E200LabBusEvent e = *ev;
    int i;

    e.device = path;
    e.t = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    for (i = 0; i < num_bus_observers; i++) {
        bus_observer[i](bus_observer_opaque[i], &e);
    }
}

int e200_lab_find_net(E200BoardState *b, const char *prop, const char *name,
                      Error **errp)
{
    int net;

    if (!name || !*name) {
        error_setg(errp, "%s: name the net (\"J5-1\", \"net:PA0\", "
                   "\"pad:PA0\")", prop);
        return -1;
    }
    net = e200_board_find_signal(b, name);
    if (net < 0) {
        error_setg(errp, "%s: the board %s Rev. %s has no net, connector "
                   "pin or pad \"%s\"", prop, b->desc->board, b->desc->rev,
                   name);
        return -1;
    }
    if (b->desc->nets[net].mv >= 0) {
        error_setg(errp, "%s: \"%s\" is the supply %s", prop, name,
                   b->desc->nets[net].name);
        return -1;
    }
    return net;
}

int e200_lab_level(E200BoardValue v)
{
    return v == E200_BOARD_HIGH ? 1 : v == E200_BOARD_LOW ? 0 : -1;
}

void e200_lab_log(GString *log, const char *fmt, ...)
{
    va_list ap;

    if (log->len > E200_LAB_LOG_MAX) {
        g_string_erase(log, 0, log->len - E200_LAB_LOG_MAX / 2);
    }
    if (log->len) {
        g_string_append_c(log, ' ');
    }
    va_start(ap, fmt);
    g_string_append_vprintf(log, fmt, ap);
    va_end(ap);
}
