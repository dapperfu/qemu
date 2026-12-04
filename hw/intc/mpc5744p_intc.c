/*
 * MPC5744P Interrupt Controller (INTC)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, Q7.
 *
 * Reference: MPC5744PRM Rev. 6 chapter 22:
 *   - INTC_BCR (0x00), INTC_CPR0 (0x10, resets to the highest priority),
 *     INTC_IACKR0 (0x20), INTC_EOIR0 (0x30), 8-bit INTC_SSCIR0-31 (0x40),
 *     16-bit INTC_PSR0-753 (0x60);
 *   - software vector mode: the request to the core is asserted while an
 *     enabled source has a priority above INTC_CPR0. Reading INTC_IACKR0
 *     acknowledges the highest one (the lowest vector number among equals),
 *     pushes INTC_CPR0 on the LIFO and raises it to that priority; the
 *     value read is VTBA | vector << 2. A write to INTC_EOIR0 pops the
 *     LIFO;
 *   - software interrupts: SSCIR[SET] sets the flag, SSCIR[CLR] clears it
 *     and reads back as the flag.
 * Not modelled: hardware vector mode (BCR[HVEN0] is stored and reported as
 * unimplemented), the second processor select bits of INTC_PSR, the
 * latency monitor and the INTC_MMRC register.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/intc/mpc5744p_intc.h"
#include "hw/core/irq.h"
#include "migration/vmstate.h"

#define A_BCR       0x00
#define A_CPR0      0x10
#define A_IACKR0    0x20
#define A_EOIR0     0x30
#define A_SSCIR     0x40
#define A_PSR       0x60

#define BCR_HVEN0       BIT(0)
#define CPR_PRI_MASK    0x1f
#define CPR_RESET       0x1f
#define IACKR_VTBA_MASK 0xfffff000u
#define SSCIR_SET       BIT(1)
#define SSCIR_CLR       BIT(0)
#define PSR_PRC_SELN0   0x8000
#define PSR_PRIN_MASK   0x001f
#define PSR_WMASK       0xf01f

/* Highest priority pending vector above the current priority, or -1 */
static int intc_pending(MPC5744PINTCState *s, int *pri)
{
    int best = -1;
    int best_pri = s->cpr & CPR_PRI_MASK;
    int i;

    for (i = 0; i < MPC5744P_INTC_NUM_VECTORS; i++) {
        int p = s->psr[i] & PSR_PRIN_MASK;

        if (s->level[i] && (s->psr[i] & PSR_PRC_SELN0) && p > best_pri) {
            best = i;
            best_pri = p;
        }
    }
    if (pri) {
        *pri = best_pri;
    }
    return best;
}

static void intc_update(MPC5744PINTCState *s)
{
    qemu_set_irq(s->irq, intc_pending(s, NULL) >= 0);
}

static void intc_set_irq(void *opaque, int n, int level)
{
    MPC5744PINTCState *s = opaque;

    s->level[MPC5744P_INTC_NUM_SW + n] = !!level;
    intc_update(s);
}

static uint32_t intc_ack(MPC5744PINTCState *s)
{
    int pri;
    int vec = intc_pending(s, &pri);

    if (vec < 0) {
        /* Spurious: the vector of the last acknowledge is read again */
        return s->iackr;
    }
    if (s->lifo_depth < MPC5744P_INTC_LIFO_DEPTH) {
        s->lifo[s->lifo_depth] = s->cpr & CPR_PRI_MASK;
    }
    s->lifo_depth++;
    s->cpr = pri;
    s->iackr = (s->iackr & IACKR_VTBA_MASK) | (vec << 2);
    intc_update(s);
    return s->iackr;
}

static void intc_eoi(MPC5744PINTCState *s)
{
    if (s->lifo_depth == 0) {
        s->cpr = 0;     /* an empty LIFO gives priority 0 (22.6.2.1.4) */
    } else {
        s->lifo_depth--;
        if (s->lifo_depth < MPC5744P_INTC_LIFO_DEPTH) {
            s->cpr = s->lifo[s->lifo_depth];
        }
    }
    intc_update(s);
}

static uint8_t intc_read_byte(MPC5744PINTCState *s, hwaddr addr)
{
    if (addr >= A_SSCIR && addr < A_SSCIR + MPC5744P_INTC_NUM_SW) {
        return s->level[addr - A_SSCIR] ? SSCIR_CLR : 0;
    }
    if (addr >= A_PSR && addr < A_PSR + 2 * MPC5744P_INTC_NUM_VECTORS) {
        uint16_t psr = s->psr[(addr - A_PSR) / 2];

        return addr & 1 ? psr & 0xff : psr >> 8;
    }
    return 0;
}

