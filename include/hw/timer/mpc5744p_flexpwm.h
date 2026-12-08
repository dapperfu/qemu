/*
 * MPC5744P Motor Control Pulse Width Modulator (FlexPWM)
 *
 * e200 fork only; not an upstream QEMU file, and never to be submitted
 * there (docs/devel/code-provenance.rst).
 * Reference: MPC5744PRM Rev. 6 chapter 40 and 7.8.5.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_TIMER_MPC5744P_FLEXPWM_H
#define HW_TIMER_MPC5744P_FLEXPWM_H

#include "hw/core/sysbus.h"
#include "hw/core/clock.h"
#include "qom/object.h"

#define TYPE_MPC5744P_FLEXPWM "mpc5744p-flexpwm"
OBJECT_DECLARE_SIMPLE_TYPE(MPC5744PFlexPWMState, MPC5744P_FLEXPWM)

/* Size of a FlexPWM slot in the memory map (MPC5744PRM Table 5-1) */
#define MPC5744P_FLEXPWM_MMIO_SIZE  0x4000
#define MPC5744P_FLEXPWM_NUM_SUB    4
#define MPC5744P_FLEXPWM_NUM_FAULTS 4

/*
 * Interrupt outputs, in sysbus IRQ order: the INTC vector order of
 * MPC5744PRM Table 7-16 (RFn, COFn, CAFn for each submodule, then FFLAG
 * and REF)
 */
#define MPC5744P_FLEXPWM_IRQ_RF(n)  (3 * (n))
#define MPC5744P_FLEXPWM_IRQ_COF(n) (3 * (n) + 1)
#define MPC5744P_FLEXPWM_IRQ_CAF(n) (3 * (n) + 2)
#define MPC5744P_FLEXPWM_IRQ_FFLAG  12
#define MPC5744P_FLEXPWM_IRQ_REF    13
#define MPC5744P_FLEXPWM_NUM_IRQS   14

/*
 * GPIO lines:
 *   "pwm-a", "pwm-b", "pwm-x"  (out, one for each submodule) the level of
 *                              the pin: 0, 1, or MPC57XX_SIUL2_MODULE_HIZ
 *                              while the output is tristated
 *   "fault"                    (in, FAULT0-3) the level on the fault pins
 *   "pwm-x-in"                 (in, one for each submodule) the level on
 *                              the PWMX pins, for OCTRL[PWMX_IN]
 *   "ext-sync"                 (in) EXT_SYNC; a rising edge initialises the
 *                              counters whose INIT_SEL is 11
 *   "master-reload"            (out) a pulse at each reload of submodule 0
 *                              (MPC5744PRM Table 7-25 takes it to the
 *                              EXT_SYNC of FlexPWM_1)
 */
#define MPC5744P_FLEXPWM_PWMA           "pwm-a"
#define MPC5744P_FLEXPWM_PWMB           "pwm-b"
#define MPC5744P_FLEXPWM_PWMX           "pwm-x"
#define MPC5744P_FLEXPWM_FAULT          "fault"
#define MPC5744P_FLEXPWM_PWMX_IN        "pwm-x-in"
#define MPC5744P_FLEXPWM_EXT_SYNC       "ext-sync"
#define MPC5744P_FLEXPWM_MASTER_RELOAD  "master-reload"

/* Outputs of a submodule, in the order of the lines above */
enum {
    MPC5744P_FLEXPWM_OUT_A,
    MPC5744P_FLEXPWM_OUT_B,
    MPC5744P_FLEXPWM_OUT_X,
    MPC5744P_FLEXPWM_NUM_OUTS,
};

typedef struct MPC5744PFlexPWMSub {
    /* Registers as software sees them; INIT, VALx and PRSC are buffers */
    uint16_t init;
    uint16_t ctrl2;
    uint16_t ctrl1;
    uint16_t val[6];
    uint16_t octrl;
    uint16_t sts;
    uint16_t inten;
    uint16_t dmaen;
    uint16_t tctrl;
    uint16_t dismap;
    uint16_t dtcnt0;
    uint16_t dtcnt1;
    uint16_t captctrlx;
    uint16_t captcmpx;

    /* The set the generator uses (40.4.3.1) */
    uint16_t init_i;
    uint16_t val_i[6];
    uint8_t prsc_i;
    uint8_t ldfq_i;
    uint8_t opportunities;      /* reload opportunities since the last */

    /* The counter: cnt at tick ticks of 2^prsc_run clocks after base_ns */
    bool run;                   /* RUN, as last seen */
    bool counting;              /* running and clocked */
    uint8_t prsc_run;
    int64_t base_ns;
    uint64_t tick;
    uint16_t cnt;
    /* The next count the counter reaches that matters, and when */
    uint64_t next_tick;
    uint16_t next_cnt;
    bool next_wrap;             /* the next count is INIT, after VAL1 */
    int64_t init_ns;            /* a pending initialisation, or -1 */

    /* The PWM generator flip-flops (Figure 40-16) */
    bool pwm23;
    bool pwm45;
    bool pwmx;
    /* Force out logic: what the last FORCE_OUT event latched (40.4.2.6) */
    uint8_t sel23;
    uint8_t sel45;
    bool out23;
    bool out45;
    bool ipol;
    uint8_t mask;               /* bit 0 A, bit 1 B, bit 2 X */
    /* Deadtime logic (40.4.2.8): its input, its outputs, a pending edge */
    bool dt_in;
    bool dt_a;
    bool dt_b;
    uint8_t dt_pending;         /* 0, or 1 + the output that will rise */
    int64_t dt_due;

    /* Faults latched for this submodule's outputs (40.4.2.11) */
    uint8_t fault_latch;
} MPC5744PFlexPWMSub;

struct MPC5744PFlexPWMState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
    Clock *clk;
    QEMUTimer *timer;
    qemu_irq irq[MPC5744P_FLEXPWM_NUM_IRQS];
    qemu_irq out[MPC5744P_FLEXPWM_NUM_OUTS][MPC5744P_FLEXPWM_NUM_SUB];
    qemu_irq master_reload;
    const char *name;

    MPC5744PFlexPWMSub sub[MPC5744P_FLEXPWM_NUM_SUB];
    uint16_t outen;
    uint16_t mask;
    uint16_t swcout;
    uint16_t dtsrcsel;
    uint16_t mctrl;
    uint16_t fctrl;
    uint16_t fsts;
    uint16_t ffilt;

    /* Inputs */
    uint8_t fault_pins;
    uint8_t fault_act;          /* FFPIN: the faults that are active */
    uint8_t pwmx_pins;
    bool ext_sync;

    /* What each output was last set to */
    uint8_t level[MPC5744P_FLEXPWM_NUM_OUTS][MPC5744P_FLEXPWM_NUM_SUB];
};

#endif
