/*
 * MPC5744P Software Watchdog Timer (SWT)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, Q2.
 *
 * Reference: MPC5744PRM Rev. 6 chapter 43 and 7.9.2:
 *   - seven 32-bit registers, word access only (43.3); SWT_CR resets to
 *     0xFF00011B, so the watchdog runs out of reset, soft-locked, with
 *     RIA set; SWT_TO resets to 0x0003FDE0 (261600 cycles);
 *   - the counter runs on IRCOSC (16 MHz, 7.9.2), here the "clk" input;
 *   - soft lock cleared by 0xC520 then 0xD928 written to SWT_SR (43.4.3);
 *   - fixed service sequence 0xA602, 0xB480, or keyed service with
 *     (17 * SK + 3) mod 2^16 (43.4.4); window mode (43.4.4.3);
 *   - time-out (43.4.5): with CR[ITR] = 0 a reset request, with ITR = 1
 *     an interrupt (IR[TIF]) first and a reset request on the second
 *     consecutive time-out;
 *   - invalid accesses (wrong size, reserved address, write to a read-only
 *     or locked register, wrong service value while enabled, service
 *     outside the window): a system reset if CR[RIA] and CR[WEN] are set,
 *     a bus error otherwise (43.3).
 * The reset request goes to the FCCU as NCF[14] on the chip; until the
 * FCCU exists (plan Q10) it is taken as QEMU's watchdog action
 * (-action watchdog=..., reset by default). Not modelled: the master
 * access protection bits CR[MAP0-7] and the debug and stop mode controls.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/watchdog/mpc5744p_swt.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-clock.h"
#include "migration/vmstate.h"
#include "system/watchdog.h"
#include "trace.h"

#define A_CR    0x00
#define A_IR    0x04
#define A_TO    0x08
#define A_WN    0x0C
#define A_SR    0x10
#define A_CO    0x14
#define A_SK    0x18

/* SWT_CR, LSB-0 (the RM numbers bits MSB-0) */
#define CR_WEN          BIT(0)
#define CR_FRZ          BIT(1)
#define CR_STP          BIT(2)
#define CR_SLK          BIT(4)
#define CR_HLK          BIT(5)
#define CR_ITR          BIT(6)
#define CR_WND          BIT(7)
#define CR_RIA          BIT(8)
#define CR_SMD_SHIFT    9
#define CR_SMD_MASK     (3u << CR_SMD_SHIFT)
#define CR_MAP_MASK     0xFF000000u
#define CR_MASK         0xFF0007FFu
#define CR_RESET        0xFF00011Bu

#define IR_TIF          BIT(0)

#define TO_RESET        0x0003FDE0u
#define TO_MIN          0x100       /* 43.4.1.2 */

#define SMD_FIXED       0
#define SMD_KEYED       1

#define WSC_UNLOCK1     0xC520
#define WSC_UNLOCK2     0xD928
#define WSC_SERVICE1    0xA602
#define WSC_SERVICE2    0xB480

static bool swt_locked(MPC5744PSWTState *s)
{
    return s->cr & (CR_SLK | CR_HLK);
}

static bool swt_enabled(MPC5744PSWTState *s)
{
    return s->cr & CR_WEN;
}

static uint32_t swt_period(MPC5744PSWTState *s)
{
    return MAX(s->to, TO_MIN);
}

/* Load the down counter with the time-out period and let it run */
static void swt_reload_in_transaction(MPC5744PSWTState *s)
{
    ptimer_set_limit(s->timer, swt_period(s), 1);
    ptimer_run(s->timer, 1);
}

static void swt_reload(MPC5744PSWTState *s)
{
    ptimer_transaction_begin(s->timer);
    swt_reload_in_transaction(s);
    ptimer_transaction_commit(s->timer);
}

static void swt_stop(MPC5744PSWTState *s)
{
    ptimer_transaction_begin(s->timer);
    ptimer_stop(s->timer);
    ptimer_transaction_commit(s->timer);
}

static void swt_update_irq(MPC5744PSWTState *s)
{
    qemu_set_irq(s->irq, !!(s->ir & IR_TIF));
}

static void swt_reset_request(MPC5744PSWTState *s, const char *why)
{
    trace_mpc5744p_swt_reset_request(s->name, why);
    watchdog_perform_action();
}

/* ptimer callback: runs inside a ptimer transaction */
static void swt_timeout(void *opaque)
{
    MPC5744PSWTState *s = opaque;

    trace_mpc5744p_swt_timeout(s->name, s->timed_out);
    if ((s->cr & CR_ITR) && !s->timed_out) {
        s->timed_out = true;
        s->ir |= IR_TIF;
        swt_update_irq(s);
        swt_reload_in_transaction(s);
        return;
    }
    /*
     * Keep counting, so that an -action watchdog=none run sees a time-out
     * every period; a reset reloads the counter anyway.
     */
    swt_reload_in_transaction(s);
    swt_reset_request(s, "time-out");
}

