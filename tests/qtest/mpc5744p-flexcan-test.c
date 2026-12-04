/*
 * qtest for the MPC5744P FlexCAN (CAN_0, CAN_1)
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance; under docs/devel/code-provenance.rst it must
 * never be submitted to upstream QEMU. Plan: plans/qemu-mpc5744p.md, T4.
 *
 * Expected values come from MPC5744PRM Rev. 6 chapter 37 (modes, message
 * buffer codes, receive masks, flags). CAN_0 and CAN_1 share one can-bus.
 * The machine has no boot image: it stays in static mode with the core
 * halted, which these registers do not depend on.
 *
 * Copyright (c) 2026 the e200 fork authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define CAN0        0xFFEC0000
#define CAN1        0xFFEC4000
#define MCR         0x00
#define RXMGMASK    0x10
#define RX14MASK    0x14
#define IMASK1      0x28
#define IFLAG1      0x30
#define MB_CS(n)    (0x80 + 16 * (n))
#define MB_ID(n)    (0x84 + 16 * (n))
#define MB_D0(n)    (0x88 + 16 * (n))
#define MB_D1(n)    (0x8C + 16 * (n))
#define RXIMR(n)    (0x880 + 4 * (n))

#define MCR_RESET   0xD890000F
#define MCR_MDIS    0x80000000
#define MCR_FRZ     0x40000000
#define MCR_HALT    0x10000000
#define MCR_NOTRDY  0x08000000
#define MCR_SOFTRST 0x02000000
#define MCR_FRZACK  0x01000000
#define MCR_LPMACK  0x00100000
#define MCR_SRXDIS  0x00020000
#define MCR_IRMQ    0x00010000
#define MCR_RUN     0x0000003F      /* 64 buffers */

#define CODE(cs)    (((cs) >> 24) & 0xf)
#define DLC(cs)     (((cs) >> 16) & 0xf)
#define CS(code, dlc) (((code) << 24) | ((dlc) << 16))
#define CS_SRR      0x00400000
#define CS_IDE      0x00200000
#define RX_EMPTY    0x4
#define RX_FULL     0x2
#define RX_OVERRUN  0x6
#define TX_INACTIVE 0x8
#define TX_DATA     0xc
#define STD(id)     ((uint32_t)(id) << 18)

/* Interrupt output of the buffers 4-7 (after error, bus off, 0-3) */
#define IRQ_MB4_7   3

static QTestState *can_start(void)
{
    QTestState *qts = qtest_init("-object can-bus,id=bus "
                                 "-M devkit-mpc5744p,canbus0=bus,canbus1=bus");

    qtest_irq_intercept_out_named(qts, "/machine/soc/can_1", "sysbus-irq");
    return qts;
}

static uint32_t rd(QTestState *qts, uint32_t can, uint32_t reg)
{
    return qtest_readl(qts, can + reg);
}

static void wr(QTestState *qts, uint32_t can, uint32_t reg, uint32_t val)
{
    qtest_writel(qts, can + reg, val);
}

/* Send from buffer @mb of @can */
static void can_send(QTestState *qts, uint32_t can, int mb, uint32_t cs_flags,
                 uint32_t id, int dlc, uint32_t d0, uint32_t d1)
{
    wr(qts, can, MB_ID(mb), id);
    wr(qts, can, MB_D0(mb), d0);
    wr(qts, can, MB_D1(mb), d1);
    wr(qts, can, MB_CS(mb), CS(TX_DATA, dlc) | cs_flags);
}

