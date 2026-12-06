/*
 * qtest for the software-in-the-loop bridge of the DEVKIT-MPC5744P
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * The test is the harness: it talks to the bridge on a Unix socket, as
 * docs/system/ppc/e200-sil.rst describes, and plays the firmware through
 * the qtest socket. The pads are those of devkit-mpc5744p-test.c.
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

#define SIUL2       0xFFFC0000
#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define GPDO(n)     (SIUL2 + 0x1300 + (n))
#define GPDI(n)     (SIUL2 + 0x1500 + (n))

#define MSCR_OBE    0x02000000
#define MSCR_IBE    0x00080000

#define ADC1_MCR    0xFFE04000
#define ADC1_NCMR0  (ADC1_MCR + 0x0A4)
#define ADC1_CDR(n) (ADC1_MCR + 0x100 + 4 * (n))
#define ADC_MCR_NSTART      0x01000000
#define ADC_MCR_ADCLKSEL    0x00000100
#define CDR_VALID   0x00080000

#define PC11        43
#define PF12        92
#define PF13        93

typedef struct Harness {
    QTestState *qts;
    char *dir;
    char *path;
    int fd;
    int64_t seq;
} Harness;

static Harness *harness_new(void)
{
    Harness *h = g_new0(Harness, 1);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    g_autofree char *args = NULL;

    h->dir = g_dir_make_tmp("e200-sil-XXXXXX", NULL);
    g_assert_nonnull(h->dir);
    h->path = g_build_filename(h->dir, "sil", NULL);
    args = g_strdup_printf("-M devkit-mpc5744p,sil=sil -chardev "
                           "socket,id=sil,path=%s,server=on,wait=off",
                           h->path);
    h->qts = qtest_init(args);

    h->fd = socket(AF_UNIX, SOCK_STREAM, 0);
    g_assert_cmpint(h->fd, >=, 0);
    g_assert_cmpuint(strlen(h->path), <, sizeof(addr.sun_path));
    strcpy(addr.sun_path, h->path);
    g_assert_cmpint(connect(h->fd, (struct sockaddr *)&addr, sizeof(addr)),
                    ==, 0);
    return h;
}

static void harness_free(Harness *h)
{
    close(h->fd);
    qtest_quit(h->qts);
    unlink(h->path);
    rmdir(h->dir);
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
static int64_t harness_send(Harness *h, const char *fields)
{
    g_autofree char *line = g_strdup_printf("{\"v\":1,\"seq\":%" PRId64
                                            ",%s}", h->seq, fields);

    harness_write(h, line);
    return h->seq++;
}

/* The next message of the bridge, which has to be an @event */
static QDict *harness_recv(Harness *h, const char *event)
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
    g_assert_cmpint(qdict_get_int(msg, "v"), ==, 1);
    g_assert_cmpstr(qdict_get_str(msg, "event"), ==, event);
    return msg;
}

/* A request and its ack, which the caller looks at and frees */
static QDict *harness_ack(Harness *h, const char *fields)
{
    int64_t seq = harness_send(h, fields);
    QDict *msg = harness_recv(h, "ack");

    g_assert_cmpint(qdict_get_int(msg, "reply_to"), ==, seq);
    return msg;
}

static void harness_ok(Harness *h, const char *fields)
{
    qobject_unref(harness_ack(h, fields));
}

static void harness_error(Harness *h, const char *fields, const char *code)
{
    int64_t seq = harness_send(h, fields);
    QDict *msg = harness_recv(h, "error");

    g_assert_cmpint(qdict_get_int(msg, "reply_to"), ==, seq);
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, code);
    qobject_unref(msg);
}

static void harness_gpio_changed(Harness *h, const char *pin, int level)
{
    QDict *msg = harness_recv(h, "gpio_changed");

    g_assert_cmpstr(qdict_get_str(msg, "pin"), ==, pin);
    g_assert_cmpint(qdict_get_int(msg, "level"), ==, level);
    qobject_unref(msg);
}

static void test_hello(void)
{
    Harness *h = harness_new();
    QDict *msg = harness_ack(h, "\"op\":\"hello\"");
    g_autofree char *with_session = NULL;

    g_assert_cmpstr(qdict_get_str(msg, "protocol"), ==, "e200-sil");
    g_assert_cmpstr(qdict_get_str(msg, "machine"), ==, "devkit-mpc5744p");
    g_assert_cmpstr(qdict_get_str(msg, "time_mode"), ==, "realtime");
    g_assert_cmpint(qdict_get_int(msg, "seq"), ==, 0);
    /* Pads A[0] to J[10], and the sixteen inputs of ADC_1 */
    g_assert_cmpint(qlist_size(qdict_get_qlist(msg, "pins")), ==, 155);
    g_assert_cmpint(qlist_size(qdict_get_qlist(msg, "analog")), ==, 16);
    g_assert_true(qdict_haskey(msg, "unsupported"));

    with_session = g_strdup_printf("\"session\":\"%s\","
                                   "\"op\":\"capabilities\"",
                                   qdict_get_str(msg, "session"));
    qobject_unref(msg);
    harness_ok(h, with_session);
    harness_free(h);
}

