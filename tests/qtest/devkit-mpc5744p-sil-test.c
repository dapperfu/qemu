/*
 * qtest for the harness interface of the DEVKIT-MPC5744P (protocol 2)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * The test is the harness: it talks to the interface on a Unix socket, as
 * docs/system/ppc/e200-sil.rst describes, and plays the firmware through
 * the qtest socket. The board is Rev. E1: J1-2 is PA3, J1-1 is PA11
 * through the level translator U22 (enabled while J29 is open), the RGB
 * LED is on PC11 to PC13, SW1 on PF12 and the potentiometer on PE12,
 * ADC1_AN6 (SCH-29333 E1 sheets 9 and 10).
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qbool.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qlist.h"
#include "qobject/qstring.h"

/* docs/system/ppc/e200-sil.rst, Framing */
#define MAX_LINE    65536

#define SIUL2       0xFFFC0000
#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define GPDO(n)     (SIUL2 + 0x1300 + (n))
#define GPDI(n)     (SIUL2 + 0x1500 + (n))
#define MSCR_OBE    0x02000000
#define MSCR_IBE    0x00080000
#define MSCR_PUS    0x00020000
#define MSCR_PUE    0x00010000

#define ADC1_MCR    0xFFE04000
#define ADC1_NCMR0  (ADC1_MCR + 0x0A4)
#define ADC1_CDR(n) (ADC1_MCR + 0x100 + 4 * (n))
#define ADC_MCR_NSTART      0x01000000
#define ADC_MCR_ADCLKSEL    0x00000100
#define CDR_VALID   0x00080000

#define PA3         3
#define PA11        11
#define PC11        43
#define PF12        92

/* plans/devkit-mpc5744p-nets.tsv as hw/ppc/devkit_mpc5744p_nets.c.inc has it */
static char *map_hash(QTestState *qts)
{
    QDict *rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                           "{ 'path': '/machine/sil-bridge', "
                           "'property': 'map-hash' } }");
    char *hash = g_strdup(qdict_get_str(rsp, "return"));

    qobject_unref(rsp);
    return hash;
}

typedef struct Harness {
    QTestState *qts;
    char *dir;
    char *path;
    char *hash;
    int fd;
    int64_t seq;
    /* Messages read while waiting for a reply, for the next harness_recv */
    GQueue pending;
    /* The length of the last line read, its line feed included */
    size_t last_len;
    /* When set, every message read goes here as JSON, without "session" */
    GPtrArray *trace;
} Harness;

static void harness_connect(Harness *h)
{
    struct sockaddr_un addr = { .sun_family = AF_UNIX };

    h->fd = socket(AF_UNIX, SOCK_STREAM, 0);
    g_assert_cmpint(h->fd, >=, 0);
    g_assert_cmpuint(strlen(h->path), <, sizeof(addr.sun_path));
    strcpy(addr.sun_path, h->path);
    g_assert_cmpint(connect(h->fd, (struct sockaddr *)&addr, sizeof(addr)),
                    ==, 0);
    h->seq = 0;
}

/* @extra goes on -M, @args on the command line */
static Harness *harness_new_full(const char *extra, const char *args,
                                 bool connect)
{
    Harness *h = g_new0(Harness, 1);
    g_autofree char *cmd = NULL;

    h->dir = g_dir_make_tmp("e200-sil-XXXXXX", NULL);
    g_assert_nonnull(h->dir);
    h->path = g_build_filename(h->dir, "sil", NULL);
    cmd = g_strdup_printf("-M devkit-mpc5744p,sil=sil%s -chardev "
                          "socket,id=sil,path=%s,server=on,wait=off %s",
                          extra, h->path, args);
    h->qts = qtest_init(cmd);
    h->hash = map_hash(h->qts);
    h->fd = -1;
    if (connect) {
        harness_connect(h);
    }
    return h;
}

static Harness *harness_new(const char *extra)
{
    return harness_new_full(extra, "", true);
}

/* Forget the messages that wait for harness_recv */
static void harness_drain(Harness *h)
{
    QDict *msg;

    while ((msg = g_queue_pop_head(&h->pending))) {
        qobject_unref(msg);
    }
}

static void harness_free(Harness *h)
{
    QDict *msg;

    while ((msg = g_queue_pop_head(&h->pending))) {
        qobject_unref(msg);
    }
    close(h->fd);
    qtest_quit(h->qts);
    unlink(h->path);
    rmdir(h->dir);
    g_free(h->hash);
    g_free(h->path);
    g_free(h->dir);
    g_free(h);
}

static void harness_write_raw(Harness *h, const void *buf, size_t len)
{
    g_assert_cmpint(write(h->fd, buf, len), ==, len);
}

static void harness_write(Harness *h, const char *line)
{
    harness_write_raw(h, line, strlen(line));
    harness_write_raw(h, "\n", 1);
}

/* Send a request: @fields is the rest of the object after v and seq */
static int64_t G_GNUC_PRINTF(2, 3) harness_send(Harness *h,
                                                const char *fmt, ...)
{
    g_autofree char *fields = NULL;
    g_autofree char *line = NULL;
    va_list ap;

    va_start(ap, fmt);
    fields = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    line = g_strdup_printf("{\"v\":2,\"seq\":%" PRId64 ",%s}", h->seq,
                           fields);
    harness_write(h, line);
    return h->seq++;
}

/* The next message off the socket */
static QDict *harness_read(Harness *h)
{
    g_autoptr(GString) line = g_string_new(NULL);
    QDict *msg;
    char c;

    for (;;) {
        GPollFD pfd = { .fd = h->fd, .events = G_IO_IN };

        g_assert_cmpint(g_poll(&pfd, 1, 30000), ==, 1);
        g_assert_cmpint(read(h->fd, &c, 1), ==, 1);
        if (c == '\n') {
            break;
        }
        g_string_append_c(line, c);
    }
    h->last_len = line->len + 1;
    msg = qobject_to(QDict, qobject_from_json(line->str, NULL));
    g_assert_nonnull(msg);
    g_assert_cmpint(qdict_get_int(msg, "v"), ==, 2);
    if (h->trace) {
        QDict *copy = qdict_clone_shallow(msg);
        GString *json;

        qdict_del(copy, "session");
        json = qobject_to_json(QOBJECT(copy));
        g_ptr_array_add(h->trace, g_string_free(json, false));
        qobject_unref(copy);
    }
    return msg;
}

/* The next message, which has to be of @type */
static QDict *harness_recv(Harness *h, const char *type)
{
    QDict *msg = g_queue_pop_head(&h->pending);

    if (!msg) {
        msg = harness_read(h);
    }
    if (strcmp(qdict_get_str(msg, "type"), type)) {
        GString *json = qobject_to_json(QOBJECT(msg));

        g_error("expected %s, got %s", type, json->str);
    }
    return msg;
}

/*
 * The next message of type @want off the socket; messages of @type before
 * it wait in the queue for harness_recv
 */
static QDict *harness_skip(Harness *h, const char *type, const char *want)
{
    for (;;) {
        QDict *msg = harness_read(h);

        if (!strcmp(qdict_get_str(msg, "type"), want)) {
            return msg;
        }
        if (strcmp(qdict_get_str(msg, "type"), type)) {
            GString *json = qobject_to_json(QOBJECT(msg));

            g_error("expected %s or %s, got %s", type, want, json->str);
        }
        g_queue_push_tail(&h->pending, msg);
    }
}

/* The next SYNC; what came before it is dropped */
static QDict *harness_sync(Harness *h)
{
    QDict *msg;

    while ((msg = g_queue_pop_head(&h->pending))) {
        qobject_unref(msg);
    }
    for (;;) {
        msg = harness_read(h);
        if (!strcmp(qdict_get_str(msg, "type"), "SYNC")) {
            return msg;
        }
        qobject_unref(msg);
    }
}

/* A request and its reply of @type, which the caller looks at and frees */
static QDict *G_GNUC_PRINTF(3, 4) harness_reply(Harness *h, const char *type,
                                                const char *fmt, ...)
{
    g_autofree char *fields = NULL;
    va_list ap;
    int64_t seq;
    QDict *msg;

    va_start(ap, fmt);
    fields = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    seq = harness_send(h, "%s", fields);
    msg = harness_skip(h, "OBSERVE", type);
    g_assert_cmpint(qdict_get_int(msg, "ref"), ==, seq);
    return msg;
}