static void test_modes(void)
{
    QTestState *qts = can_start();

    g_assert_cmphex(rd(qts, CAN0, MCR), ==, MCR_RESET);
    g_assert_cmphex(rd(qts, CAN0, RXMGMASK), ==, 0xFFFFFFFF);

    /* Enabled, with FRZ and HALT still set: freeze mode */
    wr(qts, CAN0, MCR, MCR_RESET & ~MCR_MDIS);
    g_assert_cmphex(rd(qts, CAN0, MCR) &
                    (MCR_MDIS | MCR_LPMACK | MCR_FRZACK | MCR_NOTRDY), ==,
                    MCR_FRZACK | MCR_NOTRDY);

    wr(qts, CAN0, MCR, MCR_RUN);
    g_assert_cmphex(rd(qts, CAN0, MCR), ==, MCR_RUN);

    wr(qts, CAN0, MCR, MCR_RUN | MCR_FRZ | MCR_HALT);
    g_assert_cmphex(rd(qts, CAN0, MCR), ==,
                    MCR_RUN | MCR_FRZ | MCR_HALT | MCR_FRZACK | MCR_NOTRDY);

    wr(qts, CAN0, MCR, MCR_RUN | MCR_MDIS);
    g_assert_cmphex(rd(qts, CAN0, MCR), ==,
                    MCR_RUN | MCR_MDIS | MCR_LPMACK | MCR_NOTRDY);

    /* Soft reset: MCR back to reset, the masks and buffers stay */
    wr(qts, CAN0, RXMGMASK, 0x12345678);
    wr(qts, CAN0, MB_ID(3), STD(0x55));
    wr(qts, CAN0, IMASK1, 0xFF);
    wr(qts, CAN0, MCR, MCR_SOFTRST);
    g_assert_cmphex(rd(qts, CAN0, MCR), ==, MCR_RESET);
    g_assert_cmphex(rd(qts, CAN0, IMASK1), ==, 0);
    g_assert_cmphex(rd(qts, CAN0, RXMGMASK), ==, 0x12345678);
    g_assert_cmphex(rd(qts, CAN0, MB_ID(3)), ==, STD(0x55));
    qtest_quit(qts);
}

static void test_transfer(void)
{
    QTestState *qts = can_start();
    uint32_t cs;

    wr(qts, CAN1, MB_ID(4), STD(0x123));
    wr(qts, CAN1, MB_CS(4), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MB_ID(5), STD(0x124));
    wr(qts, CAN1, MB_CS(5), CS(RX_EMPTY, 0));
    wr(qts, CAN1, IMASK1, 1 << 4);
    wr(qts, CAN1, MCR, MCR_RUN);
    wr(qts, CAN0, MCR, MCR_RUN);

    can_send(qts, CAN0, 0, 0, STD(0x123), 8, 0x11223344, 0x55667788);

    /* The sender: buffer inactive again, its flag set */
    g_assert_cmphex(CODE(rd(qts, CAN0, MB_CS(0))), ==, TX_INACTIVE);
    g_assert_cmphex(rd(qts, CAN0, IFLAG1), ==, 1 << 0);

    /* The receiver: only the buffer with this identifier */
    cs = rd(qts, CAN1, MB_CS(4));
    g_assert_cmphex(CODE(cs), ==, RX_FULL);
    g_assert_cmphex(DLC(cs), ==, 8);
    g_assert_cmphex(rd(qts, CAN1, MB_ID(4)), ==, STD(0x123));
    g_assert_cmphex(rd(qts, CAN1, MB_D0(4)), ==, 0x11223344);
    g_assert_cmphex(rd(qts, CAN1, MB_D1(4)), ==, 0x55667788);
    g_assert_cmphex(CODE(rd(qts, CAN1, MB_CS(5))), ==, RX_EMPTY);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 1 << 4);
    g_assert_true(qtest_get_irq(qts, IRQ_MB4_7));

    /* Data bytes are in bus order from the first byte of the word */
    g_assert_cmphex(qtest_readb(qts, CAN1 + MB_D0(4)), ==, 0x11);
    g_assert_cmphex(qtest_readb(qts, CAN1 + MB_D1(4) + 3), ==, 0x88);

    /* A second frame before the buffer is read: overrun */
    can_send(qts, CAN0, 0, 0, STD(0x123), 2, 0xAABB0000, 0);
    cs = rd(qts, CAN1, MB_CS(4));
    g_assert_cmphex(CODE(cs), ==, RX_OVERRUN);
    g_assert_cmphex(DLC(cs), ==, 2);
    g_assert_cmphex(rd(qts, CAN1, MB_D0(4)), ==, 0xAABB0000);

    /* An identifier no buffer has is dropped */
    wr(qts, CAN1, IFLAG1, 1 << 4);
    can_send(qts, CAN0, 0, 0, STD(0x321), 1, 0, 0);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 0);
    qtest_quit(qts);
}