/* 43.3: an invalid access resets the chip or is a bus error */
static MemTxResult swt_invalid(MPC5744PSWTState *s, hwaddr addr,
                               const char *what)
{
    qemu_log_mask(LOG_GUEST_ERROR, "%s: invalid access at 0x%" HWADDR_PRIx
                  ": %s\n", s->name, addr, what);
    if ((s->cr & CR_RIA) && swt_enabled(s)) {
        swt_reset_request(s, what);
        return MEMTX_OK;
    }
    return MEMTX_ERROR;
}

static void swt_service(MPC5744PSWTState *s)
{
    trace_mpc5744p_swt_service(s->name);
    s->timed_out = false;
    swt_reload(s);
}

/* A write to SWT_SR: unlock sequence and service sequence (43.4.3-43.4.4) */
static MemTxResult swt_write_sr(MPC5744PSWTState *s, hwaddr addr,
                                uint32_t val)
{
    uint16_t wsc = val & 0xffff;
    unsigned smd = (s->cr & CR_SMD_MASK) >> CR_SMD_SHIFT;

    /* The unlock logic ignores service writes, and vice versa */
    if (wsc == WSC_UNLOCK1) {
        s->unlock_armed = true;
        return MEMTX_OK;
    }
    if (wsc == WSC_UNLOCK2) {
        if (s->unlock_armed) {
            s->unlock_armed = false;
            s->cr &= ~CR_SLK;
            trace_mpc5744p_swt_unlock(s->name);
        }
        return MEMTX_OK;
    }

    if (!swt_enabled(s)) {
        return MEMTX_OK;
    }
    if ((s->cr & CR_WND) && ptimer_get_count(s->timer) >= s->wn) {
        return swt_invalid(s, addr, "service outside the window");
    }

    switch (smd) {
    case SMD_FIXED:
        if (wsc == WSC_SERVICE1) {
            s->service_armed = true;
        } else if (wsc == WSC_SERVICE2) {
            if (s->service_armed) {
                s->service_armed = false;
                swt_service(s);
            }
        } else {
            return swt_invalid(s, addr, "wrong fixed service value");
        }
        return MEMTX_OK;
    case SMD_KEYED: {
        uint16_t key = (17 * s->sk + 3) & 0xffff;

        if (wsc != key) {
            return swt_invalid(s, addr, "wrong service key");
        }
        s->sk = key;
        if (s->service_armed) {
            s->service_armed = false;
            swt_service(s);
        } else {
            s->service_armed = true;
        }
        return MEMTX_OK;
    }
    default:
        /* SMD 10 and 11 are reserved: the SWT is not serviced */
        qemu_log_mask(LOG_GUEST_ERROR, "%s: SWT_CR[SMD] = %u is reserved\n",
                      s->name, smd);
        return MEMTX_OK;
    }
}

static void swt_write_cr(MPC5744PSWTState *s, uint32_t val)
{
    uint32_t old = s->cr;

    val &= CR_MASK;
    if ((val & CR_MAP_MASK) != CR_MAP_MASK) {
        qemu_log_mask(LOG_UNIMP, "%s: SWT_CR[MAP] master access "
                      "protection not modelled\n", s->name);
    }
    s->cr = val;
    if ((old ^ val) & CR_SMD_MASK) {
        s->service_armed = false;
    }
    if (!(old & CR_WEN) && (val & CR_WEN)) {
        s->timed_out = false;
        swt_reload(s);
    } else if ((old & CR_WEN) && !(val & CR_WEN)) {
        swt_stop(s);
    }
}

static MemTxResult swt_read(void *opaque, hwaddr addr, uint64_t *data,
                            unsigned size, MemTxAttrs attrs)
{
    MPC5744PSWTState *s = opaque;

    *data = 0;
    if (size != 4) {
        return swt_invalid(s, addr, "access size other than 32 bits");
    }
    switch (addr) {
    case A_CR:
        *data = s->cr;
        break;
    case A_IR:
        *data = s->ir;
        break;
    case A_TO:
        *data = s->to;
        break;
    case A_WN:
        *data = s->wn;
        break;
    case A_SR:
        *data = 0;
        break;
    case A_CO:
        /* The counter is visible only while the watchdog is disabled */
        *data = swt_enabled(s) ? 0 : ptimer_get_count(s->timer);
        break;
    case A_SK:
        *data = s->sk;
        break;
    default:
        return swt_invalid(s, addr, "reserved address");
    }
    trace_mpc5744p_swt_read(s->name, addr, *data);
    return MEMTX_OK;
}

