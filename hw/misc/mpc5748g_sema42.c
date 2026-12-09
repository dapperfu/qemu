/*
 * MPC5748G hardware semaphores (SEMA42)
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst). Plan: plans/qemu-mpc5744p.md,
 * Phase 11.
 *
 * Reference: MPC5748GRM Rev. 7.1 chapter 19:
 *   - GATE0-15 (0x00-0x0F, one byte each, 19.2.1): 0 is unlocked, n + 1
 *     locked by processor n. A processor locks a free gate by writing its
 *     number plus one and unlocks the gate it holds by writing 0; any
 *     other write does nothing. Wider writes are errors and change
 *     nothing;
 *   - RSTGT (0x40, 16-bit, 19.2.2 and 19.2.3): E2h in the upper byte,
 *     then 1Dh and a gate number from the same processor, clears that
 *     gate, or all of them for a number of 64 or more. A read gives the
 *     state, the processor and the last gate number.
 * The processor number is the core's index (0 Z4a, 1 Z4b, 2 Z2), which
 * is its XBAR master ID (Table 21-1). Accesses without a core, from a
 * debugger or the qtest protocol, act as processor 0, an emulator
 * convenience.
 *
 * Address: chapter 19.2 gives FC03_0000h as the base, which Table 3-5
 * gives to PFLASH; the SoC maps SEMA42 at FC03_C000h, as Table 3-5 does.
 *
 * Not modelled: the interrupt notification of SEMA4 (this chip's
 * SEMA42 has none) and transfer errors (logged as guest errors).
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/cpu.h"
#include "hw/misc/mpc5748g_sema42.h"
#include "migration/vmstate.h"

#define A_GATE      0x00
#define A_RSTGT     0x40

#define RSTGT_KEY1  0xE2
#define RSTGT_KEY2  0x1D
#define RSTGT_ALL   64

static unsigned sema42_master(void)
{
    return current_cpu ? current_cpu->cpu_index : 0;
}

static uint64_t sema42_read(void *opaque, hwaddr addr, unsigned size)
{
    MPC5748GSEMA42State *s = opaque;
    uint64_t val = 0;
    unsigned i;

    if (addr == A_RSTGT && size == 2) {
        return (s->rst_state << 12) | ((s->rst_master & 0xf) << 8) |
               s->rst_gate;
    }
    for (i = 0; i < size; i++) {
        hwaddr a = addr + i;

        val <<= 8;
        if (a < MPC5748G_SEMA42_NUM_GATES) {
            val |= s->gate[a];
        }
    }
    return val;
}

static void sema42_write_gate(MPC5748GSEMA42State *s, unsigned n,
                              uint8_t val)
{
    unsigned lock = sema42_master() + 1;

    if (s->gate[n] == 0 && val == lock) {
        s->gate[n] = lock;
    } else if (s->gate[n] == lock && val == 0) {
        s->gate[n] = 0;
    }
}

static void sema42_write_rstgt(MPC5748GSEMA42State *s, uint16_t val)
{
    unsigned master = sema42_master();
    uint8_t key = val >> 8;
    uint8_t gate = val & 0xff;

    if (key == RSTGT_KEY1) {
        s->rst_state = 1;
        s->rst_master = master;
        return;
    }
    if (key == RSTGT_KEY2 && s->rst_state == 1 && s->rst_master == master) {
        if (gate >= RSTGT_ALL) {
            memset(s->gate, 0, sizeof(s->gate));
        } else if (gate < MPC5748G_SEMA42_NUM_GATES) {
            s->gate[gate] = 0;
        }
        s->rst_gate = gate;
    }
    /* A wrong second write aborts the sequence, without an error */
    s->rst_state = 0;
}

static void sema42_write(void *opaque, hwaddr addr, uint64_t val,
                         unsigned size)
{
    MPC5748GSEMA42State *s = opaque;

    if (addr < MPC5748G_SEMA42_NUM_GATES && size == 1) {
        sema42_write_gate(s, addr, val);
    } else if (addr == A_RSTGT && size == 2) {
        sema42_write_rstgt(s, val);
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5748g-sema42: %u byte write at "
                      "0x%" HWADDR_PRIx "\n", size, addr);
    }
}

static const MemoryRegionOps sema42_ops = {
    .read = sema42_read,
    .write = sema42_write,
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

static void sema42_reset_hold(Object *obj, ResetType type)
{
    MPC5748GSEMA42State *s = MPC5748G_SEMA42(obj);

    memset(s->gate, 0, sizeof(s->gate));
    s->rst_state = 0;
    s->rst_master = 0;
    s->rst_gate = 0;
}

static void sema42_init(Object *obj)
{
    MPC5748GSEMA42State *s = MPC5748G_SEMA42(obj);

    memory_region_init_io(&s->mmio, obj, &sema42_ops, s,
                          TYPE_MPC5748G_SEMA42, MPC5748G_SEMA42_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
}

static const VMStateDescription vmstate_sema42 = {
    .name = TYPE_MPC5748G_SEMA42,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(gate, MPC5748GSEMA42State,
                            MPC5748G_SEMA42_NUM_GATES),
        VMSTATE_UINT8(rst_state, MPC5748GSEMA42State),
        VMSTATE_UINT8(rst_master, MPC5748GSEMA42State),
        VMSTATE_UINT8(rst_gate, MPC5748GSEMA42State),
        VMSTATE_END_OF_LIST()
    },
};

static void sema42_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "MPC5748G hardware semaphores (e200 fork)";
    dc->vmsd = &vmstate_sema42;
    rc->phases.hold = sema42_reset_hold;
}

static const TypeInfo sema42_info = {
    .name          = TYPE_MPC5748G_SEMA42,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5748GSEMA42State),
    .instance_init = sema42_init,
    .class_init    = sema42_class_init,
};

static void sema42_register_types(void)
{
    type_register_static(&sema42_info);
}

type_init(sema42_register_types)
