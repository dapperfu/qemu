/*
 * MPC57xx System Integration Unit Lite2 (SIUL2): MPC5744P and MPC5748G
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * Reference: MPC5744PRM Rev. 6 chapter 16, the pin muxing of Table 4-7,
 * the ports without a pad of Table 4-8 and the chip configuration of
 * 7.4.1; MPC5748GRM Rev. 7.1 chapter 15 and the IO Signal Table attached
 * to it (chapter 4).
 *
 * The two chips have the same register layout (MSCRs at 0x240, IMCRs at
 * 0xA40, GPDO at 0x1300, GPDI at 0x1500, PGPDO at 0x1700, PGPDI at 0x1740,
 * MPGPDO at 0x1780) and differ in what the class data below says: the
 * number of pads and IMCRs, the INV bits of the MPC5744P, the bus error
 * on the MSCR of a missing port (MPC5744PRM 4.3.5; MPC5748GRM 15.1.1 says
 * there is none), the 32-bit only MSCR reads of the MPC5748G (15.1.1),
 * the MIDR values and the IMCRs of the REQ pins.
 *
 * Modelled:
 *   - MIDR1/MIDR2, from the properties "midr1" and "midr2";
 *   - the MSCRs and IMCRs. Of the pad controls OBE, ODE, IBE, PUE, PUS,
 *     INV and SSS act on the pad; the others only keep their value. The
 *     pads and their functions come from the manual's pin table
 *     (mpc5744p_pinmux.c.inc, mpc5748g_pinmux.c.inc), which the scripts
 *     in plans/tools write. An SSS value the table does not have puts
 *     the pad in the null state, both buffers off (MPC5744PRM Table 4-7,
 *     footnote 1); an input-only pad (GPI) never drives;
 *   - GPDO, GPDI, PGPDO, PGPDI and MPGPDO, with the access sizes of
 *     MPC5744PRM 16.2.13-16.2.17;
 *   - the 32 external interrupts: the REQ/EIRQ inputs, selected by their
 *     IMCRs, edge detection (IREER0, IFEER0), DISR0, DIRER0 and the four
 *     requests to the INTC.
 *
 * A pad has a "pad-drive" output that tells the board what the pad puts
 * on its net (driver, pull, input buffer), and a "pad-in" input through
 * which the board gives the level of that net back. Without a board
 * that resolves the net, pad-in is negative and the level is the PDO bit
 * while the GPIO function drives the pad, else the internal pull, else
 * 0, as before there was a board model. "pad-out" follows the level.
 *
 * Module ports (MPC5744PRM Figures 16-2 and 16-3, Tables 4-7 and 4-9):
 * every module output of the pin table has an input line through which
 * the module gives its level, and every IMCR an output line with the
 * level of the pad it selects. A pad whose MSCR selects a module output
 * with OBE set drives what the module gives, after MSCR[INV]; MSCR[ODE]
 * turns a high level into an open drain. A module input follows the
 * input buffer of the pad IMCR[SSS] selects, after IMCR[INV]; SSS 0000
 * is "Disable" (Table 4-9), and so is a pad with IBE clear: the manual
 * gives no level for a disabled input, and the model gives 0. Two more
 * lines tell a module whether its output reaches any pad and whether its
 * input comes from one, which is what gates the UART and CAN traffic
 * that goes over QEMU backends instead of pin edges. A module that has
 * no model, or does not give its level, leaves its pads at DRIVE_PERIPH,
 * with no level the SIUL2 knows.
 *
 * Not modelled: the glitch filters (IFER0, IFMCRn and IFCPR keep their
 * value and every edge passes), DMA requests (DIRSR0), the register
 * protection and the transfer error on a reserved offset.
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
#include "hw/gpio/mpc57xx_siul2.h"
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
#define A_IMCR          0xa40
#define A_GPDO          0x1300
#define A_GPDI          0x1500
#define A_PGPDO         0x1700
#define A_PGPDI         0x1740
#define A_MPGPDO        0x1780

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
#define MSCR_COMMON     (MSCR_SRC | MSCR_OBE | MSCR_ODE | MSCR_SMC | \
                         MSCR_APC | MSCR_IBE | MSCR_HYS | MSCR_PUS | \
                         MSCR_PUE | MSCR_SSS)

#define IMCR_INV        0x00008000
#define IMCR_SSS        0x0000000f

#define FILTER_MASK     0xf

#define EXT_LOW         0
#define EXT_HIGH        1
#define EXT_UNDEFINED   MPC57XX_SIUL2_LEVEL_UNDEFINED
#define EXT_FLOAT       3

/* module_level[] before the module first gives a level */
#define MODULE_UNKNOWN  3
/* out_routed[], in_level[], in_routed[]: the value has been sent */
#define LINE_SENT       2

#define PAD(port, n)    MPC57XX_SIUL2_PAD(port, n)

#include "mpc5744p_pinmux.c.inc"
#include "mpc5748g_pinmux.c.inc"

static MPC57xxSIUL2Class *siul2_class(MPC57xxSIUL2State *s)
{
    return MPC57XX_SIUL2_GET_CLASS(s);
}

static unsigned siul2_num_pads(MPC57xxSIUL2State *s)
{
    return siul2_class(s)->num_pads;
}