static void harness_error(Harness *h, const char *fields, const char *code)
{
    QDict *msg = harness_reply(h, "ERROR", "%s", fields);

    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, code);
    qobject_unref(msg);
}

static QDict *harness_hello(Harness *h, const char *extra)
{
    return harness_reply(h, "READY", "\"type\":\"HELLO\",\"version\":2,"
                         "\"board\":\"DEVKIT-MPC5744P\",\"rev\":\"E1\","
                         "\"soc\":\"MPC5744P\",\"map_hash\":\"%s\"%s",
                         h->hash, extra);
}

static void harness_ready(Harness *h, const char *extra)
{
    qobject_unref(harness_hello(h, extra));
}

/* Wait for the OBSERVE of @id and return it */
static QDict *harness_observe(Harness *h, const char *id)
{
    for (;;) {
        QDict *msg = harness_recv(h, "OBSERVE");

        if (!strcmp(qdict_get_str(msg, "id"), id)) {
            return msg;
        }
        qobject_unref(msg);
    }
}

/*
 * Let the machine run to the next boundary. The qtest socket and the
 * harness socket are read apart, so the second CONTINUE, refused as busy,
 * makes sure the first one is in before the clock moves.
 */
static void harness_continue(Harness *h, int64_t sync, int64_t ns)
{
    g_autofree char *again = g_strdup_printf("\"type\":\"CONTINUE\","
                                             "\"ref\":%" PRId64, sync);

    harness_send(h, "%s", again);
    harness_error(h, again, "busy");
    qtest_clock_step(h->qts, ns);
}

/* The entry of @list whose @key is @val */
static QDict *find_entry(QList *list, const char *key, const char *val)
{
    QListEntry *e;

    QLIST_FOREACH_ENTRY(list, e) {
        QDict *d = qobject_to(QDict, qlist_entry_obj(e));

        if (d && !g_strcmp0(qdict_get_try_str(d, key), val)) {
            return d;
        }
    }
    g_error("no %s %s", key, val);
}

static bool list_has_str(QList *list, const char *str)
{
    QListEntry *e;

    QLIST_FOREACH_ENTRY(list, e) {
        QString *qs = qobject_to(QString, qlist_entry_obj(e));

        if (qs && !strcmp(qstring_get_str(qs), str)) {
            return true;
        }
    }
    return false;
}

/* What READY says about the model beyond the signals */
static void test_ready_caps(QDict *msg)
{
    QDict *core, *q, *r, *m, *tb;
    QList *cores;

    g_assert_cmpint(qdict_get_int(msg, "version"), ==, 2);
    g_assert_cmpstr(qdict_get_str(msg, "machine"), ==, "devkit-mpc5744p");
    /* The default core of the machine, one of it */
    cores = qdict_get_qlist(msg, "cores");
    g_assert_cmpint(qlist_size(cores), ==, 1);
    core = qobject_to(QDict, qlist_peek(cores));
    g_assert_cmpint(qdict_get_int(core, "index"), ==, 0);
    g_assert_cmpstr(qdict_get_str(core, "model"), ==, "e200z4251n3");
    g_assert_true(list_has_str(qdict_get_qlist(msg, "faults"), "open"));
    g_assert_true(list_has_str(qdict_get_qlist(msg, "faults"),
                               "analog_out_of_range"));
    g_assert_cmpint(qlist_size(qdict_get_qlist(msg, "waves")), ==, 5);
    g_assert_true(list_has_str(qdict_get_qlist(msg, "features"), "cancel"));

    q = qdict_get_qdict(msg, "queues");
    g_assert_cmpint(qdict_get_int(q, "deferred"), ==, 4096);
    g_assert_cmpint(qdict_get_int(q, "deferred_used"), ==, 0);
    g_assert_cmpint(qdict_get_int(q, "line"), ==, MAX_LINE);
    g_assert_cmpint(qdict_get_int(q, "edge_batch_bytes"), ==, MAX_LINE);
    tb = qdict_get_qdict(msg, "timebase");
    g_assert_cmpint(qdict_get_int(tb, "resolution_ns"), ==, 1);
    g_assert_cmpstr(qdict_get_str(tb, "order"), ==, "t,seq");

    /* The power-on reset is the first */
    r = qdict_get_qdict(msg, "reset");
    g_assert_cmpint(qdict_get_int(r, "generation"), >=, 1);
    g_assert_cmpstr(qdict_get_str(r, "on_machine_reset"), ==, "keep");
    m = qdict_get_qdict(msg, "migration");
    g_assert_false(qdict_get_bool(m, "while_attached"));
    g_assert_cmpint(qlist_size(qdict_get_qlist(m, "reasons")), >=, 1);

    /* J1-2 is a GPIO pad, RV1's wiper is on ADC1_AN6 at PE12, J2-13 GND */
    g_assert_cmpstr(qdict_get_str(find_entry(qdict_get_qlist(msg, "conns"),
                                             "id", "J1-2"), "fidelity"),
                    ==, "edge");
    g_assert_cmpstr(qdict_get_str(find_entry(qdict_get_qlist(msg, "pads"),
                                             "pad", "PE12"), "fidelity"),
                    ==, "analog");
    g_assert_cmpstr(qdict_get_str(find_entry(qdict_get_qlist(msg, "conns"),
                                             "id", "J2-13"), "fidelity"),
                    ==, "rail");
    /* The SBC's CAN transmit line (sheet 11) */
    g_assert_cmpstr(qdict_get_str(find_entry(qdict_get_qlist(msg, "buses"),
                                             "part", "SBC-CAN-TXD"), "kind"),
                    ==, "can");
}

static void test_hello(void)
{
    Harness *h = harness_new("");
    QDict *msg;
    QList *conns;

    /* Nothing before HELLO */
    harness_error(h, "\"type\":\"SAMPLE\",\"id\":\"J1-2\"", "not_ready");
    /* A HELLO that does not fit this machine has no effect */
    harness_error(h, "\"type\":\"HELLO\",\"version\":1", "version_mismatch");
    harness_error(h, "\"type\":\"HELLO\",\"version\":2,"
                  "\"board\":\"DEVKIT-MPC5748G\"", "board_mismatch");
    harness_error(h, "\"type\":\"HELLO\",\"version\":2,\"rev\":\"B\"",
                  "board_mismatch");
    harness_error(h, "\"type\":\"HELLO\",\"version\":2,"
                  "\"map_hash\":\"0000000000000000\"", "map_mismatch");

    msg = harness_hello(h, "");
    /* READY is a frame like any other */
    g_assert_cmpuint(h->last_len, <=, MAX_LINE);
    g_assert_cmpstr(qdict_get_str(msg, "board"), ==, "DEVKIT-MPC5744P");
    g_assert_cmpstr(qdict_get_str(msg, "rev"), ==, "E1");
    g_assert_cmpstr(qdict_get_str(msg, "soc"), ==, "MPC5744P");
    g_assert_cmpstr(qdict_get_str(msg, "map_hash"), ==, h->hash);
    g_assert_cmpstr(qdict_get_str(msg, "mode"), ==, "free");
    g_assert_cmpstr(qdict_get_str(msg, "on_disconnect"), ==, "release");
    g_assert_cmpstr(qdict_get_str(qdict_get_qdict(msg, "timebase"), "unit"),
                    ==, "ns");
    g_assert_cmpint(qdict_get_int(msg, "max_line"), ==, 65536);
    /* J1 to J6 and the two connectors of the SBC: 116 pins */
    conns = qdict_get_qlist(msg, "conns");
    g_assert_cmpint(qlist_size(conns), ==, 116);
    /* Pads carry the SIUL2 LQFP pin so pin:N resolves from READY */
    {
        QList *pads = qdict_get_qlist(msg, "pads");
        QDict *pad;
        bool found = false;
        QListEntry *e;

        g_assert_cmpint(qlist_size(pads), >, 0);
        QLIST_FOREACH_ENTRY(pads, e) {
            pad = qobject_to(QDict, qlist_entry_obj(e));
            if (!strcmp(qdict_get_str(pad, "pad"), "PA3")) {
                g_assert_cmpint(qdict_get_int(pad, "lqfp"), ==, 92);
                g_assert_cmpstr(qdict_get_str(pad, "net"), ==, "PA3");
                found = true;
                break;
            }
        }
        g_assert_true(found);
    }
    test_ready_caps(msg);
    qobject_unref(msg);
    harness_free(h);
}

