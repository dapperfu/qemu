/*
 * qtest for the MPC5744P software watchdog timer (SWT_0)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, T4.
 *
 * Expected values come from MPC5744PRM Rev. 6 chapter 43 (register reset
 * values 43.3, unlock 43.4.3, service sequences and the keyed-service
 * example of 43.4.4.2, window mode 43.4.4.3, time-out 43.4.5) and 7.9.2
 * (IRCOSC, 16 MHz).
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define SWT_BASE    0xFC050000
#define SWT_CR      (SWT_BASE + 0x00)
#define SWT_IR      (SWT_BASE + 0x04)
#define SWT_TO      (SWT_BASE + 0x08)
#define SWT_WN      (SWT_BASE + 0x0C)
#define SWT_SR      (SWT_BASE + 0x10)
#define SWT_CO      (SWT_BASE + 0x14)
#define SWT_SK      (SWT_BASE + 0x18)

#define CR_RESET    0xFF00011B
#define CR_WEN      0x00000001
#define CR_SLK      0x00000010
#define CR_ITR      0x00000040
#define CR_WND      0x00000080
#define CR_RIA      0x00000100
#define CR_SMD_KEYED 0x00000200
/* What the DEVKIT startup writes to disable the watchdog */
#define CR_DISABLED 0xFF00010A

#define IRCOSC_HZ   16000000

static char *boot_image;

/*
 * A boot sector at 0x00FA0000: RCHW with BOOT_ID 0x5A and the start
 * address (MPC5744PRM 56.4.5.2), so the machine boots normally instead of
 * entering static mode, which stops the SWT.
 */
static void make_boot_image(void)
{
    static const uint8_t img[8] = {
        0x00, 0x5A, 0x00, 0x00,     /* RCHW, VLE clear */
        0x00, 0xFA, 0x00, 0x08,     /* start address */
    };
    GError *err = NULL;
    int fd = g_file_open_tmp("mpc5744p-boot-XXXXXX.bin", &boot_image, &err);

    g_assert_no_error(err);
    g_assert_cmpint(write(fd, img, sizeof(img)), ==, sizeof(img));
    close(fd);
}

static QTestState *swt_start(const char *action)
{
    return qtest_initf("-M devkit-mpc5744p -cpu e200z446n3 "
                       "-device loader,file=%s,addr=0x00FA0000,force-raw=on "
                       "-action watchdog=%s", boot_image, action);
}

static void swt_unlock(QTestState *qts)
{
    qtest_writel(qts, SWT_SR, 0xC520);
    qtest_writel(qts, SWT_SR, 0xD928);
}

/* No WATCHDOG event so far: events come before the reply to a command */
static void assert_no_watchdog_event(QTestState *qts)
{
    QDict *ev;

    qtest_qmp_assert_success(qts, "{'execute': 'query-status'}");
    ev = qtest_qmp_event_ref(qts, "WATCHDOG");
    g_assert_null(ev);
}

static void wait_watchdog_event(QTestState *qts)
{
    QDict *ev = qtest_qmp_eventwait_ref(qts, "WATCHDOG");

    qobject_unref(ev);
}

/* Advance the virtual clock by @ticks IRCOSC cycles (62.5 ns each) */
static void step_ticks(QTestState *qts, uint64_t ticks)
{
    qtest_clock_step(qts, (ticks * 1000000000ULL + IRCOSC_HZ - 1) /
                     IRCOSC_HZ);
}

static void test_reset_values(void)
{
    QTestState *qts = swt_start("none");

    g_assert_cmphex(qtest_readl(qts, SWT_CR), ==, CR_RESET);
    g_assert_cmphex(qtest_readl(qts, SWT_IR), ==, 0);
    g_assert_cmphex(qtest_readl(qts, SWT_TO), ==, 0x0003FDE0);
    g_assert_cmphex(qtest_readl(qts, SWT_WN), ==, 0);
    g_assert_cmphex(qtest_readl(qts, SWT_SR), ==, 0);
    /* Enabled: SWT_CO reads zero (43.3.6) */
    g_assert_cmphex(qtest_readl(qts, SWT_CO), ==, 0);
    g_assert_cmphex(qtest_readl(qts, SWT_SK), ==, 0);
    qtest_quit(qts);
}

/* Out of reset the SWT runs and resets the chip after 0x3FDE0 cycles */
static void test_reset_timeout(void)
{
    QTestState *qts = swt_start("none");

    step_ticks(qts, 0x3FDE0 - 0x100);
    assert_no_watchdog_event(qts);
    step_ticks(qts, 0x200);
    wait_watchdog_event(qts);
    qtest_quit(qts);
}

