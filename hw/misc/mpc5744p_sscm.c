/*
 * MPC5744P System Status and Configuration Module (SSCM)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, Q2.
 *
 * Registers (MPC5744PRM 56.3; 8, 16 and 32-bit aligned accesses):
 *   0x00 STATUS     16 R    BMODE and VLE from the boot sector search;
 *                           CER/CERS 0 (no DCF errors), NXEN 0, SEC 0
 *                           (factory NVSCI 0x55AA_55AA: unsecured), PUB 0
 *                           (Serial Boot Control 0x55AA: backdoor password)
 *   0x02 MEMCONFIG  16 R    JPIN 0x345, IVLD 1, MREV 3 (N15P), DVLD 1
 *                           (Addendum 2.4.11)
 *   0x06 ERROR      16 R/W  PAE, RAE (stored; bus aborts not modelled)
 *   0x08 DEBUGPORT  16 R/W  DEBUG_MODE (stored)
 *   0x20 UOPS       32 R    0xFFFF_FFFF (no UOPT DCF record)
 *   0x28 PSA        32 R    start address found by the boot search
 * Other offsets read as zero and ignore writes: "SSCM does not generate
 * transfer errors in all memory holes" (56.3).
 *
 * The boot sector search itself is done by the SoC at reset
 * (hw/ppc/mpc5744p_soc.c), which reports its result here.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/misc/mpc5744p_sscm.h"
#include "migration/vmstate.h"
#include "trace.h"

#define A_STATUS        0x00
#define A_MEMCONFIG     0x02
#define A_ERROR         0x06
#define A_DEBUGPORT     0x08
#define A_UOPS          0x20
#define A_PSA           0x28

#define STATUS_VLE      (1u << 4)
#define STATUS_BMODE_SHIFT 5

/* JPIN 0x345, IVLD 1, MREV 3, DVLD 1 */
#define MEMCONFIG_VALUE ((0x345u << 6) | (1u << 5) | (3u << 1) | 1u)

#define ERROR_MASK      0x0003u     /* PAE, RAE */
#define DEBUGPORT_MASK  0x0007u     /* DEBUG_MODE */
#define UOPS_VALUE      0xFFFFFFFFu

void mpc5744p_sscm_set_boot(MPC5744PSSCMState *s, unsigned bmode, bool vle,
                            uint32_t psa)
{
    s->bmode = bmode & 7;
    s->vle = vle;
    s->psa = psa;
}

static uint16_t sscm_status(MPC5744PSSCMState *s)
{
    return (s->bmode << STATUS_BMODE_SHIFT) | (s->vle ? STATUS_VLE : 0);
}

/* The register file as big-endian bytes */
static uint8_t sscm_read_byte(MPC5744PSSCMState *s, hwaddr off)
{
    uint32_t word;

    switch (off & ~3) {
    case A_STATUS:
        word = (sscm_status(s) << 16) | MEMCONFIG_VALUE;
        break;
    case 0x04:
        word = s->error;
        break;
    case A_DEBUGPORT:
        word = (uint32_t)s->debugport << 16;
        break;
    case A_UOPS:
        word = UOPS_VALUE;
        break;
    case A_PSA:
        word = s->psa;
        break;
    default:
        word = 0;
        break;
    }
    return word >> ((3 - (off & 3)) * 8);
}

static uint64_t sscm_read(void *opaque, hwaddr addr, unsigned size)
{
    MPC5744PSSCMState *s = opaque;
    uint64_t val = 0;
    unsigned i;

    for (i = 0; i < size; i++) {
        val = (val << 8) | sscm_read_byte(s, addr + i);
    }
    trace_mpc5744p_sscm_read(addr, size, val);
    return val;
}

static void sscm_write(void *opaque, hwaddr addr, uint64_t val,
                       unsigned size)
{
    MPC5744PSSCMState *s = opaque;
    unsigned i;

    trace_mpc5744p_sscm_write(addr, size, val);
    for (i = 0; i < size; i++) {
        hwaddr off = addr + i;
        uint8_t byte = val >> ((size - 1 - i) * 8);

        switch (off) {
        case A_ERROR + 1:
            s->error = byte & ERROR_MASK;
            if (s->error) {
                qemu_log_mask(LOG_UNIMP, "mpc5744p-sscm: SSCM_ERROR "
                              "PAE/RAE bus aborts not modelled\n");
            }
            break;
        case A_DEBUGPORT + 1:
            s->debugport = byte & DEBUGPORT_MASK;
            break;
        case A_STATUS:
        case A_STATUS + 1:
            /* CER and CERS are write-1-to-clear and always 0 here */
            break;
        default:
            if (off == A_ERROR || off == A_DEBUGPORT) {
                break;      /* reserved upper bytes */
            }
            qemu_log_mask(LOG_GUEST_ERROR, "mpc5744p-sscm: write to "
                          "read-only or reserved offset 0x%" HWADDR_PRIx
                          "\n", off);
            break;
        }
    }
}

static const MemoryRegionOps sscm_ops = {
    .read = sscm_read,
    .write = sscm_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
        .unaligned = false,
    },
    .impl = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

static void sscm_reset(DeviceState *dev)
{
    MPC5744PSSCMState *s = MPC5744P_SSCM(dev);

    /* The boot fields are rewritten by the boot logic after this */
    s->error = 0;
    s->debugport = 0;
}

static void sscm_init(Object *obj)
{
    MPC5744PSSCMState *s = MPC5744P_SSCM(obj);

    memory_region_init_io(&s->mmio, obj, &sscm_ops, s, TYPE_MPC5744P_SSCM,
                          MPC5744P_SSCM_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
}

static const VMStateDescription vmstate_sscm = {
    .name = TYPE_MPC5744P_SSCM,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT16(error, MPC5744PSSCMState),
        VMSTATE_UINT16(debugport, MPC5744PSSCMState),
        VMSTATE_UINT8(bmode, MPC5744PSSCMState),
        VMSTATE_BOOL(vle, MPC5744PSSCMState),
        VMSTATE_UINT32(psa, MPC5744PSSCMState),
        VMSTATE_END_OF_LIST()
    },
};

static void sscm_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->desc = "MPC5744P system status and configuration (e200 fork)";
    dc->vmsd = &vmstate_sscm;
    device_class_set_legacy_reset(dc, sscm_reset);
}

static const TypeInfo sscm_info = {
    .name          = TYPE_MPC5744P_SSCM,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(MPC5744PSSCMState),
    .instance_init = sscm_init,
    .class_init    = sscm_class_init,
};

static void sscm_register_types(void)
{
    type_register_static(&sscm_info);
}

type_init(sscm_register_types)
