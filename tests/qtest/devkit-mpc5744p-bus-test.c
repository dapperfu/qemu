/*
 * qtest for SPI and I2C on the nets of the DEVKIT-MPC5744P
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU.
 *
 * The test plays the firmware through the qtest socket and the harness
 * through the SIL interface (docs/system/ppc/e200-sil.rst), which is how
 * net faults are injected. The lab devices (hw/misc/e200_lab_spi.c,
 * e200_lab_i2c.c) sit on the board's nets:
 *
 *   SPI: DSPI_2 on PA0 SCK (J5-1), PA1 SOUT (J5-3), PA2 SIN (J5-5,
 *        IMCR47) and PA3 CS0 (J1-2), MPC5744PRM Table 4-9
 *   I2C: GPIO with open drain on PA4 SDA (J1-4) and PA5 SCL (J1-6); the
 *        MPC5744P has no I2C module, so the firmware bit-bangs
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"
#include "qobject/qjson.h"

#define SIUL2       0xFFFC0000
#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define IMCR(n)     (SIUL2 + 0xA40 + 4 * (n))
#define GPDO(n)     (SIUL2 + 0x1300 + (n))
#define GPDI(n)     (SIUL2 + 0x1500 + (n))
#define MSCR_OBE    0x02000000
#define MSCR_ODE    0x01000000
#define MSCR_IBE    0x00080000

#define DSPI2       0xFBE70000
#define MCR         (DSPI2 + 0x00)
#define CTAR(n)     (DSPI2 + 0x0C + 4 * (n))
#define SR          (DSPI2 + 0x2C)
#define PUSHR       (DSPI2 + 0x34)
#define POPR        (DSPI2 + 0x38)
#define MCR_MSTR    0x80000000
#define MCR_PCSIS0  0x00010000
#define MCR_HALT    0x00000001
#define CMD_CONT    0x80000000
#define CMD_PCS0    0x00010000
#define SR_RXCTR(x) (((x) >> 4) & 0xf)

#define PA0 0
#define PA1 1
#define PA2 2
#define PA3 3
#define SDA 4       /* PA4 */
#define SCL 5       /* PA5 */

/* The SPI device: register 5 reads 0xA5, status 0x3C */
#define SPI_DEV     "-device e200-lab-spi,id=spi,sck=J5-1,mosi=J5-3," \
                    "miso=J5-5,cs=J1-2,status=0x3c,regs=0x05=0xa5"
#define I2C_DEV     "-device e200-lab-i2c,id=tmp,sda=J1-4,scl=J1-6," \
                    "address=0x48,regs=0x00=0x19/0x00,,0x01=0x80"

/* The harness end of the SIL interface; a thread drains its OBSERVEs */
typedef struct Harness {
    QTestState *qts;
    char *dir;
    char *path;
    int fd;
    int64_t seq;
    GThread *reader;
    GAsyncQueue *replies;
} Harness;

static void reply_free(gpointer p)
{
    qobject_unref((QDict *)p);
}

static gpointer harness_read(gpointer opaque)
{
    Harness *h = opaque;
    g_autoptr(GString) line = g_string_new(NULL);
    char buf[4096];
    ssize_t n;

    while ((n = read(h->fd, buf, sizeof(buf))) > 0) {
        ssize_t i;

        for (i = 0; i < n; i++) {
            QDict *msg;

            if (buf[i] != '\n') {
                g_string_append_c(line, buf[i]);
                continue;
            }
            msg = qobject_to(QDict, qobject_from_json(line->str, NULL));
            g_string_truncate(line, 0);
            if (msg && strcmp(qdict_get_str(msg, "type"), "OBSERVE")) {
                g_async_queue_push(h->replies, msg);
            } else {
                qobject_unref(msg);
            }
        }
    }
    return NULL;
}

