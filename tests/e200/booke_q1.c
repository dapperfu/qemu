/*
 * Q1 exit test: Book E (fixed-length) code on the e200 MMU cores.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * Covers ALU and XER/CR results, loads and stores, isel, lmw/stmw, sc,
 * program and alignment interrupts, the decrementer interrupt, a 2 KB
 * TLB1 page, and the model's ID and configuration registers.
 *
 * Expected values come from the instruction definitions (Power ISA Book
 * I, e200z4RM ch. 3 and 5), worked out independently of QEMU. Inputs are
 * volatile so the compiler cannot fold the operations away.
 *
 * Output: one "ok - name" or "not ok - name" line per test on serial0.
 * main() returns the number of failed tests, which becomes QEMU's exit
 * status through the e200-test control device.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "lib.h"

extern char fault_illegal_pc[], fault_trap_pc[], do_sc_pc[];
extern char fault_lmw_pc[], fault_stmw_pc[], fault_dcbz_pc[];
extern char user_priv_pc[];
void fault_illegal(void);
void fault_trap(void);
void do_sc(void);
void fault_lmw(void *p);
void fault_stmw(void *p);
void fault_dcbz(void *p);
void copy4_lmw(uint32_t *dst, const uint32_t *src);
void run_user_priv(void);

#define XER_SO 0x80000000u
#define XER_OV 0x40000000u
#define XER_CA 0x20000000u

static void clear_xer(void)
{
    __asm__ volatile("mtxer %0" : : "r"(0));
}

static void test_alu(void)
{
    volatile int32_t a = 0x12345678, b = -0x1000, c = 7;
    volatile int32_t m7 = -7, two = 2, m2 = -2, three = 3;
    volatile uint32_t ones = 0xffffffffu, big = 0x7fffffffu;
    volatile uint32_t p = 0xff00ff00u, q = 0x0ff00ff0u;
    volatile uint32_t h = 0x00010000u, sb = 0x80, sh = 0x8000;
    uint32_t r;

    test_begin("alu");
    CHECK_EQ(a + b, 0x12344678u);
    CHECK_EQ(a - c, 0x12345671u);
    CHECK_EQ((uint32_t)(a * c), 0x7f6e5d48u);
    CHECK_EQ(a / c, 0x0299c335u);
    CHECK_EQ((uint32_t)(m7 / two), 0xfffffffdu);
    CHECK_EQ(ones / 2u, 0x7fffffffu);

    __asm__("mulhwu %0, %1, %1" : "=r"(r) : "r"(ones));
    CHECK_EQ(r, 0xfffffffeu);
    __asm__("mulhw %0, %1, %2" : "=r"(r) : "r"(m2), "r"(three));
    CHECK_EQ(r, 0xffffffffu);
    __asm__("mulhw %0, %1, %1" : "=r"(r) : "r"(big));
    CHECK_EQ(r, 0x3fffffffu);

    __asm__("rotlwi %0, %1, 8" : "=r"(r) : "r"(a));
    CHECK_EQ(r, 0x34567812u);
    __asm__("rlwinm %0, %1, 4, 24, 31" : "=r"(r) : "r"(a));
    CHECK_EQ(r, 0x81u);
    __asm__("cntlzw %0, %1" : "=r"(r) : "r"(h));
    CHECK_EQ(r, 15u);
    __asm__("extsb %0, %1" : "=r"(r) : "r"(sb));
    CHECK_EQ(r, 0xffffff80u);
    __asm__("extsh %0, %1" : "=r"(r) : "r"(sh));
    CHECK_EQ(r, 0xffff8000u);

    __asm__("andc %0, %1, %2" : "=r"(r) : "r"(p), "r"(q));
    CHECK_EQ(r, 0xf000f000u);
    __asm__("orc %0, %1, %2" : "=r"(r) : "r"(p), "r"(q));
    CHECK_EQ(r, 0xff0fff0fu);
    __asm__("nand %0, %1, %2" : "=r"(r) : "r"(p), "r"(q));
    CHECK_EQ(r, 0xf0fff0ffu);
    __asm__("nor %0, %1, %2" : "=r"(r) : "r"(p), "r"(q));
    CHECK_EQ(r, 0x000f000fu);
    __asm__("eqv %0, %1, %2" : "=r"(r) : "r"(p), "r"(q));
    CHECK_EQ(r, 0x0f0f0f0fu);
    test_end();
}

static void test_xer_cr(void)
{
    volatile uint32_t f = 0xf0000000u, t = 0x30000000u, z = 0;
    volatile int32_t max = 0x7fffffff, one = 1, m15 = -15, m1 = -1;
    volatile uint32_t sh2 = 2;
    uint32_t r, r2, xer, cr;

    test_begin("xer-cr");
    /* Each sequence reads XER in the same asm block, so nothing between */
    __asm__ volatile("mtxer %4\n\t"
                     "addc %0, %2, %3\n\t"
                     "mfxer %1"
                     : "=&r"(r), "=&r"(xer)
                     : "r"(f), "r"(t), "r"(z));
    CHECK_EQ(r, 0x20000000u);
    CHECK_EQ(xer & XER_CA, XER_CA);
    __asm__ volatile("mtxer %2\n\t"
                     "addc %0, %1, %1\n\t"   /* 0xf0000000 * 2 sets CA */
                     "adde %0, %3, %3"
                     : "=&r"(r2) : "r"(f), "r"(z), "r"(z));
    CHECK_EQ(r2, 1u);

    __asm__ volatile("mtxer %5\n\t"
                     "addo. %0, %3, %4\n\t"
                     "mfcr %1\n\t"
                     "mfxer %2"
                     : "=&r"(r), "=&r"(cr), "=&r"(xer)
                     : "r"(max), "r"(one), "r"(z) : "cr0");
    CHECK_EQ(r, 0x80000000u);
    CHECK_EQ(xer & (XER_SO | XER_OV), XER_SO | XER_OV);
    /* CR0 = LT | SO: the result is negative and XER[SO] is set */
    CHECK_EQ(cr >> 28, 0x9u);

    __asm__ volatile("mtxer %4\n\t"
                     "sraw %0, %2, %3\n\t"
                     "mfxer %1"
                     : "=&r"(r), "=&r"(xer)
                     : "r"(m15), "r"(sh2), "r"(z));
    CHECK_EQ(r, 0xfffffffcu);
    CHECK_EQ(xer & XER_CA, XER_CA);

    __asm__ volatile("cmpw %1, %2\n\tmfcr %0"
                     : "=r"(cr) : "r"(m1), "r"(one) : "cr0");
    CHECK_EQ(cr >> 28, 0x8u);   /* LT */
    __asm__ volatile("cmplw %1, %2\n\tmfcr %0"
                     : "=r"(cr) : "r"(m1), "r"(one) : "cr0");
    CHECK_EQ(cr >> 28, 0x4u);   /* GT */
    clear_xer();
    test_end();
}

