/*
 * qtest for the MPC5744P boot sector search and the SSCM registers
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, T4.
 *
 * Expected values come from MPC5744PRM Rev. 6: boot locations of Table
 * 5-4, the RCHW of 56.4.5.2, SSCM registers of 56.3 (STATUS BMODE 011 for
 * single chip, PSA), MEMCONFIG from Addendum Rev. 2 2.4.11 (JPIN 0x345,
 * MREV 3), and static mode of 55.4.2.2.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define SSCM_BASE       0xFFFF8000
#define SSCM_STATUS     (SSCM_BASE + 0x00)
#define SSCM_MEMCONFIG  (SSCM_BASE + 0x02)
#define SSCM_ERROR      (SSCM_BASE + 0x06)
#define SSCM_DEBUGPORT  (SSCM_BASE + 0x08)
#define SSCM_UOPS       (SSCM_BASE + 0x20)
#define SSCM_PSA        (SSCM_BASE + 0x28)

#define STATUS_SC       0x0060      /* BMODE = 011 */
#define STATUS_VLE      0x0010
#define MEMCONFIG_VALUE 0xD167      /* JPIN 0x345, IVLD, MREV 3, DVLD */

#define SWT_CR          0xFC050000
#define BAM_BASE        0xFFFFC000

/* A file holding @len bytes, erased flash (0xFF) except @data at @off */
static char *make_image(size_t len, size_t off, const uint8_t *data,
                        size_t data_len)
{
    g_autofree uint8_t *buf = g_malloc(len);
    GError *err = NULL;
    char *path;
    int fd;

    memset(buf, 0xff, len);
    memcpy(buf + off, data, data_len);
    fd = g_file_open_tmp("mpc5744p-boot-XXXXXX.bin", &path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(write(fd, buf, len), ==, len);
    close(fd);
    return path;
}

/* RCHW halfword, a reserved halfword, then the start address */
static char *make_sector(uint16_t rchw, uint32_t start)
{
    uint8_t s[8] = {
        rchw >> 8, rchw, 0, 0, start >> 24, start >> 16, start >> 8, start,
    };

    return make_image(sizeof(s), 0, s, sizeof(s));
}

/* No boot sector: static mode, the BAM start address, SWT stopped */
static void test_static_mode(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p -cpu e200z446n3");

    g_assert_cmphex(qtest_readw(qts, SSCM_STATUS), ==, STATUS_SC);
    g_assert_cmphex(qtest_readw(qts, SSCM_MEMCONFIG), ==, MEMCONFIG_VALUE);
    g_assert_cmphex(qtest_readl(qts, SSCM_STATUS), ==,
                    (STATUS_SC << 16) | MEMCONFIG_VALUE);
    g_assert_cmphex(qtest_readb(qts, SSCM_MEMCONFIG), ==, 0xD1);
    g_assert_cmphex(qtest_readw(qts, SSCM_ERROR), ==, 0);
    g_assert_cmphex(qtest_readw(qts, SSCM_DEBUGPORT), ==, 0);
    g_assert_cmphex(qtest_readl(qts, SSCM_UOPS), ==, 0xFFFFFFFF);
    g_assert_cmphex(qtest_readl(qts, SSCM_PSA), ==, BAM_BASE);
    g_assert_cmphex(qtest_readl(qts, SWT_CR) & 1, ==, 0);

    /* Erased flash reads as all ones */
    g_assert_cmphex(qtest_readl(qts, 0x00FA0000), ==, 0xFFFFFFFF);
    qtest_quit(qts);
}

/*
 * The lowest boot location with BOOT_ID 0x5A wins; 0x5B at a lower one
 * is not bootable; the VLE flag goes to SSCM_STATUS[VLE].
 */
static void test_search_order(void)
{
    g_autofree char *bad = make_sector(0x005B, 0x00F98010);
    g_autofree char *vle = make_sector(0x015A, 0x00FB0010);
    g_autofree char *later = make_sector(0x005A, 0x01000010);
    QTestState *qts;

    qts = qtest_initf("-M devkit-mpc5744p -cpu e200z446n3 "
        "-device loader,file=%s,addr=0x00F98000,force-raw=on "
        "-device loader,file=%s,addr=0x00FB0000,force-raw=on "
        "-device loader,file=%s,addr=0x01000000,force-raw=on",
        bad, vle, later);
    g_assert_cmphex(qtest_readw(qts, SSCM_STATUS), ==,
                    STATUS_SC | STATUS_VLE);
    g_assert_cmphex(qtest_readl(qts, SSCM_PSA), ==, 0x00FB0010);
    /* A normal boot leaves SWT_0 running */
    g_assert_cmphex(qtest_readl(qts, SWT_CR), ==, 0xFF00011B);
    /* The code flash mirror shows the same bytes */
    g_assert_cmphex(qtest_readl(qts, 0x08FB0000), ==, 0x015A0000);
    qtest_quit(qts);
    unlink(bad);
    unlink(vle);
    unlink(later);
}

/* -drive if=pflash: offset 0 of the image is 0x00F98000 */
static void test_pflash_image(void)
{
    static const uint8_t sector[8] = {
        0x00, 0x5A, 0x00, 0x00, 0x00, 0xFA, 0x00, 0x08,
    };
    g_autofree char *img = make_image(0x8000 + sizeof(sector), 0x8000,
                                      sector, sizeof(sector));
    QTestState *qts;

    qts = qtest_initf("-M devkit-mpc5744p -cpu e200z446n3 "
                      "-drive if=pflash,format=raw,file=%s", img);
    g_assert_cmphex(qtest_readl(qts, 0x00FA0000), ==, 0x005A0000);
    g_assert_cmphex(qtest_readw(qts, SSCM_STATUS), ==, STATUS_SC);
    g_assert_cmphex(qtest_readl(qts, SSCM_PSA), ==, 0x00FA0008);
    qtest_quit(qts);
    unlink(img);
}

static void test_sscm_writes(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5744p -cpu e200z446n3");

    /* ERROR[PAE, RAE] and DEBUGPORT[DEBUG_MODE] are read/write */
    qtest_writew(qts, SSCM_ERROR, 0xFFFF);
    g_assert_cmphex(qtest_readw(qts, SSCM_ERROR), ==, 0x0003);
    qtest_writew(qts, SSCM_DEBUGPORT, 0xFFFF);
    g_assert_cmphex(qtest_readw(qts, SSCM_DEBUGPORT), ==, 0x0007);
    /* STATUS, MEMCONFIG and PSA are read-only */
    qtest_writel(qts, SSCM_STATUS, 0);
    g_assert_cmphex(qtest_readl(qts, SSCM_STATUS), ==,
                    (STATUS_SC << 16) | MEMCONFIG_VALUE);
    qtest_writel(qts, SSCM_PSA, 0);
    g_assert_cmphex(qtest_readl(qts, SSCM_PSA), ==, BAM_BASE);

    /* A system reset clears ERROR and DEBUGPORT */
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(qtest_readw(qts, SSCM_ERROR), ==, 0);
    g_assert_cmphex(qtest_readw(qts, SSCM_DEBUGPORT), ==, 0);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/mpc5744p-boot/static-mode", test_static_mode);
    qtest_add_func("/mpc5744p-boot/search-order", test_search_order);
    qtest_add_func("/mpc5744p-boot/pflash-image", test_pflash_image);
    qtest_add_func("/mpc5744p-boot/sscm-writes", test_sscm_writes);

    return g_test_run();
}
