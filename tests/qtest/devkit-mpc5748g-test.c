/*
 * qtest for the MPC5748G SoC and the DEVKIT-MPC5748G board
 *
 * e200 fork only; not an upstream QEMU file and never to be submitted
 * there (docs/devel/code-provenance.rst).
 *
 * - the machine boots and its netlist hash is that of
 *   plans/devkit-mpc5748g-nets.tsv (first 16 hex digits of its SHA-256);
 * - the BAF boot header (MPC5748GRM 57.1.3, Tables 57-3 to 57-5) starts
 *   the cores it enables, and no other;
 * - a core starts only when MC_ME releases it: MC_ME_CCTLn, CADDRn and
 *   the MCTL key sequence (38.4.1), with MC_ME_CS (38.3.89);
 * - the INTC routes a software interrupt to the processor its PSR
 *   selects (23.6.12, 23.6.13), and SEMA42 locks and resets a gate
 *   (19.2);
 * - a SIUL2 pad resolves through a board net: the button SW1_PA3 (part
 *   SW4) reads high on PA3 while pressed and USR_LED1 (DS9) on PJ4 is
 *   lit while the pad drives low (sheet 14).
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"

#define SIUL2       0xFFFC0000
#define MIDR1       (SIUL2 + 0x04)
#define MIDR2       (SIUL2 + 0x08)
#define MSCR(n)     (SIUL2 + 0x240 + 4 * (n))
#define GPDO(n)     (SIUL2 + 0x1300 + (n))
#define GPDI(n)     (SIUL2 + 0x1500 + (n))
#define MSCR_OBE    0x02000000
#define MSCR_IBE    0x00080000

#define MC_ME       0xFFFB8000
#define ME_GS       (MC_ME + 0x000)
#define ME_MCTL     (MC_ME + 0x004)
#define ME_IS       (MC_ME + 0x00C)
#define ME_IMTS     (MC_ME + 0x014)
#define ME_CS       (MC_ME + 0x1C0)
#define ME_CCTL(n)  (MC_ME + 0x1C4 + 2 * (n))     /* n = 1..3 */
#define ME_CADDR(n) (MC_ME + 0x1E0 + 4 * (n))     /* n = 1..3 */
#define MODE_DRUN   0x3
#define MODE_RUN0   0x4
#define CCTL_DRUN   0x0008
#define CCTL_RUN0   0x0010
#define CADDR_RMC   0x00000001

#define INTC        0xFC040000
#define INTC_CPR(n)     (INTC + 0x10 + 4 * (n))
#define INTC_IACKR(n)   (INTC + 0x20 + 4 * (n))
#define INTC_EOIR(n)    (INTC + 0x30 + 4 * (n))
#define INTC_SSCIR(n)   (INTC + 0x40 + (n))
#define INTC_PSR(n)     (INTC + 0x60 + 2 * (n))

#define SEMA42      0xFC03C000
#define RSTGT       (SEMA42 + 0x40)

#define PA3         3
#define PJ4         148

/* A boot header at 0x00FA0000, the ninth location of Table 57-3 */
#define BH          0x00FA0000

static uint32_t soc_u32(QTestState *qts, const char *prop)
{
    QDict *rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                           "{ 'path': '/machine/soc', 'property': %s } }",
                           prop);
    uint32_t val = qdict_get_int(rsp, "return");

    qobject_unref(rsp);
    return val;
}

static bool core_running(QTestState *qts, int core)
{
    g_autofree char *prop = g_strdup_printf("core%d-running", core);

    return qtest_qom_get_bool(qts, "/machine/soc", prop);
}

static uint32_t core_start(QTestState *qts, int core)
{
    g_autofree char *prop = g_strdup_printf("core%d-start", core);

    return soc_u32(qts, prop);
}

static uint32_t core_starts(QTestState *qts, int core)
{
    g_autofree char *prop = g_strdup_printf("core%d-starts", core);

    return soc_u32(qts, prop);
}

