/*
 * e200 laboratory devices: parts that a harness attaches to board nets
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_E200_LAB_H
#define HW_MISC_E200_LAB_H

#include "hw/core/qdev.h"
#include "hw/misc/e200_board.h"
#include "qemu/timer.h"

#define TYPE_E200_LAB_I2C "e200-lab-i2c"
#define TYPE_E200_LAB_SPI "e200-lab-spi"

/*
 * A register map: @num registers of @width bits, each with a reset value
 * and a write mask (the bits a bus write changes; the others are
 * read-only). Written as "ADDR=VALUE[/WMASK],...": registers not named
 * reset to 0 and are writable. In a -device option the commas are
 * doubled.
 */
typedef struct E200LabRegs {
    uint32_t num;
    unsigned width;
    uint32_t *reset;
    uint32_t *wmask;
    uint32_t *val;
} E200LabRegs;

bool e200_lab_regs_init(E200LabRegs *r, uint32_t num, unsigned width,
                        const char *spec, Error **errp);
void e200_lab_regs_reset(E200LabRegs *r);
uint32_t e200_lab_regs_read(E200LabRegs *r, uint32_t addr);
void e200_lab_regs_write(E200LabRegs *r, uint32_t addr, uint32_t val);
/* "ADDR=VALUE,..." of every register that is not 0 (g_free it) */
char *e200_lab_regs_dump(E200LabRegs *r);

/*
 * State changes at fixed virtual times after each reset, written as
 * "NS@ADDR=VALUE,...": the register takes VALUE at NS, whatever its
 * write mask says (the device itself changes it).
 */
typedef struct E200LabSchedule {
    GArray *events;
    QEMUTimer *timer;
    E200LabRegs *regs;
    int64_t base;
    guint next;
} E200LabSchedule;

bool e200_lab_schedule_init(E200LabSchedule *sch, E200LabRegs *regs,
                            const char *spec, Error **errp);
void e200_lab_schedule_reset(E200LabSchedule *sch);

/* What a lab device saw on its bus, for the harness */
typedef enum {
    E200_LAB_BUS_START,     /* I2C START or repeated START */
    E200_LAB_BUS_ADDRESS,   /* I2C address byte: addr, read, ack */
    E200_LAB_BUS_DATA,      /* I2C data byte: data, read, ack */
    E200_LAB_BUS_STOP,      /* I2C STOP */
    E200_LAB_BUS_SELECT,    /* SPI chip select asserted */
    E200_LAB_BUS_FRAME,     /* SPI frame: data (MOSI), resp (MISO) */
    E200_LAB_BUS_DESELECT,  /* SPI chip select negated: bits left over */
} E200LabBusEventKind;

typedef struct E200LabBusEvent {
    const char *device;     /* the QOM path of the device */
    E200LabBusEventKind kind;
    int64_t t;              /* QEMU_CLOCK_VIRTUAL ns */
    uint32_t addr;
    uint32_t data;
    uint32_t resp;
    unsigned bits;
    bool read;
    bool ack;
} E200LabBusEvent;

typedef void E200LabBusObserver(void *opaque, const E200LabBusEvent *ev);

void e200_lab_add_bus_observer(E200LabBusObserver *cb, void *opaque);
void e200_lab_bus_event(Object *dev, const E200LabBusEvent *ev);

/*
 * The net @name names on the machine's board ("J5-1", "net:PA0",
 * "pad:PA0", ...), for the property @prop of a device
 */
int e200_lab_find_net(E200BoardState *b, const char *prop, const char *name,
                      Error **errp);
/* 0 or 1 for a net at LOW or HIGH, -1 for anything else */
int e200_lab_level(E200BoardValue v);

/* A device's log of what it saw, kept to the last 64 KiB */
void e200_lab_log(GString *log, const char *fmt, ...) G_GNUC_PRINTF(2, 3);

#endif
