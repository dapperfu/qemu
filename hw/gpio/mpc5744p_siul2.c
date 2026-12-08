/*
 * MPC5744P System Integration Unit Lite2 (SIUL2)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * Reference: MPC5744PRM Rev. 6 chapter 16, the pin muxing of Table 4-7,
 * the ports without a pad of Table 4-8 and the chip configuration of 7.4.1.
 *
 * Modelled:
 *   - MIDR1/MIDR2, from the properties "midr1" and "midr2" (the defaults
 *     are the 144 LQFP, mask 1N15P values of 7.4.1.2);
 *   - MSCR0-154 and IMCR32-233. Of the pad controls OBE, ODE, IBE, PUE,
 *     PUS, INV and SSS act on the pad; the others only keep their value.
 *     The MSCR of a port that has no pad (Table 4-8) gives a bus error
 *     (4.3.5), and an SSS value that Table 4-7 has as reserved puts the
 *     pad in the null state, both buffers off (Table 4-7, footnote 1).
 *     The pads and their functions are in mpc5744p_pinmux.c.inc, which
 *     plans/tools/mpc5744p_pinmux.py writes from the manual;
 *   - GPDO, GPDI, PGPDO, PGPDI and MPGPDO, with the access sizes of
 *     16.2.13-16.2.17;
 *   - the 32 external interrupts: the REQ pads of Table 4-7, selected by
 *     IMCR173-204, edge detection (IREER0, IFEER0), DISR0, DIRER0 and the
 *     four requests to the INTC of Table 16-1.
 *
 * A pad has one "pad-in" and one "pad-out" GPIO line. The board puts a
 * level on a pad through pad-in; a negative level leaves the pad floating
 * again, which is how every pad starts. pad-out follows the level of the
 * pad: the PDO bit while SIUL2 drives the pad (OBE set, SSS = 0, and not
 * a 1 on an open-drain pad), else the level from the board, else the
 * internal pull, else 0.
 *
 * Not modelled: the glitch filters (IFER0, IFMCRn and IFCPR keep their
 * value and every edge passes), DMA requests (DIRSR0), the register
 * protection of 16.1.3, the transfer error on a reserved offset, and the
 * routing of the other modules' signals: a pad that an MSCR hands to a
 * module is not driven by that module here, and the modules do not look
 * at the IMCRs.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/gpio/mpc5744p_siul2.h"
#include "migration/vmstate.h"
#include "trace.h"

#define A_MIDR1         0x04
#define A_MIDR2         0x08
#define A_DISR0         0x10
#define A_DIRER0        0x18
#define A_DIRSR0        0x20
#define A_IREER0        0x28
#define A_IFEER0        0x30
#define A_IFER0         0x38
#define A_IFMCR         0x40
#define A_IFMCR_END     0xc0
#define A_IFCPR         0xc0
#define A_MSCR          0x240
#define A_MSCR_END      (A_MSCR + 4 * MPC5744P_SIUL2_NUM_PADS)
#define A_IMCR          0xac0
#define A_IMCR_END      (A_IMCR + 4 * MPC5744P_SIUL2_NUM_IMCR)
#define A_GPDO          0x1300
#define A_GPDO_END      0x139c
#define A_GPDI          0x1500
#define A_GPDI_END      0x159c
#define A_PGPDO         0x1700
#define A_PGPDO_END     (A_PGPDO + 2 * MPC5744P_SIUL2_NUM_PORTS)
#define A_PGPDI         0x1740
#define A_PGPDI_END     (A_PGPDI + 2 * MPC5744P_SIUL2_NUM_PORTS)
#define A_MPGPDO        0x1780
#define A_MPGPDO_END    (A_MPGPDO + 4 * MPC5744P_SIUL2_NUM_PORTS)

/* 7.4.1.2: 144 LQFP, mask set 1N15P */
#define MIDR1_RESET     0x57443413
#define MIDR2_RESET     0x39005000

#define MSCR_SRC        0x30000000
#define MSCR_OBE        0x02000000
#define MSCR_ODE        0x01000000
#define MSCR_SMC        0x00800000
#define MSCR_APC        0x00400000
#define MSCR_IBE        0x00080000
#define MSCR_HYS        0x00040000
#define MSCR_PUS        0x00020000
#define MSCR_PUE        0x00010000
#define MSCR_INV        0x00008000
#define MSCR_SSS        0x0000000f
#define MSCR_WMASK      (MSCR_SRC | MSCR_OBE | MSCR_ODE | MSCR_SMC | \
                         MSCR_APC | MSCR_IBE | MSCR_HYS | MSCR_PUS | \
                         MSCR_PUE | MSCR_INV | MSCR_SSS)
