/*
 * MPC5744P Motor Control Pulse Width Modulator (FlexPWM)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p);
 * not an upstream QEMU file. Written with AI assistance; under
 * docs/devel/code-provenance.rst it must never be submitted to upstream
 * QEMU.
 *
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: chapter 40 (register map 40.3, functional description 40.4),
 * 7.8.5 (module-to-module signals), Table 7-16 (interrupt vectors)
 *
 * Modelled:
 *   - the four submodules: the 16-bit signed counter from INIT to VAL1
 *     (or initialised by master reload, master sync from submodule 0, or
 *     EXT_SYNC), the prescaler, the clock from MOTC_CLK ("clk") or from
 *     submodule 0 (AUX_CLK);
 *   - the double buffered INIT, VALx and PRSC with LDOK, CLDOK, LDMOD,
 *     the full and half cycle reload opportunities, LDFQ, the master reload
 *     (RELOAD_SEL), RUF, REF and RF (40.4.3);
 *   - the PWM generator flip-flops PWMX (VAL0/VAL1), PWM23 (VAL2/VAL3) and
 *     PWM45 (VAL4/VAL5) with the compare flags CMPF (40.4.2.4);
 *   - the force out logic: FORCE, master force, local and master reload,
 *     local and master sync, DTSRCSEL, SWCOUT, IPOL and MASK latched at
 *     FORCE_OUT, UPDATE_MASK, FRCEN (40.4.2.6);
 *   - independent and complementary pairs, double switching, deadtime
 *     insertion from DTCNT0 and DTCNT1 in MOTC_CLK cycles (40.4.2.7,
 *     40.4.2.8);
 *   - the output logic of Figure 40-25: MASK, the fault state PWMxFS,
 *     the polarity POLx and the output enable OUTEN; a disabled output
 *     is tristated (40.5);
 *   - fault protection: FLVL, FTEST, FFPIN, FFLAG, the combinational
 *     disable through DISMAP, automatic and manual clearing with FSAFE and
 *     FFULL at the half or full cycle (40.4.2.11);
 *   - the RF, COF, FFLAG and REF interrupts.
 *
 * Every edge happens in virtual time: the counter is not stepped, the
 * model computes when it next reaches a count that matters and arms a
 * timer for it. An output edge reaches the SIUL2 at that time, and from
 * there the pad and the board net.
 *
 * Not modelled, each logged as LOG_UNIMP when software turns it on: the
 * input capture (CAPTCTRLX, CVALx; capture interrupts never assert),
 * DMA (DMAEN), the output triggers to the CTU (TCTRL), EXT_CLK,
 * EXT_FORCE, EXTA/EXTB, phase shift mode (PHSSHFT), the fault filter
 * latency (FFILT: the fault flags follow the pin at once), the deadtime
 * sample bits CTRL1[DT], debug and stop mode.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-clock.h"
#include "hw/gpio/mpc57xx_siul2.h"
#include "hw/timer/mpc5744p_flexpwm.h"
#include "migration/vmstate.h"
#include "trace.h"

/* Submodule registers (40.3), 0x50 apart */
#define SUB_STRIDE      0x50
#define A_CNT           0x00
#define A_INIT          0x02
#define A_CTRL2         0x04
#define A_CTRL1         0x06
#define A_VAL0          0x08
#define A_VAL5          0x12
#define A_OCTRL         0x18
#define A_STS           0x1a
#define A_INTEN         0x1c
#define A_DMAEN         0x1e
#define A_TCTRL         0x20
#define A_DISMAP        0x22
#define A_DTCNT0        0x24
#define A_DTCNT1        0x26
#define A_CAPTCTRLX     0x30
#define A_CAPTCMPX      0x32
#define A_CVAL0         0x34
#define A_CVAL1CYC      0x3a
/* Configuration and fault registers */
#define A_OUTEN         0x140
#define A_MASK          0x142
#define A_SWCOUT        0x144
#define A_DTSRCSEL      0x146
#define A_MCTRL         0x148
#define A_RESERVED      0x14a
#define A_FCTRL         0x14c
#define A_FSTS          0x14e
#define A_FFILT         0x150

/*
 * Bit positions are LSB-0 in the 16-bit registers; the manual numbers
 * them MSB-0, so its bit n is (1 << (15 - n)).
 */

/* CTRL2 (40.3.3) */
#define CTRL2_INDEP         BIT(13)
#define CTRL2_PWM23_INIT    BIT(12)
#define CTRL2_PWM45_INIT    BIT(11)
#define CTRL2_PWMX_INIT     BIT(10)
#define CTRL2_INIT_SEL(v)   extract32(v, 8, 2)
#define CTRL2_FRCEN         BIT(7)
#define CTRL2_FORCE         BIT(6)
#define CTRL2_FORCE_SEL(v)  extract32(v, 3, 3)
#define CTRL2_RELOAD_SEL    BIT(2)
#define CTRL2_CLK_SEL(v)    extract32(v, 0, 2)
#define CTRL2_WMASK         0xbfbf

#define INIT_SEL_LOCAL      0
#define INIT_SEL_MRELOAD    1
#define INIT_SEL_MSYNC      2
#define INIT_SEL_EXT_SYNC   3

#define FORCE_SEL_LOCAL     0
#define FORCE_SEL_MFORCE    1
#define FORCE_SEL_LRELOAD   2
#define FORCE_SEL_MRELOAD   3
#define FORCE_SEL_LSYNC     4
#define FORCE_SEL_MSYNC     5
#define FORCE_SEL_EXT_FORCE 6

#define CLK_SEL_IPBUS       0
#define CLK_SEL_EXT_CLK     1
#define CLK_SEL_AUX_CLK     2

/* CTRL1 (40.3.4) */
#define CTRL1_LDFQ(v)       extract32(v, 12, 4)
#define CTRL1_HALF          BIT(11)
#define CTRL1_FULL          BIT(10)
#define CTRL1_PRSC(v)       extract32(v, 4, 3)
#define CTRL1_PRSC_MASK     0x0070
#define CTRL1_PHSSHFT       BIT(3)
#define CTRL1_LDMOD         BIT(2)
#define CTRL1_DBLEN         BIT(0)
#define CTRL1_WMASK         0xfc7d
#define CTRL1_RESET         0x0400

/* OCTRL (40.3.11) */
#define OCTRL_PWMX_IN       BIT(13)
#define OCTRL_POL(o)        BIT(10 - (o))
#define OCTRL_FS(v, o)      extract32(v, 4 - 2 * (o), 2)
#define OCTRL_WMASK         0x073f
#define FS_TRISTATE         2

/* STS (40.3.12) */
#define STS_RUF             BIT(14)
#define STS_REF             BIT(13)
#define STS_RF              BIT(12)
#define STS_CMPF            0x003f
#define STS_W1C             0x30ff