static void test_flags(void)
{
    QTestState *qts = can_start();

    wr(qts, CAN1, MB_ID(4), STD(0x10));
    wr(qts, CAN1, MB_CS(4), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MB_ID(9), STD(0x11));
    wr(qts, CAN1, MB_CS(9), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MCR, MCR_RUN);
    wr(qts, CAN0, MCR, MCR_RUN);

    can_send(qts, CAN0, 0, 0, STD(0x10), 0, 0, 0);
    can_send(qts, CAN0, 0, 0, STD(0x11), 0, 0, 0);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, (1 << 4) | (1 << 9));

    /* Masked: no interrupt until IMASK1 has the bit */
    g_assert_false(qtest_get_irq(qts, IRQ_MB4_7));
    wr(qts, CAN1, IMASK1, 1 << 4);
    g_assert_true(qtest_get_irq(qts, IRQ_MB4_7));

    /* Writing 0 clears nothing; a byte write clears in its byte only */
    wr(qts, CAN1, IFLAG1, 0);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, (1 << 4) | (1 << 9));
    qtest_writeb(qts, CAN1 + IFLAG1 + 3, 1 << 4);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 1 << 9);
    g_assert_false(qtest_get_irq(qts, IRQ_MB4_7));
    qtest_quit(qts);
}

static void test_masks(void)
{
    QTestState *qts = can_start();

    /* The global mask leaves the low four identifier bits out */
    wr(qts, CAN1, RXMGMASK, STD(0x7F0));
    wr(qts, CAN1, MB_ID(4), STD(0x200));
    wr(qts, CAN1, MB_CS(4), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MCR, MCR_RUN);
    wr(qts, CAN0, MCR, MCR_RUN);

    can_send(qts, CAN0, 0, 0, STD(0x210), 0, 0, 0);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 0);
    can_send(qts, CAN0, 0, 0, STD(0x20A), 0, 0, 0);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 1 << 4);
    /* The buffer shows the identifier that came */
    g_assert_cmphex(rd(qts, CAN1, MB_ID(4)), ==, STD(0x20A));

    /* Buffer 14 has a mask of its own */
    wr(qts, CAN1, MCR, MCR_RUN | MCR_FRZ | MCR_HALT);
    wr(qts, CAN1, IFLAG1, 0xFFFFFFFF);
    wr(qts, CAN1, MB_CS(4), 0);
    wr(qts, CAN1, RX14MASK, 0);
    wr(qts, CAN1, MB_ID(14), STD(0x001));
    wr(qts, CAN1, MB_CS(14), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MCR, MCR_RUN);
    can_send(qts, CAN0, 0, 0, STD(0x555), 0, 0, 0);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 1 << 14);

    /* MCR[IRMQ]: one mask per buffer */
    wr(qts, CAN1, MCR, MCR_RUN | MCR_FRZ | MCR_HALT);
    wr(qts, CAN1, IFLAG1, 0xFFFFFFFF);
    wr(qts, CAN1, MB_CS(14), 0);
    wr(qts, CAN1, RXIMR(6), STD(0x700));
    wr(qts, CAN1, MB_ID(6), STD(0x300));
    wr(qts, CAN1, MB_CS(6), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MCR, MCR_RUN | MCR_IRMQ);
    can_send(qts, CAN0, 0, 0, STD(0x3FF), 0, 0, 0);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 1 << 6);
    qtest_quit(qts);
}

static void test_extended_id(void)
{
    QTestState *qts = can_start();
    uint32_t cs;

    wr(qts, CAN1, MB_ID(4), 0x1ABCDEF0);
    wr(qts, CAN1, MB_CS(4), CS(RX_EMPTY, 0) | CS_IDE);
    /* Same 29 bits as a standard buffer would hold: must not match */
    wr(qts, CAN1, MB_ID(5), 0x1ABCDEF0);
    wr(qts, CAN1, MB_CS(5), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MCR, MCR_RUN);
    wr(qts, CAN0, MCR, MCR_RUN);

    can_send(qts, CAN0, 0, CS_IDE | CS_SRR, 0x1ABCDEF0, 3, 0x01020300, 0);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 1 << 4);
    cs = rd(qts, CAN1, MB_CS(4));
    g_assert_cmphex(CODE(cs), ==, RX_FULL);
    g_assert_cmphex(cs & (CS_IDE | CS_SRR), ==, CS_IDE | CS_SRR);
    g_assert_cmphex(DLC(cs), ==, 3);
    g_assert_cmphex(rd(qts, CAN1, MB_ID(4)), ==, 0x1ABCDEF0);
    g_assert_cmphex(rd(qts, CAN1, MB_D0(4)), ==, 0x01020300);
    qtest_quit(qts);
}