/* The register figure of 16.2.11: SMC and HYS set, the pad is hi-z */
#define MSCR_RESET      (MSCR_SMC | MSCR_HYS)

#define IMCR_INV        0x00008000
#define IMCR_SSS        0x0000000f
#define IMCR_WMASK      (IMCR_INV | IMCR_SSS)
/* IMCR173-204 connect REQ0-31 to their pads with SSS = 1 */
#define IMCR_REQ0       (173 - MPC5744P_SIUL2_IMCR_FIRST)

#define FILTER_MASK     0xf

#define EXT_LOW         0
#define EXT_HIGH        1
#define EXT_FLOAT       2

#define PAD(port, n)    MPC5744P_SIUL2_PAD(port, n)

typedef struct MPC5744PPad {
    uint8_t mscr;
    const char *name;
    uint8_t lqfp144;
    const char *bga257;
} MPC5744PPad;

typedef struct MPC5744PPadFunction {
    uint8_t mscr;
    uint8_t sss;
    const char *signal;
    const char *module;
    const char *dir;
} MPC5744PPadFunction;

#include "mpc5744p_pinmux.c.inc"

/* The pads by MSCR number, NULL where Table 4-8 has no pad */
static const MPC5744PPad *siul2_pads[MPC5744P_SIUL2_NUM_PADS];
/* The SSS values of each MSCR that select a function, one bit each */
static uint16_t siul2_sss_valid[MPC5744P_SIUL2_NUM_PADS];

static const MPC5744PPadFunction *siul2_pad_function(unsigned pad,
                                                     unsigned sss)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(mpc5744p_pad_functions); i++) {
        const MPC5744PPadFunction *f = &mpc5744p_pad_functions[i];

        if (f->mscr == pad && f->sss == sss) {
            return f;
        }
    }
    return NULL;
}

/* A reserved function leaves the pad with both buffers off */
static bool siul2_null_state(MPC5744PSIUL2State *s, unsigned pad)
{
    return !(siul2_sss_valid[pad] & (1u << (s->mscr[pad] & MSCR_SSS)));
}

/* The pad of each REQ pin (Table 4-7) */
static const uint8_t siul2_req_pad[MPC5744P_SIUL2_NUM_EIRQ] = {
    PAD('A', 0),  PAD('A', 1),  PAD('A', 2),  PAD('A', 3),
    PAD('A', 4),  PAD('A', 5),  PAD('A', 6),  PAD('A', 7),
    PAD('A', 8),  PAD('A', 10), PAD('A', 11), PAD('A', 12),
    PAD('A', 13), PAD('A', 14), PAD('A', 15), PAD('B', 0),
    PAD('B', 1),  PAD('B', 2),  PAD('B', 6),  PAD('B', 14),
    PAD('B', 15), PAD('G', 8),  PAD('C', 4),  PAD('C', 5),
    PAD('C', 6),  PAD('E', 13), PAD('E', 14), PAD('E', 15),
    PAD('F', 0),  PAD('G', 9),  PAD('F', 12), PAD('F', 13),
};

static bool siul2_pdo(MPC5744PSIUL2State *s, unsigned pad)
{
    return extract32(s->pdo[pad / 8], 7 - pad % 8, 1);
}

/* The PDO bits of byte @idx that belong to a pad */
static uint8_t siul2_pdo_mask(unsigned idx)
{
    int pads = MPC5744P_SIUL2_NUM_PADS - (int)idx * 8;

    return pads >= 8 ? 0xff : pads <= 0 ? 0 : 0xff << (8 - pads);
}

static bool siul2_resolve_pad(MPC5744PSIUL2State *s, unsigned pad)
{
    uint32_t mscr = s->mscr[pad];

    if ((mscr & MSCR_OBE) && !(mscr & MSCR_SSS)) {
        bool out = siul2_pdo(s, pad) ^ !!(mscr & MSCR_INV);

        if (!(mscr & MSCR_ODE) || !out) {
            return out;
        }
    }
    if (s->ext[pad] != EXT_FLOAT) {
        return s->ext[pad] == EXT_HIGH;
    }
    return (mscr & MSCR_PUE) && (mscr & MSCR_PUS);
}