/* INTEN (40.3.13) */
#define INTEN_REIE          BIT(13)
#define INTEN_RIE           BIT(12)
#define INTEN_WMASK         0x30ff

#define DMAEN_WMASK         0x03c3
#define TCTRL_WMASK         0x003f
#define DISMAP_RESERVED     0xf000
#define DISMAP_WMASK        0x0fff
#define DTCNT_MASK          0x07ff

/* OUTEN (40.3.25), MASK (40.3.26): A in 11:8, B in 7:4, X in 3:0 */
#define OUT_BIT(o, n)       BIT(8 - 4 * (o) + (n))
#define OUTEN_WMASK         0x0fff
#define MASK_UPDATE(n)      BIT(12 + (n))

/* MCTRL (40.3.29) */
#define MCTRL_IPOL(n)       BIT(12 + (n))
#define MCTRL_RUN(n)        BIT(8 + (n))
#define MCTRL_CLDOK(n)      BIT(4 + (n))
#define MCTRL_LDOK(n)       BIT(n)
#define MCTRL_STORED        0xff0f

/* FCTRL (40.3.30), FSTS (40.3.31), FFILT (40.3.32) */
#define FCTRL_FLVL(i)       BIT(12 + (i))
#define FCTRL_FAUTO(i)      BIT(8 + (i))
#define FCTRL_FSAFE(i)      BIT(4 + (i))
#define FCTRL_FIE_MASK      0x000f
#define FSTS_FTEST          BIT(12)
#define FSTS_FFPIN_SHIFT    8
#define FSTS_FFULL(i)       BIT(4 + (i))
#define FSTS_FFLAG_MASK     0x000f
#define FSTS_WMASK          0x10f0
#define FFILT_FILT_PER      0x00ff
#define FFILT_WMASK         0x87ff

/* DTSRCSEL (40.3.28) and SWCOUT (40.3.27) */
#define SEL23(v, n)         extract32(v, 4 * (n) + 2, 2)
#define SEL45(v, n)         extract32(v, 4 * (n), 2)
#define SEL_PWM             0
#define SEL_PWM_INV         1
#define SEL_OUT             2
#define SEL_EXT             3
#define SWCOUT_OUT23(n)     BIT(2 * (n) + 1)
#define SWCOUT_OUT45(n)     BIT(2 * (n))

#define DT_NONE             0
#define DT_A                1
#define DT_B                2

static void fp_force_out(MPC5744PFlexPWMState *s, int n, int64_t t);
static void fp_reload(MPC5744PFlexPWMState *s, int n, int64_t t);

/* Run state and clock of a submodule (40.4.2.1) */
static bool fp_run(MPC5744PFlexPWMState *s, int n)
{
    if (n && CTRL2_CLK_SEL(s->sub[n].ctrl2) == CLK_SEL_AUX_CLK) {
        /* AUX_CLK: the RUN bit of submodule 0 is used */
        return s->mctrl & MCTRL_RUN(0);
    }
    return s->mctrl & MCTRL_RUN(n);
}

static uint8_t fp_prsc(MPC5744PFlexPWMState *s, int n)
{
    if (n && CTRL2_CLK_SEL(s->sub[n].ctrl2) == CLK_SEL_AUX_CLK) {
        return s->sub[0].prsc_i;
    }
    return s->sub[n].prsc_i;
}

static bool fp_clocked(MPC5744PFlexPWMState *s, int n)
{
    unsigned sel = CTRL2_CLK_SEL(s->sub[n].ctrl2);

    if (!clock_is_enabled(s->clk)) {
        return false;
    }
    /* AUX_CLK in submodule 0 "will force the clock to logic 0" */
    return sel == CLK_SEL_IPBUS || (sel == CLK_SEL_AUX_CLK && n);
}

/* The virtual time of counter tick @tick of submodule @n */
static int64_t fp_tick_ns(MPC5744PFlexPWMState *s, MPC5744PFlexPWMSub *sm,
                          uint64_t tick)
{
    return sm->base_ns + clock_ticks_to_ns(s->clk, tick << sm->prsc_run);
}

static bool fp_local_init(MPC5744PFlexPWMState *s, int n)
{
    return CTRL2_INIT_SEL(s->sub[n].ctrl2) == INIT_SEL_LOCAL;
}

/*
 * Find the next count of submodule @n that matters: a VALx, or INIT
 * after VAL1 when VAL1 sets the period (40.4.2.3)
 */
static void fp_schedule_sub(MPC5744PFlexPWMState *s, int n)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    bool local = fp_local_init(s, n);
    uint32_t best = local ? (uint16_t)(sm->val_i[1] - sm->cnt) : 0x10000;
    int x;

    if (!sm->counting) {
        return;
    }
    if (local && sm->cnt == sm->val_i[1]) {
        sm->next_wrap = true;
        sm->next_tick = sm->tick + 1;
        return;
    }
    for (x = 0; x < 6; x++) {
        uint32_t d = (uint16_t)(sm->val_i[x] - sm->cnt);

        if (d && d < best) {
            best = d;
        }
    }
    sm->next_wrap = false;
    sm->next_tick = sm->tick + best;
    sm->next_cnt = sm->cnt + best;
}

/* Bring the counter of submodule @n to @now, between two counts that matter */
static void fp_sync_sub(MPC5744PFlexPWMState *s, int n, int64_t now)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    uint64_t ticks;

    if (!sm->counting || now <= sm->base_ns) {
        return;
    }
    ticks = clock_ns_to_ticks(s->clk, now - sm->base_ns) >> sm->prsc_run;
    if (ticks > sm->tick) {
        /* No count that matters lies between: it would have been taken */
        ticks = MIN(ticks, sm->next_tick - 1);
        sm->cnt += ticks - sm->tick;
        sm->tick = ticks;
    }
}

/* Start counting afresh from @cnt at @t */
static void fp_rebase(MPC5744PFlexPWMState *s, int n, int64_t t)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];

    sm->base_ns = t;
    sm->tick = 0;
    sm->prsc_run = fp_prsc(s, n);
    fp_schedule_sub(s, n);
}

/* LDOK as submodule @n sees it */
static bool fp_ldok(MPC5744PFlexPWMState *s, int n)
{
    if (n && (s->sub[n].ctrl2 & CTRL2_RELOAD_SEL)) {
        return s->mctrl & MCTRL_LDOK(0);
    }
    return s->mctrl & MCTRL_LDOK(n);
}

/* 40.4.3.1: the buffered values go to the generator */
static void fp_load(MPC5744PFlexPWMState *s, int n)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];

    sm->init_i = sm->init;
    memcpy(sm->val_i, sm->val, sizeof(sm->val_i));
    sm->prsc_i = CTRL1_PRSC(sm->ctrl1);
    sm->sts &= ~STS_RUF;
    trace_mpc5744p_flexpwm_load(s->name, n, sm->init_i, sm->val_i[1]);
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 40.4.3 PWM Generator Loading, 40.4.2.2 Register Reload Logic
 * Implementation notes: a reload cycle sets RF; with LDOK set it moves the
 * buffers to the generator and clears LDOK and RUF, without it a pending
 * update (RUF) is a reload error (REF). The reload of submodule 0 is the
 * master reload: it reloads the submodules with RELOAD_SEL set (with the
 * LDOK of submodule 0), initialises those with INIT_SEL 01 on the next
 * clock, forces those with FORCE_SEL 011, and goes to the EXT_SYNC of
 * FlexPWM_1 (Table 7-25).
 */
