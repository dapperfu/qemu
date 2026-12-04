/*
 * MPC5744P Analog-to-Digital Converter (ADC), register stub
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, Q9.
 *
 * Reference: MPC5744PRM Rev. 6 chapter 31. This is what firmware that
 * starts a scan and reads the results needs, not a converter:
 *   - the registers keep what is written to them;
 *   - ADC_CDRn (0x100 + 4 * n) reads VALID, the result number 0 and the
 *     12-bit value of the QOM property "input[n]" (0-4095), which can be
 *     set at run time (qom-set);
 *   - ADC_CALBISTREG reads with C_T_BUSY clear: the calibration is over at
 *     once and never fails.
 * Not modelled: conversion timing, the status and interrupt registers, the
 * watchdog thresholds, CTU and injected conversions, the self test.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/module.h"
#include "hw/adc/mpc5744p_adc.h"
#include "migration/vmstate.h"

#define A_CDR           0x100
#define A_CALBISTREG    0x3a0
#define A_END           0x400

#define CDR_VALID       BIT(19)
#define CDR_CDATA_MASK  0xfff
#define CALBISTREG_BUSY BIT(15)

static uint64_t adc_read(void *opaque, hwaddr addr, unsigned size)
{
    MPC5744PADCState *s = opaque;
    hwaddr reg = addr & ~3;
    unsigned shift = 8 * (4 - size - (addr & 3));
    uint32_t val = 0;

    if (reg >= A_CDR && reg < A_CDR + 4 * MPC5744P_ADC_NUM_CHANNELS) {
        val = CDR_VALID | (s->input[(reg - A_CDR) / 4] & CDR_CDATA_MASK);
    } else if (reg == A_CALBISTREG) {
        val = s->regs[reg / 4] & ~CALBISTREG_BUSY;
    } else if (reg < A_END) {
        val = s->regs[reg / 4];
    }
    return (val >> shift) & MAKE_64BIT_MASK(0, 8 * size);
}

static void adc_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    MPC5744PADCState *s = opaque;
    hwaddr reg = addr & ~3;
    unsigned shift = 8 * (4 - size - (addr & 3));
    uint32_t mask = MAKE_64BIT_MASK(0, 8 * size) << shift;

    if (reg < A_END) {
        s->regs[reg / 4] = (s->regs[reg / 4] & ~mask) |
                           ((val << shift) & mask);
    }
}

static const MemoryRegionOps adc_ops = {
    .read = adc_read,
    .write = adc_write,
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

static void adc_reset(DeviceState *dev)
{
    MPC5744PADCState *s = MPC5744P_ADC(dev);

    /* The inputs are the outside world: they keep their values */
    memset(s->regs, 0, sizeof(s->regs));
}

static void adc_init(Object *obj)
{
    MPC5744PADCState *s = MPC5744P_ADC(obj);
    int i;

    memory_region_init_io(&s->mmio, obj, &adc_ops, s, TYPE_MPC5744P_ADC,
                          MPC5744P_ADC_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    for (i = 0; i < MPC5744P_ADC_NUM_CHANNELS; i++) {
        g_autofree char *name = g_strdup_printf("input[%d]", i);

        object_property_add_uint16_ptr(obj, name, &s->input[i],
                                       OBJ_PROP_FLAG_READWRITE);
    }
}

static const VMStateDescription vmstate_adc = {
    .name = TYPE_MPC5744P_ADC,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(regs, MPC5744PADCState, MPC5744P_ADC_NUM_REGS),
        VMSTATE_UINT16_ARRAY(input, MPC5744PADCState,
                             MPC5744P_ADC_NUM_CHANNELS),
        VMSTATE_END_OF_LIST()
    },
};

static void adc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->desc = "MPC5744P ADC register stub (e200 fork)";
    dc->vmsd = &vmstate_adc;
    device_class_set_legacy_reset(dc, adc_reset);
}

static const TypeInfo adc_info = {
    .name          = TYPE_MPC5744P_ADC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5744PADCState),
    .instance_init = adc_init,
    .class_init    = adc_class_init,
};

static void adc_register_types(void)
{
    type_register_static(&adc_info);
}

type_init(adc_register_types)
