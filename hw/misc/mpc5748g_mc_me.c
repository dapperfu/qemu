/*
 * MPC5748G Mode Entry Module (MC_ME)
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst). Plan: plans/qemu-mpc5744p.md,
 * Phase 11.
 *
 * Reference: MPC5748GRM Rev. 7.1 chapter 38. Register map of 38.3:
 *   GS 0x000 (reset 0x0C130010), MCTL 0x004 (0x3000A50F), ME 0x008
 *   (0x0000A5FD), IS 0x00C, IM 0x010, IMTS 0x014, DMTS 0x018, the mode
 *   configurations RESET_MC 0x020 to STANDBY0_MC 0x054, PS0-3 0x060,
 *   RUN_PC0-7 0x080, LP_PC0-7 0x0A0, the byte-wide PCTLn at 0x0C0, CS
 *   0x1C0 (0x00000002), the 16-bit CCTL1-3 at 0x1C6-0x1CA and CADDR1-3 at
 *   0x1E4-0x1EC. Core 1 is Z4a, core 2 Z4b and core 3 Z2.
 *
 * Modelled:
 *   - a mode change (38.4.1) is the write of MCTL with KEY 0x5AF0, then
 *     with KEY 0xA50F and the same TARGET_MODE. A non-existing mode sets
 *     IMTS[S_NMA], a mode that ME disables IMTS[S_DMA], whatever the key
 *     (38.4.6.2). SAFE, DRUN and RUN0-3 are entered at once: the clock
 *     sources and the flash are always ready here, so S_MTRANS reads 0
 *     and IS[I_MTC] is set. RUN0-3 -> RUN0-3, DRUN -> DRUN and SAFE ->
 *     SAFE are valid changes (38.4.1);
 *   - at every mode change each core whose CCTLn has the bit of the new
 *     mode runs, the others are stopped (38.4.3.5, 38.4.3.13). A core
 *     that was off, or whose CADDRn[RMC] is set, starts at CADDRn[ADDR]
 *     (38.1.3.3), and RMC clears (38.3.93). CS reports the running cores;
 *   - a change to RESET or to the destructive reset mode resets the chip;
 *   - the mode configurations, peripheral configurations and PCTLn keep
 *     what is written; GS shows the configuration of the current mode.
 * Not modelled, and reported as such: STOP0 and STANDBY0, the clock
 * source switching itself (MC_CGM), the peripheral clock gating (PS0-3
 * read 0), the interrupt request to the INTC (IS and IM only keep their
 * value) and the register protection.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/misc/mpc5748g_mc_me.h"
#include "migration/vmstate.h"
#include "system/runstate.h"

#define A_GS        0x000
#define A_MCTL      0x004
#define A_ME        0x008
#define A_IS        0x00C
#define A_IM        0x010
#define A_IMTS      0x014
#define A_DMTS      0x018
#define A_MC        0x020       /* mode n at A_MC + 4 * n */
#define A_MC_END    0x058
#define A_PS        0x060
#define A_PS_END    0x070
#define A_RUN_PC    0x080
#define A_LP_PC     0x0A0
#define A_PC_END    0x0C0
#define A_PCTL      0x0C0
#define A_PCTL_END  0x140
#define A_CS        0x1C0
#define A_CCTL      0x1C4       /* CCTL0 (reserved), CCTL1-3 */
#define A_CCTL_END  0x1CC
#define A_CADDR     0x1E0       /* CADDR0 (reserved), CADDR1-3 */
#define A_CADDR_END 0x1F0

#define GS_RESET            0x0C130010u
#define GS_MODE_SHIFT       28
#define GS_MTRANS           0x08000000u
/* GS fields that mirror the mode configuration (38.3.1, 38.3.8) */
#define GS_MC_MASK          0x009300FFu
#define MCTL_RESET          0x3000A50Fu
#define MCTL_KEY            0x5AF0
#define MCTL_INVKEY         0xA50F
#define ME_RESET            0x0000A5FDu
#define IS_I_ICONF_CC       0x20
#define IS_I_MTC            0x01
#define IMTS_S_DMA          0x04
#define IMTS_S_NMA          0x02
#define CS_RESET            0x00000002u
#define CS_S_CORE(n)        (2u << (n))     /* cores 0-2 of the model */
/* CCTL1 resets to 0x0018 (Table 38-2): the boot core runs in DRUN */
#define CCTL1_RESET         0x0018