static const MPC57xxPadFunction *siul2_pad_function(MPC57xxSIUL2Class *c,
                                                    unsigned pad,
                                                    unsigned sss)
{
    size_t i;

    for (i = 0; i < c->num_functions; i++) {
        if (c->functions[i].mscr == pad && c->functions[i].sss == sss) {
            return &c->functions[i];
        }
    }
    return NULL;
}

/* A reserved function leaves the pad with both buffers off */
static bool siul2_null_state(MPC57xxSIUL2State *s, unsigned pad)
{
    MPC57xxSIUL2Class *c = siul2_class(s);

    if (c->pad[pad] && c->pad[pad]->input_only) {
        return false;
    }
    return !(c->sss_valid[pad] & (1u << (s->mscr[pad] & MSCR_SSS)));
}

static bool siul2_pdo(MPC57xxSIUL2State *s, unsigned pad)
{
    return extract32(s->pdo[pad / 8], 7 - pad % 8, 1);
}

/* The PDO bits of byte @idx that belong to a pad */
static uint8_t siul2_pdo_mask(MPC57xxSIUL2State *s, unsigned idx)
{
    int pads = siul2_num_pads(s) - (int)idx * 8;

    return pads >= 8 ? 0xff : pads <= 0 ? 0 : 0xff << (8 - pads);
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 16.2.11 SIUL2_MSCRn (OBE, ODE, INV, SSS)
 * Table: 4-7 Pin muxing
 * Implementation notes: the output of the module that MSCR[SSS] selects
 * goes to the pad through INV ("Inverts the signal selected by SSS before
 * transmitting it to the associated destination"); with ODE set a high
 * level leaves the pad undriven. A module output that is off (a FlexPWM
 * output with its enable clear) drives nothing either.
 */
static uint8_t siul2_module_drive(MPC57xxSIUL2State *s, unsigned pad)
{
    MPC57xxSIUL2Class *c = siul2_class(s);
    uint32_t mscr = s->mscr[pad];
    int m = c->pad_module_out[pad][mscr & MSCR_SSS];
    uint8_t level = m >= 0 ? s->module_level[m] : MODULE_UNKNOWN;
    bool out;

    if (level == MODULE_UNKNOWN) {
        return MPC57XX_SIUL2_DRIVE_PERIPH;
    }
    if (level == MPC57XX_SIUL2_MODULE_HIZ) {
        return MPC57XX_SIUL2_DRIVE_MODULE | MPC57XX_SIUL2_DRIVE_NONE;
    }
    out = level ^ !!(mscr & c->mscr_wmask & MSCR_INV);
    if (!out) {
        return MPC57XX_SIUL2_DRIVE_MODULE | MPC57XX_SIUL2_DRIVE_LOW;
    }
    return MPC57XX_SIUL2_DRIVE_MODULE | ((mscr & MSCR_ODE) ?
                                         MPC57XX_SIUL2_DRIVE_NONE :
                                         MPC57XX_SIUL2_DRIVE_HIGH);
}

/* What the pad puts on its net (MPC57XX_SIUL2_DRIVE_* bits) */
static uint8_t siul2_drive(MPC57xxSIUL2State *s, unsigned pad)
{
    MPC57xxSIUL2Class *c = siul2_class(s);
    uint32_t mscr = s->mscr[pad];
    uint8_t drive = MPC57XX_SIUL2_DRIVE_NONE;

    if (!c->pad[pad]) {
        return 0;
    }
    if (siul2_null_state(s, pad)) {
        return MPC57XX_SIUL2_NULL_STATE;
    }
    if ((mscr & MSCR_OBE) && !c->pad[pad]->input_only) {
        if (mscr & MSCR_SSS) {
            drive = siul2_module_drive(s, pad);
        } else {
            bool out = siul2_pdo(s, pad) ^ !!(mscr & c->mscr_wmask &
                                              MSCR_INV);

            if (!out) {
                drive = MPC57XX_SIUL2_DRIVE_LOW;
            } else if (!(mscr & MSCR_ODE)) {
                drive = MPC57XX_SIUL2_DRIVE_HIGH;
            }
        }
    }
    if (mscr & MSCR_PUE) {
        drive |= (mscr & MSCR_PUS) ? MPC57XX_SIUL2_PULL_UP :
                                     MPC57XX_SIUL2_PULL_DOWN;
    }
    if (mscr & MSCR_IBE) {
        drive |= MPC57XX_SIUL2_IBE;
    }
    return drive;
}

/*
 * A board that resolves the net gives the level of the pad, its own drive
 * included. A level from a board that does not cannot override the GPIO
 * output; with no level at all the internal pull decides.
 */
static uint8_t siul2_level(MPC57xxSIUL2State *s, unsigned pad)
{
    uint8_t drive = s->drive[pad] & MPC57XX_SIUL2_DRIVE_MASK;

    if (s->ext[pad] == EXT_UNDEFINED) {
        return MPC57XX_SIUL2_LEVEL_UNDEFINED;
    }
    if (drive == MPC57XX_SIUL2_DRIVE_LOW || drive == MPC57XX_SIUL2_DRIVE_HIGH) {
        return drive == MPC57XX_SIUL2_DRIVE_HIGH;
    }
    if (s->ext[pad] != EXT_FLOAT) {
        return s->ext[pad];
    }
    return !!(s->drive[pad] & MPC57XX_SIUL2_PULL_UP);
}

/* What the input buffer of the pad gives the chip */
static bool siul2_pdi(MPC57xxSIUL2State *s, unsigned pad, bool firmware)
{
    if (!(s->mscr[pad] & MSCR_IBE) || siul2_null_state(s, pad) ||
        !siul2_class(s)->pad[pad]) {
        return false;
    }
    if (s->level[pad] == MPC57XX_SIUL2_LEVEL_UNDEFINED) {
        if (firmware) {
            trace_mpc57xx_siul2_undefined_read(siul2_class(s)->pad[pad]->name);
            if (s->undefined_read) {
                s->undefined_read(s->undefined_read_opaque, pad);
            }
        }
        return false;
    }
    return s->level[pad];
}

uint8_t mpc57xx_siul2_pad_level(MPC57xxSIUL2State *s, unsigned pad)
{
    assert(pad < siul2_num_pads(s));
    return s->level[pad];
}

void mpc57xx_siul2_pad_info(MPC57xxSIUL2State *s, unsigned pad,
                            MPC57xxPadInfo *info)
{
    MPC57xxSIUL2Class *c = siul2_class(s);

    assert(pad < c->num_pads);
    info->pad = c->pad[pad];
    info->mscr = s->mscr[pad];
    info->function = siul2_pad_function(c, pad, s->mscr[pad] & MSCR_SSS);
    info->drive = s->drive[pad];
    info->level = s->level[pad];
}

int mpc57xx_siul2_module_out(MPC57xxSIUL2State *s, const char *module,
                             const char *signal)
{
    MPC57xxSIUL2Class *c = siul2_class(s);
    unsigned i;

    for (i = 0; i < c->num_module_out; i++) {
        if (!strcmp(c->module_out[i]->module, module) &&
            !strcmp(c->module_out[i]->signal, signal)) {
            return i;
        }
    }
    return -1;
}

int mpc57xx_siul2_module_in(MPC57xxSIUL2State *s, const char *module,
                            const char *signal)
{
    MPC57xxSIUL2Class *c = siul2_class(s);
    size_t i;

    for (i = 0; i < c->num_inputs; i++) {
        const MPC57xxInputFunction *f = &c->inputs[i];

        if (!strcmp(f->module, module) && !strcmp(f->signal, signal) &&
            f->imcr >= c->imcr_first) {
            return f->imcr - c->imcr_first;
        }
    }
    return -1;
}

int mpc57xx_siul2_input_pad(MPC57xxSIUL2State *s, const char *module,
                            const char *signal)
{
    MPC57xxSIUL2Class *c = siul2_class(s);
    size_t i;

    for (i = 0; i < c->num_inputs; i++) {
        const MPC57xxInputFunction *f = &c->inputs[i];

        if (!strcmp(f->module, module) && !strcmp(f->signal, signal) &&
            f->imcr >= c->imcr_first &&
            (s->imcr[f->imcr - c->imcr_first] & IMCR_SSS) == f->sss) {
            return f->mscr;
        }
    }
    return -1;
}

void mpc57xx_siul2_set_undefined_read(MPC57xxSIUL2State *s,
                                      void (*cb)(void *opaque, unsigned pad),
                                      void *opaque)
{
    s->undefined_read = cb;
    s->undefined_read_opaque = opaque;
}

/* The pad that IMCRn selects with its SSS value, or -1 */
static int siul2_imcr_pad(MPC57xxSIUL2State *s, unsigned imcr)
{
    MPC57xxSIUL2Class *c = siul2_class(s);
    unsigned idx = imcr - c->imcr_first;

    return c->imcr_pad[idx][s->imcr[idx] & IMCR_SSS];
}

static uint32_t siul2_req_inputs(MPC57xxSIUL2State *s)
{
    MPC57xxSIUL2Class *c = siul2_class(s);
    uint32_t req = 0;
    int i;

    for (i = 0; i < MPC57XX_SIUL2_NUM_EIRQ; i++) {
        unsigned imcr = c->eirq_imcr + i;
        int pad = siul2_imcr_pad(s, imcr);
        bool inv = s->imcr[imcr - c->imcr_first] & c->imcr_wmask & IMCR_INV;

        if (pad >= 0 && siul2_pdi(s, pad, false) != inv) {
            req |= 1u << i;
        }
    }
    return req;
}

static void siul2_update_irqs(MPC57xxSIUL2State *s)
{
    /* A request selected as a DMA request does not reach the INTC */
    uint32_t pending = s->disr & s->direr & ~s->dirsr;
    int i;

    for (i = 0; i < MPC57XX_SIUL2_NUM_IRQS; i++) {
        qemu_set_irq(s->irq[i], extract32(pending, 8 * i, 8) != 0);
    }
}

static void siul2_send(qemu_irq irq, uint8_t *sent, bool val)
{
    if (*sent != (LINE_SENT | val)) {
        *sent = LINE_SENT | val;
        qemu_set_irq(irq, val);
    }
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 16.2.11 SIUL2_MSCRn, 16.2.12 SIUL2_IMCRn, 4.3.6 Peripheral
 * input muxing
 * Table: 4-7 Pin muxing, 4-9 Peripheral muxing, 4-17 IMCR defaults
 * Implementation notes: a module output reaches a pad when the pad's
 * MSCR[SSS] selects it and OBE is set; a module input comes from the pad
 * its IMCR[SSS] selects, through that pad's input buffer (IBE) and
 * IMCR[INV]. IMCR[SSS] 0000, the reset value, is "Disable".
 */
static void siul2_update_modules(MPC57xxSIUL2State *s)
{
    MPC57xxSIUL2Class *c = siul2_class(s);
    bool routed[MPC57XX_SIUL2_MAX_MODULE_OUT] = { false };
    unsigned pad, i;

    for (pad = 0; pad < c->num_pads; pad++) {
        uint32_t mscr = s->mscr[pad];
        int m = c->pad_module_out[pad][mscr & MSCR_SSS];

        if (m >= 0 && c->pad[pad] && (mscr & MSCR_OBE) &&
            !c->pad[pad]->input_only && !siul2_null_state(s, pad)) {
            routed[m] = true;
        }
    }
    for (i = 0; i < c->num_module_out; i++) {
        siul2_send(s->module_out_routed[i], &s->out_routed[i], routed[i]);
    }
    for (i = 0; i < c->num_imcr; i++) {
        int p = c->imcr_pad[i][s->imcr[i] & IMCR_SSS];
        bool in = p >= 0 && (s->mscr[p] & MSCR_IBE) &&
                  !siul2_null_state(s, p);
        bool inv = s->imcr[i] & c->imcr_wmask & IMCR_INV;

        siul2_send(s->module_in_routed[i], &s->in_routed[i], in);
        siul2_send(s->module_in[i], &s->in_level[i],
                   in && (siul2_pdi(s, p, false) != inv));
    }
}

/*
 * Bring the pads, the module ports, the edge flags and the requests up
 * to date. Telling the board what a pad drives can make the board give a
 * new level back at once, through pad-in, and a module told of a new
 * input can give a new output: either only asks for another pass.
 */
static void siul2_update(MPC57xxSIUL2State *s, bool detect_edges)
{
    unsigned pad, n = siul2_num_pads(s);
    uint32_t req;

    if (s->updating) {
        s->update_again = true;
        return;
    }
    s->updating = true;
    do {
        s->update_again = false;
        for (pad = 0; pad < n; pad++) {
            uint8_t drive = siul2_drive(s, pad);

            if (drive != s->drive[pad]) {
                s->drive[pad] = drive;
                qemu_set_irq(s->pad_drive[pad], drive);
            }
        }
        for (pad = 0; pad < n; pad++) {
            uint8_t level = siul2_level(s, pad);

            if (level != s->level[pad]) {
                s->level[pad] = level;
                trace_mpc57xx_siul2_pad('A' + pad / 16, pad % 16, level);
                qemu_set_irq(s->pad_out[pad],
                             level == MPC57XX_SIUL2_LEVEL_UNDEFINED ? 0 :
                             level);
            }
        }
        siul2_update_modules(s);
    } while (s->update_again);
    s->updating = false;

    req = siul2_req_inputs(s);
    if (detect_edges) {
        uint32_t events = (req & ~s->req & s->ireer) |
                          (~req & s->req & s->ifeer);

        if (events) {
            trace_mpc57xx_siul2_eirq(events);
            s->disr |= events;
        }
    }
    s->req = req;
    siul2_update_irqs(s);
}

static void siul2_pad_in(void *opaque, int pad, int level)
{
    MPC57xxSIUL2State *s = opaque;

    if (level < 0) {
        s->ext[pad] = EXT_FLOAT;
    } else if (level == MPC57XX_SIUL2_LEVEL_UNDEFINED) {
        s->ext[pad] = EXT_UNDEFINED;
    } else {
        s->ext[pad] = level ? EXT_HIGH : EXT_LOW;
    }
    siul2_update(s, true);
}

static void siul2_module_out_in(void *opaque, int n, int level)
{
    MPC57xxSIUL2State *s = opaque;
    uint8_t v = level == MPC57XX_SIUL2_MODULE_HIZ ? MPC57XX_SIUL2_MODULE_HIZ :
                !!level;

    if (s->module_level[n] != v) {
        s->module_level[n] = v;
        siul2_update(s, true);
    }
}

static hwaddr siul2_end(MPC57xxSIUL2State *s, hwaddr base, unsigned width,
                        unsigned count)
{
    return base + width * count;
}

static bool siul2_in(MPC57xxSIUL2State *s, hwaddr addr, hwaddr base,
                     unsigned width, unsigned count)
{
    return addr >= base && addr < siul2_end(s, base, width, count);
}

/* GPDO, GPDI, PGPDO and PGPDI are made of bytes and take any access size */
static bool siul2_is_data(MPC57xxSIUL2State *s, hwaddr addr)
{
    unsigned pads = siul2_num_pads(s), ports = siul2_class(s)->num_ports;

    return siul2_in(s, addr, A_GPDO, 1, ROUND_UP(pads, 4)) ||
           siul2_in(s, addr, A_GPDI, 1, ROUND_UP(pads, 4)) ||
           siul2_in(s, addr, A_PGPDO, 2, ports) ||
           siul2_in(s, addr, A_PGPDI, 2, ports);
}

static uint8_t siul2_data_read(MPC57xxSIUL2State *s, hwaddr addr)
{
    unsigned pad, idx, i, n = siul2_num_pads(s);
    unsigned ports = siul2_class(s)->num_ports;
    uint8_t val = 0;

    if (siul2_in(s, addr, A_GPDO, 1, ROUND_UP(n, 4))) {
        pad = addr - A_GPDO;
        return pad < n && siul2_pdo(s, pad);
    }
    if (siul2_in(s, addr, A_GPDI, 1, ROUND_UP(n, 4))) {
        pad = addr - A_GPDI;
        return pad < n && siul2_pdi(s, pad, true);
    }
    if (siul2_in(s, addr, A_PGPDO, 2, ports)) {
        return s->pdo[addr - A_PGPDO];
    }
    if (siul2_in(s, addr, A_PGPDI, 2, ports)) {
        idx = addr - A_PGPDI;
        for (i = 0; i < 8; i++) {
            pad = idx * 8 + i;
            if (pad < n && siul2_pdi(s, pad, true)) {
                val |= 0x80 >> i;
            }
        }
    }
    return val;
}

static void siul2_data_write(MPC57xxSIUL2State *s, hwaddr addr, uint8_t val)
{
    unsigned pad, idx, n = siul2_num_pads(s);

    if (siul2_in(s, addr, A_GPDO, 1, ROUND_UP(n, 4))) {
        pad = addr - A_GPDO;
        if (pad < n) {
            s->pdo[pad / 8] = deposit32(s->pdo[pad / 8], 7 - pad % 8, 1,
                                        val & 1);
        }
    } else if (siul2_in(s, addr, A_PGPDO, 2, siul2_class(s)->num_ports)) {
        idx = addr - A_PGPDO;
        s->pdo[idx] = val & siul2_pdo_mask(s, idx);
    }
    /* GPDI and PGPDI are read-only */
}

static bool siul2_is_mscr(MPC57xxSIUL2State *s, hwaddr reg)
{
    return siul2_in(s, reg, A_MSCR, 4, siul2_num_pads(s));
}

static bool siul2_is_imcr(MPC57xxSIUL2State *s, hwaddr reg)
{
    MPC57xxSIUL2Class *c = siul2_class(s);

    return siul2_in(s, reg, A_IMCR + 4 * c->imcr_first, 4, c->num_imcr);
}

static bool siul2_is_mpgpdo(MPC57xxSIUL2State *s, hwaddr reg)
{
    return siul2_in(s, reg, A_MPGPDO, 4, siul2_class(s)->num_ports);
}

/* The MSCR of a port without a pad: any access is a bus error (4.3.5) */
static bool siul2_no_pad(MPC57xxSIUL2State *s, hwaddr reg)
{
    MPC57xxSIUL2Class *c = siul2_class(s);

    return c->no_pad_error && siul2_is_mscr(s, reg) &&
           !c->pad[(reg - A_MSCR) / 4];
}

/* Registers that take 32-bit accesses only */
static bool siul2_word_only(MPC57xxSIUL2State *s, hwaddr reg, bool is_write)
{
    if (reg == A_MIDR1 || reg == A_MIDR2 || reg == A_IFCPR ||
        (reg >= A_IFMCR && reg < A_IFMCR_END) || siul2_is_mpgpdo(s, reg)) {
        return true;
    }
    if (siul2_is_mscr(s, reg)) {
        return is_write || siul2_class(s)->mscr_word_read;
    }
    return is_write && siul2_is_imcr(s, reg);
}

static uint32_t siul2_reg_read(MPC57xxSIUL2State *s, hwaddr reg)
{
    MPC57xxSIUL2Class *c = siul2_class(s);

    if (siul2_is_mscr(s, reg)) {
        return s->mscr[(reg - A_MSCR) / 4];
    }
    if (siul2_is_imcr(s, reg)) {
        return s->imcr[(reg - A_IMCR) / 4 - c->imcr_first];
    }
    if (siul2_is_mpgpdo(s, reg)) {
        return 0;
    }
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
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s-siul2: read of reserved offset "
                      "0x%" HWADDR_PRIx "\n", c->chip, reg);
        return 0;
    }
}

static MemTxResult siul2_read(void *opaque, hwaddr addr, uint64_t *data,
                              unsigned size, MemTxAttrs attrs)
{
    MPC57xxSIUL2State *s = opaque;
    hwaddr reg = addr & ~3;
    unsigned shift = (4 - (addr & 3) - size) * 8;
    uint32_t val = 0;
    unsigned i;

    if (siul2_no_pad(s, reg)) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s-siul2: read of MSCR%u, which has "
                      "no pad\n", siul2_class(s)->chip,
                      (unsigned)(reg - A_MSCR) / 4);
        return MEMTX_ERROR;
    } else if (siul2_is_data(s, addr)) {
        for (i = 0; i < size; i++) {
            val = (val << 8) | siul2_data_read(s, addr + i);
        }
    } else if (size != 4 && siul2_word_only(s, reg, false)) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s-siul2: %u-byte read at 0x%"
                      HWADDR_PRIx " of a 32-bit only register\n",
                      siul2_class(s)->chip, size, addr);
        return MEMTX_ERROR;
    } else {
        val = extract32(siul2_reg_read(s, reg), shift, size * 8);
    }
    *data = val;
    trace_mpc57xx_siul2_read(addr, size, val);
    return MEMTX_OK;
}