/* What the input buffer of the pad gives the chip */
static bool siul2_pdi(MPC5744PSIUL2State *s, unsigned pad)
{
    return (s->mscr[pad] & MSCR_IBE) && !siul2_null_state(s, pad) &&
           s->level[pad];
}

bool mpc5744p_siul2_pad_level(MPC5744PSIUL2State *s, unsigned pad)
{
    assert(pad < MPC5744P_SIUL2_NUM_PADS);
    return s->level[pad];
}

static uint32_t siul2_req_inputs(MPC5744PSIUL2State *s)
{
    uint32_t req = 0;
    int i;

    for (i = 0; i < MPC5744P_SIUL2_NUM_EIRQ; i++) {
        uint32_t imcr = s->imcr[IMCR_REQ0 + i];

        if ((imcr & IMCR_SSS) == 1 &&
            siul2_pdi(s, siul2_req_pad[i]) != !!(imcr & IMCR_INV)) {
            req |= 1u << i;
        }
    }
    return req;
}

static void siul2_update_irqs(MPC5744PSIUL2State *s)
{
    /* A request selected as a DMA request does not reach the INTC */
    uint32_t pending = s->disr & s->direr & ~s->dirsr;
    int i;

    for (i = 0; i < MPC5744P_SIUL2_NUM_IRQS; i++) {
        qemu_set_irq(s->irq[i], extract32(pending, 8 * i, 8) != 0);
    }
}

/* Bring the pads, the edge flags and the requests up to date */
static void siul2_update(MPC5744PSIUL2State *s, bool detect_edges)
{
    uint32_t req;
    unsigned pad;

    for (pad = 0; pad < MPC5744P_SIUL2_NUM_PADS; pad++) {
        bool level = siul2_resolve_pad(s, pad);

        if (level != s->level[pad]) {
            s->level[pad] = level;
            trace_mpc5744p_siul2_pad('A' + pad / 16, pad % 16, level);
            qemu_set_irq(s->pad_out[pad], level);
        }
    }

    req = siul2_req_inputs(s);
    if (detect_edges) {
        uint32_t events = (req & ~s->req & s->ireer) |
                          (~req & s->req & s->ifeer);

        if (events) {
            trace_mpc5744p_siul2_eirq(events);
            s->disr |= events;
        }
    }
    s->req = req;
    siul2_update_irqs(s);
}

static void siul2_pad_in(void *opaque, int pad, int level)
{
    MPC5744PSIUL2State *s = opaque;

    s->ext[pad] = level < 0 ? EXT_FLOAT : level ? EXT_HIGH : EXT_LOW;
    siul2_update(s, true);
}

/* GPDO, GPDI, PGPDO and PGPDI are made of bytes and take any access size */
static bool siul2_is_data(hwaddr addr)
{
    return (addr >= A_GPDO && addr < A_GPDO_END) ||
           (addr >= A_GPDI && addr < A_GPDI_END) ||
           (addr >= A_PGPDO && addr < A_PGPDO_END) ||
           (addr >= A_PGPDI && addr < A_PGPDI_END);
}

static uint8_t siul2_data_read(MPC5744PSIUL2State *s, hwaddr addr)
{
    unsigned pad, idx, i;
    uint8_t val = 0;

    if (addr >= A_GPDO && addr < A_GPDO_END) {
        pad = addr - A_GPDO;
        return pad < MPC5744P_SIUL2_NUM_PADS && siul2_pdo(s, pad);
    }
    if (addr >= A_GPDI && addr < A_GPDI_END) {
        pad = addr - A_GPDI;
        return pad < MPC5744P_SIUL2_NUM_PADS && siul2_pdi(s, pad);
    }
    if (addr >= A_PGPDO && addr < A_PGPDO_END) {
        return s->pdo[addr - A_PGPDO];
    }
    if (addr >= A_PGPDI && addr < A_PGPDI_END) {
        idx = addr - A_PGPDI;
        for (i = 0; i < 8; i++) {
            pad = idx * 8 + i;
            if (pad < MPC5744P_SIUL2_NUM_PADS && siul2_pdi(s, pad)) {
                val |= 0x80 >> i;
            }
        }
    }
    return val;
}

