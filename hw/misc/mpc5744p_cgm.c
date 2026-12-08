/*
 * MPC5744P Clock Generation Module (MC_CGM), auxiliary clock 0
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p);
 * not an upstream QEMU file. Written with AI assistance; under
 * docs/devel/code-provenance.rst it must never be submitted to upstream
 * QEMU.
 *
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 27.3.13-27.3.17 (MC_CGM_AC0_SC, _SS, _DC0-2), 13.4 (IRCOSC is
 * the system clock at power-up)
 * Table: 13-1 (MOTC_CLK, SGEN_CLK and ADC_CLK come from auxiliary clock 0
 * dividers 0, 1 and 2)
 * Implementation notes:
 *   - Auxiliary clock 0 is modelled: SELCTL picks the source, and each
 *     divider gives source / (DIV + 1) while DE is set, no clock while it
 *     is clear. All three dividers reset with DE clear (27.3.15-27.3.17),
 *     so MOTC_CLK, SGEN_CLK and ADC_CLK are off until software turns them
 *     on.
 *   - "If DE is set to 0 ..., any write access to the DIV field is
 *     ignored": a write that leaves DE clear keeps the old DIV; a write
 *     that sets DE loads DIV with it.
 *   - Byte and half-word writes to a divider "will not be loaded"; they
 *     are dropped without an error, as the manual says.
 *   - AC0_SS follows AC0_SC at once: the manual gives no switch time.
 *   - Only IRCOSC is modelled as a source. Selecting XOSC, PLL0 PHI or
 *     PLL1 PHI (PLLDIG, chapter 25; XOSC, chapter 28) stops the clock and
 *     is logged as LOG_UNIMP; so does any other MC_CGM register, which is
 *     stored and read back with no effect. The system clock (SC_*) is not
 *     modelled: the rest of the SoC runs from fixed clocks.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/qdev-clock.h"
#include "hw/misc/mpc5744p_cgm.h"
#include "migration/vmstate.h"
#include "trace.h"

/* Offsets from the MC_CGM base, as in 27.3 */
#define A_SC_DC0        0x7e8
#define A_AC0_SC        0x800
#define A_AC0_SS        0x804
#define A_AC0_DC0       0x808
#define A_AC0_DC2       0x810

#define SC_DC0_RESET    0x80010000u
#define SELCTL(v)       extract32(v, 24, 3)
#define SELCTL_MASK     0x07000000u
#define SEL_IRCOSC      0
#define DC_DE           BIT(31)

#define REG(a)          (((a) - MPC5744P_CGM_OFFSET) / 4)

/* DIV is bits 12-15 of DC0 and 11-15 of DC1 and DC2 (MSB-0) */
static const uint32_t cgm_div_mask[MPC5744P_CGM_AC0_NUM_DIV] = {
    0x000f0000, 0x001f0000, 0x001f0000,
};

static void cgm_update(MPC5744PCGMState *s)
{
    uint32_t sc = s->regs[REG(A_AC0_SC)];
    uint64_t src = 0;
    int i;

    if (SELCTL(sc) == SEL_IRCOSC) {
        src = clock_get_hz(s->ircosc);
    }
    for (i = 0; i < MPC5744P_CGM_AC0_NUM_DIV; i++) {
        uint32_t dc = s->regs[REG(A_AC0_DC0) + i];
        uint32_t div = extract32(dc, 16, 5) + 1;

        clock_update_hz(s->ac0[i], (dc & DC_DE) ? src / div : 0);
    }
}

static MemTxResult cgm_read(void *opaque, hwaddr addr, uint64_t *data,
                            unsigned size, MemTxAttrs attrs)
{
    MPC5744PCGMState *s = opaque;
    hwaddr a = addr + MPC5744P_CGM_OFFSET;
    uint32_t val;

    if (a == A_AC0_SS) {
        val = s->regs[REG(A_AC0_SC)];
    } else {
        val = s->regs[REG(a & ~3)];
    }
    *data = extract32(val, (4 - size - (a & 3)) * 8, size * 8);
    trace_mpc5744p_cgm_read(a, *data, size);
    return MEMTX_OK;
}