static void mode_change(QTestState *qts, uint32_t mode)
{
    qtest_writel(qts, ME_MCTL, (mode << 28) | 0x5AF0);
    qtest_writel(qts, ME_MCTL, (mode << 28) | 0xA50F);
}

static void test_netlist_hash(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5748g");
    g_autofree char *tsv = NULL;
    g_autofree char *sha = NULL;
    g_autofree char *hash = NULL;
    QDict *rsp;
    gsize len;

    g_assert_true(g_file_get_contents(DEVKIT_MPC5748G_NETS_TSV, &tsv, &len,
                                      NULL));
    sha = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (guchar *)tsv, len);
    rsp = qtest_qmp(qts, "{ 'execute': 'qom-get', 'arguments': "
                    "{ 'path': '/machine', 'property': 'netlist-hash' } }");
    hash = g_strdup(qdict_get_str(rsp, "return"));
    qobject_unref(rsp);
    g_assert_cmpstr(hash, ==, (sha[16] = 0, sha));

    /* Table 15-2: MIDR2 0x42004700; MIDR1 part 0x5748, 176 LQFP */
    g_assert_cmphex(qtest_readl(qts, MIDR1) & 0xffff7c00, ==, 0x57484400);
    g_assert_cmphex(qtest_readl(qts, MIDR2), ==, 0x42004700);
    qtest_quit(qts);
}

static void test_no_header(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5748g");
    int i;

    /* Erased flash: no boot header, so no core runs */
    for (i = 0; i < 3; i++) {
        g_assert_false(core_running(qts, i));
        g_assert_cmpuint(core_starts(qts, i), ==, 0);
    }
    g_assert_cmphex(qtest_readl(qts, ME_CS), ==, 0);
    /* The BAF's DRUN request has completed (Table 57-8) */
    g_assert_cmphex(qtest_readl(qts, ME_GS), ==, 0x30130090);
    g_assert_cmphex(qtest_readl(qts, ME_IS), ==, 0x00000001);
    qtest_quit(qts);
}