static void fp_reload(MPC5744PFlexPWMState *s, int n, int64_t t)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    bool ldok = fp_ldok(s, n);
    int m;

    sm->sts |= STS_RF;
    if (n == 0) {
        for (m = 1; m < MPC5744P_FLEXPWM_NUM_SUB; m++) {
            MPC5744PFlexPWMSub *o = &s->sub[m];

            if (o->ctrl2 & CTRL2_RELOAD_SEL) {
                fp_reload(s, m, t);
            }
            if (CTRL2_INIT_SEL(o->ctrl2) == INIT_SEL_MRELOAD && o->run) {
                o->init_ns = fp_tick_ns(s, sm, sm->tick + 1);
            }
            if (CTRL2_FORCE_SEL(o->ctrl2) == FORCE_SEL_MRELOAD &&
                (s->mctrl & MCTRL_LDOK(m))) {
                fp_force_out(s, m, t);
            }
        }
        qemu_irq_pulse(s->master_reload);
    }
    if (ldok) {
        fp_load(s, n);
        if (!(n && (sm->ctrl2 & CTRL2_RELOAD_SEL))) {
            s->mctrl &= ~MCTRL_LDOK(n);
        }
    } else if (sm->sts & STS_RUF) {
        sm->sts |= STS_REF;
    }
    if (CTRL2_FORCE_SEL(sm->ctrl2) == FORCE_SEL_LRELOAD) {
        fp_force_out(s, n, t);
    }
}

/* A reload opportunity: one in LDFQ + 1 is a reload cycle (40.4.3.2) */
static void fp_reload_opportunity(MPC5744PFlexPWMState *s, int n, int64_t t)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];

    if (n && (sm->ctrl2 & CTRL2_RELOAD_SEL)) {
        return;     /* reloads come from submodule 0 */
    }
    if (++sm->opportunities <= sm->ldfq_i) {
        return;
    }
    sm->opportunities = 0;
    sm->ldfq_i = CTRL1_LDFQ(sm->ctrl1);
    fp_reload(s, n, t);
}

/* FFPIN: FLVL selects the active level of each fault input; FTEST */
static uint8_t fp_fault_active(MPC5744PFlexPWMState *s)
{
    uint8_t act = 0;
    int i;

    for (i = 0; i < MPC5744P_FLEXPWM_NUM_FAULTS; i++) {
        bool pin = extract32(s->fault_pins, i, 1);

        if (pin == !!(s->fctrl & FCTRL_FLVL(i)) ||
            (s->fsts & FSTS_FTEST)) {
            act |= BIT(i);
        }
    }
    return act;
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 40.4.2.11.2 Automatic Fault Clearing, 40.4.2.11.3 Manual Fault
 * Clearing
 * Implementation notes: outputs that a fault disabled come back at the
 * start of a half (VAL0) or full (VAL1) cycle, only a full one with FFULL
 * set: with FAUTO once FFPIN is clear; manually once FFLAG is clear, and
 * with FSAFE also FFPIN. While the generator is off this happens at once.
 * A fault input that is active disables its outputs in any case.
 */
static void fp_fault_boundary(MPC5744PFlexPWMState *s, int n, bool half)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    int i;

    for (i = 0; i < MPC5744P_FLEXPWM_NUM_FAULTS; i++) {
        bool act = extract32(s->fault_act, i, 1);
        bool flag = extract32(s->fsts, i, 1);
        bool clear;

        if (!(sm->fault_latch & BIT(i)) ||
            (half && (s->fsts & FSTS_FFULL(i)))) {
            continue;
        }
        if (s->fctrl & FCTRL_FAUTO(i)) {
            clear = !act;
        } else if (s->fctrl & FCTRL_FSAFE(i)) {
            clear = !flag && !act;
        } else {
            clear = !flag;
        }
        if (clear) {
            sm->fault_latch &= ~BIT(i);
        }
    }
}

static void fp_update_faults(MPC5744PFlexPWMState *s)
{
    uint8_t act = fp_fault_active(s);
    int n;

    /* FFLAG is set by a transition to active (40.3.31) */
    s->fsts |= act & ~s->fault_act;
    s->fault_act = act;
    for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
        s->sub[n].fault_latch |= act;
        if (!s->sub[n].counting) {
            fp_fault_boundary(s, n, false);
        }
    }
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 40.4.2.4 PWM Generation, 40.3.12 SUBn_STS[CMPF]
 * Implementation notes: the counter of submodule @n has reached @k at @t.
 * VAL0 sets PWMX and VAL1 clears it, VAL2/VAL3 set and clear PWM23,
 * VAL4/VAL5 PWM45; a set and a clear together give 0. VAL0 is the half
 * cycle and VAL1 the full cycle reload opportunity; the VAL1 compare is
 * the local sync, and that of submodule 0 the master sync.
 */
static void fp_count(MPC5744PFlexPWMState *s, int n, uint16_t k, int64_t t)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    unsigned match = 0;
    int x, m;

    sm->cnt = k;
    for (x = 0; x < 6; x++) {
        if (sm->val_i[x] == k) {
            match |= BIT(x);
        }
    }
    if (!match) {
        return;
    }
    sm->sts |= match;
    if (match & (BIT(0) | BIT(1))) {
        sm->pwmx = (match & BIT(0)) && !(match & BIT(1));
    }
    if (match & (BIT(2) | BIT(3))) {
        sm->pwm23 = (match & BIT(2)) && !(match & BIT(3));
    }
    if (match & (BIT(4) | BIT(5))) {
        sm->pwm45 = (match & BIT(4)) && !(match & BIT(5));
    }
    trace_mpc5744p_flexpwm_count(s->name, n, k, match);

    if (match & BIT(1)) {
        /* Local sync */
        if (CTRL2_FORCE_SEL(sm->ctrl2) == FORCE_SEL_LSYNC) {
            fp_force_out(s, n, t);
        }
        for (m = 1; n == 0 && m < MPC5744P_FLEXPWM_NUM_SUB; m++) {
            MPC5744PFlexPWMSub *o = &s->sub[m];

            if (CTRL2_INIT_SEL(o->ctrl2) == INIT_SEL_MSYNC && o->run) {
                o->init_ns = fp_tick_ns(s, sm, sm->tick + 1);
            }
            if (CTRL2_FORCE_SEL(o->ctrl2) == FORCE_SEL_MSYNC) {
                fp_force_out(s, m, t);
            }
        }
    }
    if ((match & BIT(0)) && (sm->ctrl1 & CTRL1_HALF)) {
        fp_reload_opportunity(s, n, t);
    }
    if ((match & BIT(1)) && (sm->ctrl1 & CTRL1_FULL)) {
        fp_reload_opportunity(s, n, t);
    }
    if (match & (BIT(0) | BIT(1))) {
        fp_fault_boundary(s, n, !(match & BIT(1)));
    }
}