static void siul2_reg_write(MPC57xxSIUL2State *s, hwaddr reg, uint32_t val,
                            uint32_t bmask)
{
    MPC57xxSIUL2Class *c = siul2_class(s);
    const MPC57xxPadFunction *fn;
    uint32_t mask, port;
    unsigned idx;

    if (siul2_is_mscr(s, reg)) {
        idx = (reg - A_MSCR) / 4;
        s->mscr[idx] = val & c->mscr_wmask;
        if (c->pad[idx]) {
            fn = siul2_pad_function(c, idx, val & MSCR_SSS);
            trace_mpc57xx_siul2_mscr(c->pad[idx]->name, val & MSCR_SSS,
                                     fn ? fn->signal : "reserved",
                                     fn ? fn->module : "null state");
        }
        return;
    }
    if (siul2_is_imcr(s, reg)) {
        s->imcr[(reg - A_IMCR) / 4 - c->imcr_first] = val & c->imcr_wmask;
        return;
    }
    if (siul2_is_mpgpdo(s, reg)) {
        /* MASK in the upper half selects the PPDO bits to write */
        idx = (reg - A_MPGPDO) / 2;
        mask = val >> 16;
        port = ((s->pdo[idx] << 8 | s->pdo[idx + 1]) & ~mask) | (val & mask);
        s->pdo[idx] = (port >> 8) & siul2_pdo_mask(s, idx);
        s->pdo[idx + 1] = port & siul2_pdo_mask(s, idx + 1);
        return;
    }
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
            qemu_log_mask(LOG_UNIMP, "%s-siul2: DMA requests are not "
                          "modelled (DIRSR0 0x%08" PRIx32 ")\n", c->chip,
                          s->dirsr);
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
            qemu_log_mask(LOG_UNIMP, "%s-siul2: the glitch filters are not "
                          "modelled (IFER0 0x%08" PRIx32 ")\n", c->chip,
                          s->ifer);
        }
        break;
    case A_IFCPR:
        s->ifcpr = val & FILTER_MASK;
        break;
    case A_IFMCR ... A_IFMCR_END - 4:
        s->ifmcr[(reg - A_IFMCR) / 4] = val & FILTER_MASK;
        break;
    case A_MIDR1:
    case A_MIDR2:
        qemu_log_mask(LOG_GUEST_ERROR, "%s-siul2: write to read-only "
                      "register 0x%" HWADDR_PRIx "\n", c->chip, reg);
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s-siul2: write of reserved offset "
                      "0x%" HWADDR_PRIx "\n", c->chip, reg);
        break;
    }
}