static void test_errors(void)
{
    Harness *h = harness_new("");
    g_autofree char *big = g_malloc(70000);
    QDict *msg;
    int i;

    harness_ready(h, "");
    harness_write(h, "{\"v\":2,");
    msg = harness_recv(h, "ERROR");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "bad_json");
    g_assert_true(qobject_type(qdict_get(msg, "ref")) == QTYPE_QNULL);
    qobject_unref(msg);
    memset(big, 'x', 69999);
    big[69999] = 0;
    harness_write(h, big);
    msg = harness_recv(h, "ERROR");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "line_too_long");
    qobject_unref(msg);

    harness_error(h, "\"type\":\"NOPE\"", "unknown_type");
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J9-1\",\"value\":1",
                  "unknown_signal");
    /* The harness drives the board, never a pad or a supply pin */
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"pad:PA3\",\"value\":1",
                  "not_drivable");
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J3-7\",\"value\":1",
                  "not_drivable");
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"led:D7-red\",\"value\":1",
                  "not_drivable");
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J1-2\",\"value\":2",
                  "bad_value");
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J1-2\",\"mode\":\"analog\","
                  "\"mv\":3400", "out_of_range");
    qtest_clock_step(h->qts, 100);
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J1-2\",\"value\":1,"
                  "\"t\":0", "late");
    harness_error(h, "\"type\":\"FAULT\",\"id\":\"net:EXT_PWR\","
                  "\"fault\":\"open\"", "bad_request");
    harness_error(h, "\"type\":\"CONTINUE\",\"ref\":0", "wrong_mode");
    harness_error(h, "\"type\":\"PWM_CONFIG\"", "unsupported");

    /* seq has to grow */
    harness_write(h, "{\"v\":2,\"seq\":1,\"type\":\"SAMPLE\",\"id\":\"J1-2\"}");
    msg = harness_recv(h, "ERROR");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "bad_seq");
    qobject_unref(msg);

    /* The queue of requests for later holds 4096; the next one is refused */
    for (i = 0; i < 4096; i++) {
        qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                    "\"id\":\"J1-2\",\"value\":%d,"
                                    "\"t\":%d", i & 1, 1000000 + i));
    }
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J1-2\",\"value\":1,"
                  "\"t\":9000000", "queue_full");
    harness_free(h);
}

static void test_nets(void)
{
    Harness *h = harness_new("");
    QTestState *qts = h->qts;
    QDict *msg;

    harness_ready(h, "");
    qtest_writel(qts, MSCR(PA3), MSCR_IBE);

    /* J1-2 is PA3, straight from the pad (sheet 10) */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1"));
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    g_assert_cmpstr(qdict_get_str(msg, "pad"), ==, "PA3");
    g_assert_cmpstr(qdict_get_str(msg, "function"), ==, "GPIO[3] "
                    "(SIUL2-GPIO[3])");
    g_assert_cmpstr(qdict_get_str(msg, "direction"), ==, "in");
    g_assert_cmpstr(qdict_get_str(msg, "cause"), ==, "harness");
    g_assert_cmpstr(qstring_get_str(qobject_to(QString,
                        qlist_peek(qdict_get_qlist(msg, "conns")))), ==,
                    "J1-2");
    qobject_unref(msg);
    g_assert_cmphex(qtest_readb(qts, GPDI(PA3)), ==, 1);

    /* Let go: nothing drives or pulls the net, and the read is reported */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":null"));
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "float");
    qobject_unref(msg);
    g_assert_cmphex(qtest_readb(qts, GPDI(PA3)), ==, 0);
    msg = harness_recv(h, "DIAG");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "undefined_read");
    g_assert_cmpstr(qdict_get_str(msg, "pad"), ==, "PA3");
    qobject_unref(msg);
    /* The pad's own pull-up gives it a level again */
    qtest_writel(qts, MSCR(PA3), MSCR_IBE | MSCR_PUE | MSCR_PUS);
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    qobject_unref(msg);

    /* J1-1 reaches PA11 through U22 while J29 is open (sheet 9) */
    qtest_writel(qts, MSCR(PA11), MSCR_IBE);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-1\",\"value\":1"));
    g_assert_cmphex(qtest_readb(qts, GPDI(PA11)), ==, 1);
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"pad:PA11\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    g_assert_cmpstr(qdict_get_str(msg, "net"), ==, "PA11");
    qobject_unref(msg);
    harness_free(h);

    /* With a shunt on J29 the translator is off and J1-1 reaches nothing */
    h = harness_new(",jumpers=J29=fitted");
    qts = h->qts;
    harness_ready(h, "");
    qtest_writel(qts, MSCR(PA11), MSCR_IBE | MSCR_PUE);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-1\",\"value\":1"));
    g_assert_cmphex(qtest_readb(qts, GPDI(PA11)), ==, 0);
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-1\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    g_assert_false(qdict_haskey(msg, "pad"));
    qobject_unref(msg);
    harness_free(h);
}

static void test_contention(void)
{
    Harness *h = harness_new("");
    QTestState *qts = h->qts;
    QDict *msg;

    harness_ready(h, "");
    /* The firmware drives PA3 high, the harness pulls J1-2 low */
    qtest_writeb(qts, GPDO(PA3), 1);
    qtest_writel(qts, MSCR(PA3), MSCR_OBE | MSCR_IBE);
    msg = harness_reply(h, "ACK", "\"type\":\"DRIVE\",\"id\":\"J1-2\","
                        "\"value\":0");
    g_assert_true(qdict_get_bool(msg, "contention"));
    qobject_unref(msg);
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-2\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "conflict");
    g_assert_true(qdict_get_bool(msg, "contention"));
    g_assert_cmpstr(qdict_get_str(msg, "direction"), ==, "out");
    qobject_unref(msg);
    /* A weak drive loses to the pad without a fight */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"mode\":\"weak\","
                                "\"value\":0"));
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-2\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    g_assert_false(qdict_haskey(msg, "contention"));
    qobject_unref(msg);
    harness_free(h);
}

static void test_faults(void)
{
    Harness *h = harness_new("");
    QTestState *qts = h->qts;
    QDict *msg;

    harness_ready(h, "");
    qtest_writel(qts, MSCR(PA3), MSCR_IBE | MSCR_PUE | MSCR_PUS);
    g_assert_cmphex(qtest_readb(qts, GPDI(PA3)), ==, 1);

    /* Stuck at 0 beats the pull, and the firmware's drive */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"FAULT\","
                                "\"id\":\"J1-2\",\"fault\":\"stuck_low\""));
    g_assert_cmphex(qtest_readb(qts, GPDI(PA3)), ==, 0);
    qtest_writeb(qts, GPDO(PA3), 1);
    qtest_writel(qts, MSCR(PA3), MSCR_OBE | MSCR_IBE);
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"net:PA3\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "low");
    g_assert_true(qdict_get_bool(msg, "contention"));
    g_assert_cmpstr(qdict_get_str(msg, "fault"), ==, "stuck_low");
    qobject_unref(msg);

    /* An open pad hears only itself; the net keeps what is outside */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"FAULT\","
                                "\"id\":\"J1-2\",\"fault\":\"none\""));
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":0"));
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"FAULT\","
                                "\"id\":\"pad:PA3\",\"fault\":\"open\""));
    qtest_writel(qts, MSCR(PA3), MSCR_IBE | MSCR_PUE | MSCR_PUS);
    g_assert_cmphex(qtest_readb(qts, GPDI(PA3)), ==, 1);
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-2\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "low");
    qobject_unref(msg);
    /* Short to the supply */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"FAULT\","
                                "\"id\":\"J1-2\",\"fault\":"
                                "\"short_supply\""));
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-2\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    g_assert_cmpint(qdict_get_int(msg, "uv"), ==, 3300000);
    qobject_unref(msg);
    harness_free(h);
}

