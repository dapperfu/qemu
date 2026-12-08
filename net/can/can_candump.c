/*
 * CAN host endpoint: candump log file
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * A can-bus has two host endpoints. can-host-socketcan joins it to a
 * Linux SocketCAN interface, real (can0) or virtual (vcan0). This object
 * is the other one: it writes every frame on the bus to a file in the
 * candump -l format, which canplayer and log2asc read. A line is
 *
 *   (seconds.microseconds) ifname id#data
 *
 * with a 10-digit second count and a 6-digit microsecond count, the
 * absolute time of the host (can-utils candump.c). "if" is only the name
 * in that line. It does not open an interface, and it is not a /dev path.
 *
 * The frame text is the can-utils compact form (lib.h): 3 hex digits for
 * a standard identifier, 8 for an extended one or an error frame, '#'
 * then the data bytes, 'R' and the length for a remote frame, and '##'
 * plus a flags nibble for a CAN FD frame.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qom/object.h"
#include "net/can_emu.h"
#include "net/can_host.h"

#define TYPE_CAN_HOST_CANDUMP "can-host-candump"
OBJECT_DECLARE_SIMPLE_TYPE(CanHostCandump, CAN_HOST_CANDUMP)

/* Including the trailing NUL, as Linux IFNAMSIZ. */
#define CANDUMP_IFNAME_SIZE 16

struct CanHostCandump {
    CanHostState parent;
    char *path;
    char *ifname;
    int fd;
    bool warned;
};

static int candump_format_frame(char *buf, size_t size,
                                const qemu_can_frame *f)
{
    bool fd = f->flags & QEMU_CAN_FRMF_TYPE_FD;
    bool err = f->can_id & QEMU_CAN_ERR_FLAG;
    bool eff = f->can_id & QEMU_CAN_EFF_FLAG;
    bool rtr = !fd && !err && (f->can_id & QEMU_CAN_RTR_FLAG);
    /*
     * Classical CAN carries at most 8 data bytes. A CAN FD frame stores
     * its byte count in can_dlc, as the SocketCAN canfd_frame length.
     */
    unsigned len = fd ? MIN(f->can_dlc, sizeof(f->data)) : MIN(f->can_dlc, 8);
    unsigned i;
    int n;

    if (err) {
        n = snprintf(buf, size, "%08X#",
                     f->can_id & (QEMU_CAN_ERR_FLAG | QEMU_CAN_EFF_MASK));
    } else if (eff) {
        n = snprintf(buf, size, "%08X#", f->can_id & QEMU_CAN_EFF_MASK);
    } else {
        n = snprintf(buf, size, "%03X#", f->can_id & QEMU_CAN_SFF_MASK);
    }
    if (n < 0 || (size_t)n >= size) {
        return -1;
    }

    if (rtr) {
        int r = len ? snprintf(buf + n, size - n, "R%X", len)
                    : snprintf(buf + n, size - n, "R");

        if (r < 0 || (size_t)n + r >= size) {
            return -1;
        }
        return n + r;
    }

    if (fd) {
        int r = snprintf(buf + n, size - n, "#%X", f->flags & 0x0f);

        if (r < 0 || (size_t)n + r >= size) {
            return -1;
        }
        n += r;
    }

    for (i = 0; i < len; i++) {
        int r = snprintf(buf + n, size - n, "%02X", f->data[i]);

        if (r < 0 || (size_t)n + r >= size) {
            return -1;
        }
        n += r;
    }
    return n;
}

static void candump_log_frame(CanHostCandump *c, const qemu_can_frame *f)
{
    char frame[160];
    char line[64 + CANDUMP_IFNAME_SIZE + sizeof(frame)];
    int64_t us, sec, usec;
    int n, flen;
    ssize_t wr;

    if (c->fd < 0) {
        return;
    }

    flen = candump_format_frame(frame, sizeof(frame), f);
    if (flen < 0) {
        return;
    }

    us = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
    sec = us / G_USEC_PER_SEC;
    usec = us % G_USEC_PER_SEC;
    n = snprintf(line, sizeof(line),
                 "(%010" PRId64 ".%06" PRId64 ") %s %s\n",
                 sec, usec, c->ifname, frame);
    if (n < 0 || (size_t)n >= sizeof(line)) {
        return;
    }

    wr = qemu_write_full(c->fd, line, n);
    if (wr != n && !c->warned) {
        warn_report("candump log %s: write failed (%s)",
                    c->path, strerror(errno));
        c->warned = true;
    }
}

static bool can_host_candump_can_receive(CanBusClientState *client)
{
    return true;
}

static ssize_t can_host_candump_receive(CanBusClientState *client,
                                        const qemu_can_frame *frames,
                                        size_t frames_cnt)
{
    CanHostState *ch = container_of(client, CanHostState, bus_client);
    CanHostCandump *c = CAN_HOST_CANDUMP(ch);
    size_t i;

    for (i = 0; i < frames_cnt; i++) {
        candump_log_frame(c, &frames[i]);
    }
    return frames_cnt;
}