static void test_unlock_and_disable(void)
{
    QTestState *qts = swt_start("none");
    uint32_t co;

    /* A first key alone does not unlock */
    qtest_writel(qts, SWT_SR, 0xC520);
    g_assert_cmphex(qtest_readl(qts, SWT_CR), ==, CR_RESET);
    qtest_writel(qts, SWT_SR, 0xD928);
    g_assert_cmphex(qtest_readl(qts, SWT_CR), ==, CR_RESET & ~CR_SLK);

    qtest_writel(qts, SWT_CR, CR_DISABLED);
    g_assert_cmphex(qtest_readl(qts, SWT_CR), ==, CR_DISABLED);
    /* Disabled: SWT_CO shows the stopped counter */
    step_ticks(qts, 0x1000);
    co = qtest_readl(qts, SWT_CO);
    g_assert_cmphex(co, <=, 0x0003FDE0);
    g_assert_cmphex(co, >, 0);
    step_ticks(qts, 0x100000);
    g_assert_cmphex(qtest_readl(qts, SWT_CO), ==, co);
    assert_no_watchdog_event(qts);
    qtest_quit(qts);
}

/* Fixed service sequence reloads the counter (43.4.4.1) */
static void test_fixed_service(void)
{
    QTestState *qts = swt_start("none");
    uint32_t co;

    swt_unlock(qts);
    qtest_writel(qts, SWT_CR, CR_DISABLED);
    qtest_writel(qts, SWT_TO, 0x10000);
    qtest_writel(qts, SWT_CR, CR_DISABLED | CR_WEN);

    step_ticks(qts, 0xC000);
    qtest_writel(qts, SWT_SR, 0xA602);
    qtest_writel(qts, SWT_SR, 0xB480);
    step_ticks(qts, 0xC000);
    assert_no_watchdog_event(qts);

    /* 0xC000 cycles since the service: 0x4000 left, give or take one */
    qtest_writel(qts, SWT_CR, CR_DISABLED);
    co = qtest_readl(qts, SWT_CO);
    g_assert_cmphex(co, >=, 0x3FFF);
    g_assert_cmphex(co, <=, 0x4001);

    /* Without service it times out */
    qtest_writel(qts, SWT_CR, CR_DISABLED | CR_WEN);
    step_ticks(qts, 0x10100);
    wait_watchdog_event(qts);
    qtest_quit(qts);
}

/* SWT_TO below 0x100 counts as 0x100 (43.4.1.2) */
static void test_minimum_timeout(void)
{
    QTestState *qts = swt_start("none");

    swt_unlock(qts);
    qtest_writel(qts, SWT_CR, CR_DISABLED);
    qtest_writel(qts, SWT_TO, 1);
    qtest_writel(qts, SWT_CR, CR_DISABLED | CR_WEN);
    step_ticks(qts, 0xF0);
    assert_no_watchdog_event(qts);
    step_ticks(qts, 0x20);
    wait_watchdog_event(qts);
    qtest_quit(qts);
}

/* The keyed-service example of 43.4.4.2: SK 0x0100 -> 0x1103, 0x2136 */
static void test_keyed_service(void)
{
    QTestState *qts = swt_start("none");

    swt_unlock(qts);
    qtest_writel(qts, SWT_CR, CR_DISABLED);
    qtest_writel(qts, SWT_SK, 0x0100);
    qtest_writel(qts, SWT_CR, CR_DISABLED | CR_SMD_KEYED | CR_WEN);
    qtest_writel(qts, SWT_SR, 0x1103);
    g_assert_cmphex(qtest_readl(qts, SWT_SK), ==, 0x1103);
    qtest_writel(qts, SWT_SR, 0x2136);
    g_assert_cmphex(qtest_readl(qts, SWT_SK), ==, 0x2136);
    qtest_writel(qts, SWT_SR, 0x3499);
    qtest_writel(qts, SWT_SR, 0x7E2C);
    g_assert_cmphex(qtest_readl(qts, SWT_SK), ==, 0x7E2C);
    assert_no_watchdog_event(qts);

    /* A wrong key while enabled is an invalid access; RIA is set */
    qtest_writel(qts, SWT_SR, 0x1234);
    wait_watchdog_event(qts);
    qtest_quit(qts);
}

