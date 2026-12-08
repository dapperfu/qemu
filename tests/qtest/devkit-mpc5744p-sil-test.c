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
#include "qobject/qdict.h"
#include "qobject/qjson.h"
#include "qobject/qlist.h"
#include "qobject/qstring.h"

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

static Harness *harness_new(const char *extra)
{
    Harness *h = g_new0(Harness, 1);
    g_autofree char *args = NULL;

    h->dir = g_dir_make_tmp("e200-sil-XXXXXX", NULL);
    g_assert_nonnull(h->dir);
    h->path = g_build_filename(h->dir, "sil", NULL);
    args = g_strdup_printf("-M devkit-mpc5744p,sil=sil%s -chardev "
                           "socket,id=sil,path=%s,server=on,wait=off",
                           extra, h->path);
    h->qts = qtest_init(args);
    h->hash = map_hash(h->qts);
    harness_connect(h);
    return h;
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

static void harness_write(Harness *h, const char *line)
{
    size_t len = strlen(line);

    g_assert_cmpint(write(h->fd, line, len), ==, len);
    g_assert_cmpint(write(h->fd, "\n", 1), ==, 1);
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
    msg = qobject_to(QDict, qobject_from_json(line->str, NULL));
    g_assert_nonnull(msg);
    g_assert_cmpint(qdict_get_int(msg, "v"), ==, 2);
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
    return g_test_run();
}