/* A request and its reply of @type */
static QDict *G_GNUC_PRINTF(3, 4) harness_reply(Harness *h, const char *type,
                                                const char *fmt, ...)
{
    g_autofree char *fields = NULL;
    g_autofree char *line = NULL;
    int64_t seq = h->seq++;
    va_list ap;

    va_start(ap, fmt);
    fields = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    line = g_strdup_printf("{\"v\":2,\"seq\":%" PRId64 ",%s}\n", seq, fields);
    g_assert_cmpint(write(h->fd, line, strlen(line)), ==, strlen(line));
    for (;;) {
        QDict *msg = g_async_queue_timeout_pop(h->replies,
                                               30 * G_USEC_PER_SEC);

        g_assert_nonnull(msg);
        if (qdict_haskey(msg, "ref") && qdict_get_int(msg, "ref") == seq) {
            g_assert_cmpstr(qdict_get_str(msg, "type"), ==, type);
            return msg;
        }
        qobject_unref(msg);
    }
}

static void harness_fault(Harness *h, const char *id, const char *fault)
{
    qobject_unref(harness_reply(h, "ACK", "\"type\":\"FAULT\",\"id\":\"%s\","
                                "\"fault\":\"%s\"", id, fault));
}

static Harness *harness_new(const char *devices)
{
    Harness *h = g_new0(Harness, 1);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    g_autofree char *args = NULL;
    QDict *rsp;

    h->dir = g_dir_make_tmp("e200-bus-XXXXXX", NULL);
    g_assert_nonnull(h->dir);
    h->path = g_build_filename(h->dir, "sil", NULL);
    args = g_strdup_printf("-M devkit-mpc5744p,sil=sil -chardev "
                           "socket,id=sil,path=%s,server=on,wait=off %s",
                           h->path, devices);
    h->qts = qtest_init(args);
    h->fd = socket(AF_UNIX, SOCK_STREAM, 0);
    g_assert_cmpint(h->fd, >=, 0);
    g_assert_cmpuint(strlen(h->path), <, sizeof(addr.sun_path));
    strcpy(addr.sun_path, h->path);
    g_assert_cmpint(connect(h->fd, (struct sockaddr *)&addr, sizeof(addr)),
                    ==, 0);
    h->replies = g_async_queue_new_full(reply_free);
    h->reader = g_thread_new("harness", harness_read, h);

    rsp = qtest_qmp(h->qts, "{ 'execute': 'qom-get', 'arguments': "
                    "{ 'path': '/machine/sil-bridge', "
                    "'property': 'map-hash' } }");
    qobject_unref(harness_reply(h, "READY", "\"type\":\"HELLO\","
                                "\"version\":2,\"board\":\"DEVKIT-MPC5744P\","
                                "\"rev\":\"E1\",\"soc\":\"MPC5744P\","
                                "\"map_hash\":\"%s\"",
                                qdict_get_str(rsp, "return")));
    qobject_unref(rsp);
    return h;
}

static void harness_free(Harness *h)
{
    shutdown(h->fd, SHUT_RDWR);
    qtest_quit(h->qts);
    g_thread_join(h->reader);
    close(h->fd);
    g_async_queue_unref(h->replies);
    unlink(h->path);
    rmdir(h->dir);
    g_free(h->path);
    g_free(h->dir);
    g_free(h);
}

static char *lab_prop(QTestState *qts, const char *id, const char *prop)
{
    g_autofree char *path = g_strdup_printf("/machine/peripheral/%s", id);
    QDict *rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                           "{ 'path': %s, 'property': %s } }", path, prop);
    char *val = g_strdup(qdict_get_str(rsp, "return"));

    qobject_unref(rsp);
    return val;
}

static void assert_log(QTestState *qts, const char *id, const char *want)
{
    g_autofree char *log = lab_prop(qts, id, "log");

    g_assert_cmpstr(log, ==, want);
}

/* SPI ------------------------------------------------------------------ */

enum {
    R_SCK = 1,
    R_SOUT = 2,
    R_SIN = 4,
    R_CS = 8,
    R_SIN_IBE = 16,
    R_ALL = 31,
};

static void spi_route(QTestState *qts, unsigned what)
{
    qtest_writel(qts, MSCR(PA0), (what & R_SCK) ? MSCR_OBE | 2 : 0);
    qtest_writel(qts, MSCR(PA1), (what & R_SOUT) ? MSCR_OBE | 2 : 0);
    qtest_writel(qts, MSCR(PA2), (what & R_SIN_IBE) ? MSCR_IBE : 0);
    qtest_writel(qts, IMCR(47), (what & R_SIN) ? 2 : 0);
    qtest_writel(qts, MSCR(PA3), (what & R_CS) ? MSCR_OBE | 2 : 0);
}