static void siul2_data_write(MPC5744PSIUL2State *s, hwaddr addr, uint8_t val)
{
    unsigned pad, idx;

    if (addr >= A_GPDO && addr < A_GPDO_END) {
        pad = addr - A_GPDO;
        if (pad < MPC5744P_SIUL2_NUM_PADS) {
            s->pdo[pad / 8] = deposit32(s->pdo[pad / 8], 7 - pad % 8, 1,
                                        val & 1);
        }
    } else if (addr >= A_PGPDO && addr < A_PGPDO_END) {
        idx = addr - A_PGPDO;
        s->pdo[idx] = val & siul2_pdo_mask(idx);
    }
    /* GPDI and PGPDI are read-only */
}

/* The MSCR of a port without a pad: any access is a bus error (4.3.5) */
static bool siul2_no_pad(hwaddr reg)
{
    return reg >= A_MSCR && reg < A_MSCR_END &&
           !siul2_pads[(reg - A_MSCR) / 4];
}

/* Registers that take 32-bit accesses only (writes only for the MSCRs) */
static bool siul2_word_only(hwaddr reg, bool is_write)
{
    if (reg == A_MIDR1 || reg == A_MIDR2 || reg == A_IFCPR ||
        (reg >= A_IFMCR && reg < A_IFMCR_END) ||
        (reg >= A_MPGPDO && reg < A_MPGPDO_END)) {
        return true;
    }
    return is_write && ((reg >= A_MSCR && reg < A_MSCR_END) ||
                        (reg >= A_IMCR && reg < A_IMCR_END));
}

static uint32_t siul2_reg_read(MPC5744PSIUL2State *s, hwaddr reg)
{
    switch (reg) {
    case A_MIDR1:
        return s->midr1;
    case A_MIDR2:
        return s->midr2;
    case A_DISR0:
        return s->disr;
    case A_DIRER0:
        return s->direr;
    case A_DIRSR0:
        return s->dirsr;
    case A_IREER0:
        return s->ireer;
    case A_IFEER0:
        return s->ifeer;
    case A_IFER0:
        return s->ifer;
    case A_IFCPR:
        return s->ifcpr;
    case A_IFMCR ... A_IFMCR_END - 4:
        return s->ifmcr[(reg - A_IFMCR) / 4];
    case A_MSCR ... A_MSCR_END - 4:
        return s->mscr[(reg - A_MSCR) / 4];
    case A_IMCR ... A_IMCR_END - 4:
        return s->imcr[(reg - A_IMCR) / 4];
    case A_MPGPDO ... A_MPGPDO_END - 4:
        return 0;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-siul2: read of reserved "
                      "offset 0x%" HWADDR_PRIx "\n", reg);
        return 0;
    }
}

static MemTxResult siul2_read(void *opaque, hwaddr addr, uint64_t *data,
                              unsigned size, MemTxAttrs attrs)
{
    MPC5744PSIUL2State *s = opaque;
    hwaddr reg = addr & ~3;
    unsigned shift = (4 - (addr & 3) - size) * 8;
    uint32_t val = 0;
    unsigned i;

    if (siul2_no_pad(reg)) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-siul2: read of MSCR%u, "
                      "which has no pad\n", (unsigned)(reg - A_MSCR) / 4);
        return MEMTX_ERROR;
    } else if (siul2_is_data(addr)) {
        for (i = 0; i < size; i++) {
            val = (val << 8) | siul2_data_read(s, addr + i);
        }
    } else if (size != 4 && siul2_word_only(reg, false)) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-siul2: %u-byte read at 0x%"
                      HWADDR_PRIx " of a 32-bit only register\n", size, addr);
        return MEMTX_ERROR;
    } else {
        val = extract32(siul2_reg_read(s, reg), shift, size * 8);
    }
    *data = val;
    trace_mpc5744p_siul2_read(addr, size, val);
    return MEMTX_OK;
}