static MemTxResult siul2_write(void *opaque, hwaddr addr, uint64_t data,
                               unsigned size, MemTxAttrs attrs)
{
    MPC57xxSIUL2State *s = opaque;
    hwaddr reg = addr & ~3;
    unsigned shift = (4 - (addr & 3) - size) * 8;
    unsigned i;

    trace_mpc57xx_siul2_write(addr, size, data);
    if (siul2_no_pad(s, reg)) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s-siul2: write of MSCR%u, which "
                      "has no pad\n", siul2_class(s)->chip,
                      (unsigned)(reg - A_MSCR) / 4);
        return MEMTX_ERROR;
    } else if (siul2_is_data(s, addr)) {
        for (i = 0; i < size; i++) {
            siul2_data_write(s, addr + i, data >> (8 * (size - 1 - i)));
        }
    } else if (size != 4 && siul2_word_only(s, reg, true)) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s-siul2: %u-byte write at 0x%"
                      HWADDR_PRIx " of a 32-bit only register\n",
                      siul2_class(s)->chip, size, addr);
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
    MPC57xxSIUL2State *s = MPC57XX_SIUL2(obj);
    MPC57xxSIUL2Class *c = siul2_class(s);
    unsigned i;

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
    for (i = 0; i < c->num_pads; i++) {
        s->mscr[i] = c->pad[i] ? c->mscr_reset : 0;
    }
    /* Send every module port line again in the hold phase */
    memset(s->out_routed, 0, sizeof(s->out_routed));
    memset(s->in_level, 0, sizeof(s->in_level));
    memset(s->in_routed, 0, sizeof(s->in_routed));
    /*
     * What the board puts on the pads, and what the modules give, is not
     * the SIUL2's to reset
     */
}