static uint8_t ldst_buf[16] __attribute__((aligned(16))) = {
    0x11, 0x22, 0x83, 0x44, 0x55, 0x66, 0x77, 0x88,
};

static void test_ldst(void)
{
    volatile uint8_t *p = ldst_buf;
    uint32_t r;
    uint8_t *up;

    test_begin("loads-stores");
    CHECK_EQ(p[2], 0x83u);
    CHECK_EQ(*(volatile uint16_t *)(p + 2), 0x8344u);
    CHECK_EQ((uint32_t)(int32_t)*(volatile int16_t *)(p + 2), 0xffff8344u);
    CHECK_EQ(*(volatile uint32_t *)p, 0x11228344u);
    /* e200z4 performs misaligned loads (e200z4RM 1.2.1.3) */
    CHECK_EQ(*(volatile uint32_t *)(p + 1), 0x22834455u);

    __asm__ volatile("lwbrx %0, 0, %1" : "=r"(r) : "r"(p) : "memory");
    CHECK_EQ(r, 0x44832211u);
    __asm__ volatile("lhbrx %0, 0, %1" : "=r"(r) : "r"(p + 2) : "memory");
    CHECK_EQ(r, 0x4483u);

    __asm__ volatile("stwbrx %0, 0, %1" : : "r"(0xa1b2c3d4u), "r"(p + 8)
                     : "memory");
    CHECK_EQ(*(volatile uint32_t *)(p + 8), 0xd4c3b2a1u);
    __asm__ volatile("sthbrx %0, 0, %1" : : "r"(0x1234u), "r"(p + 12)
                     : "memory");
    CHECK_EQ(*(volatile uint16_t *)(p + 12), 0x3412u);

    up = (uint8_t *)p;
    __asm__ volatile("lbzu %0, 1(%1)" : "=r"(r), "+b"(up) : : "memory");
    CHECK_EQ(r, 0x22u);
    CHECK_EQ((uint32_t)up, (uint32_t)(p + 1));
    __asm__ volatile("stbu %1, 1(%0)" : "+b"(up) : "r"(0x5a) : "memory");
    CHECK_EQ(p[2], 0x5au);
    CHECK_EQ((uint32_t)up, (uint32_t)(p + 2));
    p[2] = 0x83;
    test_end();
}