static MemTxResult cgm_write(void *opaque, hwaddr addr, uint64_t data,
                             unsigned size, MemTxAttrs attrs)
{
    MPC5744PCGMState *s = opaque;
    hwaddr a = addr + MPC5744P_CGM_OFFSET;
    uint32_t *reg = &s->regs[REG(a & ~3)];
    int i;

    trace_mpc5744p_cgm_write(a, data, size);
    switch (a & ~3) {
    case A_AC0_SC:
        *reg = deposit32(*reg, (4 - size - (a & 3)) * 8, size * 8, data) &
               SELCTL_MASK;
        if (SELCTL(*reg) != SEL_IRCOSC) {
            qemu_log_mask(LOG_UNIMP, "mpc5744p-cgm: auxiliary clock 0 "
                          "source %u is not modelled; MOTC_CLK, SGEN_CLK "
                          "and ADC_CLK stop\n", SELCTL(*reg));
        }
        break;
    case A_AC0_SS:
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-cgm: write to read-only "
                      "AC0_SS\n");
        break;
    case A_AC0_DC0 ... A_AC0_DC2:
        i = ((a & ~3) - A_AC0_DC0) / 4;
        if (size != 4) {
            break;      /* "the value will not be loaded" (27.3.15) */
        }
        if (data & DC_DE) {
            *reg = DC_DE | (data & cgm_div_mask[i]);
        } else {
            *reg &= ~DC_DE;
        }
        break;
    default:
        *reg = deposit32(*reg, (4 - size - (a & 3)) * 8, size * 8, data);
        qemu_log_mask(LOG_UNIMP, "mpc5744p-cgm: register 0x%03" HWADDR_PRIx
                      " is stored but not modelled\n", a & ~3);
        break;
    }
    cgm_update(s);
    return MEMTX_OK;
}

static const MemoryRegionOps cgm_ops = {
    .read_with_attrs = cgm_read,
    .write_with_attrs = cgm_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
    .impl = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

static void cgm_ircosc_update(void *opaque, ClockEvent event)
{
    cgm_update(opaque);
}

static void cgm_reset_hold(Object *obj, ResetType type)
{
    MPC5744PCGMState *s = MPC5744P_CGM(obj);

    memset(s->regs, 0, sizeof(s->regs));
    s->regs[REG(A_SC_DC0)] = SC_DC0_RESET;
    cgm_update(s);
}

static void cgm_init(Object *obj)
{
    MPC5744PCGMState *s = MPC5744P_CGM(obj);
    DeviceState *dev = DEVICE(obj);

    memory_region_init_io(&s->mmio, obj, &cgm_ops, s, TYPE_MPC5744P_CGM,
                          MPC5744P_CGM_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    s->ircosc = qdev_init_clock_in(dev, "ircosc", cgm_ircosc_update, s,
                                   ClockUpdate);
    s->ac0[0] = qdev_init_clock_out(dev, "motc-clk");
    s->ac0[1] = qdev_init_clock_out(dev, "sgen-clk");
    s->ac0[2] = qdev_init_clock_out(dev, "adc-clk");
}

static int cgm_post_load(void *opaque, int version_id)
{
    cgm_update(opaque);
    return 0;
}

static const VMStateDescription vmstate_cgm = {
    .name = TYPE_MPC5744P_CGM,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = cgm_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, MPC5744PCGMState,
                             MPC5744P_CGM_MMIO_SIZE / 4),
        VMSTATE_CLOCK(ircosc, MPC5744PCGMState),
        VMSTATE_END_OF_LIST()
    },
};

static void cgm_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "MPC5744P MC_CGM auxiliary clock 0 (e200 fork)";
    dc->vmsd = &vmstate_cgm;
    rc->phases.hold = cgm_reset_hold;
}

static const TypeInfo cgm_info = {
    .name          = TYPE_MPC5744P_CGM,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5744PCGMState),
    .instance_init = cgm_init,
    .class_init    = cgm_class_init,
};

static void cgm_register_types(void)
{
    type_register_static(&cgm_info);
}

type_init(cgm_register_types)