static void can_host_candump_disconnect(CanHostState *ch)
{
    CanHostCandump *c = CAN_HOST_CANDUMP(ch);

    if (c->fd >= 0) {
        qemu_close(c->fd);
        c->fd = -1;
    }
}

static CanBusClientInfo can_host_candump_bus_client_info = {
    .can_receive = can_host_candump_can_receive,
    .receive = can_host_candump_receive,
};

static void can_host_candump_connect(CanHostState *ch, Error **errp)
{
    CanHostCandump *c = CAN_HOST_CANDUMP(ch);
    int fd;

    if (!c->path) {
        error_setg(errp, "'file' property not set");
        return;
    }

    fd = qemu_create(c->path, O_WRONLY | O_TRUNC | O_BINARY, 0666, errp);
    if (fd < 0) {
        return;
    }

    c->fd = fd;
    ch->bus_client.info = &can_host_candump_bus_client_info;
}

static char *can_host_candump_get_if(Object *obj, Error **errp)
{
    CanHostCandump *c = CAN_HOST_CANDUMP(obj);

    return g_strdup(c->ifname);
}

static bool candump_ifname_ok(const char *value, Error **errp)
{
    size_t len, i;

    if (!value || !value[0]) {
        error_setg(errp, "CAN interface name is empty");
        return false;
    }
    if (strchr(value, '/')) {
        error_setg(errp,
                   "CAN interface '%s' is a SocketCAN name such as "
                   "can0 or vcan0, not a /dev path",
                   value);
        return false;
    }
    len = strlen(value);
    if (len >= CANDUMP_IFNAME_SIZE) {
        error_setg(errp, "CAN interface name longer than %d characters",
                   CANDUMP_IFNAME_SIZE - 1);
        return false;
    }
    for (i = 0; i < len; i++) {
        char ch = value[i];

        if (!g_ascii_isalnum(ch) && ch != '_' && ch != '-') {
            error_setg(errp,
                       "CAN interface name '%s' must look like "
                       "can0 or vcan0",
                       value);
            return false;
        }
    }
    return true;
}

static void can_host_candump_set_if(Object *obj, const char *value,
                                    Error **errp)
{
    CanHostCandump *c = CAN_HOST_CANDUMP(obj);

    if (c->fd != -1) {
        error_setg(errp, "CAN log file already open");
        return;
    }
    if (!candump_ifname_ok(value, errp)) {
        return;
    }
    g_free(c->ifname);
    c->ifname = g_strdup(value);
}

static char *can_host_candump_get_file(Object *obj, Error **errp)
{
    CanHostCandump *c = CAN_HOST_CANDUMP(obj);

    return g_strdup(c->path);
}

static void can_host_candump_set_file(Object *obj, const char *value,
                                      Error **errp)
{
    CanHostCandump *c = CAN_HOST_CANDUMP(obj);

    if (c->fd != -1) {
        error_setg(errp, "CAN log file already open");
        return;
    }
    if (!value || !value[0]) {
        error_setg(errp, "'file' property not set");
        return;
    }
    g_free(c->path);
    c->path = g_strdup(value);
}

static void can_host_candump_instance_init(Object *obj)
{
    CanHostCandump *c = CAN_HOST_CANDUMP(obj);

    c->fd = -1;
    c->ifname = g_strdup("can0");
}

static void can_host_candump_class_init(ObjectClass *klass,
                                        const void *class_data G_GNUC_UNUSED)
{
    CanHostClass *chc = CAN_HOST_CLASS(klass);

    object_class_property_add_str(klass, "file",
                                  can_host_candump_get_file,
                                  can_host_candump_set_file);
    object_class_property_set_description(klass, "file",
        "Log file in candump -l format, created or truncated at start");
    object_class_property_add_str(klass, "if",
                                  can_host_candump_get_if,
                                  can_host_candump_set_if);
    object_class_property_set_description(klass, "if",
        "SocketCAN name written in each log line (default can0). "
        "Does not open a host interface");
    chc->connect = can_host_candump_connect;
    chc->disconnect = can_host_candump_disconnect;
}

static void can_host_candump_finalize(Object *obj)
{
    CanHostCandump *c = CAN_HOST_CANDUMP(obj);

    if (c->fd >= 0) {
        qemu_close(c->fd);
        c->fd = -1;
    }
    g_free(c->path);
    g_free(c->ifname);
}

static const TypeInfo can_host_candump_info = {
    .parent = TYPE_CAN_HOST,
    .name = TYPE_CAN_HOST_CANDUMP,
    .instance_size = sizeof(CanHostCandump),
    .instance_init = can_host_candump_instance_init,
    .instance_finalize = can_host_candump_finalize,
    .class_init = can_host_candump_class_init,
};

static void can_host_candump_register_types(void)
{
    type_register_static(&can_host_candump_info);
}

type_init(can_host_candump_register_types);