static void spi_master(QTestState *qts, unsigned bits, unsigned mode,
                       bool lsbfe)
{
    qtest_writel(qts, MCR, MCR_MSTR | MCR_PCSIS0 | MCR_HALT);
    qtest_writel(qts, CTAR(0), ((bits - 1) << 27) | ((mode >> 1) << 26) |
                 ((mode & 1) << 25) | (lsbfe << 24));
    qtest_writel(qts, MCR, MCR_MSTR | MCR_PCSIS0);
}

/* Frames in one continuous selection; the answers in @rx */
static void spi_xfer(QTestState *qts, const uint32_t *tx, uint32_t *rx,
                     int n)
{
    int i;

    for (i = 0; i < n; i++) {
        qtest_writel(qts, PUSHR, (i < n - 1 ? CMD_CONT : 0) | CMD_PCS0 |
                     tx[i]);
    }
    qtest_clock_step(qts, 100000);
    g_assert_cmpuint(SR_RXCTR(qtest_readl(qts, SR)), ==, n);
    for (i = 0; i < n; i++) {
        rx[i] = qtest_readl(qts, POPR);
    }
}

/* Read register 5: the command 0x85, then one frame for the data */
static void test_spi_mode(gconstpointer data)
{
    unsigned mode = GPOINTER_TO_UINT(data);
    g_autofree char *args = g_strdup_printf("-M devkit-mpc5744p "
                                            SPI_DEV ",mode=%u", mode);
    QTestState *qts = qtest_init(args);
    static const uint32_t tx[] = { 0x85, 0x00 };
    uint32_t rx[2];

    spi_route(qts, R_ALL);
    spi_master(qts, 8, mode, false);
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[0], ==, 0x3c);
    g_assert_cmphex(rx[1], ==, 0xa5);
    assert_log(qts, "spi", "< 85/3c 00/a5 >");
    qtest_quit(qts);
}

/* A master in mode 0 and a slave in mode 1 do not understand each other */
static void test_spi_mode_mismatch(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p " SPI_DEV ",mode=1");
    static const uint32_t tx[] = { 0x85, 0x00 };
    uint32_t rx[2];

    spi_route(qts, R_ALL);
    spi_master(qts, 8, 0, false);
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[1], !=, 0xa5);
    qtest_quit(qts);
}

/* Frames of 16 and 12 bits, MSB and LSB first (CTAR[FMSZ], [LSBFE]) */
static void test_spi_frame_size(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p -device e200-lab-spi,"
                                 "id=spi,sck=J5-1,mosi=J5-3,miso=J5-5,"
                                 "cs=J1-2,bits=16,mode=3,regs=0x12=0xbeef");
    uint32_t tx[] = { 0x8012, 0x0000 }, rx[2];

    spi_route(qts, R_ALL);
    spi_master(qts, 16, 3, false);
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[1], ==, 0xbeef);
    qtest_quit(qts);

    qts = qtest_init("-M devkit-mpc5744p -device e200-lab-spi,id=spi,"
                     "sck=J5-1,mosi=J5-3,miso=J5-5,cs=J1-2,bits=12,"
                     "lsb-first=on,regs=0x07=0xabc");
    tx[0] = 0x807;
    spi_route(qts, R_ALL);
    spi_master(qts, 12, 0, true);
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[1], ==, 0xabc);
    assert_log(qts, "spi", "< 807/000 000/abc >");
    qtest_quit(qts);

    /* A 12-bit slave behind a master that sends 8-bit frames */
    qts = qtest_init("-M devkit-mpc5744p -device e200-lab-spi,id=spi,"
                     "sck=J5-1,mosi=J5-3,miso=J5-5,cs=J1-2,bits=12");
    spi_route(qts, R_ALL);
    spi_master(qts, 8, 0, false);
    tx[0] = 0x12;
    spi_xfer(qts, tx, rx, 1);
    assert_log(qts, "spi", "< >+8");
    qtest_quit(qts);
}