/* Mode configuration resets (Table 38-2); DRUN as RESET (Table 57-8) */
static const uint32_t mc_reset[16] = {
    [MPC5748G_MODE_RESET]    = 0x00130090,
    [MPC5748G_MODE_SAFE]     = 0x00930010,
    [MPC5748G_MODE_DRUN]     = 0x00130090,
    [MPC5748G_MODE_RUN0]     = 0x00130010,
    [MPC5748G_MODE_RUN0 + 1] = 0x00130010,
    [MPC5748G_MODE_RUN0 + 2] = 0x00130010,
    [MPC5748G_MODE_RUN3]     = 0x00130010,
    [MPC5748G_MODE_STOP0]    = 0x00110010,
    [MPC5748G_MODE_STANDBY0] = 0x0081001F,
};

/* Modes that exist (38.4.6.2 lists 1001, 1011, 1100 and 1110 as not) */
static bool mc_me_mode_exists(unsigned mode)
{
    return mode != 0x1 && mode != 0x8 && mode != 0x9 && mode != 0xB &&
           mode != 0xC && mode != 0xE;
}

static bool mc_me_mode_has_mc(unsigned mode)
{
    return mc_me_mode_exists(mode) && mode != MPC5748G_MODE_RESET_DEST;
}

static unsigned mc_me_mode(MPC5748GMCMEState *s)
{
    return s->gs >> GS_MODE_SHIFT;
}

static void mc_me_enter(MPC5748GMCMEState *s, unsigned mode)
{
    int i;

    s->gs = (mode << GS_MODE_SHIFT) | (s->mc[mode] & GS_MC_MASK);
    s->is |= IS_I_MTC;

    for (i = 0; i < MPC5748G_MC_ME_NUM_CORES; i++) {
        bool was = s->cs & CS_S_CORE(i);
        bool run = s->cctl[i] & BIT(mode);
        bool start = run && (!was || (s->caddr[i] & MPC5748G_MC_ME_CADDR_RMC));

        if (run) {
            s->cs |= CS_S_CORE(i);
        } else {
            s->cs &= ~CS_S_CORE(i);
        }
        /* RMC clears itself when the reset it asked for is done (38.3.93) */
        if (start) {
            s->caddr[i] &= ~MPC5748G_MC_ME_CADDR_RMC;
        }
        if (s->core_ctl && (run != was || start)) {
            s->core_ctl(s->core_ctl_opaque, i, run, start,
                        s->caddr[i] & MPC5748G_MC_ME_CADDR_ADDR);
        }
    }
}

static void mc_me_request(MPC5748GMCMEState *s, unsigned mode)
{
    switch (mode) {
    case MPC5748G_MODE_RESET:
    case MPC5748G_MODE_RESET_DEST:
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        break;
    case MPC5748G_MODE_STOP0:
    case MPC5748G_MODE_STANDBY0:
        qemu_log_mask(LOG_UNIMP, "mpc5748g-mc-me: mode 0x%x (low power) is "
                      "not implemented; the chip stays in mode 0x%x\n",
                      mode, mc_me_mode(s));
        break;
    default:
        mc_me_enter(s, mode);
        break;
    }
}

static void mc_me_write_mctl(MPC5748GMCMEState *s, uint32_t val)
{
    unsigned mode = val >> 28;
    uint16_t key = val & 0xffff;

    if (!mc_me_mode_exists(mode)) {
        s->imts |= IMTS_S_NMA;
        s->key_ok = false;
        return;
    }
    if (!(s->me & BIT(mode))) {
        s->imts |= IMTS_S_DMA;
        s->key_ok = false;
        return;
    }
    if (key == MCTL_KEY) {
        s->mctl = val;
        s->key_ok = true;
        return;
    }
    if (key == MCTL_INVKEY && s->key_ok && mode == s->mctl >> 28) {
        s->mctl = val;
        s->key_ok = false;
        mc_me_request(s, mode);
        return;
    }
    /* A wrong key: the write is ignored (38.4.6.2) */
    s->key_ok = false;
}

static uint16_t mc_me_read_cctl(MPC5748GMCMEState *s, hwaddr addr)
{
    int n = (addr - A_CCTL) / 2;

    return n ? s->cctl[n - 1] : 0;
}

static void mc_me_write_cctl(MPC5748GMCMEState *s, hwaddr addr, uint16_t val)
{
    int n = (addr - A_CCTL) / 2;

    if (n) {
        s->cctl[n - 1] = val;
    }
}