/* Initialise the counter of submodule @n to INIT at @t (40.4.2.3) */
static void fp_init_counter(MPC5744PFlexPWMState *s, int n, int64_t t)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];

    sm->init_ns = -1;
    sm->counting = sm->run && fp_clocked(s, n);
    sm->cnt = sm->init_i;
    sm->base_ns = t;
    sm->tick = 0;
    sm->prsc_run = fp_prsc(s, n);
    fp_count(s, n, sm->init_i, t);
    fp_schedule_sub(s, n);
}

/* MASK of submodule @n: bit 0 PWMA, bit 1 PWMB, bit 2 PWMX */
static uint8_t fp_mask_bits(MPC5744PFlexPWMState *s, int n)
{
    uint8_t m = 0;
    int o;

    for (o = 0; o < MPC5744P_FLEXPWM_NUM_OUTS; o++) {
        if (s->mask & OUT_BIT(o, n)) {
            m |= BIT(o);
        }
    }
    return m;
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 40.4.2.6 Force Out Logic, 40.3.26 MASK, 40.3.27 SWCOUT,
 * 40.3.28 DTSRCSEL, 40.3.29 MCTRL[IPOL]
 * Implementation notes: a FORCE_OUT event latches the source selection,
 * the software outputs, IPOL and the masks of the submodule. With FRCEN
 * it also initialises the counter and the generator flip-flops.
 */
static void fp_force_out(MPC5744PFlexPWMState *s, int n, int64_t t)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];

    sm->sel23 = SEL23(s->dtsrcsel, n);
    sm->sel45 = SEL45(s->dtsrcsel, n);
    sm->out23 = s->swcout & SWCOUT_OUT23(n);
    sm->out45 = s->swcout & SWCOUT_OUT45(n);
    sm->ipol = s->mctrl & MCTRL_IPOL(n);
    sm->mask = fp_mask_bits(s, n);
    if (sm->sel23 == SEL_EXT || sm->sel45 == SEL_EXT) {
        qemu_log_mask(LOG_UNIMP, "%s: submodule %d: EXTA/EXTB are not "
                      "modelled; they read as 0\n", s->name, n);
    }
    if (sm->ctrl2 & CTRL2_FRCEN) {
        sm->pwm23 = sm->ctrl2 & CTRL2_PWM23_INIT;
        sm->pwm45 = sm->ctrl2 & CTRL2_PWM45_INIT;
        sm->pwmx = sm->ctrl2 & CTRL2_PWMX_INIT;
        if (sm->run) {
            sm->init_ns = t;
        }
    }
    trace_mpc5744p_flexpwm_force(s->name, n);
}

static bool fp_select(uint8_t sel, bool pwm, bool out)
{
    switch (sel) {
    case SEL_PWM:
        return pwm;
    case SEL_PWM_INV:
        return !pwm;
    case SEL_OUT:
        return out;
    default:
        return false;   /* EXTA/EXTB, not modelled */
    }
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 40.4.2.8 Deadtime Insertion Logic, 40.3.17-40.3.18 DTCNT0/1
 * Implementation notes: each change of the deadtime generator input
 * inserts deadtime: both outputs are inactive, and the one that turns on
 * does so DTCNT0 (PWMA) or DTCNT1 (PWMB) MOTC_CLK cycles later,
 * regardless of PRSC. A change before that restarts the deadtime.
 */
static void fp_deadtime(MPC5744PFlexPWMState *s, int n, bool in, int64_t t)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    uint16_t dt = in ? sm->dtcnt0 : sm->dtcnt1;

    if (in == sm->dt_in) {
        return;
    }
    sm->dt_in = in;
    sm->dt_a = false;
    sm->dt_b = false;
    sm->dt_pending = DT_NONE;
    if (!dt) {
        sm->dt_a = in;
        sm->dt_b = !in;
    } else {
        sm->dt_pending = in ? DT_A : DT_B;
        sm->dt_due = t + clock_ticks_to_ns(s->clk, dt);
    }
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 40.4.2.9 Output Logic, 40.3.11 OCTRL, 40.3.16 DISMAP,
 * 40.3.25 OUTEN, 40.5 Resets
 * Table: 40-2 Fault Mapping
 * Figure: 40-25 Output Logic Section
 * Implementation notes: MASK forces 0, a fault mapped by DISMAP replaces
 * the signal by PWMxFS (0, 1 or tristate), then the polarity applies and
 * the output enable drives the pin or tristates it.
 */
static uint8_t fp_pin(MPC5744PFlexPWMState *s, int n, int o, bool v)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    uint8_t faults = sm->fault_latch | s->fault_act;
    unsigned fs = OCTRL_FS(sm->octrl, o);

    if (!(s->outen & OUT_BIT(o, n))) {
        return MPC57XX_SIUL2_MODULE_HIZ;
    }
    if (sm->mask & BIT(o)) {
        v = false;
    }
    if (faults & extract32(sm->dismap, 4 * o, 4)) {
        if (fs & FS_TRISTATE) {
            return MPC57XX_SIUL2_MODULE_HIZ;
        }
        v = fs & 1;
    }
    return v ^ !!(sm->octrl & OCTRL_POL(o));
}

/* Work out the pins of every submodule, as they are at @t */
static void fp_outputs(MPC5744PFlexPWMState *s, int64_t t)
{
    int n, o;

    for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
        MPC5744PFlexPWMSub *sm = &s->sub[n];
        bool src23 = fp_select(sm->sel23, sm->pwm23, sm->out23);
        bool src45 = fp_select(sm->sel45, sm->pwm45, sm->out45);
        bool v[MPC5744P_FLEXPWM_NUM_OUTS];

        if (sm->ctrl2 & CTRL2_INDEP) {
            v[MPC5744P_FLEXPWM_OUT_A] = src23;
            v[MPC5744P_FLEXPWM_OUT_B] = src45;
        } else {
            /* Figure 40-20: DBLPWM, or IPOL picks PWM23 or PWM45 */
            bool in = (sm->ctrl1 & CTRL1_DBLEN) ? src23 ^ src45 :
                      sm->ipol ? src45 : src23;

            fp_deadtime(s, n, in, t);
            v[MPC5744P_FLEXPWM_OUT_A] = sm->dt_a;
            v[MPC5744P_FLEXPWM_OUT_B] = sm->dt_b;
        }
        v[MPC5744P_FLEXPWM_OUT_X] = sm->pwmx;
        for (o = 0; o < MPC5744P_FLEXPWM_NUM_OUTS; o++) {
            uint8_t level = fp_pin(s, n, o, v[o]);

            if (level != s->level[o][n]) {
                s->level[o][n] = level;
                trace_mpc5744p_flexpwm_pin(s->name, n, "ABX"[o], level);
                qemu_set_irq(s->out[o][n], level);
            }
        }
    }
}