static void test_errors(void)
{
    Harness *h = harness_new();
    QDict *msg;

    harness_write(h, "not json");
    msg = harness_recv(h, "error");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "bad_json");
    g_assert_true(qobject_type(qdict_get(msg, "reply_to")) == QTYPE_QNULL);
    qobject_unref(msg);

    harness_write(h, "{\"v\":2,\"seq\":0,\"op\":\"hello\"}");
    msg = harness_recv(h, "error");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "bad_version");
    qobject_unref(msg);
    /* That line used up seq 0 */
    harness_write(h, "{\"v\":1,\"seq\":0,\"op\":\"hello\"}");
    msg = harness_recv(h, "error");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "bad_seq");
    qobject_unref(msg);
    h->seq = 1;

    harness_error(h, "\"session\":\"other\",\"op\":\"capabilities\"",
                  "bad_session");
    harness_error(h, "\"op\":\"drive_gpio\",\"pin\":\"PZ9\",\"level\":1",
                  "unknown_pin");
    harness_error(h, "\"op\":\"read_gpio\",\"pin\":\"PZ9\"", "unknown_pin");
    harness_error(h, "\"op\":\"drive_gpio\",\"pin\":\"PA0\",\"level\":2",
                  "bad_request");
    harness_error(h, "\"op\":\"drive_analog\",\"pin\":\"PA0\","
                  "\"millivolts\":1", "unknown_pin");
    harness_error(h, "\"op\":\"uart_rx\",\"data\":\"00\"", "unsupported");
    harness_error(h, "\"op\":\"launch\"", "unknown_op");
    harness_error(h, "\"op\":\"advance_time\",\"delta_ns\":1000",
                  "wrong_mode");

    qtest_clock_step(h->qts, 1000);
    harness_send(h, "\"op\":\"drive_gpio\",\"pin\":\"PA0\",\"level\":1,"
                 "\"time_ns\":10");
    msg = harness_recv(h, "error");
    g_assert_cmpstr(qdict_get_str(msg, "code"), ==, "late");
    g_assert_cmpint(qdict_get_int(msg, "time_ns"), ==, 1000);
    /* Every refusal is counted */
    g_assert_cmpint(qdict_get_int(msg, "rejected"), ==, 12);
    qobject_unref(msg);
    harness_free(h);
}

static void test_gpio(void)
{
    Harness *h = harness_new();
    QTestState *qts = h->qts;
    QDict *msg;

    /* A level from the harness reaches the firmware */
    qtest_writel(qts, MSCR(PF12), MSCR_IBE);
    g_assert_cmphex(qtest_readb(qts, GPDI(PF12)), ==, 0);
    harness_send(h, "\"op\":\"drive_gpio\",\"pin\":\"PF12\",\"level\":1");
    harness_gpio_changed(h, "PF12", 1);
    qobject_unref(harness_recv(h, "ack"));
    g_assert_cmphex(qtest_readb(qts, GPDI(PF12)), ==, 1);
    /* The pin under the name of what the board has there */
    harness_send(h, "\"op\":\"drive_gpio\",\"pin\":\"sw1\",\"level\":0");
    harness_gpio_changed(h, "PF12", 0);
    qobject_unref(harness_recv(h, "ack"));
    g_assert_cmphex(qtest_readb(qts, GPDI(PF12)), ==, 0);

    /* What the firmware drives reaches the harness, and the LED still */
    g_assert_false(qtest_qom_get_bool(qts, "/machine", "led-red"));
    qtest_writel(qts, MSCR(PC11), MSCR_OBE);
    msg = harness_recv(h, "gpio_changed");
    g_assert_cmpstr(qdict_get_str(msg, "pin"), ==, "PC11");
    g_assert_cmpstr(qdict_get_str(msg, "net"), ==, "led-red");
    g_assert_cmpint(qdict_get_int(msg, "level"), ==, 0);
    qobject_unref(msg);
    g_assert_true(qtest_qom_get_bool(qts, "/machine", "led-red"));
    qtest_writeb(qts, GPDO(PC11), 1);
    harness_gpio_changed(h, "PC11", 1);
    g_assert_false(qtest_qom_get_bool(qts, "/machine", "led-red"));

    /* The harness can ask for a level too, by pad or by net */
    msg = harness_ack(h, "\"op\":\"read_gpio\",\"pin\":\"led-red\"");
    g_assert_cmpstr(qdict_get_str(msg, "name"), ==, "PC11");
    g_assert_cmpint(qdict_get_int(msg, "level"), ==, 1);
    g_assert_false(qdict_haskey(msg, "driven"));
    qobject_unref(msg);

    /* The pad wins against the harness, which is told */
    msg = harness_ack(h, "\"op\":\"drive_gpio\",\"pin\":\"PC11\",\"level\":0");
    g_assert_true(qdict_get_bool(msg, "contention"));
    qobject_unref(msg);
    g_assert_false(qtest_qom_get_bool(qts, "/machine", "led-red"));
    /* Once the firmware lets go, the level of the harness is there */
    qtest_writel(qts, MSCR(PC11), 0);
    harness_gpio_changed(h, "PC11", 0);
    msg = harness_ack(h, "\"op\":\"drive_gpio\",\"pin\":\"PC11\","
                      "\"level\":null");
    g_assert_false(qdict_haskey(msg, "contention"));
    qobject_unref(msg);
    harness_free(h);
}