static uint64_t mc_me_read(void *opaque, hwaddr addr, unsigned size)
{
    MPC5748GMCMEState *s = opaque;

    if (addr >= A_PCTL && addr < A_PCTL_END) {
        uint64_t val = 0;
        unsigned i;

        for (i = 0; i < size && addr + i < A_PCTL_END; i++) {
            val = (val << 8) | s->pctl[addr + i - A_PCTL];
        }
        return val;
    }
    if (addr >= A_CCTL && addr < A_CCTL_END && !(addr & 1)) {
        if (size == 2) {
            return mc_me_read_cctl(s, addr);
        }
        if (size == 4 && !(addr & 3)) {
            return (mc_me_read_cctl(s, addr) << 16) |
                   mc_me_read_cctl(s, addr + 2);
        }
    }
    if (size != 4 || (addr & 3)) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5748g-mc-me: %u byte read at 0x%"
                      HWADDR_PRIx "\n", size, addr);
        return 0;
    }
    switch (addr) {
    case A_GS:
        return s->gs;
    case A_MCTL:
        return (s->mctl & 0xf0000000u) | MCTL_INVKEY;
    case A_ME:
        return s->me;
    case A_IS:
        return s->is;
    case A_IM:
        return s->im;
    case A_IMTS:
        return s->imts;
    case A_DMTS:
        return s->dmts;
    case A_CS:
        return s->cs;
    }
    if (addr >= A_MC && addr < A_MC_END) {
        return s->mc[(addr - A_MC) / 4];
    }
    if (addr >= A_RUN_PC && addr < A_LP_PC) {
        return s->run_pc[(addr - A_RUN_PC) / 4];
    }
    if (addr >= A_LP_PC && addr < A_PC_END) {
        return s->lp_pc[(addr - A_LP_PC) / 4];
    }
    if (addr >= A_CADDR + 4 && addr < A_CADDR_END) {
        return s->caddr[(addr - A_CADDR) / 4 - 1];
    }
    return 0;
}

static void mc_me_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned size)
{
    MPC5748GMCMEState *s = opaque;

    if (addr >= A_PCTL && addr < A_PCTL_END) {
        unsigned i;

        for (i = 0; i < size && addr + i < A_PCTL_END; i++) {
            s->pctl[addr + i - A_PCTL] = val >> (8 * (size - 1 - i));
        }
        return;
    }
    if (addr >= A_CCTL && addr < A_CCTL_END && !(addr & 1)) {
        if (size == 2) {
            mc_me_write_cctl(s, addr, val);
            return;
        }
        if (size == 4 && !(addr & 3)) {
            mc_me_write_cctl(s, addr, val >> 16);
            mc_me_write_cctl(s, addr + 2, val);
            return;
        }
    }
    if (size != 4 || (addr & 3)) {
        qemu_log_mask(LOG_GUEST_ERROR, "mpc5748g-mc-me: %u byte write at 0x%"
                      HWADDR_PRIx "\n", size, addr);
        return;
    }
    switch (addr) {
    case A_MCTL:
        mc_me_write_mctl(s, val);
        return;
    case A_ME:
        /* RESET_FUNC, SAFE, DRUN and RESET_DEST are always enabled */
        s->me = (val & 0xA5FD) | 0x800D;
        return;
    case A_IS:
        s->is &= ~val;
        return;
    case A_IM:
        s->im = val & 0x2F;
        return;
    case A_IMTS:
        s->imts &= ~val;
        return;
    }
    if (addr >= A_MC && addr < A_MC_END) {
        unsigned mode = (addr - A_MC) / 4;

        /* RESET_MC is read-only (Table 38-2) */
        if (mode != MPC5748G_MODE_RESET && mc_me_mode_has_mc(mode)) {
            s->mc[mode] = val;
        }
        return;
    }
    if (addr >= A_RUN_PC && addr < A_LP_PC) {
        s->run_pc[(addr - A_RUN_PC) / 4] = val;
        return;
    }
    if (addr >= A_LP_PC && addr < A_PC_END) {
        s->lp_pc[(addr - A_LP_PC) / 4] = val;
        return;
    }
    if (addr >= A_CADDR + 4 && addr < A_CADDR_END) {
        /* GS[S_MTRANS] is never set here, so I_ICONF_CC cannot happen */
        s->caddr[(addr - A_CADDR) / 4 - 1] =
            val & (MPC5748G_MC_ME_CADDR_ADDR | MPC5748G_MC_ME_CADDR_RMC);
        return;
    }
    qemu_log_mask(LOG_GUEST_ERROR, "mpc5748g-mc-me: write to read-only or "
                  "reserved offset 0x%" HWADDR_PRIx "\n", addr);
}

