/*
 * MPC5748G Interrupt Controller (INTC), three processors
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst). Plan: plans/qemu-mpc5744p.md,
 * Phase 11.
 *
 * Reference: MPC5748GRM Rev. 7.1 chapter 23. Processor 0 is Z4a,
 * processor 1 Z4b and processor 2 Z2 (Table 21-1 master IDs 0-2).
 *   - INTC_BCR (0x00, HVEN0/1/2), INTC_MPROT (0x04), INTC_CPR0-2 (0x10,
 *     reset 0xF), INTC_IACKR0-2 (0x20), INTC_EOIR0-2 (0x30), the byte-wide
 *     INTC_SSCIR0-23 (0x40) and the 16-bit INTC_PSR0-1023 (0x60, reset
 *     0x8000: to processor 0, priority 0);
 *   - each processor has its own request, priority and LIFO. A source is
 *     sent to every processor whose PRC_SELNn bit its PSR sets; processor
 *     n is requested while such a source has a priority above CPRn.
 *     Reading IACKRn acknowledges the highest one (the lowest vector among
 *     equals), pushes CPRn and raises it; the value read is
 *     VTBA | vector << 2. Writing EOIRn pops the LIFO (23.6.3);
 *   - software interrupts: SSCIRn[SET] sets the flag CLR, writing 1 to CLR
 *     clears it, and SET wins when both are written (23.6.12). The PSR
 *     SWTN bit of a peripheral vector is a second flag, cleared on the
 *     acknowledge by a processor it is sent to (23.6.13).
 * Not modelled: hardware vector mode (HVENn is kept and reported as
 * unimplemented), the INTC_MPROT write protection (the register keeps its
 * value) and the transfer errors of 23.6.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/intc/mpc5748g_intc.h"
#include "hw/core/irq.h"
#include "migration/vmstate.h"

#define A_BCR       0x00
#define A_MPROT     0x04
#define A_CPR       0x10
#define A_IACKR     0x20
#define A_EOIR      0x30
#define A_SSCIR     0x40
#define A_PSR       0x60
#define A_PSR_END   (A_PSR + 2 * MPC5748G_INTC_NUM_VECTORS)

#define BCR_WMASK       0x00000111u     /* HVEN2, HVEN1, HVEN0 */
#define MPROT_WMASK     0x00000031u     /* ID, MPROT */
#define CPR_PRI_MASK    0xf
#define CPR_RESET       0xf
#define IACKR_VTBA_MASK 0xfffff000u
#define SSCIR_SET       BIT(1)
#define SSCIR_CLR       BIT(0)
#define PSR_PRC_SELN(n) (0x8000 >> (n))
#define PSR_SWTN        0x0100
#define PSR_PRIN_MASK   0x000f
#define PSR_WMASK       0xe10f
#define PSR_RESET       0x8000

static bool intc_asserted(MPC5748GINTCState *s, int vec)
{
    return s->level[vec] || (s->psr[vec] & PSR_SWTN);
}

/* Highest pending vector for processor @prc above its priority, or -1 */
static int intc_pending(MPC5748GINTCState *s, int prc, int *pri)
{
    int best = -1;
    int best_pri = s->cpr[prc] & CPR_PRI_MASK;
    int i;

    for (i = 0; i < MPC5748G_INTC_NUM_VECTORS; i++) {
        int p = s->psr[i] & PSR_PRIN_MASK;

        if ((s->psr[i] & PSR_PRC_SELN(prc)) && p > best_pri &&
            intc_asserted(s, i)) {
            best = i;
            best_pri = p;
        }
    }
    if (pri) {
        *pri = best_pri;
    }
    return best;
}

static void intc_update(MPC5748GINTCState *s)
{
    int prc;

    for (prc = 0; prc < MPC5748G_INTC_NUM_PRC; prc++) {
        qemu_set_irq(s->irq[prc], intc_pending(s, prc, NULL) >= 0);
    }
}

static void intc_set_irq(void *opaque, int n, int level)
{
    MPC5748GINTCState *s = opaque;

    s->level[MPC5748G_INTC_FIRST_PERIPH + n] = !!level;
    intc_update(s);
}

