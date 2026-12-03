/*
 * e200 test device: lets a bare-metal test program end QEMU with an exit
 * status. Used by the e200-test machine and, with test-device=on, by
 * devkit-mpc5744p. Emulator-only: no such device exists on any chip.
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, D6.
 *
 * Registers (32-bit accesses only):
 *   0x00 EXIT  W  end QEMU; 0 is a pass, any other value (low 8 bits) is
 *                 the failing test's code and the run ends as a guest panic
 *   0x04 ID    R  0x45323030 ("E200")
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/misc/e200_testdev.h"
#include "system/runstate.h"

static uint64_t e200_testdev_read(void *opaque, hwaddr addr, unsigned size)
{
    switch (addr) {
    case E200_TESTDEV_ID:
        return E200_TESTDEV_ID_VALUE;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: read of unknown register 0x%"
                      HWADDR_PRIx "\n", TYPE_E200_TESTDEV, addr);
        return 0;
    }
}

static void e200_testdev_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    switch (addr) {
    case E200_TESTDEV_EXIT:
        qemu_system_shutdown_request_with_code(
            val ? SHUTDOWN_CAUSE_GUEST_PANIC : SHUTDOWN_CAUSE_GUEST_SHUTDOWN,
            (int)(val & 0xff));
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: write of unknown register 0x%"
                      HWADDR_PRIx "\n", TYPE_E200_TESTDEV, addr);
        break;
    }
}

static const MemoryRegionOps e200_testdev_ops = {
    .read = e200_testdev_read,
    .write = e200_testdev_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 4,
    },
};

static void e200_testdev_init(Object *obj)
{
    E200TestDevState *s = E200_TESTDEV(obj);

    memory_region_init_io(&s->mmio, obj, &e200_testdev_ops, s,
                          TYPE_E200_TESTDEV, E200_TESTDEV_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
}

static void e200_testdev_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->desc = "e200 test exit device (emulator only; e200 fork)";
}

static const TypeInfo e200_testdev_info = {
    .name          = TYPE_E200_TESTDEV,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(E200TestDevState),
    .instance_init = e200_testdev_init,
    .class_init    = e200_testdev_class_init,
};

static void e200_testdev_register_types(void)
{
    type_register_static(&e200_testdev_info);
}

type_init(e200_testdev_register_types)
