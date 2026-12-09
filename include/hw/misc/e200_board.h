/*
 * e200 board nets: what an MCU's pads are wired to on a development board
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_E200_BOARD_H
#define HW_MISC_E200_BOARD_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_E200_BOARD "e200-board"
OBJECT_DECLARE_SIMPLE_TYPE(E200BoardState, E200_BOARD)

/*
 * The board description, generated from plans/devkit-*-nets.tsv by
 * plans/tools/devkit_nets.py. Indices are into the nets of the same
 * description; -1 is none.
 */
typedef enum {
    E200_BOARD_CONN_SIGNAL,
    E200_BOARD_CONN_POWER,
    E200_BOARD_CONN_GND,
    E200_BOARD_CONN_NC,
    E200_BOARD_CONN_BUS,
    E200_BOARD_CONN_UNRESOLVED,
} E200BoardConnRole;

typedef enum {
    E200_BOARD_LINK_LTRANS,
    E200_BOARD_LINK_JUMPER,
    E200_BOARD_LINK_RESISTOR,
} E200BoardLinkKind;

typedef enum {
    E200_BOARD_BUS_CAN,
    E200_BOARD_BUS_LIN,
    E200_BOARD_BUS_FLEXRAY,
} E200BoardBus;

typedef struct E200BoardNet {
    const char *name;
    int16_t pad;            /* the SIUL2 pad (MSCR number) on the net */
    int32_t mv;             /* a rail: its voltage; -1: a signal */
} E200BoardNet;

typedef struct E200BoardConn {
    const char *name;       /* "J1-2" */
    int16_t net;
    E200BoardConnRole role;
} E200BoardConn;

typedef struct E200BoardLed {
    const char *name;
    int16_t net;
    bool active_low;
    int16_t supply;
    uint16_t r_ohm;
    const char *color;
} E200BoardLed;

typedef struct E200BoardButton {
    const char *name;
    int16_t net;
    bool active_high;
    int16_t supply;
    bool pull_down;
    uint32_t pull_ohm;
} E200BoardButton;

typedef struct E200BoardPot {
    const char *name;
    int16_t net;
    int16_t hi;
    int16_t lo;
    uint32_t ohm;
} E200BoardPot;

typedef struct E200BoardJumper {
    const char *name;
    const char *positions;  /* "1-3+2-4|3-5+4-6|open" */
    const char *dflt;
} E200BoardJumper;

typedef struct E200BoardLink {
    const char *name;
    int16_t a;
    int16_t b;
    E200BoardLinkKind kind;
    int16_t jumper;         /* conducts while this jumper is in "on" */
    const char *on;
} E200BoardLink;

typedef struct E200BoardXcvr {
    const char *name;
    int16_t net;
    E200BoardBus bus;
    const char *pin;        /* "TXD", "RXD", ...: the MCU-side pin */
    int16_t needs;          /* the rail that powers it */
    const char *chip;
} E200BoardXcvr;

typedef struct E200BoardUart {
    const char *name;
    int16_t net;
    bool to_host;           /* the MCU transmits on this net */
} E200BoardUart;

typedef struct E200BoardDesc {
    const char *board;
    const char *rev;
    const char *source;
    const E200BoardNet *nets;
    int num_nets;
    const E200BoardConn *conns;
    int num_conns;
    const E200BoardLed *leds;
    int num_leds;
    const E200BoardButton *buttons;
    int num_buttons;
    const E200BoardPot *pots;
    int num_pots;
    const E200BoardJumper *jumpers;
    int num_jumpers;
    const E200BoardLink *links;
    int num_links;
    const E200BoardXcvr *xcvrs;
    int num_xcvrs;
    const E200BoardUart *uarts;
    int num_uarts;
} E200BoardDesc;

/*
 * The resolved state of an electrical node: the nets that the conducting
 * links (jumpers in place, enabled level translators) join.
 */
typedef enum {
    E200_BOARD_LOW,
    E200_BOARD_HIGH,
    E200_BOARD_FLOAT,       /* nothing drives or pulls the node */
    E200_BOARD_CONFLICT,    /* drivers disagree */
    E200_BOARD_PERIPH,      /* a module owns the pad; no level modelled */
    E200_BOARD_BETWEEN,     /* a voltage between VIL and VIH: no level */
} E200BoardValue;

/* Who puts what on a net */
typedef enum {
    E200_BOARD_DRIVE_NONE,
    E200_BOARD_DRIVE_STRONG,    /* push-pull, or a part tied to a rail */
    E200_BOARD_DRIVE_WEAK,      /* a pull resistor */
    E200_BOARD_DRIVE_ANALOG,    /* a voltage from a low impedance source */
} E200BoardDriveKind;

typedef struct E200BoardDrive {
    E200BoardDriveKind kind;
    int value;              /* 0 or 1 for STRONG and WEAK */
    int64_t uv;             /* microvolts for ANALOG */
} E200BoardDrive;