static void test_analog(void)
{
    Harness *h = harness_new();
    QTestState *qts = h->qts;
    QDict *msg;

    /* Half of the 3.3 V reference on the potentiometer's input */
    harness_ok(h, "\"op\":\"drive_analog\",\"pin\":\"potentiometer\","
               "\"millivolts\":1650");
    /* The firmware converts channel 6 as it would on the board */
    qtest_writel(qts, ADC1_NCMR0, 1 << 6);
    qtest_writel(qts, ADC1_MCR, ADC_MCR_ADCLKSEL);
    qtest_writel(qts, ADC1_MCR, ADC_MCR_ADCLKSEL | ADC_MCR_NSTART);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readl(qts, ADC1_CDR(6)), ==, CDR_VALID | 2048);

    /* More than the reference reads as full scale */
    msg = harness_ack(h, "\"op\":\"drive_analog\",\"pin\":\"ADC1_AN6\","
                      "\"millivolts\":5000");
    g_assert_true(qdict_get_bool(msg, "clipped"));
    qobject_unref(msg);
    qtest_writel(qts, ADC1_MCR, ADC_MCR_ADCLKSEL | ADC_MCR_NSTART);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(qtest_readl(qts, ADC1_CDR(6)), ==, CDR_VALID | 4095);
    harness_free(h);
}

static void test_time(void)
{
    Harness *h = harness_new();
    QTestState *qts = h->qts;
    g_autofree char *req = NULL;
    int64_t seq, now;
    QDict *msg;

    msg = harness_ack(h, "\"op\":\"hello\",\"time_mode\":\"deterministic\"");
    g_assert_cmpstr(qdict_get_str(msg, "time_mode"), ==, "deterministic");
    now = qdict_get_int(msg, "time_ns");
    qobject_unref(msg);

    /* A level for later, then let the machine run past it */
    qtest_writel(qts, MSCR(PF13), MSCR_IBE);
    req = g_strdup_printf("\"op\":\"drive_gpio\",\"pin\":\"PF13\","
                          "\"level\":1,\"time_ns\":%" PRId64, now + 1000);
    msg = harness_ack(h, req);
    g_assert_true(qdict_get_bool(msg, "scheduled"));
    qobject_unref(msg);
    seq = harness_send(h, "\"op\":\"advance_time\",\"delta_ns\":5000");
    harness_error(h, "\"op\":\"run_until\",\"until_ns\":0", "busy");
    g_assert_cmphex(qtest_readb(qts, GPDI(PF13)), ==, 0);

    /* The bridge has the request by now: the error came after it */
    qtest_clock_step(qts, 5000);
    msg = harness_recv(h, "gpio_changed");
    g_assert_cmpstr(qdict_get_str(msg, "pin"), ==, "PF13");
    g_assert_cmpint(qdict_get_int(msg, "time_ns"), ==, now + 1000);
    qobject_unref(msg);
    msg = harness_recv(h, "ack");
    g_assert_cmpint(qdict_get_int(msg, "reply_to"), ==, seq);
    g_assert_cmpint(qdict_get_int(msg, "time_ns"), ==, now + 5000);
    qobject_unref(msg);
    g_assert_cmphex(qtest_readb(qts, GPDI(PF13)), ==, 1);

    harness_error(h, "\"op\":\"run_until\",\"until_ns\":0", "late");

    /* A reset is seen, and leaves the pin where the harness put it */
    harness_ok(h, "\"op\":\"reset\"");
    qobject_unref(harness_recv(h, "reset"));
    qtest_writel(qts, MSCR(PF13), MSCR_IBE);
    g_assert_cmphex(qtest_readb(qts, GPDI(PF13)), ==, 1);
    harness_free(h);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/devkit-mpc5744p-sil/hello", test_hello);
    qtest_add_func("/devkit-mpc5744p-sil/errors", test_errors);
    qtest_add_func("/devkit-mpc5744p-sil/gpio", test_gpio);
    qtest_add_func("/devkit-mpc5744p-sil/analog", test_analog);
    qtest_add_func("/devkit-mpc5744p-sil/time", test_time);
    return g_test_run();
}