static MemTxResult swt_write(void *opaque, hwaddr addr, uint64_t data,
                             unsigned size, MemTxAttrs attrs)
{
    MPC5744PSWTState *s = opaque;
    uint32_t val = data;

    trace_mpc5744p_swt_write(s->name, addr, val);
    if (size != 4) {
        return swt_invalid(s, addr, "access size other than 32 bits");
    }
    switch (addr) {
    case A_CR:
    case A_TO:
    case A_WN:
    case A_SK:
        if (swt_locked(s)) {
            return swt_invalid(s, addr, "write to a locked register");
        }
        break;
    default:
        break;
    }

    switch (addr) {
    case A_CR:
        swt_write_cr(s, val);
        break;
    case A_IR:
        if (val & IR_TIF) {
            s->ir &= ~IR_TIF;
            swt_update_irq(s);
        }
        break;
    case A_TO:
        s->to = val;
        break;
    case A_WN:
        s->wn = val;
        break;
    case A_SR:
        return swt_write_sr(s, addr, val);
    case A_SK:
        s->sk = val & 0xffff;
        break;
    case A_CO:
        return swt_invalid(s, addr, "write to a read-only register");
    default:
        return swt_invalid(s, addr, "reserved address");
    }
    return MEMTX_OK;
}

static const MemoryRegionOps swt_ops = {
    .read_with_attrs = swt_read,
    .write_with_attrs = swt_write,
    .endianness = DEVICE_BIG_ENDIAN,
    /* Narrow accesses reach the handlers, which treat them as invalid */
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
        .unaligned = false,
    },
    .impl = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

static void swt_reset(DeviceState *dev)
{
    MPC5744PSWTState *s = MPC5744P_SWT(dev);

    s->cr = CR_RESET;
    s->ir = 0;
    s->to = TO_RESET;
    s->wn = 0;
    s->sk = 0;
    s->unlock_armed = false;
    s->service_armed = false;
    s->timed_out = false;
    swt_update_irq(s);
    /* CR[WEN] = 1 at reset: the watchdog runs (43.4.1.1) */
    swt_reload(s);
}

static void swt_clk_update(void *opaque, ClockEvent event)
{
    MPC5744PSWTState *s = opaque;

    ptimer_transaction_begin(s->timer);
    ptimer_set_period_from_clock(s->timer, s->clk, 1);
    ptimer_transaction_commit(s->timer);
}

static void swt_init(Object *obj)
{
    MPC5744PSWTState *s = MPC5744P_SWT(obj);

    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    memory_region_init_io(&s->mmio, obj, &swt_ops, s, TYPE_MPC5744P_SWT,
                          MPC5744P_SWT_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    s->clk = qdev_init_clock_in(DEVICE(obj), "clk", swt_clk_update, s,
                                ClockUpdate);
}

static void swt_realize(DeviceState *dev, Error **errp)
{
    MPC5744PSWTState *s = MPC5744P_SWT(dev);

    if (!clock_has_source(s->clk)) {
        error_setg(errp, "%s: the clk input must be connected",
                   TYPE_MPC5744P_SWT);
        return;
    }
    s->name = object_get_canonical_path_component(OBJECT(dev));
    if (!s->name) {
        s->name = TYPE_MPC5744P_SWT;
    }
    s->timer = ptimer_init(swt_timeout, s,
                           PTIMER_POLICY_NO_IMMEDIATE_TRIGGER |
                           PTIMER_POLICY_NO_COUNTER_ROUND_DOWN);
    ptimer_transaction_begin(s->timer);
    ptimer_set_period_from_clock(s->timer, s->clk, 1);
    ptimer_transaction_commit(s->timer);
}

static void swt_unrealize(DeviceState *dev)
{
    MPC5744PSWTState *s = MPC5744P_SWT(dev);

    ptimer_free(s->timer);
}

static const VMStateDescription vmstate_swt = {
    .name = TYPE_MPC5744P_SWT,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_CLOCK(clk, MPC5744PSWTState),
        VMSTATE_PTIMER(timer, MPC5744PSWTState),
        VMSTATE_UINT32(cr, MPC5744PSWTState),
        VMSTATE_UINT32(ir, MPC5744PSWTState),
        VMSTATE_UINT32(to, MPC5744PSWTState),
        VMSTATE_UINT32(wn, MPC5744PSWTState),
        VMSTATE_UINT32(sk, MPC5744PSWTState),
        VMSTATE_BOOL(unlock_armed, MPC5744PSWTState),
        VMSTATE_BOOL(service_armed, MPC5744PSWTState),
        VMSTATE_BOOL(timed_out, MPC5744PSWTState),
        VMSTATE_END_OF_LIST()
    },
};

static void swt_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->desc = "MPC5744P software watchdog timer (e200 fork)";
    dc->realize = swt_realize;
    dc->unrealize = swt_unrealize;
    dc->vmsd = &vmstate_swt;
    device_class_set_legacy_reset(dc, swt_reset);
    set_bit(DEVICE_CATEGORY_WATCHDOG, dc->categories);
}

static const TypeInfo swt_info = {
    .name          = TYPE_MPC5744P_SWT,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5744PSWTState),
    .instance_init = swt_init,
    .class_init    = swt_class_init,
};

static void swt_register_types(void)
{
    type_register_static(&swt_info);
}

type_init(swt_register_types)