static const MemoryRegionOps mc_me_ops = {
    .read = mc_me_read,
    .write = mc_me_write,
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

void mpc5748g_mc_me_set_core_control(MPC5748GMCMEState *s,
                                     MPC5748GCoreControl *cb, void *opaque)
{
    s->core_ctl = cb;
    s->core_ctl_opaque = opaque;
}

void mpc5748g_mc_me_boot(MPC5748GMCMEState *s, unsigned cores,
                         const uint32_t addr[MPC5748G_MC_ME_NUM_CORES])
{
    int i;

    /*
     * 57.1.3: the BAF sets CCTLn[DRUN] and CADDRn (with RMC) of each core
     * the boot header enables and requests DRUN -> DRUN. No core is
     * running before that request here: the BAF's own core is the one
     * the request restarts.
     */
    s->cs = 0;
    for (i = 0; i < MPC5748G_MC_ME_NUM_CORES; i++) {
        if (cores & BIT(i)) {
            s->cctl[i] |= BIT(MPC5748G_MODE_DRUN);
            s->caddr[i] = (addr[i] & MPC5748G_MC_ME_CADDR_ADDR) |
                          MPC5748G_MC_ME_CADDR_RMC;
        } else {
            s->cctl[i] &= ~BIT(MPC5748G_MODE_DRUN);
        }
    }
    s->mctl = (MPC5748G_MODE_DRUN << 28) | MCTL_INVKEY;
    mc_me_enter(s, MPC5748G_MODE_DRUN);
}

static void mc_me_reset_hold(Object *obj, ResetType type)
{
    MPC5748GMCMEState *s = MPC5748G_MC_ME(obj);

    s->gs = GS_RESET;
    s->mctl = MCTL_RESET;
    s->me = ME_RESET;
    s->is = 0;
    s->im = 0;
    s->imts = 0;
    s->dmts = 0;
    memcpy(s->mc, mc_reset, sizeof(s->mc));
    memset(s->run_pc, 0, sizeof(s->run_pc));
    memset(s->lp_pc, 0, sizeof(s->lp_pc));
    memset(s->pctl, 0, sizeof(s->pctl));
    s->cs = CS_RESET;
    s->cctl[0] = CCTL1_RESET;
    s->cctl[1] = 0;
    s->cctl[2] = 0;
    memset(s->caddr, 0, sizeof(s->caddr));
    s->key_ok = false;
}

static void mc_me_init(Object *obj)
{
    MPC5748GMCMEState *s = MPC5748G_MC_ME(obj);

    memory_region_init_io(&s->mmio, obj, &mc_me_ops, s, TYPE_MPC5748G_MC_ME,
                          MPC5748G_MC_ME_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
}

static const VMStateDescription vmstate_mc_me = {
    .name = TYPE_MPC5748G_MC_ME,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(gs, MPC5748GMCMEState),
        VMSTATE_UINT32(mctl, MPC5748GMCMEState),
        VMSTATE_UINT32(me, MPC5748GMCMEState),
        VMSTATE_UINT32(is, MPC5748GMCMEState),
        VMSTATE_UINT32(im, MPC5748GMCMEState),
        VMSTATE_UINT32(imts, MPC5748GMCMEState),
        VMSTATE_UINT32(dmts, MPC5748GMCMEState),
        VMSTATE_UINT32_ARRAY(mc, MPC5748GMCMEState, 16),
        VMSTATE_UINT32_ARRAY(run_pc, MPC5748GMCMEState, 8),
        VMSTATE_UINT32_ARRAY(lp_pc, MPC5748GMCMEState, 8),
        VMSTATE_UINT8_ARRAY(pctl, MPC5748GMCMEState, 128),
        VMSTATE_UINT32(cs, MPC5748GMCMEState),
        VMSTATE_UINT16_ARRAY(cctl, MPC5748GMCMEState,
                             MPC5748G_MC_ME_NUM_CORES),
        VMSTATE_UINT32_ARRAY(caddr, MPC5748GMCMEState,
                             MPC5748G_MC_ME_NUM_CORES),
        VMSTATE_BOOL(key_ok, MPC5748GMCMEState),
        VMSTATE_END_OF_LIST()
    },
};

static void mc_me_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "MPC5748G mode entry module (e200 fork)";
    dc->vmsd = &vmstate_mc_me;
    rc->phases.hold = mc_me_reset_hold;
}

static const TypeInfo mc_me_info = {
    .name          = TYPE_MPC5748G_MC_ME,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5748GMCMEState),
    .instance_init = mc_me_init,
    .class_init    = mc_me_class_init,
};

static void mc_me_register_types(void)
{
    type_register_static(&mc_me_info);
}

type_init(mc_me_register_types)