static uint32_t intc_ack(MPC5748GINTCState *s, int prc)
{
    int pri;
    int vec = intc_pending(s, prc, &pri);

    if (s->bcr & BIT(4 * prc)) {
        qemu_log_mask(LOG_UNIMP, "mpc5748g-intc: hardware vector mode is "
                      "not implemented\n");
    }
    if (vec < 0) {
        /* 23.7.1: no spurious vector; the last vector is read again */
        return s->iackr[prc];
    }
    if (s->lifo_depth[prc] < MPC5748G_INTC_LIFO_DEPTH) {
        s->lifo[prc][s->lifo_depth[prc]] = s->cpr[prc] & CPR_PRI_MASK;
    }
    s->lifo_depth[prc]++;
    s->cpr[prc] = pri;
    s->psr[vec] &= ~PSR_SWTN;
    s->iackr[prc] = (s->iackr[prc] & IACKR_VTBA_MASK) | (vec << 2);
    intc_update(s);
    return s->iackr[prc];
}

static void intc_eoi(MPC5748GINTCState *s, int prc)
{
    if (s->lifo_depth[prc] == 0) {
        s->cpr[prc] = 0;
    } else {
        s->lifo_depth[prc]--;
        if (s->lifo_depth[prc] < MPC5748G_INTC_LIFO_DEPTH) {
            s->cpr[prc] = s->lifo[prc][s->lifo_depth[prc]];
        }
    }
    intc_update(s);
}

static uint8_t intc_read_byte(MPC5748GINTCState *s, hwaddr addr)
{
    if (addr >= A_SSCIR && addr < A_SSCIR + MPC5748G_INTC_NUM_SSCIR) {
        return s->level[addr - A_SSCIR] ? SSCIR_CLR : 0;
    }
    if (addr >= A_PSR && addr < A_PSR_END) {
        uint16_t psr = s->psr[(addr - A_PSR) / 2];

        return addr & 1 ? psr & 0xff : psr >> 8;
    }
    return 0;
}

static void intc_write_byte(MPC5748GINTCState *s, hwaddr addr, uint8_t val)
{
    if (addr >= A_SSCIR && addr < A_SSCIR + MPC5748G_INTC_NUM_SSCIR) {
        int n = addr - A_SSCIR;

        if (val & SSCIR_SET) {
            s->level[n] = 1;
        } else if (val & SSCIR_CLR) {
            s->level[n] = 0;
        }
    } else if (addr >= A_PSR && addr < A_PSR_END) {
        int n = (addr - A_PSR) / 2;
        uint16_t *psr = &s->psr[n];
        uint16_t wmask = PSR_WMASK;

        if (n < MPC5748G_INTC_FIRST_PERIPH) {
            wmask &= ~PSR_SWTN;     /* no SWT bit for the SSCIR vectors */
        }
        if (addr & 1) {
            *psr = (*psr & 0xff00) | val;
        } else {
            *psr = (*psr & 0x00ff) | (val << 8);
        }
        *psr &= wmask;
    }
}

static uint64_t intc_read(void *opaque, hwaddr addr, unsigned size)
{
    MPC5748GINTCState *s = opaque;
    uint64_t val = 0;
    unsigned i;
    int prc = (addr & 0xf) / 4;

    if (addr >= A_SSCIR) {
        for (i = 0; i < size; i++) {
            val = (val << 8) | intc_read_byte(s, addr + i);
        }
        return val;
    }
    if (size != 4 || (addr & 3)) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5748g-intc: %u byte read at 0x%"
                      HWADDR_PRIx "\n", size, addr);
        return 0;
    }
    switch (addr & ~0xfull) {
    case A_BCR:
        return addr == A_BCR ? s->bcr : addr == A_MPROT ? s->mprot : 0;
    case A_CPR:
        return prc < MPC5748G_INTC_NUM_PRC ? s->cpr[prc] : 0;
    case A_IACKR:
        return prc < MPC5748G_INTC_NUM_PRC ? intc_ack(s, prc) : 0;
    default:
        return 0;
    }
}

