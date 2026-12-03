/*
 * e200 test device: lets a bare-metal test program end QEMU with an exit
 * status.
 *
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 * Plan: plans/qemu-mpc5744p.md, D6 and Q2.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_E200_TESTDEV_H
#define HW_MISC_E200_TESTDEV_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_E200_TESTDEV "e200-testdev"
OBJECT_DECLARE_SIMPLE_TYPE(E200TestDevState, E200_TESTDEV)

#define E200_TESTDEV_MMIO_SIZE  0x100

/* Registers (32-bit, big-endian) */
#define E200_TESTDEV_EXIT       0x00    /* W: exit QEMU with this status */
#define E200_TESTDEV_ID         0x04    /* R: E200_TESTDEV_ID_VALUE */
#define E200_TESTDEV_ID_VALUE   0x45323030  /* "E200" */

struct E200TestDevState {
    SysBusDevice parent_obj;

    MemoryRegion mmio;
};

#endif