static void siul2_reset_hold(Object *obj, ResetType type)
{
    siul2_update(MPC57XX_SIUL2(obj), false);
}

static void siul2_init(Object *obj)
{
    MPC57xxSIUL2State *s = MPC57XX_SIUL2(obj);
    MPC57xxSIUL2Class *c = siul2_class(s);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);
    DeviceState *dev = DEVICE(obj);
    int i;

    memory_region_init_io(&s->mmio, obj, &siul2_ops, s,
                          object_get_typename(obj), MPC57XX_SIUL2_MMIO_SIZE);
    sysbus_init_mmio(sbd, &s->mmio);
    for (i = 0; i < MPC57XX_SIUL2_NUM_IRQS; i++) {
        sysbus_init_irq(sbd, &s->irq[i]);
    }
    qdev_init_gpio_in_named(dev, siul2_pad_in, MPC57XX_SIUL2_PAD_IN,
                            c->num_pads);
    qdev_init_gpio_out_named(dev, s->pad_out, MPC57XX_SIUL2_PAD_OUT,
                             c->num_pads);
    qdev_init_gpio_out_named(dev, s->pad_drive, MPC57XX_SIUL2_PAD_DRIVE,
                             c->num_pads);
    qdev_init_gpio_in_named(dev, siul2_module_out_in,
                            MPC57XX_SIUL2_MODULE_OUT, c->num_module_out);
    qdev_init_gpio_out_named(dev, s->module_out_routed,
                             MPC57XX_SIUL2_MODULE_OUT_ROUTED,
                             c->num_module_out);
    qdev_init_gpio_out_named(dev, s->module_in, MPC57XX_SIUL2_MODULE_IN,
                             c->num_imcr);
    qdev_init_gpio_out_named(dev, s->module_in_routed,
                             MPC57XX_SIUL2_MODULE_IN_ROUTED, c->num_imcr);
    memset(s->ext, EXT_FLOAT, sizeof(s->ext));
    memset(s->module_level, MODULE_UNKNOWN, sizeof(s->module_level));
    s->midr1 = c->midr1;
    s->midr2 = c->midr2;
    for (i = 0; i < c->num_pads; i++) {
        g_autofree char *name = g_strdup_printf("drive[%d]", i);

        object_property_add_uint8_ptr(obj, name, &s->drive[i],
                                      OBJ_PROP_FLAG_READ);
    }
}