static void fp_update_irq(MPC5744PFlexPWMState *s)
{
    bool ref = false;
    int n;

    for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
        MPC5744PFlexPWMSub *sm = &s->sub[n];

        qemu_set_irq(s->irq[MPC5744P_FLEXPWM_IRQ_RF(n)],
                     (sm->sts & STS_RF) && (sm->inten & INTEN_RIE));
        qemu_set_irq(s->irq[MPC5744P_FLEXPWM_IRQ_COF(n)],
                     sm->sts & sm->inten & STS_CMPF);
        ref |= (sm->sts & STS_REF) && (sm->inten & INTEN_REIE);
    }
    qemu_set_irq(s->irq[MPC5744P_FLEXPWM_IRQ_FFLAG],
                 s->fsts & s->fctrl & FSTS_FFLAG_MASK & FCTRL_FIE_MASK);
    qemu_set_irq(s->irq[MPC5744P_FLEXPWM_IRQ_REF], ref);
}

static int64_t fp_sub_due(MPC5744PFlexPWMState *s, int n)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    int64_t t = INT64_MAX;

    if (sm->init_ns >= 0) {
        t = sm->init_ns;
    }
    if (sm->counting) {
        t = MIN(t, fp_tick_ns(s, sm, sm->next_tick));
    }
    if (sm->dt_pending) {
        t = MIN(t, sm->dt_due);
    }
    return t;
}

/* Take every event up to @now, in time order, and arm the timer */
static void fp_advance(MPC5744PFlexPWMState *s, int64_t now)
{
    int64_t next = INT64_MAX;
    int n;

    for (;;) {
        MPC5744PFlexPWMSub *sm;
        int64_t t = INT64_MAX;
        int best = -1;

        for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
            int64_t due = fp_sub_due(s, n);

            if (due <= now && due < t) {
                t = due;
                best = n;
            }
        }
        if (best < 0) {
            break;
        }
        sm = &s->sub[best];
        if (sm->init_ns == t) {
            fp_init_counter(s, best, t);
        } else if (sm->dt_pending && sm->dt_due == t) {
            if (sm->dt_pending == DT_A) {
                sm->dt_a = true;
            } else {
                sm->dt_b = true;
            }
            sm->dt_pending = DT_NONE;
        } else {
            uint16_t k = sm->next_wrap ? sm->init_i : sm->next_cnt;
            bool wrap = sm->next_wrap;

            sm->tick = sm->next_tick;
            if (wrap && sm->prsc_run != fp_prsc(s, best)) {
                /* A new prescaler takes effect with the new cycle */
                sm->base_ns = t;
                sm->tick = 0;
                sm->prsc_run = fp_prsc(s, best);
            }
            fp_count(s, best, k, t);
            fp_schedule_sub(s, best);
        }
        fp_outputs(s, t);
    }
    fp_outputs(s, now);
    fp_update_irq(s);

    for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
        next = MIN(next, fp_sub_due(s, n));
    }
    if (next == INT64_MAX) {
        timer_del(s->timer);
    } else {
        timer_mod(s->timer, next);
    }
}

static void fp_update(MPC5744PFlexPWMState *s)
{
    fp_advance(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

static void fp_timer(void *opaque)
{
    fp_update(opaque);
}

/*
 * Reference: reference/MPC5744PRM.pdf
 * Revision: Rev. 6, 06/2016
 * Section: 40.3.29 MCTRL[RUN], 40.4.3.5 Initialization
 * Implementation notes: setting RUN starts the counter from INIT and sets
 * RF ("Even if LDOK is not set, setting RUN also sets the RF flag"), with
 * a load if LDOK is set; the generator flip-flops start from their
 * initial values. Clearing RUN resets the counter; the outputs, the
 * software and fault control keep working. A clock that stops (MOTC_CLK
 * off, EXT_CLK) holds the counter where it is.
 */
static void fp_update_run(MPC5744PFlexPWMState *s, int n, int64_t now)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    bool run = fp_run(s, n);
    bool clocked = fp_clocked(s, n);

    if (run && !sm->run) {
        sm->run = true;
        sm->opportunities = 0;
        fp_reload(s, n, now);
        sm->pwm23 = sm->ctrl2 & CTRL2_PWM23_INIT;
        sm->pwm45 = sm->ctrl2 & CTRL2_PWM45_INIT;
        sm->pwmx = sm->ctrl2 & CTRL2_PWMX_INIT;
        fp_init_counter(s, n, now);
    } else if (!run && sm->run) {
        sm->run = false;
        sm->counting = false;
        sm->cnt = 0;
        sm->tick = 0;
        sm->init_ns = -1;
        fp_fault_boundary(s, n, false);
    } else if (run && clocked && !sm->counting) {
        sm->counting = true;
        fp_rebase(s, n, now);
    } else if (run && !clocked && sm->counting) {
        fp_sync_sub(s, n, now);
        sm->counting = false;
    }
    if (run && CTRL2_CLK_SEL(sm->ctrl2) == CLK_SEL_EXT_CLK) {
        qemu_log_mask(LOG_UNIMP, "%s: submodule %d: EXT_CLK is not "
                      "modelled; the counter does not run\n", s->name, n);
    }
}

static void fp_update_runs(MPC5744PFlexPWMState *s, int64_t now)
{
    int n;

    for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
        fp_update_run(s, n, now);
    }
}

static void fp_clock_update(void *opaque, ClockEvent event)
{
    MPC5744PFlexPWMState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int n;

    if (event == ClockPreUpdate) {
        fp_advance(s, now);
        for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
            fp_sync_sub(s, n, now);
        }
        return;
    }
    for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
        MPC5744PFlexPWMSub *sm = &s->sub[n];

        if (sm->counting && fp_clocked(s, n)) {
            fp_rebase(s, n, now);
        }
    }
    fp_update_runs(s, now);
    fp_update(s);
}