static uint32_t isel_gt(int32_t a, int32_t b, uint32_t x, uint32_t y)
{
    uint32_t r;

    __asm__("cmpw %1, %2\n\tiselgt %0, %3, %4"
            : "=r"(r) : "r"(a), "r"(b), "b"(x), "r"(y) : "cr0");
    return r;
}

static uint32_t isel_cr1_eq(int32_t a, int32_t b, uint32_t x, uint32_t y)
{
    uint32_t r;

    /* isel rD, rA, rB, 6: CR bit 6 is CR1[EQ] */
    __asm__("cmpw 1, %1, %2\n\tisel %0, %3, %4, 6"
            : "=r"(r) : "r"(a), "r"(b), "b"(x), "r"(y) : "cr1");
    return r;
}

static void test_isel(void)
{
    volatile int32_t a = 5, a2 = 5, b = -3;

    test_begin("isel");
    CHECK_EQ(isel_gt(a, b, 0x111, 0x222), 0x111u);
    CHECK_EQ(isel_gt(b, a, 0x111, 0x222), 0x222u);
    CHECK_EQ(isel_cr1_eq(a, a2, 0x333, 0x444), 0x333u);
    CHECK_EQ(isel_cr1_eq(a, b, 0x333, 0x444), 0x444u);
    test_end();
}

static void test_lmw_stmw(void)
{
    static const uint32_t src[4] = { 0xdeadbeef, 0x01234567, 0x89abcdef,
                                     0xcafef00d };
    uint32_t dst[4] = { 0 };

    test_begin("lmw-stmw");
    copy4_lmw(dst, src);
    CHECK_EQ(dst[0], 0xdeadbeefu);
    CHECK_EQ(dst[1], 0x01234567u);
    CHECK_EQ(dst[2], 0x89abcdefu);
    CHECK_EQ(dst[3], 0xcafef00du);
    test_end();
}

static void test_sc(void)
{
    test_begin("sc");
    exc_reset();
    do_sc();
    CHECK_EQ(last_exc.count, 1u);
    CHECK_EQ(last_exc.ivor, IVOR_SYSCALL);
    CHECK_EQ(last_exc.srr0, (uint32_t)do_sc_pc + 4);
    test_end();
}