static void test_parts(void)
{
    Harness *h = harness_new("");
    QTestState *qts = h->qts;
    QDict *msg;

    harness_ready(h, "");
    qtest_writel(qts, MSCR(PF12), MSCR_IBE);
    /* SW1 ties PF12 to 3V3_SR2 while pressed, R66 pulls it down */
    g_assert_cmphex(qtest_readb(qts, GPDI(PF12)), ==, 0);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"part:SW1\",\"value\":1"));
    msg = harness_observe(h, "net:PB_SW1");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    g_assert_cmpstr(qdict_get_str(msg, "cause"), ==, "part");
    qobject_unref(msg);
    g_assert_cmphex(qtest_readb(qts, GPDI(PF12)), ==, 1);

    /* The red LED lights when the firmware drives PC11 low */
    qtest_writel(qts, MSCR(PC11), MSCR_OBE);
    msg = harness_observe(h, "led:D7-red");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "on");
    g_assert_cmpstr(qdict_get_str(msg, "cause"), ==, "mcu");
    qobject_unref(msg);
    harness_free(h);
}

static void test_analog(void)
{
    Harness *h = harness_new("");
    QTestState *qts = h->qts;
    QDict *msg, *adc;

    harness_ready(h, "");
    /* The potentiometer at half travel: VDD_AREF / 2 on ADC1_AN6 */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"part:RV1\",\"value\":2048"));
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"net:ADC1_AN6\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "between");
    adc = qobject_to(QDict, qlist_peek(qdict_get_qlist(msg, "adc")));
    g_assert_cmpstr(qdict_get_str(adc, "input"), ==, "input[6]");
    g_assert_cmpint(qdict_get_int(adc, "code"), ==, 2048);
    g_assert_cmpint(qdict_get_int(adc, "vref_uv"), ==, 3300000);
    qobject_unref(msg);

    /* The harness's source is stronger than the wiper */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"net:ADC1_AN6\",\"mode\":"
                                "\"analog\",\"mv\":825"));
    qtest_writel(qts, ADC1_NCMR0, 1 << 6);
    qtest_writel(qts, ADC1_MCR, ADC_MCR_ADCLKSEL);
    qtest_writel(qts, ADC1_MCR, ADC_MCR_ADCLKSEL | ADC_MCR_NSTART);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readl(qts, ADC1_CDR(6)), ==, CDR_VALID | 1024);

    /* Beyond the supply only as a fault; the converter reads full scale */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"FAULT\","
                                "\"id\":\"net:ADC1_AN6\",\"fault\":"
                                "\"analog_out_of_range\",\"mv\":5000"));
    qtest_writel(qts, ADC1_MCR, ADC_MCR_ADCLKSEL | ADC_MCR_NSTART);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readl(qts, ADC1_CDR(6)), ==, CDR_VALID | 4095);
    harness_free(h);
}

static void test_wave(void)
{
    Harness *h = harness_new("");
    QTestState *qts = h->qts;
    QDict *msg;

    harness_ready(h, "");
    qtest_writel(qts, MSCR(PA3), MSCR_IBE);

    /* 1 kHz, 25% duty, two periods: high 250 us, low 750 us */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"WAVE\","
                                "\"id\":\"J1-2\",\"shape\":\"square\","
                                "\"period_ns\":1000000,\"high_ns\":250000,"
                                "\"count\":2,\"release\":true"));
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    qobject_unref(msg);
    qtest_clock_step(qts, 250000);
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "low");
    qobject_unref(msg);
    qtest_clock_step(qts, 750000);
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    qobject_unref(msg);
    qtest_clock_step(qts, 250000);
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "low");
    qobject_unref(msg);
    qtest_clock_step(qts, 750000);
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "float");
    qobject_unref(msg);
    harness_free(h);
}

static void test_disconnect_hold(void)
{
    Harness *h = harness_new("");
    QTestState *qts = h->qts;
    QDict *msg;

    msg = harness_hello(h, ",\"on_disconnect\":\"hold\"");
    g_assert_cmpstr(qdict_get_str(msg, "on_disconnect"), ==, "hold");
    qobject_unref(msg);
    qtest_writel(qts, MSCR(PA3), MSCR_IBE);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1"));
    qobject_unref(harness_observe(h, "net:PA3"));
    close(h->fd);
    harness_connect(h);
    msg = harness_hello(h, ",\"on_disconnect\":\"hold\"");
    qobject_unref(msg);
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-2\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    qobject_unref(msg);
    harness_free(h);
}

static void test_lockstep(void)
{
    Harness *h = harness_new("");
    QTestState *qts = h->qts;
    int64_t t0, sync;
    QDict *msg;

    harness_ready(h, ",\"mode\":\"lockstep\",\"quantum_ns\":1000");
    msg = harness_recv(h, "SYNC");
    t0 = qdict_get_int(msg, "t");
    sync = qdict_get_int(msg, "seq");
    g_assert_cmpint(qdict_get_int(msg, "boundary"), ==, 0);
    qobject_unref(msg);

    /* Inputs for times within the quantum, two of them at the same time */
    qtest_writel(qts, MSCR(PA3), MSCR_IBE);
    qtest_writel(qts, MSCR(PA11), MSCR_IBE);
    msg = harness_reply(h, "ACK", "\"type\":\"DRIVE\",\"id\":\"J1-2\","
                        "\"value\":1,\"t\":%" PRId64, t0 + 300);
    g_assert_true(qdict_get_bool(msg, "scheduled"));
    qobject_unref(msg);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-1\",\"value\":1,\"t\":%"
                                PRId64, t0 + 500));
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":0,\"t\":%"
                                PRId64, t0 + 500));
    harness_error(h, "\"type\":\"CONTINUE\",\"ref\":12345", "bad_ref");

    harness_continue(h, sync, 1000);
    /*
     * Each change at its time. At the same time: in the order of the
     * requests, and the nets of one change in the order of the netlist
     * (U22 joins PA11 and LT_PA11)
     */
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpint(qdict_get_int(msg, "t"), ==, t0 + 300);
    qobject_unref(msg);
    msg = harness_recv(h, "OBSERVE");
    g_assert_cmpstr(qdict_get_str(msg, "id"), ==, "net:PA11");
    g_assert_cmpint(qdict_get_int(msg, "t"), ==, t0 + 500);
    qobject_unref(msg);
    msg = harness_recv(h, "OBSERVE");
    g_assert_cmpstr(qdict_get_str(msg, "id"), ==, "net:LT_PA11");
    g_assert_cmpint(qdict_get_int(msg, "t"), ==, t0 + 500);
    qobject_unref(msg);
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "low");
    g_assert_cmpint(qdict_get_int(msg, "t"), ==, t0 + 500);
    qobject_unref(msg);
    msg = harness_sync(h);
    g_assert_cmpint(qdict_get_int(msg, "t"), ==, t0 + 1000);
    g_assert_cmpint(qdict_get_int(msg, "boundary"), ==, 1);
    sync = qdict_get_int(msg, "seq");
    qobject_unref(msg);

    /* At a boundary the harness resets board and plant */
    msg = harness_reply(h, "RESET_DONE", "\"type\":\"RESET\"");
    g_assert_cmpstr(qdict_get_str(msg, "cause"), ==, "harness");
    g_assert_cmpint(qlist_size(qdict_get_qlist(msg, "signals")), >, 100);
    qobject_unref(msg);
    harness_continue(h, sync, 1000);
    msg = harness_sync(h);
    g_assert_cmpint(qdict_get_int(msg, "t"), ==, t0 + 2000);
    qobject_unref(msg);
    harness_free(h);
}