/* The pin multiplexing decides whether anything gets through */
static void test_spi_mux(void)
{
    static const uint32_t tx[] = { 0x85, 0x00 };
    QTestState *qts = qtest_init("-M devkit-mpc5744p " SPI_DEV);
    uint32_t rx[2];

    /* SIN not selected by IMCR47: the slave answers, the DSPI hears 0 */
    spi_route(qts, R_ALL & ~R_SIN);
    spi_master(qts, 8, 0, false);
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[1], ==, 0);
    assert_log(qts, "spi", "< 85/3c 00/a5 >");

    /* SIN selected but its input buffer off (Addendum 2.4.9 note) */
    spi_route(qts, R_ALL & ~R_SIN_IBE);
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[1], ==, 0);
    assert_log(qts, "spi", "< 85/3c 00/a5 > < 85/3c 00/a5 >");

    /* SCK left to GPIO: the slave is selected but sees no clock */
    spi_route(qts, R_ALL & ~R_SCK);
    spi_xfer(qts, tx, rx, 2);
    assert_log(qts, "spi", "< 85/3c 00/a5 > < 85/3c 00/a5 > < >");

    /* CS0 not routed: never selected */
    spi_route(qts, R_ALL & ~R_CS);
    spi_xfer(qts, tx, rx, 2);
    assert_log(qts, "spi", "< 85/3c 00/a5 > < 85/3c 00/a5 > < >");
    g_assert_cmphex(rx[0], ==, 0);
    qtest_quit(qts);
}

/* Net faults act on the transfer */
static void test_spi_faults(void)
{
    static const uint32_t tx[] = { 0x85, 0x00 };
    Harness *h = harness_new(SPI_DEV);
    QTestState *qts = h->qts;
    uint32_t rx[2];

    spi_route(qts, R_ALL);
    spi_master(qts, 8, 0, false);

    harness_fault(h, "J5-5", "stuck_high");
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[0], ==, 0xff);
    g_assert_cmphex(rx[1], ==, 0xff);
    harness_fault(h, "J5-5", "stuck_low");
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[1], ==, 0x00);
    harness_fault(h, "J5-5", "none");

    /* MOSI shorted to ground: the slave reads a write of register 0 */
    harness_fault(h, "J5-3", "short_gnd");
    spi_xfer(qts, tx, rx, 2);
    harness_fault(h, "J5-3", "none");
    assert_log(qts, "spi", "< 85/3c 00/a5 > < 85/3c 00/a5 > "
               "< 00/3c 00/3c >");

    /* CS cut from its pad: the slave stays deselected, SIN floats */
    harness_fault(h, "pad:PA3", "open");
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[1], ==, 0);
    harness_fault(h, "pad:PA3", "none");
    assert_log(qts, "spi", "< 85/3c 00/a5 > < 85/3c 00/a5 > "
               "< 00/3c 00/3c >");

    /* And all is well again */
    spi_xfer(qts, tx, rx, 2);
    g_assert_cmphex(rx[1], ==, 0xa5);
    harness_free(h);
}

/* I2C by GPIO ------------------------------------------------------------ */

static void i2c_set(QTestState *qts, int pad, int level)
{
    qtest_writeb(qts, GPDO(pad), level);
    qtest_clock_step(qts, 2500);
}

/* Release SCL and wait while a target stretches it */
static int i2c_scl_high(QTestState *qts)
{
    int waited = 0;

    i2c_set(qts, SCL, 1);
    while (!qtest_readb(qts, GPDI(SCL)) && waited < 100) {
        qtest_clock_step(qts, 1000);
        waited++;
    }
    return waited;
}

static void i2c_init(QTestState *qts)
{
    qtest_writeb(qts, GPDO(SDA), 1);
    qtest_writeb(qts, GPDO(SCL), 1);
    qtest_writel(qts, MSCR(SDA), MSCR_OBE | MSCR_ODE | MSCR_IBE);
    qtest_writel(qts, MSCR(SCL), MSCR_OBE | MSCR_ODE | MSCR_IBE);
    qtest_clock_step(qts, 10000);
}

static void i2c_start(QTestState *qts)
{
    i2c_set(qts, SDA, 1);
    i2c_scl_high(qts);
    i2c_set(qts, SDA, 0);
    i2c_set(qts, SCL, 0);
}