static const VMStateDescription vmstate_siul2 = {
    .name = TYPE_MPC57XX_SIUL2,
    .version_id = 3,
    .minimum_version_id = 3,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(disr, MPC57xxSIUL2State),
        VMSTATE_UINT32(direr, MPC57xxSIUL2State),
        VMSTATE_UINT32(dirsr, MPC57xxSIUL2State),
        VMSTATE_UINT32(ireer, MPC57xxSIUL2State),
        VMSTATE_UINT32(ifeer, MPC57xxSIUL2State),
        VMSTATE_UINT32(ifer, MPC57xxSIUL2State),
        VMSTATE_UINT32_ARRAY(ifmcr, MPC57xxSIUL2State,
                             MPC57XX_SIUL2_NUM_EIRQ),
        VMSTATE_UINT32(ifcpr, MPC57xxSIUL2State),
        VMSTATE_UINT32_ARRAY(mscr, MPC57xxSIUL2State,
                             MPC57XX_SIUL2_MAX_PADS),
        VMSTATE_UINT32_ARRAY(imcr, MPC57xxSIUL2State,
                             MPC57XX_SIUL2_MAX_IMCR),
        VMSTATE_UINT8_ARRAY(pdo, MPC57xxSIUL2State,
                            MPC57XX_SIUL2_MAX_PORTS * 2),
        VMSTATE_UINT8_ARRAY(ext, MPC57xxSIUL2State,
                            MPC57XX_SIUL2_MAX_PADS),
        VMSTATE_UINT8_ARRAY(level, MPC57xxSIUL2State,
                            MPC57XX_SIUL2_MAX_PADS),
        VMSTATE_UINT8_ARRAY(drive, MPC57xxSIUL2State,
                            MPC57XX_SIUL2_MAX_PADS),
        VMSTATE_UINT32(req, MPC57xxSIUL2State),
        VMSTATE_UINT8_ARRAY(module_level, MPC57xxSIUL2State,
                            MPC57XX_SIUL2_MAX_MODULE_OUT),
        VMSTATE_UINT8_ARRAY(out_routed, MPC57xxSIUL2State,
                            MPC57XX_SIUL2_MAX_MODULE_OUT),
        VMSTATE_UINT8_ARRAY(in_level, MPC57xxSIUL2State,
                            MPC57XX_SIUL2_MAX_IMCR),
        VMSTATE_UINT8_ARRAY(in_routed, MPC57xxSIUL2State,
                            MPC57XX_SIUL2_MAX_IMCR),
        VMSTATE_END_OF_LIST()
    },
};