/* Faults injected on a net, at the board boundary */
typedef enum {
    E200_BOARD_FAULT_NONE,
    E200_BOARD_FAULT_STUCK_LOW,     /* stuck at 0, overrides every driver */
    E200_BOARD_FAULT_STUCK_HIGH,    /* stuck at 1 */
    E200_BOARD_FAULT_SHORT_GND,     /* shorted to ground: a strong 0 */
    E200_BOARD_FAULT_SHORT_SUPPLY,  /* shorted to the I/O supply */
    E200_BOARD_FAULT_OPEN,          /* the pad is cut from its net */
    E200_BOARD_FAULT_CONTENTION,    /* an external strong driver */
} E200BoardFault;

typedef enum {
    E200_BOARD_CAUSE_RESET,
    E200_BOARD_CAUSE_PAD,       /* the MCU changed what a pad drives */
    E200_BOARD_CAUSE_EXTERNAL,  /* the harness drove or let go of a net */
    E200_BOARD_CAUSE_PART,      /* a button, the potentiometer */
    E200_BOARD_CAUSE_FAULT,
    E200_BOARD_CAUSE_CONFIG,    /* a jumper or a supply */
} E200BoardCause;

typedef struct E200BoardEvent {
    int net;
    E200BoardValue value;
    int64_t uv;             /* -1 when the node has no defined voltage */
    E200BoardCause cause;
    int pad;                /* the pad that caused it, or -1 */
    uint8_t pad_drive;      /* that pad's MPC57XX_SIUL2_DRIVE_* bits */
    bool contention;
} E200BoardEvent;

typedef void E200BoardObserver(void *opaque, const E200BoardEvent *ev);

/* Answers questions about a pad that only the chip's SIUL2 can answer */
typedef struct E200BoardPadOps {
    const char *(*name)(void *opaque, int pad);
    /* The function its MSCR selects, "GPIO[43] (SIUL2)" or "reserved" */
    void (*function)(void *opaque, int pad, char *buf, size_t len);
    /*
     * Package pin of the primary LQFP (0 if unbonded) and the BGA ball
     * name ("-" or NULL if none). Either callback may be NULL.
     */
    uint16_t (*lqfp)(void *opaque, int pad);
    const char *(*ball)(void *opaque, int pad);
    /*
     * The module output that owns the pad now: true, with the module
     * ("DSPI2") and signal ("SCK") as the pin table names them, while
     * the pad's MSCR hands its output buffer to a module. May be NULL.
     */
    bool (*periph)(void *opaque, int pad, const char **module,
                   const char **signal);
    void *opaque;
} E200BoardPadOps;

#define E200_BOARD_MAX_OBSERVERS 16

/*
 * The level of a module output (e200_board_set_periph_output): 0, 1, or
 * one of these. A pad that a module owns and whose output level is
 * UNKNOWN shows as PERIPH, as for a module that does not model its pins.
 */
#define E200_BOARD_PERIPH_RELEASE   (-1)    /* driver off: open drain, Hi-Z */
#define E200_BOARD_PERIPH_UNKNOWN   (-2)

typedef struct E200BoardPeriphOutput {
    char *module;
    char *signal;
    int level;
} E200BoardPeriphOutput;

/* A part that is not in the netlist and drives a net: a lab device */
typedef struct E200BoardPartDrive {
    int net;
    char *owner;
    E200BoardDrive drive;
} E200BoardPartDrive;

typedef struct E200BoardAnalogSink {
    int net;
    Object *obj;
    char *prop;
    unsigned bits;
    int vref;               /* the rail that is the reference */
} E200BoardAnalogSink;

struct E200BoardState {
    SysBusDevice parent_obj;

    const E200BoardDesc *desc;
    E200BoardPadOps pad_ops;
    char *jumper_config;    /* property "jumpers": "J174=3-5+4-6,..." */
    uint32_t io_mv;         /* the MCU's I/O supply, for analog levels */

    int *jumper_pos;        /* by jumper: index into its positions */
    int *node;              /* by net: the node it is part of */
    int64_t *rail_uv;       /* by net: a rail's voltage now, -1 if off */
    uint8_t *pad_drive;     /* by net: the drive of its pad */
    E200BoardDrive *ext;    /* by net: what the harness drives */
    E200BoardFault *fault;  /* by net */
    bool *pressed;          /* by button */
    uint32_t *pot_pos;      /* by potentiometer, 0 to 4095 */
    bool *xcvr_idle;        /* by transceiver: its receiver drives idle */

    E200BoardValue *value;  /* by net: resolved */
    int64_t *uv;            /* by net: resolved voltage, -1 unknown */
    bool *contention;       /* by net */
    bool *led_lit;          /* by LED */

    qemu_irq *pad_in;       /* by net with a pad: level to the SIUL2 */
    int *pad_in_level;      /* by pad line: the level last sent */

    GArray *periph_outputs; /* E200BoardPeriphOutput */
    GArray *part_drives;    /* E200BoardPartDrive */

    GArray *analog_sinks;
    E200BoardObserver *observer[E200_BOARD_MAX_OBSERVERS];
    void *observer_opaque[E200_BOARD_MAX_OBSERVERS];
    int num_observers;
    bool resolving;
    bool resolve_again;
    E200BoardCause cause;
    int cause_pad;
};