static void i2c_stop(QTestState *qts)
{
    i2c_set(qts, SDA, 0);
    i2c_scl_high(qts);
    i2c_set(qts, SDA, 1);
}

/* Send a byte; true if acknowledged */
static bool i2c_write(QTestState *qts, uint8_t byte)
{
    bool ack;
    int i;

    for (i = 7; i >= 0; i--) {
        i2c_set(qts, SDA, (byte >> i) & 1);
        i2c_scl_high(qts);
        i2c_set(qts, SCL, 0);
    }
    i2c_set(qts, SDA, 1);
    i2c_scl_high(qts);
    ack = !qtest_readb(qts, GPDI(SDA));
    i2c_set(qts, SCL, 0);
    return ack;
}

static uint8_t i2c_read(QTestState *qts, bool ack)
{
    uint8_t byte = 0;
    int i;

    i2c_set(qts, SDA, 1);
    for (i = 0; i < 8; i++) {
        i2c_scl_high(qts);
        byte = (byte << 1) | qtest_readb(qts, GPDI(SDA));
        i2c_set(qts, SCL, 0);
    }
    i2c_set(qts, SDA, !ack);
    i2c_scl_high(qts);
    i2c_set(qts, SCL, 0);
    i2c_set(qts, SDA, 1);
    return byte;
}

/* Write register 1, then read registers 0 and 1 after a repeated START */
static void test_i2c_transfer(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p " I2C_DEV);
    g_autofree char *regs = NULL;

    i2c_init(qts);
    g_assert_cmpint(qtest_readb(qts, GPDI(SDA)), ==, 1);
    g_assert_cmpint(qtest_readb(qts, GPDI(SCL)), ==, 1);

    i2c_start(qts);
    g_assert_true(i2c_write(qts, 0x48 << 1));
    g_assert_true(i2c_write(qts, 0x01));
    g_assert_true(i2c_write(qts, 0x5a));
    /* Register 0 is read-only */
    i2c_stop(qts);
    i2c_start(qts);
    g_assert_true(i2c_write(qts, 0x48 << 1));
    g_assert_true(i2c_write(qts, 0x00));
    g_assert_true(i2c_write(qts, 0xff));
    i2c_stop(qts);

    i2c_start(qts);
    g_assert_true(i2c_write(qts, 0x48 << 1));
    g_assert_true(i2c_write(qts, 0x00));
    i2c_start(qts);
    g_assert_true(i2c_write(qts, (0x48 << 1) | 1));
    g_assert_cmphex(i2c_read(qts, true), ==, 0x19);
    g_assert_cmphex(i2c_read(qts, false), ==, 0x5a);
    i2c_stop(qts);
    assert_log(qts, "tmp", "S @48w+ w01+ w5a+ P S @48w+ w00+ wff+ P "
               "S @48w+ w00+ S @48r+ r19+ r5a- P");
    regs = lab_prop(qts, "tmp", "reg-values");
    g_assert_cmpstr(regs, ==, "0x00=0x19,0x01=0x5a");
    qtest_quit(qts);
}

/* NACKs: another address, a data NACK the device is told to give */
static void test_i2c_nack(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p " I2C_DEV
                                 ",fault=nack-data");

    i2c_init(qts);
    i2c_start(qts);
    g_assert_false(i2c_write(qts, 0x49 << 1));
    i2c_stop(qts);
    i2c_start(qts);
    g_assert_true(i2c_write(qts, 0x48 << 1));
    g_assert_false(i2c_write(qts, 0x01));
    i2c_stop(qts);
    assert_log(qts, "tmp", "S P S @48w+ w01- P");
    qtest_quit(qts);
}