static void intc_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    MPC5748GINTCState *s = opaque;
    unsigned i;
    int prc = (addr & 0xf) / 4;

    if (addr >= A_SSCIR) {
        for (i = 0; i < size; i++) {
            intc_write_byte(s, addr + i, val >> (8 * (size - 1 - i)));
        }
        intc_update(s);
        return;
    }
    if (size != 4 || (addr & 3)) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5748g-intc: %u byte write at 0x%"
                      HWADDR_PRIx "\n", size, addr);
        return;
    }
    if (addr == A_BCR) {
        s->bcr = val & BCR_WMASK;
        if (s->bcr) {
            qemu_log_mask(LOG_UNIMP, "mpc5748g-intc: hardware vector mode "
                          "is not implemented\n");
        }
    } else if (addr == A_MPROT) {
        s->mprot = val & MPROT_WMASK;
    } else if (prc < MPC5748G_INTC_NUM_PRC) {
        switch (addr & ~0xfull) {
        case A_CPR:
            s->cpr[prc] = val & CPR_PRI_MASK;
            break;
        case A_IACKR:
            s->iackr[prc] = (s->iackr[prc] & ~IACKR_VTBA_MASK) |
                            (val & IACKR_VTBA_MASK);
            break;
        case A_EOIR:
            intc_eoi(s, prc);
            break;
        }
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

static void intc_reset_hold(Object *obj, ResetType type)
{
    MPC5748GINTCState *s = MPC5748G_INTC(obj);
    int i;

    s->bcr = 0;
    s->mprot = 0;
    for (i = 0; i < MPC5748G_INTC_NUM_PRC; i++) {
        s->cpr[i] = CPR_RESET;
        s->iackr[i] = 0;
        s->lifo_depth[i] = 0;
    }
    for (i = 0; i < MPC5748G_INTC_NUM_VECTORS; i++) {
        s->psr[i] = PSR_RESET;
    }
    /* The request lines keep their level; the software flags clear */
    memset(s->level, 0, MPC5748G_INTC_FIRST_PERIPH);
}

static void intc_reset_exit(Object *obj, ResetType type)
{
    intc_update(MPC5748G_INTC(obj));
}

static void intc_init(Object *obj)
{
    MPC5748GINTCState *s = MPC5748G_INTC(obj);
    int i;

    for (i = 0; i < MPC5748G_INTC_NUM_PRC; i++) {
        sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq[i]);
    }
    memory_region_init_io(&s->mmio, obj, &intc_ops, s, TYPE_MPC5748G_INTC,
                          MPC5748G_INTC_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    qdev_init_gpio_in(DEVICE(obj), intc_set_irq,
                      MPC5748G_INTC_NUM_VECTORS - MPC5748G_INTC_FIRST_PERIPH);
}

static const VMStateDescription vmstate_intc = {
    .name = TYPE_MPC5748G_INTC,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(bcr, MPC5748GINTCState),
        VMSTATE_UINT32(mprot, MPC5748GINTCState),
        VMSTATE_UINT32_ARRAY(cpr, MPC5748GINTCState, MPC5748G_INTC_NUM_PRC),
        VMSTATE_UINT32_ARRAY(iackr, MPC5748GINTCState,
                             MPC5748G_INTC_NUM_PRC),
        VMSTATE_UINT8_2DARRAY(lifo, MPC5748GINTCState,
                              MPC5748G_INTC_NUM_PRC,
                              MPC5748G_INTC_LIFO_DEPTH),
        VMSTATE_UINT32_ARRAY(lifo_depth, MPC5748GINTCState,
                             MPC5748G_INTC_NUM_PRC),
        VMSTATE_UINT16_ARRAY(psr, MPC5748GINTCState,
                             MPC5748G_INTC_NUM_VECTORS),
        VMSTATE_UINT8_ARRAY(level, MPC5748GINTCState,
                            MPC5748G_INTC_NUM_VECTORS),
        VMSTATE_END_OF_LIST()
    },
};

static void intc_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "MPC5748G interrupt controller (e200 fork)";
    dc->vmsd = &vmstate_intc;
    rc->phases.hold = intc_reset_hold;
    rc->phases.exit = intc_reset_exit;
}

static const TypeInfo intc_info = {
    .name          = TYPE_MPC5748G_INTC,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5748GINTCState),
    .instance_init = intc_init,
    .class_init    = intc_class_init,
};

static void intc_register_types(void)
{
    type_register_static(&intc_info);
}

type_init(intc_register_types)