static void test_send_after_freeze(void)
{
    QTestState *qts = can_start();

    wr(qts, CAN1, MB_ID(4), STD(0x40));
    wr(qts, CAN1, MB_CS(4), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MCR, MCR_RUN);

    /* CAN_0 is in freeze mode: the frame waits */
    wr(qts, CAN0, MCR, MCR_RUN | MCR_FRZ | MCR_HALT);
    can_send(qts, CAN0, 2, 0, STD(0x40), 1, 0x99000000, 0);
    g_assert_cmphex(CODE(rd(qts, CAN0, MB_CS(2))), ==, TX_DATA);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 0);

    wr(qts, CAN0, MCR, MCR_RUN);
    g_assert_cmphex(CODE(rd(qts, CAN0, MB_CS(2))), ==, TX_INACTIVE);
    g_assert_cmphex(rd(qts, CAN0, IFLAG1), ==, 1 << 2);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 1 << 4);

    /* A receiver in freeze mode takes nothing */
    wr(qts, CAN1, IFLAG1, 1 << 4);
    wr(qts, CAN1, MB_CS(4), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MCR, MCR_RUN | MCR_FRZ | MCR_HALT);
    can_send(qts, CAN0, 2, 0, STD(0x40), 1, 0, 0);
    g_assert_cmphex(rd(qts, CAN1, IFLAG1), ==, 0);
    qtest_quit(qts);
}

static void test_self_reception(void)
{
    QTestState *qts = can_start();

    wr(qts, CAN0, MB_ID(8), STD(0x77));
    wr(qts, CAN0, MB_CS(8), CS(RX_EMPTY, 0));
    wr(qts, CAN0, MCR, MCR_RUN);
    can_send(qts, CAN0, 0, 0, STD(0x77), 1, 0x42000000, 0);
    g_assert_cmphex(rd(qts, CAN0, IFLAG1), ==, (1 << 0) | (1 << 8));
    g_assert_cmphex(rd(qts, CAN0, MB_D0(8)), ==, 0x42000000);

    wr(qts, CAN0, IFLAG1, 0xFFFFFFFF);
    wr(qts, CAN0, MB_CS(8), CS(RX_EMPTY, 0));
    wr(qts, CAN0, MCR, MCR_RUN | MCR_FRZ | MCR_HALT);
    wr(qts, CAN0, MCR, MCR_RUN | MCR_SRXDIS);
    can_send(qts, CAN0, 0, 0, STD(0x77), 1, 0, 0);
    g_assert_cmphex(rd(qts, CAN0, IFLAG1), ==, 1 << 0);
    qtest_quit(qts);
}

/* Firmware fills the data field byte by byte */
static void test_byte_writes(void)
{
    QTestState *qts = can_start();
    int i;

    wr(qts, CAN1, MB_ID(4), STD(0x100));
    wr(qts, CAN1, MB_CS(4), CS(RX_EMPTY, 0));
    wr(qts, CAN1, MCR, MCR_RUN);
    wr(qts, CAN0, MCR, MCR_RUN);

    wr(qts, CAN0, MB_ID(1), STD(0x100));
    for (i = 0; i < 8; i++) {
        qtest_writeb(qts, CAN0 + MB_D0(1) + i, 0xA0 + i);
    }
    wr(qts, CAN0, MB_CS(1), CS(TX_DATA, 8));
    g_assert_cmphex(rd(qts, CAN1, MB_D0(4)), ==, 0xA0A1A2A3);
    g_assert_cmphex(rd(qts, CAN1, MB_D1(4)), ==, 0xA4A5A6A7);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/mpc5744p-flexcan/modes", test_modes);
    qtest_add_func("/mpc5744p-flexcan/transfer", test_transfer);
    qtest_add_func("/mpc5744p-flexcan/flags", test_flags);
    qtest_add_func("/mpc5744p-flexcan/masks", test_masks);
    qtest_add_func("/mpc5744p-flexcan/extended-id", test_extended_id);
    qtest_add_func("/mpc5744p-flexcan/send-after-freeze",
                   test_send_after_freeze);
    qtest_add_func("/mpc5744p-flexcan/self-reception", test_self_reception);
    qtest_add_func("/mpc5744p-flexcan/byte-writes", test_byte_writes);
    return g_test_run();
}
