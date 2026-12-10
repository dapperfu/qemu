/*
 * Raw VLE encodings from VLEPEM Rev. 0, executed on e200z0.
 * The expected byte is computed from the manual, not from LLVM.
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include <sys/wait.h>

static void run_encoding(const uint8_t *code, size_t len, int expect)
{
    g_autofree char *bin = g_strdup(qtest_qemu_binary(NULL));
    g_autofree char *path = NULL;
    g_autofree char *cmd = NULL;
    int fd;
    int status = -1;

    fd = g_file_open_tmp("e200-vle-XXXXXX", &path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, code, len), ==, (gssize)len);
    close(fd);
    cmd = g_strdup_printf("%s -M e200-cpu -cpu e200z0 -display none "
                          "-device loader,file=%s,addr=0",
                          bin, path);
    g_assert_true(g_spawn_command_line_sync(cmd, NULL, NULL, &status, NULL));
    unlink(path);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), ==, expect);
}

static void finish(uint8_t *buf, size_t n, int expect)
{
    buf[n++] = 0x70;
    buf[n++] = 0x80;
    buf[n++] = 0xe0;
    buf[n++] = 0x01;
    buf[n++] = 0x90;
    buf[n++] = 0x34;
    run_encoding(buf, n, expect);
}

static void test_se_li(void)
{
    uint8_t code[16] = { 0x48, 0x53 };

    finish(code, 2, 5);
}

static void test_se_addi(void)
{
    uint8_t code[16] = { 0x48, 0x13, 0x20, 0x03 };

    finish(code, 4, 2);
}

static void test_se_add(void)
{
    uint8_t code[16] = { 0x48, 0x33, 0x48, 0x44, 0x04, 0x43 };

    finish(code, 6, 7);
}

static void test_se_bc(void)
{
    uint8_t code[16] = { 0x48, 0x13, 0x2a, 0x13, 0xe6, 0x02, 0x48, 0x93 };

    finish(code, 8, 1);
}

static void test_se_sub(void)
{
    uint8_t code[16] = { 0x48, 0x53, 0x48, 0x24, 0x06, 0x43 };

    finish(code, 6, 3);
}

static void test_se_bgeni(void)
{
    uint8_t code[16] = { 0x63, 0xf3 };

    finish(code, 2, 1);
}

static void test_e_addi(void)
{
    uint8_t code[16] = { 0x18, 0x60, 0x80, 0x01 };

    finish(code, 4, 1);
}

static void test_e_rlwinm(void)
{
    uint8_t code[16] = { 0x48, 0x13, 0x74, 0x63, 0x26, 0xff };

    finish(code, 6, 16);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/e200/vle/se_li", test_se_li);
    qtest_add_func("/e200/vle/se_addi", test_se_addi);
    qtest_add_func("/e200/vle/se_add", test_se_add);
    qtest_add_func("/e200/vle/se_bc", test_se_bc);
    qtest_add_func("/e200/vle/se_sub", test_se_sub);
    qtest_add_func("/e200/vle/se_bgeni", test_se_bgeni);
    qtest_add_func("/e200/vle/e_addi", test_e_addi);
    qtest_add_func("/e200/vle/e_rlwinm", test_e_rlwinm);
    return g_test_run();
}