static uint16_t fp_sub_read(MPC5744PFlexPWMState *s, int n, hwaddr reg,
                            int64_t now)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];

    switch (reg) {
    case A_CNT:
        fp_sync_sub(s, n, now);
        return sm->run ? sm->cnt : 0;
    case A_INIT:
        return sm->init;
    case A_CTRL2:
        return sm->ctrl2;
    case A_CTRL1:
        return sm->ctrl1;
    case A_VAL0 ... A_VAL5:
        return sm->val[(reg - A_VAL0) / 2];
    case A_OCTRL:
        return (sm->octrl & ~OCTRL_PWMX_IN) |
               (extract32(s->pwmx_pins, n, 1) ? OCTRL_PWMX_IN : 0);
    case A_STS:
        return sm->sts;
    case A_INTEN:
        return sm->inten;
    case A_DMAEN:
        return sm->dmaen;
    case A_TCTRL:
        return sm->tctrl;
    case A_DISMAP:
        return sm->dismap | DISMAP_RESERVED;
    case A_DTCNT0:
        return sm->dtcnt0;
    case A_DTCNT1:
        return sm->dtcnt1;
    case A_CAPTCTRLX:
        return sm->captctrlx;
    case A_CAPTCMPX:
        return sm->captcmpx;
    case A_CVAL0 ... A_CVAL1CYC:
        return 0;   /* nothing is captured */
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: read of reserved offset 0x%"
                      HWADDR_PRIx "\n", s->name, n * SUB_STRIDE + reg);
        return 0;
    }
}

static uint16_t fp_read16(MPC5744PFlexPWMState *s, hwaddr addr)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    fp_advance(s, now);
    if (addr < MPC5744P_FLEXPWM_NUM_SUB * SUB_STRIDE) {
        return fp_sub_read(s, addr / SUB_STRIDE, addr % SUB_STRIDE, now);
    }
    switch (addr) {
    case A_OUTEN:
        return s->outen;
    case A_MASK:
        return s->mask;
    case A_SWCOUT:
        return s->swcout;
    case A_DTSRCSEL:
        return s->dtsrcsel;
    case A_MCTRL:
        return s->mctrl;
    case A_RESERVED:
        return 0;
    case A_FCTRL:
        return s->fctrl;
    case A_FSTS:
        return s->fsts | s->fault_act << FSTS_FFPIN_SHIFT;
    case A_FFILT:
        return s->ffilt;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: read of reserved offset 0x%"
                      HWADDR_PRIx "\n", s->name, addr);
        return 0;
    }
}

/* INIT, VALx and PRSC "cannot be written when LDOK is set" (40.3.2) */
static bool fp_buffer_locked(MPC5744PFlexPWMState *s, int n, hwaddr reg)
{
    if (!(s->mctrl & MCTRL_LDOK(n))) {
        return false;
    }
    qemu_log_mask(LOG_GUEST_ERROR, "%s: submodule %d: write of 0x%" HWADDR_PRIx
                  " ignored while LDOK is set\n", s->name, n, reg);
    return true;
}

static void fp_sub_write(MPC5744PFlexPWMState *s, int n, hwaddr reg,
                         uint16_t val, int64_t now)
{
    MPC5744PFlexPWMSub *sm = &s->sub[n];
    int m;

    switch (reg) {
    case A_CNT:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: write to read-only CNT\n",
                      s->name);
        break;
    case A_INIT:
        if (!fp_buffer_locked(s, n, reg)) {
            sm->init = val;
            sm->sts |= STS_RUF;
        }
        break;
    case A_CTRL2:
        sm->ctrl2 = val & CTRL2_WMASK;
        if (CTRL2_FORCE_SEL(val) == FORCE_SEL_EXT_FORCE) {
            qemu_log_mask(LOG_UNIMP, "%s: submodule %d: EXT_FORCE is not "
                          "modelled\n", s->name, n);
        }
        if (val & CTRL2_FORCE) {
            /* Local FORCE, which submodule 0 also gives as master force */
            if (CTRL2_FORCE_SEL(val) == FORCE_SEL_LOCAL) {
                fp_force_out(s, n, now);
            }
            for (m = 1; n == 0 && m < MPC5744P_FLEXPWM_NUM_SUB; m++) {
                if (CTRL2_FORCE_SEL(s->sub[m].ctrl2) == FORCE_SEL_MFORCE) {
                    fp_force_out(s, m, now);
                }
            }
        }
        fp_sync_sub(s, n, now);
        fp_schedule_sub(s, n);
        break;
    case A_CTRL1:
        if (fp_buffer_locked(s, n, reg)) {
            val = (val & ~CTRL1_PRSC_MASK) | (sm->ctrl1 & CTRL1_PRSC_MASK);
        } else if ((val ^ sm->ctrl1) & CTRL1_PRSC_MASK) {
            sm->sts |= STS_RUF;
        }
        sm->ctrl1 = val & CTRL1_WMASK;
        if (val & CTRL1_PHSSHFT) {
            qemu_log_mask(LOG_UNIMP, "%s: phase shift mode (PHSSHFT) is not "
                          "modelled\n", s->name);
        }
        break;
    case A_VAL0 ... A_VAL5:
        if (!fp_buffer_locked(s, n, reg)) {
            sm->val[(reg - A_VAL0) / 2] = val;
            sm->sts |= STS_RUF;
        }
        break;
    case A_OCTRL:
        sm->octrl = val & OCTRL_WMASK;
        break;
    case A_STS:
        sm->sts &= ~(val & STS_W1C);
        break;
    case A_INTEN:
        sm->inten = val & INTEN_WMASK;
        break;
    case A_DMAEN:
        sm->dmaen = val & DMAEN_WMASK;
        if (sm->dmaen) {
            qemu_log_mask(LOG_UNIMP, "%s: DMA requests are not modelled\n",
                          s->name);
        }
        break;
    case A_TCTRL:
        sm->tctrl = val & TCTRL_WMASK;
        if (sm->tctrl) {
            qemu_log_mask(LOG_UNIMP, "%s: the output triggers go to the CTU, "
                          "which is not modelled\n", s->name);
        }
        break;
    case A_DISMAP:
        sm->dismap = val & DISMAP_WMASK;
        break;
    case A_DTCNT0:
        sm->dtcnt0 = val & DTCNT_MASK;
        break;
    case A_DTCNT1:
        sm->dtcnt1 = val & DTCNT_MASK;
        break;
    case A_CAPTCTRLX:
        sm->captctrlx = val;
        if (val) {
            qemu_log_mask(LOG_UNIMP, "%s: input capture is not modelled\n",
                          s->name);
        }
        break;
    case A_CAPTCMPX:
        sm->captcmpx = val;
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: write of reserved offset 0x%"
                      HWADDR_PRIx "\n", s->name, n * SUB_STRIDE + reg);
        break;
    }
}

static void fp_write_mctrl(MPC5744PFlexPWMState *s, uint16_t val,
                           int64_t now)
{
    int n;

    /* LDOK is set by writing 1 and cleared by CLDOK (40.3.29) */
    s->mctrl = (s->mctrl & MCTRL_LDOK(0) * 0xf) | (val & MCTRL_STORED);
    for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
        MPC5744PFlexPWMSub *sm = &s->sub[n];

        if (val & MCTRL_CLDOK(n)) {
            s->mctrl &= ~MCTRL_LDOK(n);
        }
        if ((s->mctrl & MCTRL_LDOK(n)) && (sm->ctrl1 & CTRL1_LDMOD)) {
            /* LDMOD: the buffers take effect upon LDOK being set */
            fp_sync_sub(s, n, now);
            fp_load(s, n);
            s->mctrl &= ~MCTRL_LDOK(n);
            if (sm->counting) {
                if (sm->prsc_run != fp_prsc(s, n)) {
                    sm->base_ns = now;
                    sm->tick = 0;
                    sm->prsc_run = fp_prsc(s, n);
                }
                fp_schedule_sub(s, n);
            }
        }
    }
    fp_update_runs(s, now);
}

