/*
 * Support library for bare-metal tests on the e200-test machine.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef E200_TEST_LIB_H
#define E200_TEST_LIB_H

#include <stdint.h>

/* SPR numbers (e200z4RM Table 2-15) */
#define SPR_DEC     22
#define SPR_SRR0    26
#define SPR_SRR1    27
#define SPR_DEAR    61
#define SPR_ESR     62
#define SPR_PVR     287
#define SPR_TSR     336
#define SPR_TCR     340
#define SPR_L1CSR1  1011
#define SPR_MMUCFG  1015
#define SPR_TLB1CFG 689

/* ESR bits (e200z4RM Table 2-6, 32-bit numbering) */
#define ESR_PIL     0x08000000u
#define ESR_PPR     0x04000000u
#define ESR_PTR     0x02000000u
#define ESR_ST      0x00800000u

/* MSR, TCR and TSR bits (e200z4RM Tables 2-1, 2-8, 2-9) */
#define MSR_PR      0x00004000u
#define TCR_DIE     0x04000000u
#define TSR_DIS     0x08000000u

/* IVOR numbers */
#define IVOR_ALIGN      5
#define IVOR_PROGRAM    6
#define IVOR_SYSCALL    8
#define IVOR_DEC        10
#define IVOR_DTLB       13

#define MFSPR(n) ({ uint32_t v_; \
    __asm__ volatile("mfspr %0, %1" : "=r"(v_) : "i"(n)); v_; })
#define MTSPR(n, v) \
    __asm__ volatile("mtspr %0, %1" : : "i"(n), "r"((uint32_t)(v)))

/* The last interrupt taken, recorded by e200_exception() */
struct exc_record {
    uint32_t ivor;
    uint32_t srr0;
    uint32_t srr1;
    uint32_t esr;
    uint32_t dear;
    uint32_t count;
};

extern volatile struct exc_record last_exc;
/* Every interrupt since exc_reset(), oldest first (up to EXC_LOG_SIZE) */
#define EXC_LOG_SIZE 8
extern volatile struct exc_record exc_log[EXC_LOG_SIZE];
extern volatile uint32_t exc_log_n;
extern volatile uint32_t dec_count;
extern volatile uint32_t user_resume_pc;
extern volatile uint32_t user_saved_msr;

void exc_reset(void);
void putc_uart(char c);
void puts_uart(const char *s);
void puthex(uint32_t v);

extern int failures;

#define CHECK(cond) check_one((cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(a, b) check_eq((uint32_t)(a), (uint32_t)(b), #a, #b, \
                                __LINE__)

void check_one(int ok, const char *what, const char *file, int line);
void check_eq(uint32_t a, uint32_t b, const char *sa, const char *sb,
              int line);
void test_begin(const char *name);
void test_end(void);

#endif