static const Property siul2_properties[] = {
    DEFINE_PROP_UINT32("midr1", MPC57xxSIUL2State, midr1, 0),
    DEFINE_PROP_UINT32("midr2", MPC57xxSIUL2State, midr2, 0),
};

static void siul2_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->vmsd = &vmstate_siul2;
    rc->phases.enter = siul2_reset_enter;
    rc->phases.hold = siul2_reset_hold;
    device_class_set_props(dc, siul2_properties);
}

/* A function the pad drives for a module, not a GPIO or an input */
static bool siul2_is_module_output(const MPC57xxPadFunction *f)
{
    return f->sss && strchr(f->dir, 'O') &&
           !g_str_has_prefix(f->module, "SIUL2");
}

/* Index the chip's pin table */
static void siul2_class_tables(MPC57xxSIUL2Class *c)
{
    size_t i;
    unsigned m;

    memset(c->pad_module_out, -1, sizeof(c->pad_module_out));
    memset(c->imcr_pad, -1, sizeof(c->imcr_pad));
    for (i = 0; i < c->num_pad_rows; i++) {
        assert(c->pads[i].mscr < c->num_pads);
        c->pad[c->pads[i].mscr] = &c->pads[i];
    }
    for (i = 0; i < c->num_functions; i++) {
        const MPC57xxPadFunction *f = &c->functions[i];

        c->sss_valid[f->mscr] |= 1u << f->sss;
        if (!siul2_is_module_output(f)) {
            continue;
        }
        for (m = 0; m < c->num_module_out; m++) {
            if (!strcmp(c->module_out[m]->module, f->module) &&
                !strcmp(c->module_out[m]->signal, f->signal)) {
                break;
            }
        }
        if (m == c->num_module_out) {
            assert(m < MPC57XX_SIUL2_MAX_MODULE_OUT);
            c->module_out[c->num_module_out++] = f;
        }
        c->pad_module_out[f->mscr][f->sss] = m;
    }
    for (i = 0; i < c->num_inputs; i++) {
        const MPC57xxInputFunction *f = &c->inputs[i];

        if (f->imcr >= c->imcr_first &&
            f->imcr < c->imcr_first + c->num_imcr) {
            c->imcr_pad[f->imcr - c->imcr_first][f->sss] = f->mscr;
        }
    }
}