static void fp_write16(MPC5744PFlexPWMState *s, hwaddr addr, uint16_t val)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int n;

    fp_advance(s, now);
    if (addr < MPC5744P_FLEXPWM_NUM_SUB * SUB_STRIDE) {
        n = addr / SUB_STRIDE;
        fp_sub_write(s, n, addr % SUB_STRIDE, val, now);
        fp_update_run(s, n, now);
        /* A change of CTRL2 or of submodule 0 can move the others */
        fp_update_runs(s, now);
        fp_advance(s, now);
        return;
    }
    switch (addr) {
    case A_OUTEN:
        s->outen = val & OUTEN_WMASK;
        break;
    case A_MASK:
        s->mask = val & OUTEN_WMASK;
        for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
            if (val & MASK_UPDATE(n)) {
                s->sub[n].mask = fp_mask_bits(s, n);
            }
        }
        break;
    case A_SWCOUT:
        s->swcout = val & 0xff;
        break;
    case A_DTSRCSEL:
        s->dtsrcsel = val;
        break;
    case A_MCTRL:
        fp_write_mctrl(s, val, now);
        break;
    case A_RESERVED:
        break;
    case A_FCTRL:
        s->fctrl = val;
        fp_update_faults(s);
        break;
    case A_FSTS:
        s->fsts = (s->fsts & ~(val & FSTS_FFLAG_MASK) & ~FSTS_WMASK) |
                  (val & FSTS_WMASK);
        fp_update_faults(s);
        for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
            if (!s->sub[n].counting) {
                fp_fault_boundary(s, n, false);
            }
        }
        break;
    case A_FFILT:
        s->ffilt = val & FFILT_WMASK;
        if (s->ffilt & FFILT_FILT_PER) {
            qemu_log_mask(LOG_UNIMP, "%s: the fault filter latency is not "
                          "modelled; FFLAG and FFPIN follow the pins at "
                          "once\n", s->name);
        }
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: write of reserved offset 0x%"
                      HWADDR_PRIx "\n", s->name, addr);
        break;
    }
    fp_advance(s, now);
}

static MemTxResult fp_read(void *opaque, hwaddr addr, uint64_t *data,
                           unsigned size, MemTxAttrs attrs)
{
    MPC5744PFlexPWMState *s = opaque;

    *data = fp_read16(s, addr);
    trace_mpc5744p_flexpwm_read(s->name, addr, *data);
    return MEMTX_OK;
}

static MemTxResult fp_write(void *opaque, hwaddr addr, uint64_t data,
                            unsigned size, MemTxAttrs attrs)
{
    MPC5744PFlexPWMState *s = opaque;
    hwaddr reg = addr % SUB_STRIDE;

    trace_mpc5744p_flexpwm_write(s->name, addr, data);
    /* "A write access to the read-only Capture Value ... bus error" */
    if (addr < MPC5744P_FLEXPWM_NUM_SUB * SUB_STRIDE &&
        reg >= A_CVAL0 && reg <= A_CVAL1CYC) {
        qemu_log_mask(LOG_GUEST_ERROR, "%s: write to read-only capture "
                      "register 0x%" HWADDR_PRIx "\n", s->name, addr);
        return MEMTX_ERROR;
    }
    fp_write16(s, addr, data);
    return MEMTX_OK;
}

/* "Registers are only accessible using 16- or 32-bit accesses" (40.3) */
static const MemoryRegionOps fp_ops = {
    .read_with_attrs = fp_read,
    .write_with_attrs = fp_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = {
        .min_access_size = 2,
        .max_access_size = 4,
    },
    .impl = {
        .min_access_size = 2,
        .max_access_size = 2,
    },
};

static void fp_fault_in(void *opaque, int n, int level)
{
    MPC5744PFlexPWMState *s = opaque;

    fp_advance(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    s->fault_pins = deposit32(s->fault_pins, n, 1, level != 0);
    fp_update_faults(s);
    fp_update(s);
}

static void fp_pwmx_in(void *opaque, int n, int level)
{
    MPC5744PFlexPWMState *s = opaque;

    s->pwmx_pins = deposit32(s->pwmx_pins, n, 1, level != 0);
}

static void fp_ext_sync(void *opaque, int n, int level)
{
    MPC5744PFlexPWMState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int m;

    fp_advance(s, now);
    if (level && !s->ext_sync) {
        for (m = 0; m < MPC5744P_FLEXPWM_NUM_SUB; m++) {
            if (CTRL2_INIT_SEL(s->sub[m].ctrl2) == INIT_SEL_EXT_SYNC &&
                s->sub[m].run) {
                s->sub[m].init_ns = now;
            }
        }
    }
    s->ext_sync = level;
    fp_advance(s, now);
}

static void fp_reset_enter(Object *obj, ResetType type)
{
    MPC5744PFlexPWMState *s = MPC5744P_FLEXPWM(obj);
    int n;

    timer_del(s->timer);
    for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
        MPC5744PFlexPWMSub *sm = &s->sub[n];

        memset(sm, 0, sizeof(*sm));
        sm->ctrl1 = CTRL1_RESET;
        sm->dismap = DISMAP_WMASK;
        sm->dtcnt0 = DTCNT_MASK;
        sm->dtcnt1 = DTCNT_MASK;
        sm->init_ns = -1;
        sm->dt_b = true;
    }
    s->outen = 0;
    s->mask = 0;
    s->swcout = 0;
    s->dtsrcsel = 0;
    s->mctrl = 0;
    s->fctrl = 0;
    s->fsts = 0;
    s->ffilt = 0;
    s->fault_act = 0;
    /* fault_pins, pwmx_pins and ext_sync are inputs, not reset */
}

static void fp_reset_hold(Object *obj, ResetType type)
{
    MPC5744PFlexPWMState *s = MPC5744P_FLEXPWM(obj);
    int n, o;

    /* "A reset ... tri-state[s] the PWM outputs" (40.5) */
    for (n = 0; n < MPC5744P_FLEXPWM_NUM_SUB; n++) {
        for (o = 0; o < MPC5744P_FLEXPWM_NUM_OUTS; o++) {
            s->level[o][n] = MPC57XX_SIUL2_MODULE_HIZ;
            qemu_set_irq(s->out[o][n], MPC57XX_SIUL2_MODULE_HIZ);
        }
    }
    fp_update_faults(s);
    fp_update_irq(s);
}