/* Clock stretching, delayed availability, a scheduled change */
static void test_i2c_timing(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p " I2C_DEV
                                 ",stretch-ns=20000,available-ns=1000000,"
                                 "events=1500000@0x00=0x42");
    int waited;

    i2c_init(qts);
    i2c_start(qts);
    g_assert_false(i2c_write(qts, 0x48 << 1));
    i2c_stop(qts);
    qtest_clock_step(qts, 1000000);

    /* After the ACK of the address the target holds SCL for 20 us */
    i2c_start(qts);
    g_assert_true(i2c_write(qts, 0x48 << 1));
    i2c_set(qts, SDA, 0);
    waited = i2c_scl_high(qts);
    /* 7.5 us of the 20 have gone by in the two steps before */
    g_assert_cmpint(waited, >=, 10);
    g_assert_cmpint(waited, <=, 15);
    i2c_set(qts, SCL, 0);
    i2c_stop(qts);

    qtest_clock_step(qts, 500000);
    i2c_start(qts);
    g_assert_true(i2c_write(qts, 0x48 << 1));
    g_assert_true(i2c_write(qts, 0x00));
    i2c_start(qts);
    g_assert_true(i2c_write(qts, (0x48 << 1) | 1));
    g_assert_cmphex(i2c_read(qts, false), ==, 0x42);
    i2c_stop(qts);
    qtest_quit(qts);
}

/* SDA without its output buffer: no START ever reaches the bus */
static void test_i2c_mux(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p " I2C_DEV);

    i2c_init(qts);
    qtest_writel(qts, MSCR(SDA), MSCR_IBE);
    i2c_start(qts);
    g_assert_false(i2c_write(qts, 0x48 << 1));
    i2c_stop(qts);
    assert_log(qts, "tmp", "");
    qtest_quit(qts);
}

/*
 * Stuck lines. SDA stuck low while SCL is high is a START to the target
 * (44.3.6), and its release a STOP; with SDA stuck no address gets
 * through, and the controller reads every ACK bit as an ACK. With SCL
 * stuck low the target sees nothing at all.
 */
static void test_i2c_stuck(void)
{
    Harness *h = harness_new(I2C_DEV);
    QTestState *qts = h->qts;

    i2c_init(qts);
    harness_fault(h, "J1-4", "stuck_low");
    g_assert_cmpint(qtest_readb(qts, GPDI(SDA)), ==, 0);
    i2c_start(qts);
    g_assert_true(i2c_write(qts, 0x48 << 1));
    i2c_stop(qts);
    assert_log(qts, "tmp", "S");

    harness_fault(h, "J1-4", "none");
    assert_log(qts, "tmp", "S P");
    harness_fault(h, "J1-6", "stuck_low");
    g_assert_cmpint(qtest_readb(qts, GPDI(SCL)), ==, 0);
    i2c_start(qts);
    g_assert_false(i2c_write(qts, 0x48 << 1));
    i2c_stop(qts);
    assert_log(qts, "tmp", "S P");

    /* Released, the bus works again */
    harness_fault(h, "J1-6", "none");
    i2c_start(qts);
    g_assert_true(i2c_write(qts, 0x48 << 1));
    i2c_stop(qts);
    assert_log(qts, "tmp", "S P S @48w+ P");
    harness_free(h);
}

int main(int argc, char **argv)
{
    unsigned mode;

    g_test_init(&argc, &argv, NULL);

    for (mode = 0; mode < 4; mode++) {
        g_autofree char *name = g_strdup_printf("/devkit-mpc5744p-bus/spi/"
                                                "mode%u", mode);

        qtest_add_data_func(name, GUINT_TO_POINTER(mode), test_spi_mode);
    }
    qtest_add_func("/devkit-mpc5744p-bus/spi/mode-mismatch",
                   test_spi_mode_mismatch);
    qtest_add_func("/devkit-mpc5744p-bus/spi/frame-size",
                   test_spi_frame_size);
    qtest_add_func("/devkit-mpc5744p-bus/spi/mux", test_spi_mux);
    qtest_add_func("/devkit-mpc5744p-bus/spi/faults", test_spi_faults);
    qtest_add_func("/devkit-mpc5744p-bus/i2c/transfer", test_i2c_transfer);
    qtest_add_func("/devkit-mpc5744p-bus/i2c/nack", test_i2c_nack);
    qtest_add_func("/devkit-mpc5744p-bus/i2c/timing", test_i2c_timing);
    qtest_add_func("/devkit-mpc5744p-bus/i2c/mux", test_i2c_mux);
    qtest_add_func("/devkit-mpc5744p-bus/i2c/stuck", test_i2c_stuck);
    return g_test_run();
}