static void test_batch(void)
{
    Harness *h = harness_new("");
    QTestState *qts = h->qts;
    int64_t t0, sync;
    QDict *msg;
    QList *edges;

    harness_error(h, "\"type\":\"HELLO\",\"version\":2,"
                  "\"observe\":\"batch\"", "bad_request");
    harness_ready(h, ",\"mode\":\"lockstep\",\"quantum_ns\":1000,"
                  "\"observe\":\"batch\"");
    msg = harness_recv(h, "SYNC");
    t0 = qdict_get_int(msg, "t");
    sync = qdict_get_int(msg, "seq");
    qobject_unref(msg);
    qtest_writel(qts, MSCR(PA3), MSCR_IBE);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1,\"t\":%"
                                PRId64, t0 + 100));
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":0,\"t\":%"
                                PRId64, t0 + 200));
    harness_continue(h, sync, 1000);
    /* The edges of the quantum come in one message before the SYNC */
    msg = harness_recv(h, "EDGE_BATCH");
    edges = qdict_get_qlist(msg, "edges");
    g_assert_cmpint(qlist_size(edges), >=, 2);
    qobject_unref(msg);
    msg = harness_recv(h, "SYNC");
    g_assert_cmpint(qdict_get_int(msg, "events"), >=, 2);
    qobject_unref(msg);
    harness_free(h);
}

static char *runstate(QTestState *qts)
{
    QDict *rsp = qtest_qmp(qts, "{ 'execute': 'query-status' }");
    char *state = g_strdup(qdict_get_str(qdict_get_qdict(rsp, "return"),
                                         "status"));

    qobject_unref(rsp);
    return state;
}

static void test_strict(void)
{
    Harness *h = harness_new(",sil-strict=on");
    QTestState *qts = h->qts;
    g_autofree char *before = runstate(qts);
    g_autofree char *after = NULL;
    g_autofree char *free_mode = NULL;
    QDict *msg;
    int64_t sync;

    /* Nothing runs before the harness: no value comes from nowhere */
    g_assert_cmpstr(before, ==, "prelaunch");
    harness_error(h, "\"type\":\"HELLO\",\"version\":2", "map_mismatch");
    free_mode = g_strdup_printf("\"type\":\"HELLO\",\"version\":2,"
                                "\"map_hash\":\"%s\",\"mode\":\"free\"",
                                h->hash);
    harness_error(h, free_mode, "bad_request");
    harness_ready(h, ",\"quantum_ns\":1000");
    msg = harness_recv(h, "SYNC");
    sync = qdict_get_int(msg, "seq");
    qobject_unref(msg);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1"));
    harness_continue(h, sync, 1000);
    qobject_unref(harness_sync(h));

    /* Unplugged: the machine stays stopped and the drive is gone */
    close(h->fd);
    after = runstate(qts);
    g_assert_cmpstr(after, ==, "paused");
    harness_connect(h);
    msg = harness_hello(h, ",\"quantum_ns\":1000");
    qobject_unref(msg);
    qobject_unref(harness_recv(h, "SYNC"));
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-2\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "float");
    qobject_unref(msg);
    harness_free(h);
}

/* A frame that is not one gives bad_json, and the stream goes on */
static void expect_bad_frame(Harness *h, const void *buf, size_t len,
                             const char *code)
{
    QDict *msg;

    harness_write_raw(h, buf, len);
    msg = harness_recv(h, "ERROR");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, code);
    g_assert_true(qobject_type(qdict_get(msg, "ref")) == QTYPE_QNULL);
    qobject_unref(msg);
}

static void test_framing(void)
{
    static const char bad_utf8[] = "{\"v\":2,\"seq\":0,\"type\":\"\xff\"}\n";
    static const char nul[] = "{\"v\":2,\"seq\":0,\"type\":\"SAMPLE\","
                              "\"id\":\"J1-2\"}\0garbage\n";
    Harness *h = harness_new("");
    g_autofree char *frame = NULL;
    g_autofree char *head = NULL;
    QDict *msg;
    size_t i, pad;

    harness_ready(h, "");
    /* Not UTF-8, or a NUL that would cut the frame short */
    expect_bad_frame(h, bad_utf8, sizeof(bad_utf8) - 1, "bad_json");
    expect_bad_frame(h, nul, sizeof(nul) - 1, "bad_json");
    /* One object a line, and an object at that */
    expect_bad_frame(h, "{\"v\":2}{\"v\":2}\n", 16, "bad_json");
    expect_bad_frame(h, "[1,2]\n", 6, "bad_json");
    expect_bad_frame(h, "42\n", 3, "bad_json");

    /* Exactly 65536 bytes with the line feed is a frame... */
    head = g_strdup_printf("{\"v\":2,\"seq\":%" PRId64 ",\"type\":\"SAMPLE\","
                           "\"id\":\"J1-2\"", h->seq);
    pad = MAX_LINE - 1 - strlen(head) - 1;
    frame = g_malloc(MAX_LINE + 1);
    memcpy(frame, head, strlen(head));
    memset(frame + strlen(head), ' ', pad);
    frame[MAX_LINE - 2] = '}';
    frame[MAX_LINE - 1] = '\n';
    harness_write_raw(h, frame, MAX_LINE);
    msg = harness_recv(h, "SAMPLE_RESULT");
    g_assert_cmpint(qdict_get_int(msg, "ref"), ==, h->seq);
    h->seq++;
    qobject_unref(msg);
    /* ...and one byte more is too long, whatever it says */
    frame[MAX_LINE - 1] = ' ';
    frame[MAX_LINE] = '\n';
    expect_bad_frame(h, frame, MAX_LINE + 1, "line_too_long");

    /* A frame in pieces is one frame */
    g_free(head);
    head = g_strdup_printf("{\"v\":2,\"seq\":%" PRId64 ",\"type\":\"SAMPLE\","
                           "\"id\":\"J1-2\"}\n", h->seq);
    for (i = 0; head[i]; i++) {
        harness_write_raw(h, &head[i], 1);
        g_usleep(1000);
    }
    msg = harness_recv(h, "SAMPLE_RESULT");
    g_assert_cmpint(qdict_get_int(msg, "ref"), ==, h->seq);
    h->seq++;
    qobject_unref(msg);
    harness_free(h);
}

/* Fields of the wrong type are refused, never taken for their default */
static void test_fields(void)
{
    Harness *h = harness_new("");
    g_autofree char *line = NULL;
    QDict *msg;
    int64_t seq;

    harness_error(h, "\"type\":\"HELLO\",\"version\":2,\"mode\":1",
                  "bad_request");
    harness_error(h, "\"type\":\"HELLO\",\"version\":2,\"map_hash\":7",
                  "bad_request");
    harness_ready(h, "");
    harness_error(h, "\"type\":5", "bad_request");
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J1-2\",\"value\":1,"
                  "\"mode\":7", "bad_request");
    harness_error(h, "\"type\":\"FAULT\",\"id\":\"J1-2\",\"fault\":1",
                  "bad_request");
    harness_error(h, "\"type\":\"WAVE\",\"id\":\"J1-2\",\"shape\":"
                  "\"square\",\"period_ns\":1000,\"high_ns\":500,"
                  "\"count\":1,\"release\":1", "bad_request");

    /* Times: integers, not in the past, and a wave has to end in time */
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J1-2\",\"value\":1,"
                  "\"t\":1.5", "bad_request");
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J1-2\",\"value\":1,"
                  "\"t\":\"soon\"", "bad_request");
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J1-2\",\"value\":1,"
                  "\"t\":18446744073709551616", "bad_request");
    qtest_clock_step(h->qts, 10);
    harness_error(h, "\"type\":\"DRIVE\",\"id\":\"J1-2\",\"value\":1,"
                  "\"t\":-1", "late");
    harness_error(h, "\"type\":\"WAVE\",\"id\":\"J1-2\",\"shape\":"
                  "\"square\",\"period_ns\":1000000,\"high_ns\":500,"
                  "\"count\":9223372036854775807", "out_of_range");
    /* A FAULT for later is checked when it is sent, not when it is due */
    harness_error(h, "\"type\":\"FAULT\",\"id\":\"J1-2\",\"fault\":"
                  "\"melted\",\"t\":1000000", "bad_value");

    /* Refs: CANCEL names something scheduled */
    harness_error(h, "\"type\":\"CANCEL\"", "bad_request");
    harness_error(h, "\"type\":\"CANCEL\",\"ref\":99999", "bad_ref");
    harness_error(h, "\"type\":\"CANCEL\",\"ref\":0,\"t\":1000000",
                  "bad_request");

    /* A seq used twice: the second request is refused, the first stood */
    seq = h->seq;
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1"));
    line = g_strdup_printf("{\"v\":2,\"seq\":%" PRId64 ",\"type\":\"DRIVE\","
                           "\"id\":\"J1-2\",\"value\":0}", seq);
    harness_write(h, line);
    msg = harness_skip(h, "OBSERVE", "ERROR");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "bad_seq");
    g_assert_cmpint(qdict_get_int(msg, "ref"), ==, seq);
    qobject_unref(msg);
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-2\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    qobject_unref(msg);
    harness_free(h);
}

