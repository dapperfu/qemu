/*
 * Synthetic SIL fixture for protocol and net tests.
 *
 * This machine is not an e200 MCU. The only accepted CPU is the
 * upstream 405 alias, used so qtest can realize a machine. e200 CPU
 * names are rejected by valid_cpu_types.
 *
 * [Req: QEMU-SRS-CPU-007]
 * [Req: QEMU-SRS-IO-001]
 * [Req: QEMU-SRS-TIME-001]
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "qobject/qjson.h"
#include "qobject/qdict.h"
#include "qobject/qobject.h"
#include "chardev/char.h"
#include "chardev/char-fe.h"
#include "hw/core/boards.h"
#include "hw/core/sysbus.h"
#include "hw/core/irq.h"
#include "hw/ppc/ppc.h"
#include "system/address-spaces.h"
#include "system/system.h"
#include "system/runstate.h"
#include "system/reset.h"
#include "hw/core/loader.h"
#include "exec/page-protection.h"
#include "qemu/timer.h"

#define TYPE_E200_FIXTURE_NET "e200-fixture-net"
OBJECT_DECLARE_SIMPLE_TYPE(E200FixtureNet, E200_FIXTURE_NET)

#define FIXTURE_MMIO 0x80000000u
#define FIXTURE_SESSION "e200-fixture"

struct E200FixtureNet {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
    CharFrontend chr;
    qemu_irq irq;
    uint8_t level;
    int64_t time_ns;
    uint64_t expect_seq;
    uint64_t out_seq;
    bool joined;
    unsigned rejects;
    GString *rx;
};

static void fixture_send(E200FixtureNet *s, const char *line)
{
    size_t len = strlen(line);
    int wrote;

    if (!qemu_chr_fe_backend_connected(&s->chr)) {
        return;
    }
    wrote = qemu_chr_fe_write(&s->chr, (const uint8_t *)line, len);
    if (wrote != (int)len) {
        s->rejects++;
    }
}

static void fixture_error(E200FixtureNet *s, const char *code, uint64_t req)
{
    char buf[256];

    s->rejects++;
    s->out_seq++;
    snprintf(buf, sizeof(buf),
             "{\"v\":1,\"session\":\"%s\",\"seq\":%" PRIu64
             ",\"time_ns\":%" PRId64
             ",\"op\":\"error\",\"code\":\"%s\",\"req\":%" PRIu64 "}\n",
             FIXTURE_SESSION, s->out_seq, s->time_ns, code, req);
    fixture_send(s, buf);
}

static void fixture_ack(E200FixtureNet *s, const char *op, uint64_t req)
{
    char buf[320];

    s->out_seq++;
    snprintf(buf, sizeof(buf),
             "{\"v\":1,\"session\":\"%s\",\"seq\":%" PRIu64
             ",\"time_ns\":%" PRId64
             ",\"op\":\"ack\",\"req\":%" PRIu64
             ",\"for\":\"%s\",\"pin\":\"NET0\",\"level\":%u}\n",
             FIXTURE_SESSION, s->out_seq, s->time_ns, req, op, s->level);
    fixture_send(s, buf);
}

static void fixture_handle(E200FixtureNet *s, const char *line)
{
    QObject *obj;
    QDict *msg;
    const char *op;
    const char *session;
    int64_t seq;
    int64_t time_ns;

    obj = qobject_from_json(line, NULL);
    if (!obj || qobject_type(obj) != QTYPE_QDICT) {
        if (obj) {
            qobject_unref(obj);
        }
        fixture_error(s, "malformed", 0);
        return;
    }
    msg = qobject_to(QDict, obj);
    op = qdict_get_try_str(msg, "op");
    session = qdict_get_try_str(msg, "session");
    seq = qdict_get_try_int(msg, "seq", -1);
    time_ns = qdict_get_try_int(msg, "time_ns", -1);
    if (!op || seq < 1 || time_ns < 0 || qdict_get_try_int(msg, "v", -1) != 1) {
        fixture_error(s, "malformed", seq < 0 ? 0 : (uint64_t)seq);
        qobject_unref(obj);
        return;
    }
    if ((uint64_t)seq != s->expect_seq) {
        fixture_error(s, "sequence", (uint64_t)seq);
        qobject_unref(obj);
        return;
    }
    s->expect_seq++;
    if (time_ns < s->time_ns) {
        fixture_error(s, "late", (uint64_t)seq);
        qobject_unref(obj);
        return;
    }

    if (g_str_equal(op, "hello")) {
        char buf[384];

        s->joined = true;
        s->out_seq++;
        snprintf(buf, sizeof(buf),
                 "{\"v\":1,\"session\":\"%s\",\"seq\":%" PRIu64
                 ",\"time_ns\":%" PRId64
                 ",\"op\":\"capabilities\",\"pins\":[\"NET0\"],"
                 "\"mcu\":null,\"note\":\"synthetic fixture\"}\n",
                 FIXTURE_SESSION, s->out_seq, s->time_ns);
        fixture_send(s, buf);
    } else if (!s->joined || !session || !g_str_equal(session, FIXTURE_SESSION)) {
        fixture_error(s, "session", (uint64_t)seq);
    } else if (g_str_equal(op, "drive_gpio")) {
        const char *pin = qdict_get_try_str(msg, "pin");
        int64_t level = qdict_get_try_int(msg, "level", -1);

        if (!pin || !g_str_equal(pin, "NET0") || (level != 0 && level != 1)) {
            fixture_error(s, "pin", (uint64_t)seq);
        } else {
            s->time_ns = time_ns;
            s->level = (uint8_t)level;
            qemu_set_irq(s->irq, s->level);
            fixture_ack(s, "drive_gpio", (uint64_t)seq);
        }
    } else if (g_str_equal(op, "observe")) {
        s->time_ns = time_ns;
        fixture_ack(s, "observe", (uint64_t)seq);
    } else if (g_str_equal(op, "advance_time")) {
        int64_t delta = qdict_get_try_int(msg, "delta_ns", -1);

        if (delta < 0) {
            fixture_error(s, "time", (uint64_t)seq);
        } else {
            s->time_ns = time_ns + delta;
            qemu_clock_advance_virtual_time(s->time_ns);
            fixture_ack(s, "advance_time", (uint64_t)seq);
        }
    } else {
        fixture_error(s, "unsupported", (uint64_t)seq);
    }
    qobject_unref(obj);
}

static int fixture_can_read(void *opaque)
{
    return 1024;
}

static void fixture_read(void *opaque, const uint8_t *buf, int size)
{
    E200FixtureNet *s = opaque;
    int i;

    for (i = 0; i < size; i++) {
        if (buf[i] == '\n') {
            fixture_handle(s, s->rx->str);
            g_string_truncate(s->rx, 0);
        } else if (s->rx->len < 2048) {
            g_string_append_c(s->rx, buf[i]);
        } else {
            g_string_truncate(s->rx, 0);
            fixture_error(s, "overflow", 0);
        }
    }
}

static void fixture_event(void *opaque, QEMUChrEvent event)
{
    E200FixtureNet *s = opaque;

    if (event == CHR_EVENT_CLOSED) {
        s->joined = false;
        s->expect_seq = 1;
        g_string_truncate(s->rx, 0);
    }
}

static uint64_t fixture_mmio_read(void *opaque, hwaddr addr, unsigned size)
{
    E200FixtureNet *s = opaque;

    if (addr == 0 && size == 1) {
        return s->level;
    }
    return 0;
}

static void fixture_mmio_write(void *opaque, hwaddr addr, uint64_t val,
                               unsigned size)
{
    E200FixtureNet *s = opaque;
    char buf[256];

    if (addr != 0 || size != 1 || (val != 0 && val != 1)) {
        return;
    }
    s->level = (uint8_t)val;
    qemu_set_irq(s->irq, s->level);
    if (s->joined) {
        s->out_seq++;
        snprintf(buf, sizeof(buf),
                 "{\"v\":1,\"session\":\"%s\",\"seq\":%" PRIu64
                 ",\"time_ns\":%" PRId64
                 ",\"event\":\"gpio_changed\",\"pin\":\"NET0\",\"level\":%u,"
                 "\"source\":\"fixture\"}\n",
                 FIXTURE_SESSION, s->out_seq, s->time_ns, s->level);
        fixture_send(s, buf);
    }
}

static const MemoryRegionOps fixture_mmio_ops = {
    .read = fixture_mmio_read,
    .write = fixture_mmio_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 1,
};

static void fixture_net_realize(DeviceState *dev, Error **errp)
{
    E200FixtureNet *s = E200_FIXTURE_NET(dev);

    if (qemu_chr_fe_backend_connected(&s->chr)) {
        qemu_chr_fe_set_handlers(&s->chr, fixture_can_read, fixture_read,
                                 fixture_event, NULL, s, NULL, true);
    }
}

static void fixture_net_init(Object *obj)
{
    E200FixtureNet *s = E200_FIXTURE_NET(obj);

    s->expect_seq = 1;
    s->rx = g_string_new(NULL);
    memory_region_init_io(&s->mmio, obj, &fixture_mmio_ops, s,
                          "e200-fixture-net", 4);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mmio);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
}

static void fixture_net_finalize(Object *obj)
{
    E200FixtureNet *s = E200_FIXTURE_NET(obj);

    g_string_free(s->rx, TRUE);
}

static void fixture_net_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = fixture_net_realize;
    dc->user_creatable = false;
}

static const TypeInfo fixture_net_info = {
    .name = TYPE_E200_FIXTURE_NET,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(E200FixtureNet),
    .instance_init = fixture_net_init,
    .instance_finalize = fixture_net_finalize,
    .class_init = fixture_net_class_init,
};

#define TYPE_E200_FIXTURE_MACHINE MACHINE_TYPE_NAME("e200-fixture")
OBJECT_DECLARE_SIMPLE_TYPE(E200FixtureMachineState, E200_FIXTURE_MACHINE)

struct E200FixtureMachineState {
    MachineState parent_obj;
    PowerPCCPU cpu;
    E200FixtureNet net;
    char *sil_path;
};

static void fixture_machine_init(MachineState *machine)
{
    E200FixtureMachineState *ms = E200_FIXTURE_MACHINE(machine);
    Chardev *chr = NULL;

    object_initialize_child(OBJECT(ms), "cpu", &ms->cpu, machine->cpu_type);
    if (!qdev_realize(DEVICE(&ms->cpu), NULL, &error_fatal)) {
        return;
    }

    memory_region_add_subregion(get_system_memory(), 0, machine->ram);

    object_initialize_child(OBJECT(ms), "net", &ms->net, TYPE_E200_FIXTURE_NET);
    if (ms->sil_path) {
        g_autofree char *backend = g_strdup_printf(
            "unix:%s,server=on,wait=off", ms->sil_path);
        chr = qemu_chr_new("e200-sil", backend, NULL);
        if (!chr) {
            error_setg(&error_fatal, "failed to open SIL socket");
        }
        if (!qemu_chr_fe_init(&ms->net.chr, chr, &error_fatal)) {
            return;
        }
    }
    sysbus_realize(SYS_BUS_DEVICE(&ms->net), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(&ms->net), 0, FIXTURE_MMIO);
}

static char *fixture_get_sil_path(Object *obj, Error **errp)
{
    return g_strdup(E200_FIXTURE_MACHINE(obj)->sil_path);
}

static void fixture_set_sil_path(Object *obj, const char *value, Error **errp)
{
    E200FixtureMachineState *ms = E200_FIXTURE_MACHINE(obj);

    g_free(ms->sil_path);
    ms->sil_path = g_strdup(value);
}

static void fixture_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    static const char * const valid_cpu_types[] = {
        POWERPC_CPU_TYPE_NAME("405d4"),
        NULL,
    };

    mc->desc = "Synthetic e200 SIL fixture (not an MCU)";
    mc->init = fixture_machine_init;
    mc->default_cpu_type = POWERPC_CPU_TYPE_NAME("405d4");
    mc->valid_cpu_types = valid_cpu_types;
    mc->default_ram_id = "ram";
    mc->default_ram_size = 64 * KiB;
    object_class_property_add_str(oc, "sil-path",
                                  fixture_get_sil_path, fixture_set_sil_path);
    object_class_property_set_description(oc, "sil-path",
        "Unix socket path for the synthetic SIL endpoint");
}

static const TypeInfo fixture_machine_info = {
    .name = TYPE_E200_FIXTURE_MACHINE,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(E200FixtureMachineState),
    .class_init = fixture_machine_class_init,
};

#define TYPE_E200_CPU_EXIT "e200-cpu-exit"
OBJECT_DECLARE_SIMPLE_TYPE(E200CpuExit, E200_CPU_EXIT)

struct E200CpuExit {
    SysBusDevice parent_obj;
    MemoryRegion mmio;
};

static uint64_t e200_cpu_exit_read(void *opaque, hwaddr addr, unsigned size)
{
    return 0;
}

static void e200_cpu_exit_write(void *opaque, hwaddr addr, uint64_t value,
                                unsigned size)
{
    qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_GUEST_SHUTDOWN,
                                           value & 0xff);
}

static const MemoryRegionOps e200_cpu_exit_ops = {
    .read = e200_cpu_exit_read,
    .write = e200_cpu_exit_write,
    .endianness = DEVICE_BIG_ENDIAN,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
};

static void e200_cpu_exit_init(Object *obj)
{
    E200CpuExit *dev = E200_CPU_EXIT(obj);

    memory_region_init_io(&dev->mmio, obj, &e200_cpu_exit_ops, dev,
                          "e200-cpu-exit", 4);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &dev->mmio);
}

static const TypeInfo e200_cpu_exit_info = {
    .name = TYPE_E200_CPU_EXIT,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(E200CpuExit),
    .instance_init = e200_cpu_exit_init,
};

typedef struct E200CpuMachineState {
    MachineState parent_obj;
    PowerPCCPU cpu;
    E200CpuExit exit_dev;
} E200CpuMachineState;

static void e200_cpu_machine_init(MachineState *machine)
{
    E200CpuMachineState *ms = container_of(machine, E200CpuMachineState,
                                           parent_obj);
    /*
     * Book E resets to 0xFFFFFFFC, which has room for one instruction.
     * Branch to address 0, where the test image is loaded.
     * e_b encoding: VLEPEM BD24, displacement +4.
     */
    static const uint8_t reset_branch[] = { 0x78, 0x00, 0x00, 0x04 };

    object_initialize_child(OBJECT(ms), "cpu", &ms->cpu, machine->cpu_type);
    qdev_realize(DEVICE(&ms->cpu), NULL, &error_fatal);
    /*
     * Book E fetch uses the TLB even when MSR[IR] is clear. Cover the
     * reset vector and the test image with identity translations.
     */
    {
        CPUPPCState *env = &ms->cpu.env;
        int i;
        for (i = 0; i < 2; i++) {
            env->tlb.tlbe[i].EPN = (target_ulong)i << 31;
            env->tlb.tlbe[i].RPN = (target_ulong)i << 31;
            env->tlb.tlbe[i].size = 1u << 31;
            env->tlb.tlbe[i].PID = 0;
            env->tlb.tlbe[i].prot = PAGE_VALID | PAGE_READ | PAGE_WRITE |
                                    PAGE_EXEC |
                                    (PAGE_READ | PAGE_WRITE | PAGE_EXEC) << 4;
        }
    }
    memory_region_add_subregion(get_system_memory(), 0, machine->ram);
    rom_add_blob_fixed("e200-reset-branch", reset_branch,
                       sizeof(reset_branch), 0xfffffffc);
    object_initialize_child(OBJECT(ms), "exit", &ms->exit_dev,
                            TYPE_E200_CPU_EXIT);
    sysbus_realize(SYS_BUS_DEVICE(&ms->exit_dev), &error_fatal);
    memory_region_add_subregion_overlap(
        get_system_memory(), 0x10000,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(&ms->exit_dev), 0), 1);
}

static void e200_cpu_machine_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    static const char * const valid_cpu_types[] = {
        POWERPC_CPU_TYPE_NAME("e200z0"),
        NULL,
    };

    mc->desc = "e200 instruction harness (not an MCU)";
    mc->init = e200_cpu_machine_init;
    mc->default_cpu_type = POWERPC_CPU_TYPE_NAME("e200z0");
    mc->valid_cpu_types = valid_cpu_types;
    mc->default_ram_id = "ram";
    mc->default_ram_size = 64 * KiB;
}

static const TypeInfo e200_cpu_machine_info = {
    .name = "e200-cpu-machine",
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(E200CpuMachineState),
    .class_init = e200_cpu_machine_class_init,
};

static void e200_fixture_register(void)
{
    type_register_static(&fixture_net_info);
    type_register_static(&fixture_machine_info);
    type_register_static(&e200_cpu_exit_info);
    type_register_static(&e200_cpu_machine_info);
}

type_init(e200_fixture_register);