static void test_program(void)
{
    test_begin("program-interrupt");
    exc_reset();
    fault_illegal();
    CHECK_EQ(last_exc.count, 1u);
    CHECK_EQ(last_exc.ivor, IVOR_PROGRAM);
    CHECK_EQ(last_exc.srr0, (uint32_t)fault_illegal_pc);
    CHECK_EQ(last_exc.esr, ESR_PIL);

    exc_reset();
    fault_trap();
    CHECK_EQ(last_exc.ivor, IVOR_PROGRAM);
    CHECK_EQ(last_exc.srr0, (uint32_t)fault_trap_pc);
    CHECK_EQ(last_exc.esr, ESR_PTR);

    /* mfmsr in problem state, then sc back to supervisor */
    exc_reset();
    run_user_priv();
    CHECK_EQ(exc_log_n, 2u);
    CHECK_EQ(exc_log[0].ivor, IVOR_PROGRAM);
    CHECK_EQ(exc_log[0].srr0, (uint32_t)user_priv_pc);
    CHECK_EQ(exc_log[0].esr, ESR_PPR);
    CHECK_EQ(exc_log[0].srr1 & MSR_PR, MSR_PR);
    CHECK_EQ(exc_log[1].ivor, IVOR_SYSCALL);
    test_end();
}

static uint8_t align_buf[32] __attribute__((aligned(32)));

static void test_alignment(void)
{
    uint32_t r;

    test_begin("alignment-interrupt");
    /* lmw/stmw need a word-aligned operand (e200z4RM 5.7.6) */
    exc_reset();
    fault_lmw(align_buf + 2);
    CHECK_EQ(last_exc.count, 1u);
    CHECK_EQ(last_exc.ivor, IVOR_ALIGN);
    CHECK_EQ(last_exc.srr0, (uint32_t)fault_lmw_pc);
    CHECK_EQ(last_exc.dear, (uint32_t)(align_buf + 2));
    CHECK_EQ(last_exc.esr, 0u);

    exc_reset();
    fault_stmw(align_buf + 1);
    CHECK_EQ(last_exc.ivor, IVOR_ALIGN);
    CHECK_EQ(last_exc.srr0, (uint32_t)fault_stmw_pc);
    CHECK_EQ(last_exc.dear, (uint32_t)(align_buf + 1));
    CHECK_EQ(last_exc.esr, ESR_ST);

    /* Every dcbz raises alignment on e200z4 */
    exc_reset();
    fault_dcbz(align_buf + 8);
    CHECK_EQ(last_exc.ivor, IVOR_ALIGN);
    CHECK_EQ(last_exc.srr0, (uint32_t)fault_dcbz_pc);
    CHECK_EQ(last_exc.dear, (uint32_t)(align_buf + 8));
    CHECK_EQ(last_exc.esr, ESR_ST);

    /* lwarx needs a word-aligned operand */
    exc_reset();
    __asm__ volatile("lwarx %0, 0, %1" : "=r"(r) : "r"(align_buf + 2)
                     : "memory");
    CHECK_EQ(last_exc.ivor, IVOR_ALIGN);
    CHECK_EQ(last_exc.dear, (uint32_t)(align_buf + 2));
    CHECK_EQ(last_exc.esr, 0u);
    (void)r;
    test_end();
}

static void test_decrementer(void)
{
    volatile uint32_t i;

    test_begin("decrementer-interrupt");
    exc_reset();
    dec_count = 0;
    MTSPR(SPR_TSR, TSR_DIS);
    MTSPR(SPR_DEC, 2000);
    MTSPR(SPR_TCR, TCR_DIE);
    __asm__ volatile("wrteei 1");
    for (i = 0; i < 50000000 && !dec_count; i++) {
        /* wait */
    }
    __asm__ volatile("wrteei 0");
    MTSPR(SPR_TCR, 0);
    CHECK_EQ(dec_count, 1u);
    CHECK_EQ(last_exc.ivor, IVOR_DEC);
    CHECK_EQ(MFSPR(SPR_TSR) & TSR_DIS, 0u);
    test_end();
}