/* A harness that goes away mid-frame or mid-quantum leaves nothing behind */
static void test_disconnect_midframe(void)
{
    Harness *h = harness_new("");
    int64_t t0, sync;
    QDict *msg;

    harness_ready(h, ",\"mode\":\"lockstep\",\"quantum_ns\":1000,"
                  "\"observe\":\"batch\"");
    msg = harness_recv(h, "SYNC");
    t0 = qdict_get_int(msg, "t");
    sync = qdict_get_int(msg, "seq");
    qobject_unref(msg);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1,\"t\":%"
                                PRId64, t0 + 100));
    harness_continue(h, sync, 500);
    /* The edge at t0 + 100 waits in the batch; half a frame follows */
    harness_write_raw(h, "{\"v\":2,\"seq\":99,\"type\":\"SAM", 28);
    close(h->fd);

    harness_connect(h);
    /* The half frame is gone: HELLO is the first frame of the session */
    harness_ready(h, ",\"mode\":\"lockstep\",\"quantum_ns\":1000,"
                  "\"observe\":\"batch\"");
    msg = harness_recv(h, "SYNC");
    sync = qdict_get_int(msg, "seq");
    qobject_unref(msg);
    harness_continue(h, sync, 1000);
    /* The edges of the last session's quantum are not this session's */
    msg = harness_recv(h, "SYNC");
    g_assert_cmpint(qdict_get_int(msg, "events"), ==, 0);
    qobject_unref(msg);
    harness_free(h);
}

static void unref_dict(gpointer msg)
{
    qobject_unref((QDict *)msg);
}

typedef struct Reader {
    Harness *h;
    GAsyncQueue *busy;      /* gets a token when ERROR busy is read */
    GPtrArray *msgs;        /* everything up to and with the SYNC */
    GArray *lens;           /* the length of each */
} Reader;

/* A slow consumer: it reads one message at a time and dawdles */
static gpointer reader_thread(gpointer opaque)
{
    Reader *r = opaque;

    for (;;) {
        QDict *msg = harness_read(r->h);
        const char *type = qdict_get_str(msg, "type");

        if (!strcmp(type, "ERROR")) {
            g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "busy");
            g_async_queue_push(r->busy, GINT_TO_POINTER(1));
            qobject_unref(msg);
            continue;
        }
        g_ptr_array_add(r->msgs, msg);
        g_array_append_val(r->lens, r->h->last_len);
        if (!strcmp(type, "SYNC")) {
            return NULL;
        }
        if (r->msgs->len % 64 == 0) {
            g_usleep(2000);
        }
    }
}

/*
 * 3000 edges in one quantum, many times what the socket buffers hold,
 * read by a harness that is slow: QEMU waits for it, and every message
 * arrives, in order, with the seq and t it had.
 */
static void run_backpressure(bool batch)
{
    Harness *h = harness_new("");
    Reader r = { .h = h };
    int rcvbuf = 4096;
    int64_t t0, sync, last_seq = -1, last_t = -1, edges = 0;
    g_autofree char *again = NULL;
    GThread *thread;
    QDict *msg;
    int i;

    harness_ready(h, batch ? ",\"mode\":\"lockstep\",\"quantum_ns\":2000000,"
                  "\"observe\":\"batch\"" :
                  ",\"mode\":\"lockstep\",\"quantum_ns\":2000000");
    msg = harness_recv(h, "SYNC");
    t0 = qdict_get_int(msg, "t");
    sync = qdict_get_int(msg, "seq");
    qobject_unref(msg);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"WAVE\","
                                "\"id\":\"J1-2\",\"shape\":\"square\","
                                "\"period_ns\":1000,\"high_ns\":500,"
                                "\"count\":1500,\"t\":%" PRId64, t0 + 1));
    g_assert_cmpint(setsockopt(h->fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf,
                               sizeof(rcvbuf)), ==, 0);

    r.busy = g_async_queue_new();
    r.msgs = g_ptr_array_new_with_free_func(unref_dict);
    r.lens = g_array_new(false, false, sizeof(size_t));
    thread = g_thread_new("slow-harness", reader_thread, &r);
    again = g_strdup_printf("\"type\":\"CONTINUE\",\"ref\":%" PRId64, sync);
    harness_send(h, "%s", again);
    harness_send(h, "%s", again);
    g_async_queue_pop(r.busy);
    qtest_clock_step(h->qts, 2000000);
    g_thread_join(thread);

    for (i = 0; i < r.msgs->len; i++) {
        QDict *m = g_ptr_array_index(r.msgs, i);
        const char *type = qdict_get_str(m, "type");
        int64_t seq = qdict_get_int(m, "seq");

        g_assert_cmpuint(g_array_index(r.lens, size_t, i), <=, MAX_LINE);
        if (!strcmp(type, "SYNC")) {
            g_assert_cmpint(i, ==, r.msgs->len - 1);
            g_assert_cmpint(qdict_get_int(m, "events"), ==, 3000);
        } else if (!strcmp(type, "EDGE_BATCH")) {
            QList *list = qdict_get_qlist(m, "edges");
            QListEntry *e;

            g_assert_true(batch);
            /* Every batch but the last of the quantum says more */
            g_assert_cmpint(qdict_get_bool(m, "more"), ==,
                            i < r.msgs->len - 2);
            /* An edge has its seq from when it happened, the batch after */
            QLIST_FOREACH_ENTRY(list, e) {
                QDict *edge = qobject_to(QDict, qlist_entry_obj(e));

                if (last_seq >= 0) {
                    g_assert_cmpint(qdict_get_int(edge, "seq"), ==,
                                    last_seq + 1);
                }
                last_seq = qdict_get_int(edge, "seq");
                g_assert_cmpint(qdict_get_int(edge, "t"), >=, last_t);
                last_t = qdict_get_int(edge, "t");
                edges++;
            }
        } else {
            g_assert_false(batch);
            g_assert_cmpstr(type, ==, "OBSERVE");
            g_assert_cmpint(qdict_get_int(m, "t"), >=, last_t);
            last_t = qdict_get_int(m, "t");
            edges++;
        }
        /* Nothing is missing: every seq of QEMU is there, in order */
        if (last_seq >= 0) {
            g_assert_cmpint(seq, ==, last_seq + 1);
        }
        last_seq = seq;
    }
    g_assert_cmpint(edges, ==, 3000);
    /* The last edge: the falling one of the last period */
    g_assert_cmpint(last_t, ==, t0 + 1 + 1499 * 1000 + 500);
    if (batch) {
        /* 3000 OBSERVEs do not fit one frame: the batch was split */
        g_assert_cmpint(r.msgs->len, >, 2);
    }
    g_ptr_array_free(r.msgs, true);
    g_array_free(r.lens, true);
    g_async_queue_unref(r.busy);
    harness_free(h);
}

static void test_backpressure_events(void)
{
    run_backpressure(false);
}

static void test_backpressure_batch(void)
{
    run_backpressure(true);
}

/* Read up to the next SYNC; returns its seq and keeps what came before */
static int64_t collect_quantum(Harness *h, GPtrArray *out)
{
    for (;;) {
        QDict *msg = harness_read(h);

        if (!strcmp(qdict_get_str(msg, "type"), "SYNC")) {
            int64_t seq = qdict_get_int(msg, "seq");

            qobject_unref(msg);
            return seq;
        }
        g_ptr_array_add(out, msg);
    }
}