static void siul2_reg_write(MPC5744PSIUL2State *s, hwaddr reg, uint32_t val,
                            uint32_t bmask)
{
    const MPC5744PPadFunction *fn;
    uint32_t mask, port;
    unsigned idx;

    switch (reg) {
    case A_DISR0:
        /* Write 1 to clear */
        s->disr &= ~(val & bmask);
        break;
    case A_DIRER0:
        s->direr = (s->direr & ~bmask) | (val & bmask);
        break;
    case A_DIRSR0:
        s->dirsr = (s->dirsr & ~bmask) | (val & bmask);
        if (s->dirsr) {
            qemu_log_mask(LOG_UNIMP, "mpc5744p-siul2: DMA requests are not "
                          "modelled (DIRSR0 0x%08" PRIx32 ")\n", s->dirsr);
        }
        break;
    case A_IREER0:
        s->ireer = (s->ireer & ~bmask) | (val & bmask);
        break;
    case A_IFEER0:
        s->ifeer = (s->ifeer & ~bmask) | (val & bmask);
        break;
    case A_IFER0:
        s->ifer = (s->ifer & ~bmask) | (val & bmask);
        if (s->ifer) {
            qemu_log_mask(LOG_UNIMP, "mpc5744p-siul2: the glitch filters "
                          "are not modelled (IFER0 0x%08" PRIx32 ")\n",
                          s->ifer);
        }
        break;
    case A_IFCPR:
        s->ifcpr = val & FILTER_MASK;
        break;
    case A_IFMCR ... A_IFMCR_END - 4:
        s->ifmcr[(reg - A_IFMCR) / 4] = val & FILTER_MASK;
        break;
    case A_MSCR ... A_MSCR_END - 4:
        idx = (reg - A_MSCR) / 4;
        s->mscr[idx] = val & MSCR_WMASK;
        fn = siul2_pad_function(idx, val & MSCR_SSS);
        trace_mpc5744p_siul2_mscr(siul2_pads[idx]->name, val & MSCR_SSS,
                                  fn ? fn->signal : "reserved",
                                  fn ? fn->module : "null state");
        break;
    case A_IMCR ... A_IMCR_END - 4:
        s->imcr[(reg - A_IMCR) / 4] = val & IMCR_WMASK;
        break;
    case A_MPGPDO ... A_MPGPDO_END - 4:
        /* MASK in the upper half selects the PPDO bits to write */
        idx = (reg - A_MPGPDO) / 2;
        mask = val >> 16;
        port = ((s->pdo[idx] << 8 | s->pdo[idx + 1]) & ~mask) | (val & mask);
        s->pdo[idx] = (port >> 8) & siul2_pdo_mask(idx);
        s->pdo[idx + 1] = port & siul2_pdo_mask(idx + 1);
        break;
    case A_MIDR1:
    case A_MIDR2:
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-siul2: write to read-only "
                      "register 0x%" HWADDR_PRIx "\n", reg);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-siul2: write of reserved "
                      "offset 0x%" HWADDR_PRIx "\n", reg);
        break;
    }
}

static MemTxResult siul2_write(void *opaque, hwaddr addr, uint64_t data,
                               unsigned size, MemTxAttrs attrs)
{
    MPC5744PSIUL2State *s = opaque;
    hwaddr reg = addr & ~3;
    unsigned shift = (4 - (addr & 3) - size) * 8;
    unsigned i;

    trace_mpc5744p_siul2_write(addr, size, data);
    if (siul2_no_pad(reg)) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-siul2: write of MSCR%u, "
                      "which has no pad\n", (unsigned)(reg - A_MSCR) / 4);
        return MEMTX_ERROR;
    } else if (siul2_is_data(addr)) {
        for (i = 0; i < size; i++) {
            siul2_data_write(s, addr + i, data >> (8 * (size - 1 - i)));
        }
    } else if (size != 4 && siul2_word_only(reg, true)) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-siul2: %u-byte write at 0x%"
                      HWADDR_PRIx " of a 32-bit only register\n", size, addr);
        return MEMTX_ERROR;
    } else {
        siul2_reg_write(s, reg, data << shift,
                        MAKE_64BIT_MASK(shift, size * 8));
    }
    siul2_update(s, true);
    return MEMTX_OK;
}