/*
 * A 2 KB page needs the odd power-of-2 sizes of TLB1CFG[P2PSA]. QEMU maps
 * pages smaller than its 4 KB softmmu page only when the page keeps its
 * offset within the 4 KB page, so EA and PA agree in bit 11 here.
 */
static uint32_t page2k[512] __attribute__((aligned(2048)));

static void test_tlb_2k_page(void)
{
    const uint32_t pa = (uint32_t)page2k;
    const uint32_t ea = 0x20000000 | (pa & 0x800);
    const uint32_t other_half = ea ^ 0x800;
    uint32_t r;

    test_begin("tlb1-2k-page");
    page2k[0] = 0x600df00d;
    page2k[511] = 0x0badcafe;
    /* MAS0: TLBSEL 1, ESEL 5. MAS1: V, TSIZE 1 (2 KB). MAS3: SR SW */
    MTSPR(624, 0x10050000);
    MTSPR(625, 0x80000000 | (1 << 7));
    MTSPR(626, ea);
    MTSPR(627, pa | 0x5);
    __asm__ volatile("isync\n\ttlbwe\n\tisync" : : : "memory");
    CHECK_EQ(*(volatile uint32_t *)ea, 0x600df00du);
    CHECK_EQ(*(volatile uint32_t *)(ea + 2044), 0x0badcafeu);
    *(volatile uint32_t *)(ea + 4) = 0x12345678;
    CHECK_EQ(page2k[1], 0x12345678u);

    /* The other 2 KB of the same 4 KB page is not mapped: data TLB error */
    exc_reset();
    r = *(volatile uint32_t *)other_half;
    CHECK_EQ(last_exc.count, 1u);
    CHECK_EQ(last_exc.ivor, IVOR_DTLB);
    CHECK_EQ(last_exc.dear, other_half);
    (void)r;
    /* Invalidate the entry again */
    MTSPR(624, 0x10050000);
    MTSPR(625, 0);
    __asm__ volatile("isync\n\ttlbwe\n\tisync" : : : "memory");
    test_end();
}

static void test_ids(void)
{
    uint32_t pvr = MFSPR(SPR_PVR);
    uint32_t tlb1cfg = MFSPR(SPR_TLB1CFG);
    uint32_t entries = pvr >> 16 == 0x8163 ? 64 : 16;

    test_begin("ids-and-config");
    /* 0x8155 z446n3, 0x8154 z4204n3 (placeholder), 0x8163 z760n3 */
    CHECK(pvr >> 16 == 0x8155 || pvr >> 16 == 0x8154 || pvr >> 16 == 0x8163);
    /* MMUCFG: RASIZE 32, NPIDS 1, PIDSIZE 7, NTLBS 1 (e200z4RM 10.4.1) */
    CHECK_EQ(MFSPR(SPR_MMUCFG), 0x004009c4u);
    /* TLB1CFG: ASSOC, MINSIZE 0, MAXSIZE 0xB, IPROT AVAIL P2PSA, NENTRY */
    CHECK_EQ(tlb1cfg, (entries << 24) | 0x000be000u | entries);
    /* L1CSR1: ICINV clears itself, ICE stays (e200z4RM Table 9-2) */
    MTSPR(SPR_L1CSR1, 0x3);
    CHECK_EQ(MFSPR(SPR_L1CSR1), 0x1u);
    MTSPR(SPR_L1CSR1, 0);
    test_end();
}

int main(void)
{
    puts_uart("e200 Book E tests, PVR ");
    puthex(MFSPR(SPR_PVR));
    puts_uart("\n");

    test_alu();
    test_xer_cr();
    test_ldst();
    test_isel();
    test_lmw_stmw();
    test_sc();
    test_program();
    test_alignment();
    test_decrementer();
    test_tlb_2k_page();
    test_ids();

    puts_uart(failures ? "FAILED\n" : "PASSED\n");
    return failures;
}
