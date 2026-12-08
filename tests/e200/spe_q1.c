/*
 * SPE 1.1 / EFPU scalar smoke test (plans/qemu-mpc5xxx-spc5.md Phase 1).
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * Runs as Book E on e200z446n3 / e200z760n3 / e200z4204n3. efsadd uses
 * GPRs as 32-bit IEEE754 singles (SPEPEM / e200z4RM ch. 6). Host SIMD
 * fast paths are not enabled here; this is the reference path.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "lib.h"

static uint32_t efsadd(uint32_t a, uint32_t b)
{
    uint32_t r;

    __asm__ volatile("efsadd %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}

static uint32_t efsmul(uint32_t a, uint32_t b)
{
    uint32_t r;

    __asm__ volatile("efsmul %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}

static void test_efs(void)
{
    /* 1.0f + 2.0f = 3.0f ; 2.0f * 4.0f = 8.0f */
    const uint32_t one = 0x3f800000u;
    const uint32_t two = 0x40000000u;
    const uint32_t four = 0x40800000u;
    const uint32_t three = 0x40400000u;
    const uint32_t eight = 0x41000000u;

    test_begin("efs");
    CHECK_EQ(efsadd(one, two), three);
    CHECK_EQ(efsmul(two, four), eight);
    test_end();
}

int main(void)
{
    test_efs();
    return failures;
}