static void intc_write_byte(MPC5744PINTCState *s, hwaddr addr, uint8_t val)
{
    if (addr >= A_SSCIR && addr < A_SSCIR + MPC5744P_INTC_NUM_SW) {
        int n = addr - A_SSCIR;

        /* CLR wins when both are written (22.5.6) */
        if (val & SSCIR_CLR) {
            s->level[n] = 0;
        } else if (val & SSCIR_SET) {
            s->level[n] = 1;
        }
    } else if (addr >= A_PSR &&
               addr < A_PSR + 2 * MPC5744P_INTC_NUM_VECTORS) {
        uint16_t *psr = &s->psr[(addr - A_PSR) / 2];

        if (addr & 1) {
            *psr = (*psr & 0xff00) | val;
        } else {
            *psr = (*psr & 0x00ff) | (val << 8);
        }
        *psr &= PSR_WMASK;
    }
}

static uint64_t intc_read(void *opaque, hwaddr addr, unsigned size)
{
    MPC5744PINTCState *s = opaque;
    uint64_t val = 0;
    unsigned i;

    if (addr >= A_SSCIR) {
        for (i = 0; i < size; i++) {
            val = (val << 8) | intc_read_byte(s, addr + i);
        }
        return val;
    }
    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-intc: %u byte read at 0x%"
                      HWADDR_PRIx "\n", size, addr);
        return 0;
    }
    switch (addr) {
    case A_BCR:
        return s->bcr;
    case A_CPR0:
        return s->cpr;
    case A_IACKR0:
        return intc_ack(s);
    default:
        return 0;
    }
}

static void intc_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    MPC5744PINTCState *s = opaque;
    unsigned i;

    if (addr >= A_SSCIR) {
        for (i = 0; i < size; i++) {
            intc_write_byte(s, addr + i, val >> (8 * (size - 1 - i)));
        }
        intc_update(s);
        return;
    }
    if (size != 4) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-intc: %u byte write at 0x%"
                      HWADDR_PRIx "\n", size, addr);
        return;
    }
    switch (addr) {
    case A_BCR:
        s->bcr = val;
        if (val & BCR_HVEN0) {
            qemu_log_mask(LOG_UNIMP, "mpc5744p-intc: hardware vector mode "
                          "is not implemented\n");
        }
        break;
    case A_CPR0:
        s->cpr = val & CPR_PRI_MASK;
        break;
    case A_IACKR0:
        s->iackr = (s->iackr & ~IACKR_VTBA_MASK) | (val & IACKR_VTBA_MASK);
        break;
    case A_EOIR0:
        intc_eoi(s);
        break;
    default:
        break;
    }
    intc_update(s);
}

static const MemoryRegionOps intc_ops = {
    .read = intc_read,
    .write = intc_write,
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

static void intc_reset(DeviceState *dev)
{
    MPC5744PINTCState *s = MPC5744P_INTC(dev);
    int i;

    s->bcr = 0;
    s->cpr = CPR_RESET;
    s->iackr = 0;
    s->lifo_depth = 0;
    memset(s->psr, 0, sizeof(s->psr));
    /* The request lines keep their level; the software flags clear */
    for (i = 0; i < MPC5744P_INTC_NUM_SW; i++) {
        s->level[i] = 0;
    }
    intc_update(s);
}

static void intc_init(Object *obj)
{
    MPC5744PINTCState *s = MPC5744P_INTC(obj);

    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    memory_region_init_io(&s->mmio, obj, &intc_ops, s, TYPE_MPC5744P_INTC,
                          MPC5744P_INTC_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    qdev_init_gpio_in(DEVICE(obj), intc_set_irq,
                      MPC5744P_INTC_NUM_VECTORS - MPC5744P_INTC_NUM_SW);
}

static const VMStateDescription vmstate_intc = {
    .name = TYPE_MPC5744P_INTC,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(bcr, MPC5744PINTCState),
        VMSTATE_UINT32(cpr, MPC5744PINTCState),
        VMSTATE_UINT32(iackr, MPC5744PINTCState),
        VMSTATE_UINT16_ARRAY(psr, MPC5744PINTCState,
                             MPC5744P_INTC_NUM_VECTORS),
        VMSTATE_UINT8_ARRAY(level, MPC5744PINTCState,
                            MPC5744P_INTC_NUM_VECTORS),
        VMSTATE_UINT8_ARRAY(lifo, MPC5744PINTCState,
                            MPC5744P_INTC_LIFO_DEPTH),
        VMSTATE_UINT32(lifo_depth, MPC5744PINTCState),
        VMSTATE_END_OF_LIST()
    },
};

static void intc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->desc = "MPC5744P interrupt controller (e200 fork)";
    dc->vmsd = &vmstate_intc;
    device_class_set_legacy_reset(dc, intc_reset);
}

static const TypeInfo intc_info = {
    .name          = TYPE_MPC5744P_INTC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5744PINTCState),
    .instance_init = intc_init,
    .class_init    = intc_class_init,
};

static void intc_register_types(void)
{
    type_register_static(&intc_info);
}

type_init(intc_register_types)