/* Same-time order across kinds, cancellation, and what resets do */
static void test_order_cancel(void)
{
    Harness *h = harness_new("");
    g_autoptr(GPtrArray) got = g_ptr_array_new_with_free_func(unref_dict);
    int64_t t0, sync, drive, wave, sample, fault, gen;
    g_autofree char *again = NULL;
    QDict *msg;
    int i;

    harness_ready(h, ",\"mode\":\"lockstep\",\"quantum_ns\":1000");
    msg = harness_recv(h, "SYNC");
    t0 = qdict_get_int(msg, "t");
    sync = qdict_get_int(msg, "seq");
    qobject_unref(msg);

    /* At t0 + 500: a DRIVE, a WAVE starting, another DRIVE, by seq */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1,\"t\":%"
                                PRId64, t0 + 500));
    wave = h->seq;
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"WAVE\","
                                "\"id\":\"J1-1\",\"shape\":\"square\","
                                "\"period_ns\":200,\"high_ns\":100,"
                                "\"count\":100,\"t\":%" PRId64, t0 + 500));
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":0,\"t\":%"
                                PRId64, t0 + 500));
    /* Scheduled, then thought better of */
    drive = h->seq;
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1,\"t\":%"
                                PRId64, t0 + 700));
    sample = harness_send(h, "\"type\":\"SAMPLE\",\"id\":\"J1-2\",\"t\":%"
                          PRId64, t0 + 800);
    fault = h->seq;
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"FAULT\","
                                "\"id\":\"J1-2\",\"fault\":\"stuck_high\","
                                "\"t\":%" PRId64, t0 + 900));
    msg = harness_reply(h, "ACK", "\"type\":\"CANCEL\",\"ref\":%" PRId64,
                        drive);
    g_assert_cmpstr(qdict_get_str(msg, "cancelled"), ==, "DRIVE");
    g_assert_cmpint(qdict_get_int(msg, "at"), ==, t0 + 700);
    qobject_unref(msg);
    again = g_strdup_printf("\"type\":\"CANCEL\",\"ref\":%" PRId64, drive);
    harness_error(h, again, "bad_ref");
    msg = harness_reply(h, "ACK", "\"type\":\"CANCEL\",\"ref\":%" PRId64,
                        sample);
    g_assert_cmpstr(qdict_get_str(msg, "cancelled"), ==, "SAMPLE");
    qobject_unref(msg);
    msg = harness_reply(h, "ACK", "\"type\":\"CANCEL\",\"ref\":%" PRId64,
                        fault);
    g_assert_cmpstr(qdict_get_str(msg, "cancelled"), ==, "FAULT");
    qobject_unref(msg);

    harness_continue(h, sync, 1000);
    sync = collect_quantum(h, got);
    /* t0 + 500: J1-2 high, the wave's first edge on PA11, J1-2 low */
    for (i = 0; i < got->len; i++) {
        msg = g_ptr_array_index(got, i);
        g_assert_cmpstr(qdict_get_str(msg, "type"), ==, "OBSERVE");
        g_assert_cmpint(qdict_get_int(msg, "t"), >=, t0 + 500);
    }
    msg = g_ptr_array_index(got, 0);
    g_assert_cmpstr(qdict_get_str(msg, "id"), ==, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    msg = g_ptr_array_index(got, 1);
    g_assert_cmpstr(qdict_get_str(msg, "id"), ==, "net:PA11");
    g_assert_cmpint(qdict_get_int(msg, "t"), ==, t0 + 500);
    msg = g_ptr_array_index(got, 3);
    g_assert_cmpstr(qdict_get_str(msg, "id"), ==, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "low");
    g_assert_cmpint(qdict_get_int(msg, "t"), ==, t0 + 500);
    /* No cancelled DRIVE at t0 + 700, no SAMPLE_RESULT, no fault */
    for (i = 4; i < got->len; i++) {
        msg = g_ptr_array_index(got, i);
        g_assert_cmpstr(qdict_get_str(msg, "id"), !=, "net:PA3");
    }

    /* A wave that plays stops where it is */
    msg = harness_reply(h, "ACK", "\"type\":\"CANCEL\",\"ref\":%" PRId64,
                        wave);
    g_assert_cmpstr(qdict_get_str(msg, "cancelled"), ==, "WAVE");
    g_assert_true(qdict_get_bool(msg, "started"));
    qobject_unref(msg);
    g_ptr_array_set_size(got, 0);
    harness_continue(h, sync, 1000);
    sync = collect_quantum(h, got);
    g_assert_cmpint(got->len, ==, 0);

    /* RESET from the harness lets go of what it scheduled... */
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1,\"t\":%"
                                PRId64, t0 + 2500));
    msg = harness_reply(h, "RESET_DONE", "\"type\":\"RESET\"");
    gen = qdict_get_int(msg, "generation");
    qobject_unref(msg);
    harness_continue(h, sync, 1000);
    g_ptr_array_set_size(got, 0);
    sync = collect_quantum(h, got);
    for (i = 0; i < got->len; i++) {
        msg = g_ptr_array_index(got, i);
        g_assert_cmpstr(qdict_get_str(msg, "id"), !=, "net:PA3");
    }
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1,\"t\":%"
                                PRId64, t0 + 3500));
    /* ...a reset of the machine does not: the plant is outside it */
    qtest_qmp_assert_success(h->qts, "{ 'execute': 'system_reset' }");
    msg = harness_skip(h, "OBSERVE", "RESET_DONE");
    g_assert_cmpstr(qdict_get_str(msg, "cause"), ==, "machine");
    g_assert_cmpint(qdict_get_int(msg, "generation"), ==, gen + 1);
    qobject_unref(msg);
    harness_drain(h);
    harness_continue(h, sync, 1000);
    msg = harness_observe(h, "net:PA3");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    g_assert_cmpstr(qdict_get_str(msg, "cause"), ==, "harness");
    g_assert_cmpint(qdict_get_int(msg, "t"), ==, t0 + 3500);
    qobject_unref(msg);

    qobject_unref(harness_sync(h));

    /* A wave that has not started lets go of nothing, release or not */
    wave = h->seq;
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"WAVE\","
                                "\"id\":\"J1-2\",\"shape\":\"square\","
                                "\"period_ns\":200,\"high_ns\":100,"
                                "\"count\":1,\"release\":true,\"t\":%"
                                PRId64, t0 + 9000));
    msg = harness_reply(h, "ACK", "\"type\":\"CANCEL\",\"ref\":%" PRId64,
                        wave);
    g_assert_false(qdict_get_bool(msg, "started"));
    qobject_unref(msg);
    msg = harness_reply(h, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-2\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    qobject_unref(msg);
    harness_free(h);
}

/* One scenario; the messages of QEMU, all of them, in order */
static GPtrArray *run_scenario(void)
{
    Harness *h = harness_new("");
    GPtrArray *trace = g_ptr_array_new_with_free_func(g_free);
    int64_t t0, sync;
    QDict *msg;
    int i;

    h->trace = trace;
    qtest_writel(h->qts, MSCR(PA3), MSCR_IBE);
    harness_ready(h, ",\"mode\":\"lockstep\",\"quantum_ns\":1000");
    msg = harness_recv(h, "SYNC");
    t0 = qdict_get_int(msg, "t");
    sync = qdict_get_int(msg, "seq");
    qobject_unref(msg);
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"WAVE\","
                                "\"id\":\"net:ADC1_AN6\",\"shape\":\"sine\","
                                "\"period_ns\":2000,\"step_ns\":250,"
                                "\"offset_uv\":1650000,\"amplitude_uv\":"
                                "1000000,\"count\":2"));
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"WAVE\","
                                "\"id\":\"J1-1\",\"shape\":\"square\","
                                "\"period_ns\":300,\"high_ns\":100,"
                                "\"count\":10,\"t\":%" PRId64, t0 + 250));
    for (i = 0; i < 8; i++) {
        qobject_unref(harness_reply(h, "ACK", "\"type\":\"DRIVE\","
                                    "\"id\":\"J1-2\",\"value\":%d,\"t\":%"
                                    PRId64, i & 1, t0 + 250 * (i + 1)));
        harness_send(h, "\"type\":\"SAMPLE\",\"id\":\"net:ADC1_AN6\","
                     "\"t\":%" PRId64, t0 + 250 * (i + 1));
    }
    for (i = 0; i < 4; i++) {
        harness_continue(h, sync, 1000);
        msg = harness_sync(h);
        sync = qdict_get_int(msg, "seq");
        qobject_unref(msg);
    }
    h->trace = NULL;
    harness_free(h);
    return trace;
}