static void fp_init(Object *obj)
{
    MPC5744PFlexPWMState *s = MPC5744P_FLEXPWM(obj);
    DeviceState *dev = DEVICE(obj);
    int i;

    memory_region_init_io(&s->mmio, obj, &fp_ops, s, TYPE_MPC5744P_FLEXPWM,
                          MPC5744P_FLEXPWM_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    for (i = 0; i < MPC5744P_FLEXPWM_NUM_IRQS; i++) {
        sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq[i]);
    }
    qdev_init_gpio_out_named(dev, s->out[MPC5744P_FLEXPWM_OUT_A],
                             MPC5744P_FLEXPWM_PWMA, MPC5744P_FLEXPWM_NUM_SUB);
    qdev_init_gpio_out_named(dev, s->out[MPC5744P_FLEXPWM_OUT_B],
                             MPC5744P_FLEXPWM_PWMB, MPC5744P_FLEXPWM_NUM_SUB);
    qdev_init_gpio_out_named(dev, s->out[MPC5744P_FLEXPWM_OUT_X],
                             MPC5744P_FLEXPWM_PWMX, MPC5744P_FLEXPWM_NUM_SUB);
    qdev_init_gpio_out_named(dev, &s->master_reload,
                             MPC5744P_FLEXPWM_MASTER_RELOAD, 1);
    qdev_init_gpio_in_named(dev, fp_fault_in, MPC5744P_FLEXPWM_FAULT,
                            MPC5744P_FLEXPWM_NUM_FAULTS);
    qdev_init_gpio_in_named(dev, fp_pwmx_in, MPC5744P_FLEXPWM_PWMX_IN,
                            MPC5744P_FLEXPWM_NUM_SUB);
    qdev_init_gpio_in_named(dev, fp_ext_sync, MPC5744P_FLEXPWM_EXT_SYNC, 1);
    s->clk = qdev_init_clock_in(dev, "clk", fp_clock_update, s,
                                ClockPreUpdate | ClockUpdate);
    s->timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, fp_timer, s);
}

static void fp_realize(DeviceState *dev, Error **errp)
{
    MPC5744PFlexPWMState *s = MPC5744P_FLEXPWM(dev);

    s->name = object_get_canonical_path_component(OBJECT(dev));
    if (!s->name) {
        s->name = TYPE_MPC5744P_FLEXPWM;
    }
}

static const VMStateDescription vmstate_fp_sub = {
    .name = TYPE_MPC5744P_FLEXPWM "/sub",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16(init, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(ctrl2, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(ctrl1, MPC5744PFlexPWMSub),
        VMSTATE_UINT16_ARRAY(val, MPC5744PFlexPWMSub, 6),
        VMSTATE_UINT16(octrl, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(sts, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(inten, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(dmaen, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(tctrl, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(dismap, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(dtcnt0, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(dtcnt1, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(captctrlx, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(captcmpx, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(init_i, MPC5744PFlexPWMSub),
        VMSTATE_UINT16_ARRAY(val_i, MPC5744PFlexPWMSub, 6),
        VMSTATE_UINT8(prsc_i, MPC5744PFlexPWMSub),
        VMSTATE_UINT8(ldfq_i, MPC5744PFlexPWMSub),
        VMSTATE_UINT8(opportunities, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(run, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(counting, MPC5744PFlexPWMSub),
        VMSTATE_UINT8(prsc_run, MPC5744PFlexPWMSub),
        VMSTATE_INT64(base_ns, MPC5744PFlexPWMSub),
        VMSTATE_UINT64(tick, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(cnt, MPC5744PFlexPWMSub),
        VMSTATE_UINT64(next_tick, MPC5744PFlexPWMSub),
        VMSTATE_UINT16(next_cnt, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(next_wrap, MPC5744PFlexPWMSub),
        VMSTATE_INT64(init_ns, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(pwm23, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(pwm45, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(pwmx, MPC5744PFlexPWMSub),
        VMSTATE_UINT8(sel23, MPC5744PFlexPWMSub),
        VMSTATE_UINT8(sel45, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(out23, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(out45, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(ipol, MPC5744PFlexPWMSub),
        VMSTATE_UINT8(mask, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(dt_in, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(dt_a, MPC5744PFlexPWMSub),
        VMSTATE_BOOL(dt_b, MPC5744PFlexPWMSub),
        VMSTATE_UINT8(dt_pending, MPC5744PFlexPWMSub),
        VMSTATE_INT64(dt_due, MPC5744PFlexPWMSub),
        VMSTATE_UINT8(fault_latch, MPC5744PFlexPWMSub),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_fp = {
    .name = TYPE_MPC5744P_FLEXPWM,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_STRUCT_ARRAY(sub, MPC5744PFlexPWMState,
                             MPC5744P_FLEXPWM_NUM_SUB, 1, vmstate_fp_sub,
                             MPC5744PFlexPWMSub),
        VMSTATE_UINT16(outen, MPC5744PFlexPWMState),
        VMSTATE_UINT16(mask, MPC5744PFlexPWMState),
        VMSTATE_UINT16(swcout, MPC5744PFlexPWMState),
        VMSTATE_UINT16(dtsrcsel, MPC5744PFlexPWMState),
        VMSTATE_UINT16(mctrl, MPC5744PFlexPWMState),
        VMSTATE_UINT16(fctrl, MPC5744PFlexPWMState),
        VMSTATE_UINT16(fsts, MPC5744PFlexPWMState),
        VMSTATE_UINT16(ffilt, MPC5744PFlexPWMState),
        VMSTATE_UINT8(fault_pins, MPC5744PFlexPWMState),
        VMSTATE_UINT8(fault_act, MPC5744PFlexPWMState),
        VMSTATE_UINT8(pwmx_pins, MPC5744PFlexPWMState),
        VMSTATE_BOOL(ext_sync, MPC5744PFlexPWMState),
        VMSTATE_UINT8_2DARRAY(level, MPC5744PFlexPWMState,
                              MPC5744P_FLEXPWM_NUM_OUTS,
                              MPC5744P_FLEXPWM_NUM_SUB),
        VMSTATE_CLOCK(clk, MPC5744PFlexPWMState),
        VMSTATE_TIMER_PTR(timer, MPC5744PFlexPWMState),
        VMSTATE_END_OF_LIST()
    },
};

static void fp_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "MPC5744P FlexPWM (e200 fork)";
    dc->realize = fp_realize;
    dc->vmsd = &vmstate_fp;
    rc->phases.enter = fp_reset_enter;
    rc->phases.hold = fp_reset_hold;
}

static const TypeInfo fp_info = {
    .name          = TYPE_MPC5744P_FLEXPWM,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5744PFlexPWMState),
    .instance_init = fp_init,
    .class_init    = fp_class_init,
};

static void fp_register_types(void)
{
    type_register_static(&fp_info);
}

type_init(fp_register_types)