/* CR[ITR]: interrupt first, reset on the second consecutive time-out */
static void test_interrupt_then_reset(void)
{
    QTestState *qts = swt_start("none");

    qtest_irq_intercept_out_named(qts, "/machine/soc/swt_0", "sysbus-irq");
    swt_unlock(qts);
    qtest_writel(qts, SWT_CR, CR_DISABLED);
    qtest_writel(qts, SWT_TO, 0x1000);
    qtest_writel(qts, SWT_CR, CR_DISABLED | CR_ITR | CR_WEN);

    step_ticks(qts, 0x1010);
    g_assert_cmphex(qtest_readl(qts, SWT_IR), ==, 1);
    g_assert_true(qtest_get_irq(qts, 0));
    assert_no_watchdog_event(qts);

    /* TIF is write-1-to-clear */
    qtest_writel(qts, SWT_IR, 1);
    g_assert_cmphex(qtest_readl(qts, SWT_IR), ==, 0);
    g_assert_false(qtest_get_irq(qts, 0));

    /* A service in between starts over: the next time-out interrupts */
    qtest_writel(qts, SWT_SR, 0xA602);
    qtest_writel(qts, SWT_SR, 0xB480);
    step_ticks(qts, 0x1010);
    g_assert_cmphex(qtest_readl(qts, SWT_IR), ==, 1);
    assert_no_watchdog_event(qts);

    /* No service: the second consecutive time-out resets */
    step_ticks(qts, 0x1010);
    wait_watchdog_event(qts);
    qtest_quit(qts);
}

/* Window mode: service only while the counter is below SWT_WN */
static void test_window(void)
{
    QTestState *qts = swt_start("none");

    swt_unlock(qts);
    qtest_writel(qts, SWT_CR, CR_DISABLED);
    qtest_writel(qts, SWT_TO, 0x10000);
    qtest_writel(qts, SWT_WN, 0x4000);
    qtest_writel(qts, SWT_CR, CR_DISABLED | CR_WND | CR_WEN);

    /* Counter at 0x8000: window closed */
    step_ticks(qts, 0x8000);
    qtest_writel(qts, SWT_SR, 0xA602);
    wait_watchdog_event(qts);

    /* Counter below 0x4000: a service is accepted */
    step_ticks(qts, 0x5000);
    qtest_writel(qts, SWT_SR, 0xA602);
    qtest_writel(qts, SWT_SR, 0xB480);
    assert_no_watchdog_event(qts);
    qtest_quit(qts);
}

/* Invalid accesses with CR[RIA] and CR[WEN] set reset the chip */
static void test_invalid_access_resets(void)
{
    QTestState *qts = swt_start("reset");

    /* Writing SWT_CR while soft-locked */
    qtest_writel(qts, SWT_CR, CR_DISABLED);
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(qtest_readl(qts, SWT_CR), ==, CR_RESET);

    /* A byte access; the unlock is undone by the reset */
    swt_unlock(qts);
    g_assert_cmphex(qtest_readl(qts, SWT_CR), ==, CR_RESET & ~CR_SLK);
    qtest_writeb(qts, SWT_SK + 3, 0x55);
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmphex(qtest_readl(qts, SWT_CR), ==, CR_RESET);

    /* A write to the read-only SWT_CO */
    qtest_writel(qts, SWT_CO, 0);
    qtest_qmp_eventwait(qts, "RESET");
    qtest_quit(qts);
}

/* With RIA clear an invalid access is only a bus error */
static void test_invalid_access_no_ria(void)
{
    QTestState *qts = swt_start("none");

    swt_unlock(qts);
    qtest_writel(qts, SWT_CR, (CR_RESET & ~(CR_SLK | CR_RIA)));
    qtest_writel(qts, SWT_SR, 0x1234);
    qtest_writel(qts, SWT_CO, 0);
    assert_no_watchdog_event(qts);
    /* Locking again makes SWT_TO read-only */
    qtest_writel(qts, SWT_CR, (CR_RESET & ~CR_RIA));
    qtest_writel(qts, SWT_TO, 0x1234);
    g_assert_cmphex(qtest_readl(qts, SWT_TO), ==, 0x0003FDE0);
    assert_no_watchdog_event(qts);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    int ret;

    g_test_init(&argc, &argv, NULL);
    make_boot_image();

    qtest_add_func("/mpc5744p-swt/reset-values", test_reset_values);
    qtest_add_func("/mpc5744p-swt/reset-timeout", test_reset_timeout);
    qtest_add_func("/mpc5744p-swt/unlock-and-disable",
                   test_unlock_and_disable);
    qtest_add_func("/mpc5744p-swt/fixed-service", test_fixed_service);
    qtest_add_func("/mpc5744p-swt/minimum-timeout", test_minimum_timeout);
    qtest_add_func("/mpc5744p-swt/keyed-service", test_keyed_service);
    qtest_add_func("/mpc5744p-swt/interrupt-then-reset",
                   test_interrupt_then_reset);
    qtest_add_func("/mpc5744p-swt/window", test_window);
    qtest_add_func("/mpc5744p-swt/invalid-access-resets",
                   test_invalid_access_resets);
    qtest_add_func("/mpc5744p-swt/invalid-access-no-ria",
                   test_invalid_access_no_ria);

    ret = g_test_run();
    unlink(boot_image);
    g_free(boot_image);
    return ret;
}
