/*
 * Synthetic e200 SIL fixture tests.
 *
 * [Req: QEMU-SRS-CPU-007]
 * [Req: QEMU-SRS-IO-001]
 * [Req: QEMU-SRS-TIME-001]
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/sockets.h"
#include <sys/wait.h>

static const char *e200_cpus[] = {
    "e200z0", "e200z0h", "e200z1", "e200z3", "e200z4d", "e200z446n3",
    "e200z448n3", "e200z4251n3", "e200z425n3", "e200z425Bn3", "e200z4256n3",
    "e200z4204n3", "e200z4201n3", "e200z210n3", "e200z6", "e200z6vle",
    "e200z759n3", "e200z760", "e200z710n3", "e200z7260n3",
};

static void test_all_cores_listed(void)
{
    g_autofree char *bin = g_strdup(qtest_qemu_binary(NULL));
    g_autofree char *cmd = NULL;
    g_autofree char *out = NULL;
    int status = -1;
    size_t i;

    cmd = g_strdup_printf("%s -cpu help", bin);
    g_assert_true(g_spawn_command_line_sync(cmd, &out, NULL, &status, NULL));
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), ==, 0);
    g_assert_nonnull(out);
    for (i = 0; i < G_N_ELEMENTS(e200_cpus); i++) {
        g_autofree char *row = g_strdup_printf("  %s ", e200_cpus[i]);
        g_assert_true(strstr(out, row) != NULL);
    }
    g_assert_null(strstr(out, "  e200z4 "));
    g_assert_null(strstr(out, "  e200z7 "));
}

static void test_rejects_e200_cpu(void)
{
    g_autofree char *bin = NULL;
    g_autofree char *cmd = NULL;
    int status = -1;
    g_autofree char *err = NULL;

    bin = g_strdup(qtest_qemu_binary(NULL));
    g_assert_nonnull(bin);
    cmd = g_strdup_printf("%s -M e200-fixture -cpu e200z4251n3 -display none",
                          bin);
    g_assert_true(g_spawn_command_line_sync(cmd, NULL, &err, &status, NULL));
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), !=, 0);
    g_assert_nonnull(err);
    g_assert_true(strstr(err, "e200") != NULL || strstr(err, "Invalid") != NULL
                  || strstr(err, "not") != NULL);
}

static void test_mmio_level(void)
{
    QTestState *qts = qtest_init("-M e200-fixture");

    g_assert_cmpint(qtest_readb(qts, 0x80000000), ==, 0);
    qtest_writeb(qts, 0x80000000, 1);
    g_assert_cmpint(qtest_readb(qts, 0x80000000), ==, 1);
    qtest_quit(qts);
}

static int connect_socket(const char *path)
{
    int fd = -1;
    int i;

    for (i = 0; i < 50 && fd < 0; i++) {
        fd = qemu_socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            return -1;
        }
        struct sockaddr_un addr = { 0 };
        addr.sun_family = AF_UNIX;
        g_strlcpy(addr.sun_path, path, sizeof(addr.sun_path));
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            return fd;
        }
        close(fd);
        fd = -1;
        g_usleep(20 * 1000);
    }
    return -1;
}

static void send_line(int fd, const char *line)
{
    size_t len = strlen(line);
    g_assert_cmpint(write(fd, line, len), ==, (int)len);
}

static void read_line(int fd, char *buf, size_t buflen)
{
    size_t n = 0;

    while (n + 1 < buflen) {
        char c;
        ssize_t r = read(fd, &c, 1);
        g_assert_cmpint(r, ==, 1);
        buf[n++] = c;
        if (c == '\n') {
            break;
        }
    }
    buf[n] = 0;
}

static void test_socket_protocol(void)
{
    g_autofree char *path = g_strdup("/tmp/e200-fixture-sil.sock");
    g_autofree char *args = NULL;
    QTestState *qts;
    int fd;
    char buf[512];

    unlink(path);
    args = g_strdup_printf("-M e200-fixture,sil-path=%s", path);
    qts = qtest_init(args);
    fd = connect_socket(path);
    g_assert_cmpint(fd, >=, 0);

    send_line(fd,
              "{\"v\":1,\"session\":\"x\",\"seq\":1,\"time_ns\":0,\"op\":\"hello\"}\n");
    read_line(fd, buf, sizeof(buf));
    g_assert_nonnull(strstr(buf, "capabilities"));
    g_assert_nonnull(strstr(buf, "NET0"));

    send_line(fd,
              "{\"v\":1,\"session\":\"e200-fixture\",\"seq\":2,\"time_ns\":0,"
              "\"op\":\"drive_gpio\",\"pin\":\"NO_SUCH\",\"level\":1}\n");
    read_line(fd, buf, sizeof(buf));
    g_assert_nonnull(strstr(buf, "\"code\":\"pin\""));

    send_line(fd,
              "{\"v\":1,\"session\":\"e200-fixture\",\"seq\":3,\"time_ns\":0,"
              "\"op\":\"advance_time\",\"delta_ns\":1000}\n");
    read_line(fd, buf, sizeof(buf));
    g_assert_nonnull(strstr(buf, "advance_time"));

    send_line(fd,
              "{\"v\":1,\"session\":\"e200-fixture\",\"seq\":4,\"time_ns\":0,"
              "\"op\":\"observe\"}\n");
    read_line(fd, buf, sizeof(buf));
    g_assert_nonnull(strstr(buf, "\"code\":\"late\""));

    close(fd);
    qtest_quit(qts);
    unlink(path);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/e200-fixture/all-cores", test_all_cores_listed);
    qtest_add_func("/e200-fixture/reject-cpu", test_rejects_e200_cpu);
    qtest_add_func("/e200-fixture/mmio", test_mmio_level);
    qtest_add_func("/e200-fixture/socket", test_socket_protocol);
    return g_test_run();
}