/* GPIO lines, one for each net that has a pad, in net order */
#define E200_BOARD_PAD_DRIVE    "pad-drive"     /* from the SIUL2 */
#define E200_BOARD_PAD_LEVEL    "pad-level"     /* to the SIUL2 */

/* Set up before realize */
void e200_board_set_desc(E200BoardState *s, const E200BoardDesc *desc,
                         const E200BoardPadOps *ops);

/* The GPIO index of the net that @pad is on, or -1 */
int e200_board_pad_line(E200BoardState *s, int pad);

int e200_board_find_net(E200BoardState *s, const char *name);
int e200_board_find_conn(E200BoardState *s, const char *name);
const char *e200_board_net_name(E200BoardState *s, int net);
/* The connector pins on @net, joined by spaces, or "" (g_free it) */
char *e200_board_net_conns(E200BoardState *s, int net);
char *e200_board_pad_function(E200BoardState *s, int pad);
const char *e200_board_pad_name(E200BoardState *s, int pad);
/* LQFP package pin, 0 if the pad is not bonded there or unknown */
uint16_t e200_board_pad_lqfp(E200BoardState *s, int pad);
/* BGA ball name, or NULL when unknown / unbonded */
const char *e200_board_pad_ball(E200BoardState *s, int pad);

/* Inputs */
void e200_board_set_rail(E200BoardState *s, int net, int64_t uv);
bool e200_board_set_jumper(E200BoardState *s, const char *name,
                           const char *position, Error **errp);
const char *e200_board_jumper(E200BoardState *s, const char *name);
void e200_board_press(E200BoardState *s, int button, bool pressed);
void e200_board_set_pot(E200BoardState *s, int pot, uint32_t pos);
void e200_board_drive(E200BoardState *s, int net, const E200BoardDrive *d);
void e200_board_set_fault(E200BoardState *s, int net, E200BoardFault f);
void e200_board_set_xcvr_idle(E200BoardState *s, int xcvr, bool idle);

/* Outputs */
E200BoardValue e200_board_value(E200BoardState *s, int net);
int64_t e200_board_uv(E200BoardState *s, int net);
bool e200_board_contention(E200BoardState *s, int net);
bool e200_board_led(E200BoardState *s, int led);
bool e200_board_rail_on(E200BoardState *s, int net);
/* Whether the conducting links join two nets now */
bool e200_board_joined(E200BoardState *s, int a, int b);

/* An ADC input that converts the voltage of @net against rail @vref */
void e200_board_add_analog_sink(E200BoardState *s, int net, Object *obj,
                                const char *prop, unsigned bits, int vref);
void e200_board_add_observer(E200BoardState *s, E200BoardObserver *cb,
                             void *opaque);

/*
 * The board of an MPC57xx: @desc on the pads of @siul2. Call init before
 * the board is realized, and wire once both are realized.
 */
typedef struct MPC57xxSIUL2State MPC57xxSIUL2State;
void e200_board_init_siul2(E200BoardState *s, const E200BoardDesc *desc,
                           MPC57xxSIUL2State *siul2);
void e200_board_wire_siul2(E200BoardState *s, MPC57xxSIUL2State *siul2);
int e200_board_find_led(E200BoardState *s, const char *name);
int e200_board_find_button(E200BoardState *s, const char *name);

const char *e200_board_value_name(E200BoardValue v);
const char *e200_board_cause_name(E200BoardCause c);
const char *e200_board_fault_name(E200BoardFault f);
bool e200_board_parse_fault(const char *name, E200BoardFault *f);
E200BoardFault e200_board_fault(E200BoardState *s, int net);

/* The net that @pad is on, or -1 */
int e200_board_pad_net(E200BoardState *s, int pad);
/*
 * A net by the name a harness uses: "net:NAME", "conn:J1-2", "pad:PA3",
 * or the bare net name, connector pin or pad name; -1 if none.
 */
int e200_board_find_signal(E200BoardState *s, const char *name);
/* The board of the machine, or NULL if it has none */
E200BoardState *e200_board_get(void);

/*
 * Module outputs. A module registers each output it models with the
 * module and signal names of the chip's pin table and sets its level;
 * the board puts that level on every pad whose MSCR routes the output,
 * as a push-pull driver (0, 1) or none (RELEASE). Registering the same
 * output again returns the same handle.
 */
int e200_board_add_periph_output(E200BoardState *s, const char *module,
                                 const char *signal);
void e200_board_set_periph_output(E200BoardState *s, int out, int level);
/* The first net on which a pad routes output @out now, or -1 */
int e200_board_periph_net(E200BoardState *s, int out);

/*
 * Parts outside the netlist (lab devices) that drive a net: each driver
 * is a class 1 (STRONG) or class 3 (WEAK, a pull-up) source of its own,
 * apart from the harness's drive (e200_board_drive) on the same net.
 */
int e200_board_add_part_drive(E200BoardState *s, int net,
                              const char *owner);
void e200_board_part_drive(E200BoardState *s, int drv,
                           const E200BoardDrive *d);

#endif