static void mpc5744p_siul2_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    MPC57xxSIUL2Class *c = MPC57XX_SIUL2_CLASS(klass);

    dc->desc = "MPC5744P SIUL2 (e200 fork)";
    c->chip = "mpc5744p";
    c->num_pads = MPC5744P_SIUL2_NUM_PADS;
    c->num_ports = 10;
    c->imcr_first = 32;
    c->num_imcr = 202;
    /* IMCR173-204 connect REQ0-31 to their pads (Table 4-7) */
    c->eirq_imcr = 173;
    c->mscr_wmask = MSCR_COMMON | MSCR_INV;
    c->imcr_wmask = IMCR_INV | IMCR_SSS;
    /* The register figure of 16.2.11: SMC and HYS set, the pad is hi-z */
    c->mscr_reset = MSCR_SMC | MSCR_HYS;
    c->no_pad_error = true;
    c->mscr_word_read = false;
    /* 7.4.1.2: 144 LQFP, mask set 1N15P */
    c->midr1 = 0x57443413;
    c->midr2 = 0x39005000;
    c->pads = mpc5744p_pads;
    c->num_pad_rows = ARRAY_SIZE(mpc5744p_pads);
    c->functions = mpc5744p_pad_functions;
    c->num_functions = ARRAY_SIZE(mpc5744p_pad_functions);
    c->inputs = mpc5744p_input_functions;
    c->num_inputs = ARRAY_SIZE(mpc5744p_input_functions);
    siul2_class_tables(c);
}

static void mpc5748g_siul2_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    MPC57xxSIUL2Class *c = MPC57XX_SIUL2_CLASS(klass);

    dc->desc = "MPC5748G SIUL2 (e200 fork)";
    c->chip = "mpc5748g";
    c->num_pads = MPC5748G_SIUL2_NUM_PADS;
    c->num_ports = 17;
    /* IMCR0-511 (MPC5748GRM 15.2.12) */
    c->imcr_first = 0;
    c->num_imcr = 512;
    /* IMCR144-175 connect EIRQ0-31 to their pads (IO Signal Table) */
    c->eirq_imcr = 144;
    /* 15.2.11 and 15.2.12: no INV bit in either register */
    c->mscr_wmask = MSCR_COMMON;
    c->imcr_wmask = IMCR_SSS;
    c->mscr_reset = MSCR_SMC | MSCR_HYS;
    /* 15.1.1: no error on the MSCR of a missing pad; 32-bit reads only */
    c->no_pad_error = false;
    c->mscr_word_read = true;
    /*
     * 15.2.1 and 15.2.2: part 0x5748, 176 LQFP (PKG 0b10001). The mask
     * revision is set in the factory and the manual does not give it,
     * so MAJOR_MASK and MINOR_MASK read 0.
     */
    c->midr1 = 0x57484400;
    c->midr2 = 0x42004700;
    c->pads = mpc5748g_pads;
    c->num_pad_rows = ARRAY_SIZE(mpc5748g_pads);
    c->functions = mpc5748g_pad_functions;
    c->num_functions = ARRAY_SIZE(mpc5748g_pad_functions);
    c->inputs = mpc5748g_input_functions;
    c->num_inputs = ARRAY_SIZE(mpc5748g_input_functions);
    siul2_class_tables(c);
}

static const TypeInfo siul2_types[] = {
    {
        .name          = TYPE_MPC57XX_SIUL2,
        .parent        = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(MPC57xxSIUL2State),
        .instance_init = siul2_init,
        .class_size    = sizeof(MPC57xxSIUL2Class),
        .class_init    = siul2_class_init,
        .abstract      = true,
    }, {
        .name          = TYPE_MPC5744P_SIUL2,
        .parent        = TYPE_MPC57XX_SIUL2,
        .class_init    = mpc5744p_siul2_class_init,
    }, {
        .name          = TYPE_MPC5748G_SIUL2,
        .parent        = TYPE_MPC57XX_SIUL2,
        .class_init    = mpc5748g_siul2_class_init,
    },
};

DEFINE_TYPES(siul2_types)