static const MemoryRegionOps siul2_ops = {
    .read_with_attrs = siul2_read,
    .write_with_attrs = siul2_write,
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

static void siul2_reset_enter(Object *obj, ResetType type)
{
    MPC5744PSIUL2State *s = MPC5744P_SIUL2(obj);
    int i;

    s->disr = 0;
    s->direr = 0;
    s->dirsr = 0;
    s->ireer = 0;
    s->ifeer = 0;
    s->ifer = 0;
    s->ifcpr = 0;
    memset(s->ifmcr, 0, sizeof(s->ifmcr));
    memset(s->imcr, 0, sizeof(s->imcr));
    memset(s->pdo, 0, sizeof(s->pdo));
    for (i = 0; i < MPC5744P_SIUL2_NUM_PADS; i++) {
        s->mscr[i] = MSCR_RESET;
    }
    /* What the board puts on the pads is not the chip's to reset */
}

static void siul2_reset_hold(Object *obj, ResetType type)
{
    siul2_update(MPC5744P_SIUL2(obj), false);
}

static void siul2_init(Object *obj)
{
    MPC5744PSIUL2State *s = MPC5744P_SIUL2(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);
    DeviceState *dev = DEVICE(obj);
    int i;

    memory_region_init_io(&s->mmio, obj, &siul2_ops, s, TYPE_MPC5744P_SIUL2,
                          MPC5744P_SIUL2_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->mmio);
    for (i = 0; i < MPC5744P_SIUL2_NUM_IRQS; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
    }
    qdev_init_gpio_in_named(dev, siul2_pad_in, MPC5744P_SIUL2_PAD_IN,
                            MPC5744P_SIUL2_NUM_PADS);
    qdev_init_gpio_out_named(dev, s->pad_out, MPC5744P_SIUL2_PAD_OUT,
                             MPC5744P_SIUL2_NUM_PADS);
    memset(s->ext, EXT_FLOAT, sizeof(s->ext));
}

static const VMStateDescription vmstate_siul2 = {
    .name = TYPE_MPC5744P_SIUL2,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(disr, MPC5744PSIUL2State),
        VMSTATE_UINT32(direr, MPC5744PSIUL2State),
        VMSTATE_UINT32(dirsr, MPC5744PSIUL2State),
        VMSTATE_UINT32(ireer, MPC5744PSIUL2State),
        VMSTATE_UINT32(ifeer, MPC5744PSIUL2State),
        VMSTATE_UINT32(ifer, MPC5744PSIUL2State),
        VMSTATE_UINT32_ARRAY(ifmcr, MPC5744PSIUL2State,
                             MPC5744P_SIUL2_NUM_EIRQ),
        VMSTATE_UINT32(ifcpr, MPC5744PSIUL2State),
        VMSTATE_UINT32_ARRAY(mscr, MPC5744PSIUL2State,
                             MPC5744P_SIUL2_NUM_PADS),
        VMSTATE_UINT32_ARRAY(imcr, MPC5744PSIUL2State,
                             MPC5744P_SIUL2_NUM_IMCR),
        VMSTATE_UINT8_ARRAY(pdo, MPC5744PSIUL2State,
                            MPC5744P_SIUL2_NUM_PORTS * 2),
        VMSTATE_UINT8_ARRAY(ext, MPC5744PSIUL2State,
                            MPC5744P_SIUL2_NUM_PADS),
        VMSTATE_UINT8_ARRAY(level, MPC5744PSIUL2State,
                            MPC5744P_SIUL2_NUM_PADS),
        VMSTATE_UINT32(req, MPC5744PSIUL2State),
        VMSTATE_END_OF_LIST()
    },
};

static const Property siul2_properties[] = {
    DEFINE_PROP_UINT32("midr1", MPC5744PSIUL2State, midr1, MIDR1_RESET),
    DEFINE_PROP_UINT32("midr2", MPC5744PSIUL2State, midr2, MIDR2_RESET),
};

static void siul2_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);
    size_t i;

    for (i = 0; i < ARRAY_SIZE(mpc5744p_pads); i++) {
        siul2_pads[mpc5744p_pads[i].mscr] = &mpc5744p_pads[i];
    }
    for (i = 0; i < ARRAY_SIZE(mpc5744p_pad_functions); i++) {
        siul2_sss_valid[mpc5744p_pad_functions[i].mscr] |=
            1u << mpc5744p_pad_functions[i].sss;
    }

    dc->desc = "MPC5744P SIUL2 (e200 fork)";
    dc->vmsd = &vmstate_siul2;
    rc->phases.enter = siul2_reset_enter;
    rc->phases.hold = siul2_reset_hold;
    device_class_set_props(dc, siul2_properties);
}

static const TypeInfo siul2_info = {
    .name          = TYPE_MPC5744P_SIUL2,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5744PSIUL2State),
    .instance_init = siul2_init,
    .class_init    = siul2_class_init,
};

static void siul2_register_types(void)
{
    type_register_static(&siul2_info);
}

type_init(siul2_register_types)