static void test_boot_header(void)
{
    QTestState *qts;
    g_autofree char *img = NULL;
    uint8_t hdr[0x18];
    int fd;

    /* Table 57-4: CPU0 and CPU2 enabled (bits 30 and 31), CPU1 not */
    memset(hdr, 0, sizeof(hdr));
    stl_be_p(hdr + 0x00, 0x005A0003);
    stl_be_p(hdr + 0x04, 0x01000200);   /* CPU2 */
    stl_be_p(hdr + 0x10, 0x01000000);   /* CPU0 */
    stl_be_p(hdr + 0x14, 0x01000100);   /* CPU1 */
    fd = g_file_open_tmp("mpc5748g-bh-XXXXXX", &img, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(write(fd, hdr, sizeof(hdr)), ==, sizeof(hdr));
    close(fd);

    qts = qtest_initf("-M devkit-mpc5748g "
                      "-device loader,file=%s,addr=0x%x,force-raw=on",
                      img, BH);
    g_assert_true(core_running(qts, 0));
    g_assert_false(core_running(qts, 1));
    g_assert_true(core_running(qts, 2));
    g_assert_cmphex(core_start(qts, 0), ==, 0x01000000);
    g_assert_cmphex(core_start(qts, 2), ==, 0x01000200);
    g_assert_cmpuint(core_starts(qts, 1), ==, 0);
    /* S_CORE1 (Z4a) and S_CORE3 (Z2) */
    g_assert_cmphex(qtest_readl(qts, ME_CS), ==, 0x0000000A);
    /* The BAF sets RMC; it clears once the core has started (38.3.93) */
    g_assert_cmphex(qtest_readl(qts, ME_CADDR(1)), ==, 0x01000000);
    g_assert_cmphex(qtest_readw(qts, ME_CCTL(1)) & CCTL_DRUN, ==,
                    CCTL_DRUN);
    g_assert_cmphex(qtest_readw(qts, ME_CCTL(2)) & CCTL_DRUN, ==, 0);

    qtest_quit(qts);
    unlink(img);
}

static void test_core_release(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5748g");

    g_assert_false(core_running(qts, 1));

    /* CCTL2 and CADDR2 alone start nothing: MC_ME waits for a mode change */
    qtest_writew(qts, ME_CCTL(2), CCTL_DRUN | CCTL_RUN0);
    qtest_writel(qts, ME_CADDR(2), 0x01000100);
    g_assert_false(core_running(qts, 1));

    /* The first key alone does nothing either */
    qtest_writel(qts, ME_MCTL, (MODE_RUN0 << 28) | 0x5AF0);
    g_assert_false(core_running(qts, 1));
    /* A wrong second key aborts the request */
    qtest_writel(qts, ME_MCTL, (MODE_RUN0 << 28) | 0x1234);
    qtest_writel(qts, ME_MCTL, (MODE_RUN0 << 28) | 0xA50F);
    g_assert_false(core_running(qts, 1));

    /* The key sequence: Z4b starts at CADDR2, Z4a (CCTL1 0x0018) runs */
    mode_change(qts, MODE_RUN0);
    g_assert_cmphex(qtest_readl(qts, ME_GS) >> 28, ==, MODE_RUN0);
    g_assert_true(core_running(qts, 1));
    g_assert_cmphex(core_start(qts, 1), ==, 0x01000100);
    g_assert_cmpuint(core_starts(qts, 1), ==, 1);
    g_assert_false(core_running(qts, 2));
    g_assert_cmphex(qtest_readl(qts, ME_CS), ==, 0x00000006);

    /* A running core without RMC is not restarted on the next change */
    mode_change(qts, MODE_RUN0);
    g_assert_cmpuint(core_starts(qts, 1), ==, 1);
    /* With RMC it is (38.1.3.3) */
    qtest_writel(qts, ME_CADDR(2), 0x01000180 | CADDR_RMC);
    mode_change(qts, MODE_RUN0);
    g_assert_cmpuint(core_starts(qts, 1), ==, 2);
    g_assert_cmphex(core_start(qts, 1), ==, 0x01000180);
    g_assert_cmphex(qtest_readl(qts, ME_CADDR(2)), ==, 0x01000180);
    mode_change(qts, MODE_RUN0);
    g_assert_cmpuint(core_starts(qts, 1), ==, 2);

    /*
     * DRUN without Z4b's DRUN bit stops it. Z4a stops too: without a boot
     * header nothing set its DRUN bit for the BAF's request.
     */
    qtest_writew(qts, ME_CCTL(2), CCTL_RUN0);
    mode_change(qts, MODE_DRUN);
    g_assert_false(core_running(qts, 0));
    g_assert_false(core_running(qts, 1));
    g_assert_cmphex(qtest_readl(qts, ME_CS), ==, 0x00000000);

    /* A non-existing mode is refused (38.4.6.2, S_NMA) */
    mode_change(qts, 0x9);
    g_assert_cmphex(qtest_readl(qts, ME_IMTS) & 0x2, ==, 0x2);
    g_assert_cmphex(qtest_readl(qts, ME_GS) >> 28, ==, MODE_DRUN);
    qtest_quit(qts);
}

static void test_intc_routing(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5748g");

    qtest_irq_intercept_out_named(qts, "/machine/soc/intc", "sysbus-irq");

    /* Software interrupt 3 to processor 1 at priority 5 */
    qtest_writeb(qts, INTC_PSR(3), 0x40);
    qtest_writeb(qts, INTC_PSR(3) + 1, 0x05);
    qtest_writel(qts, INTC_CPR(0), 0);
    qtest_writel(qts, INTC_CPR(1), 0);
    qtest_writel(qts, INTC_CPR(2), 0);
    qtest_writeb(qts, INTC_SSCIR(3), 0x02);
    g_assert_false(qtest_get_irq(qts, 0));
    g_assert_true(qtest_get_irq(qts, 1));
    g_assert_false(qtest_get_irq(qts, 2));

    /* Processor 0 has nothing; processor 1 acknowledges vector 3 */
    g_assert_cmphex(qtest_readl(qts, INTC_IACKR(1)), ==, 3 << 2);
    g_assert_cmpuint(qtest_readl(qts, INTC_CPR(1)), ==, 5);
    g_assert_false(qtest_get_irq(qts, 1));
    qtest_writeb(qts, INTC_SSCIR(3), 0x01);
    qtest_writel(qts, INTC_EOIR(1), 0);
    g_assert_cmpuint(qtest_readl(qts, INTC_CPR(1)), ==, 0);

    /* Rerouted to processors 0 and 2 */
    qtest_writeb(qts, INTC_PSR(3), 0xA0);
    qtest_writeb(qts, INTC_SSCIR(3), 0x02);
    g_assert_true(qtest_get_irq(qts, 0));
    g_assert_false(qtest_get_irq(qts, 1));
    g_assert_true(qtest_get_irq(qts, 2));
    qtest_quit(qts);
}

static void test_sema42(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5748g");

    /* qtest accesses act as processor 0, whose lock value is 1 */
    qtest_writeb(qts, SEMA42 + 5, 2);
    g_assert_cmpuint(qtest_readb(qts, SEMA42 + 5), ==, 0);
    qtest_writeb(qts, SEMA42 + 5, 1);
    g_assert_cmpuint(qtest_readb(qts, SEMA42 + 5), ==, 1);
    qtest_writeb(qts, SEMA42 + 6, 1);
    /* The reset sequence for all gates */
    qtest_writew(qts, RSTGT, 0xE200);
    qtest_writew(qts, RSTGT, 0x1D40);
    g_assert_cmpuint(qtest_readb(qts, SEMA42 + 5), ==, 0);
    g_assert_cmpuint(qtest_readb(qts, SEMA42 + 6), ==, 0);
    g_assert_cmphex(qtest_readw(qts, RSTGT) & 0xff, ==, 0x40);
    qtest_quit(qts);
}

static void test_board_nets(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5748g");

    /* SW1_PA3: 10 kohm to ground, PER_HVA while pressed */
    qtest_writel(qts, MSCR(PA3), MSCR_IBE);
    g_assert_cmpuint(qtest_readb(qts, GPDI(PA3)), ==, 0);
    qtest_qom_set_bool(qts, "/machine", "sw1", true);
    g_assert_cmpuint(qtest_readb(qts, GPDI(PA3)), ==, 1);
    qtest_qom_set_bool(qts, "/machine", "sw1", false);
    g_assert_cmpuint(qtest_readb(qts, GPDI(PA3)), ==, 0);

    /* USR_LED1 on PJ4: dark until the pad drives low */
    g_assert_false(qtest_qom_get_bool(qts, "/machine", "led1"));
    qtest_writeb(qts, GPDO(PJ4), 1);
    qtest_writel(qts, MSCR(PJ4), MSCR_OBE);
    g_assert_false(qtest_qom_get_bool(qts, "/machine", "led1"));
    qtest_writeb(qts, GPDO(PJ4), 0);
    g_assert_true(qtest_qom_get_bool(qts, "/machine", "led1"));
    g_assert_false(qtest_qom_get_bool(qts, "/machine", "led2"));
    qtest_quit(qts);
}

static void test_rev_b(void)
{
    QTestState *qts = qtest_init("-M devkit-mpc5748g,rev=B");

    qtest_qom_set_bool(qts, "/machine", "sw2", true);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("devkit-mpc5748g/netlist-hash", test_netlist_hash);
    qtest_add_func("devkit-mpc5748g/no-header", test_no_header);
    qtest_add_func("devkit-mpc5748g/boot-header", test_boot_header);
    qtest_add_func("devkit-mpc5748g/core-release", test_core_release);
    qtest_add_func("devkit-mpc5748g/intc-routing", test_intc_routing);
    qtest_add_func("devkit-mpc5748g/sema42", test_sema42);
    qtest_add_func("devkit-mpc5748g/board-nets", test_board_nets);
    qtest_add_func("devkit-mpc5748g/rev-b", test_rev_b);

    return g_test_run();
}