/*
 * The same firmware state, requests and configuration give the same
 * messages, field for field, run after run
 */
static void test_determinism(void)
{
    g_autoptr(GPtrArray) a = run_scenario();
    g_autoptr(GPtrArray) b = run_scenario();
    int i;

    g_assert_cmpint(a->len, >, 40);
    g_assert_cmpint(a->len, ==, b->len);
    for (i = 0; i < a->len; i++) {
        g_assert_cmpstr(g_ptr_array_index(a, i), ==,
                        g_ptr_array_index(b, i));
    }
}

/* The reasons query-migrate gives that name @what */
static int blocked_by(QTestState *qts, const char *what)
{
    QDict *rsp = qtest_qmp(qts, "{ 'execute': 'query-migrate' }");
    QDict *ret = qdict_get_qdict(rsp, "return");
    QList *reasons = qdict_haskey(ret, "blocked-reasons") ?
                     qdict_get_qlist(ret, "blocked-reasons") : NULL;
    QListEntry *e;
    int n = 0;

    if (reasons) {
        QLIST_FOREACH_ENTRY(reasons, e) {
            const char *r = qstring_get_str(qobject_to(QString,
                                                       qlist_entry_obj(e)));

            n += strstr(r, what) != NULL;
        }
    }
    qobject_unref(rsp);
    return n;
}

/* Wait for the disconnect to reach the bridge */
static void wait_detached(Harness *h)
{
    int i;

    for (i = 0; i < 3000 && blocked_by(h->qts, "a harness is attached");
         i++) {
        g_usleep(1000);
    }
    g_assert_cmpint(blocked_by(h->qts, "a harness is attached"), ==, 0);
}

static void test_migration_blocker(void)
{
    Harness *h = harness_new("");

    /* The connection alone blocks: there is a session to lose */
    g_assert_cmpint(blocked_by(h->qts, "a harness is attached"), ==, 1);
    harness_ready(h, "");
    close(h->fd);
    wait_detached(h);
    /* What is left of the bridge has a VMState */
    g_assert_cmpint(blocked_by(h->qts, "e200-sil-bridge"), ==, 0);
    harness_connect(h);
    harness_ready(h, "");
    g_assert_cmpint(blocked_by(h->qts, "a harness is attached"), ==, 1);
    harness_free(h);
}

static void wait_migrated(QTestState *qts)
{
    for (;;) {
        QDict *rsp = qtest_qmp(qts, "{ 'execute': 'query-migrate' }");
        QDict *ret = qdict_get_qdict(rsp, "return");
        const char *st = qdict_get_try_str(ret, "status");

        g_assert_cmpstr(st, !=, "failed");
        if (!g_strcmp0(st, "completed")) {
            qobject_unref(rsp);
            return;
        }
        qobject_unref(rsp);
        g_usleep(1000);
    }
}

/*
 * The count of boundaries and of resets, and what the harness left on
 * the board with on_disconnect hold, are there after a migration
 */
static void test_migration_roundtrip(void)
{
    Harness *src = harness_new("");
    g_autofree char *file = g_build_filename(src->dir, "vm", NULL);
    g_autofree char *incoming = g_strdup_printf("-incoming file:%s", file);
    g_autofree char *uri = g_strdup_printf("file:%s", file);
    g_autofree char *st = NULL;
    Harness *dst;
    int64_t sync, gen;
    QDict *msg;
    int i;

    harness_ready(src, ",\"mode\":\"lockstep\",\"quantum_ns\":1000,"
                  "\"on_disconnect\":\"hold\"");
    msg = harness_recv(src, "SYNC");
    sync = qdict_get_int(msg, "seq");
    qobject_unref(msg);
    msg = harness_reply(src, "RESET_DONE", "\"type\":\"RESET\"");
    gen = qdict_get_int(msg, "generation");
    qobject_unref(msg);
    for (i = 0; i < 3; i++) {
        harness_continue(src, sync, 1000);
        msg = harness_sync(src);
        sync = qdict_get_int(msg, "seq");
        qobject_unref(msg);
    }
    qobject_unref(harness_reply(src, "ACK", "\"type\":\"DRIVE\","
                                "\"id\":\"J1-2\",\"value\":1"));
    close(src->fd);
    wait_detached(src);
    if (blocked_by(src->qts, "e200-board")) {
        g_test_skip("the board nets (hw/misc/e200_board.c) have no "
                    "VMState yet");
        src->fd = -1;
        harness_free(src);
        return;
    }
    qtest_qmp_assert_success(src->qts, "{ 'execute': 'migrate', 'arguments':"
                             " { 'uri': %s } }", uri);
    wait_migrated(src->qts);

    /* Connect once the state is in: a harness blocks migration */
    dst = harness_new_full("", incoming, false);
    for (;;) {
        g_free(st);
        st = runstate(dst->qts);
        if (strcmp(st, "inmigrate")) {
            break;
        }
        g_usleep(1000);
    }
    harness_connect(dst);
    msg = harness_hello(dst, ",\"mode\":\"lockstep\",\"quantum_ns\":1000");
    g_assert_cmpint(qdict_get_int(qdict_get_qdict(msg, "reset"),
                                  "generation"), ==, gen);
    qobject_unref(msg);
    msg = harness_recv(dst, "SYNC");
    g_assert_cmpint(qdict_get_int(msg, "boundary"), ==, 3);
    qobject_unref(msg);
    msg = harness_reply(dst, "SAMPLE_RESULT", "\"type\":\"SAMPLE\","
                        "\"id\":\"J1-2\"");
    g_assert_cmpstr(qdict_get_str(msg, "value"), ==, "high");
    qobject_unref(msg);
    harness_free(dst);
    src->fd = -1;
    harness_free(src);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/devkit-mpc5744p-sil/hello", test_hello);
    qtest_add_func("/devkit-mpc5744p-sil/errors", test_errors);
    qtest_add_func("/devkit-mpc5744p-sil/nets", test_nets);
    qtest_add_func("/devkit-mpc5744p-sil/contention", test_contention);
    qtest_add_func("/devkit-mpc5744p-sil/faults", test_faults);
    qtest_add_func("/devkit-mpc5744p-sil/parts", test_parts);
    qtest_add_func("/devkit-mpc5744p-sil/analog", test_analog);
    qtest_add_func("/devkit-mpc5744p-sil/wave", test_wave);
    qtest_add_func("/devkit-mpc5744p-sil/disconnect-hold",
                   test_disconnect_hold);
    qtest_add_func("/devkit-mpc5744p-sil/lockstep", test_lockstep);
    qtest_add_func("/devkit-mpc5744p-sil/batch", test_batch);
    qtest_add_func("/devkit-mpc5744p-sil/strict", test_strict);
    qtest_add_func("/devkit-mpc5744p-sil/framing", test_framing);
    qtest_add_func("/devkit-mpc5744p-sil/fields", test_fields);
    qtest_add_func("/devkit-mpc5744p-sil/disconnect-midframe",
                   test_disconnect_midframe);
    qtest_add_func("/devkit-mpc5744p-sil/backpressure-events",
                   test_backpressure_events);
    qtest_add_func("/devkit-mpc5744p-sil/backpressure-batch",
                   test_backpressure_batch);
    qtest_add_func("/devkit-mpc5744p-sil/order-cancel", test_order_cancel);
    qtest_add_func("/devkit-mpc5744p-sil/determinism", test_determinism);
    qtest_add_func("/devkit-mpc5744p-sil/migration-blocker",
                   test_migration_blocker);
    qtest_add_func("/devkit-mpc5744p-sil/migration-roundtrip",
                   test_migration_roundtrip);
    return g_test_run();
}
