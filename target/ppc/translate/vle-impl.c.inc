/*
 * PowerPC VLE (variable length encoding) instruction decoding
 *
 * e200 fork only (github.com/dapperfu/qemu, branch e200-vle-mpc5744p).
 * Written with AI assistance: not for upstream QEMU
 * (docs/devel/code-provenance.rst).
 *
 * References: VLEPEM (Variable-Length Encoding Programming Environments
 * Manual) chapter 3 and appendix A/B for the encodings and semantics,
 * e200z4RM 3.11-3.15 for the e_lmv and e_stmv instructions.
 *
 * A VLE instruction is 32 bits long when the top four bits of its first
 * halfword are 1, 3, 5 or 7, and 16 bits long otherwise. Primary opcodes 4
 * and 31 keep their Book E encodings and go to the Book E decoders.
 *
 * Status (plans/qemu-mpc5xxx-spc5.md Phase 1): ESR[VLEMI] is set in the
 * Book E exception path; per-page VLE uses MAS2[VLE] via the softmmu;
 * se_illegal / se_dnh / e_dnh are decoded below. Opcode 31 still falls
 * through to Book E for shared encodings (allow-list tightening remains).
 * Disassembler not done.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

/* 4-bit register fields: 0-7 are r0-r7, 8-15 are r24-r31 */
static inline int vle_rx(uint32_t f)
{
    return f < 8 ? f : f + 16;
}

/* Alternate register fields (se_mtar, se_mfar): r8-r23 */
static inline int vle_arx(uint32_t f)
{
    return f + 8;
}

/* SCI8 immediate (VLEPEM Table 3-2): UI8 in byte SCL, F in the other bytes */
static inline uint32_t vle_sci8(uint32_t insn)
{
    uint32_t f = (insn >> 10) & 1;
    uint32_t scl = (insn >> 8) & 3;
    uint32_t ui8 = insn & 0xff;
    uint32_t fill = f ? 0xffffffffu : 0;

    return (fill & ~(0xffu << (8 * scl))) | (ui8 << (8 * scl));
}

/* Mask with bits mb..me set, in PowerPC (bit 0 = MSB) numbering */
static inline uint32_t vle_mask(uint32_t mb, uint32_t me)
{
    uint32_t m = (0xffffffffu >> mb) & (0xffffffffu << (31 - me));

    if (mb > me) {
        m = (0xffffffffu >> mb) | (0xffffffffu << (31 - me));
    }
    return m;
}

static void vle_set_ca(DisasContext *ctx, TCGv ca)
{
    tcg_gen_mov_tl(cpu_ca, ca);
    if (is_isa300(ctx)) {
        tcg_gen_mov_tl(cpu_ca32, ca);
    }
}

/*
 * Branches. A branch target keeps address bit 30: instructions are
 * halfword aligned (VLEPEM 2.2.2.1).
 */
static void vle_branch(DisasContext *ctx, target_ulong target, bool lk)
{
    if (lk) {
        gen_setlr(ctx, ctx->base.pc_next);
    }
    gen_goto_tb(ctx, 0, target);
    ctx->base.is_jmp = DISAS_NORETURN;
}

static void vle_branch_reg(DisasContext *ctx, TCGv reg, bool lk)
{
    TCGv target = tcg_temp_new();

    tcg_gen_andi_tl(target, reg, ~(target_ulong)1);
    if (lk) {
        gen_setlr(ctx, ctx->base.pc_next);
    }
    tcg_gen_mov_tl(cpu_nip, target);
    gen_lookup_and_goto_ptr(ctx);
    ctx->base.is_jmp = DISAS_NORETURN;
}

/* Branch when CR bit bi (0..31) equals on_true */
static void vle_bcond_cr(DisasContext *ctx, bool on_true, int bi,
                         target_ulong target, bool lk)
{
    TCGLabel *l1 = gen_new_label();
    TCGv_i32 temp = tcg_temp_new_i32();

    if (lk) {
        gen_setlr(ctx, ctx->base.pc_next);
    }
    tcg_gen_andi_i32(temp, cpu_crf[bi >> 2], 0x08 >> (bi & 3));
    tcg_gen_brcondi_i32(on_true ? TCG_COND_EQ : TCG_COND_NE, temp, 0, l1);
    gen_goto_tb(ctx, 0, target);
    gen_set_label(l1);
    gen_goto_tb(ctx, 1, ctx->base.pc_next);
    ctx->base.is_jmp = DISAS_NORETURN;
}

/* Decrement CTR, branch when it is zero (on_zero) or not zero */
static void vle_bcond_ctr(DisasContext *ctx, bool on_zero,
                          target_ulong target, bool lk)
{
    TCGLabel *l1 = gen_new_label();

    if (lk) {
        gen_setlr(ctx, ctx->base.pc_next);
    }
    tcg_gen_subi_tl(cpu_ctr, cpu_ctr, 1);
    tcg_gen_brcondi_tl(on_zero ? TCG_COND_NE : TCG_COND_EQ, cpu_ctr, 0, l1);
    gen_goto_tb(ctx, 0, target);
    gen_set_label(l1);
    gen_goto_tb(ctx, 1, ctx->base.pc_next);
    ctx->base.is_jmp = DISAS_NORETURN;
}

/* Compare the low halfwords of a and b, signed or unsigned */
static void vle_cmph(TCGv a, TCGv b, bool s, int crf)
{
    TCGv t0 = tcg_temp_new();
    TCGv t1 = tcg_temp_new();

    if (s) {
        tcg_gen_ext16s_tl(t0, a);
        tcg_gen_ext16s_tl(t1, b);
    } else {
        tcg_gen_ext16u_tl(t0, a);
        tcg_gen_ext16u_tl(t1, b);
    }
    gen_op_cmp(t0, t1, s, crf);
}

/* Shifts by a register: the amount is the low 6 bits, 32..63 shift all out */
static void vle_shift_reg(DisasContext *ctx, TCGv ret, TCGv src, TCGv amt,
                          int kind)
{
    TCGv sh = tcg_temp_new();
    TCGv big = tcg_temp_new();
    TCGv res = tcg_temp_new();
    TCGv zero = tcg_constant_tl(0);

    tcg_gen_andi_tl(sh, amt, 0x1f);
    tcg_gen_andi_tl(big, amt, 0x20);

    switch (kind) {
    case 0: /* srw */
        tcg_gen_shr_tl(res, src, sh);
        tcg_gen_movcond_tl(TCG_COND_NE, ret, big, zero, zero, res);
        break;
    case 1: /* slw */
        tcg_gen_shl_tl(res, src, sh);
        tcg_gen_movcond_tl(TCG_COND_NE, ret, big, zero, zero, res);
        break;
    default: /* sraw: CA = negative and a one bit was shifted out */
    {
        TCGv mask = tcg_temp_new();
        TCGv ca = tcg_temp_new();
        TCGv sign = tcg_temp_new();
        TCGv all = tcg_temp_new();

        tcg_gen_shri_tl(sign, src, 31);
        tcg_gen_sari_tl(all, src, 31);
        tcg_gen_shl_tl(mask, tcg_constant_tl(1), sh);
        tcg_gen_subi_tl(mask, mask, 1);
        tcg_gen_and_tl(mask, mask, src);
        tcg_gen_setcond_tl(TCG_COND_NE, ca, mask, zero);
        tcg_gen_and_tl(ca, ca, sign);
        tcg_gen_sar_tl(res, src, sh);
        /* amounts of 32 and more: every bit is the sign, CA is the sign */
        tcg_gen_movcond_tl(TCG_COND_NE, ca, big, zero, sign, ca);
        tcg_gen_movcond_tl(TCG_COND_NE, ret, big, zero, all, res);
        vle_set_ca(ctx, ca);
        break;
    }
    }
}

static void vle_srawi(DisasContext *ctx, TCGv ret, TCGv src, uint32_t sh)
{
    TCGv ca = tcg_temp_new();
    TCGv sign = tcg_temp_new();

    tcg_gen_shri_tl(sign, src, 31);
    tcg_gen_andi_tl(ca, src, sh ? (1u << sh) - 1 : 0);
    tcg_gen_setcondi_tl(TCG_COND_NE, ca, ca, 0);
    tcg_gen_and_tl(ca, ca, sign);
    tcg_gen_sari_tl(ret, src, sh);
    vle_set_ca(ctx, ca);
}

/* EA = (ra | 0) + disp */
static TCGv vle_ea(DisasContext *ctx, int ra, int32_t disp, bool ra0_is_zero)
{
    TCGv ea = tcg_temp_new();

    if (ra == 0 && ra0_is_zero) {
        tcg_gen_movi_tl(ea, (uint32_t)disp);
    } else {
        tcg_gen_addi_tl(ea, cpu_gpr[ra], disp);
    }
    return ea;
}

enum { VLE_B, VLE_H, VLE_HA, VLE_W };

static void vle_load(DisasContext *ctx, int rt, TCGv ea, int size)
{
    gen_set_access_type(ctx, ACCESS_INT);
    switch (size) {
    case VLE_B:
        gen_qemu_ld8u(ctx, cpu_gpr[rt], ea);
        break;
    case VLE_H:
        gen_qemu_ld16u(ctx, cpu_gpr[rt], ea);
        break;
    case VLE_HA:
        gen_qemu_ld16s(ctx, cpu_gpr[rt], ea);
        break;
    default:
        gen_qemu_ld32u(ctx, cpu_gpr[rt], ea);
        break;
    }
}

static void vle_store(DisasContext *ctx, int rs, TCGv ea, int size)
{
    gen_set_access_type(ctx, ACCESS_INT);
    switch (size) {
    case VLE_B:
        gen_qemu_st8(ctx, cpu_gpr[rs], ea);
        break;
    case VLE_H:
        gen_qemu_st16(ctx, cpu_gpr[rs], ea);
        break;
    default:
        gen_qemu_st32(ctx, cpu_gpr[rs], ea);
        break;
    }
}

/* Load or store with update: the base register gets the address */
static bool vle_update(DisasContext *ctx, int rt, int ra, int32_t disp,
                       int size, bool store)
{
    TCGv ea;

    if (ra == 0 || (!store && ra == rt)) {
        gen_inval_exception(ctx, POWERPC_EXCP_INVAL_INVAL);
        return true;
    }
    ea = vle_ea(ctx, ra, disp, false);
    if (store) {
        vle_store(ctx, rt, ea, size);
    } else {
        vle_load(ctx, rt, ea, size);
    }
    tcg_gen_mov_tl(cpu_gpr[ra], ea);
    return true;
}

/*
 * e_lmvXw / e_stmvXw (e200z4RM 3.12): load or store a set of registers as
 * consecutive words. set: 0 r0 and r3-r12, 1 CR LR CTR XER, 4 SRR0/1,
 * 5 CSRR0/1, 6 DSRR0/1, 7 MCSRR0/1.
 */
static bool vle_volatile(DisasContext *ctx, uint32_t set, int ra, int32_t disp,
                         bool store)
{
    static const int gprs[] = { 0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
    TCGv ea = vle_ea(ctx, ra, disp, true);
    TCGv addr = tcg_temp_new();
    TCGv t = tcg_temp_new();
    int spr0 = -1, spr1 = -1;
    int i;

    gen_set_access_type(ctx, ACCESS_INT);

    switch (set) {
    case 0:
        for (i = 0; i < ARRAY_SIZE(gprs); i++) {
            tcg_gen_addi_tl(addr, ea, 4 * i);
            if (store) {
                gen_qemu_st32(ctx, cpu_gpr[gprs[i]], addr);
            } else {
                /* the base register may be in the set: load it last */
                if (gprs[i] == ra) {
                    continue;
                }
                gen_qemu_ld32u(ctx, cpu_gpr[gprs[i]], addr);
            }
        }
        if (!store) {
            for (i = 0; i < ARRAY_SIZE(gprs); i++) {
                if (gprs[i] == ra) {
                    tcg_gen_addi_tl(addr, ea, 4 * i);
                    gen_qemu_ld32u(ctx, cpu_gpr[ra], addr);
                }
            }
        }
        return true;
    case 1:
        if (store) {
            gen_helper_vle_get_cr(t, tcg_env);
            gen_qemu_st32(ctx, t, ea);
            tcg_gen_addi_tl(addr, ea, 4);
            gen_qemu_st32(ctx, cpu_lr, addr);
            tcg_gen_addi_tl(addr, ea, 8);
            gen_qemu_st32(ctx, cpu_ctr, addr);
            gen_helper_vle_get_xer(t, tcg_env);
            tcg_gen_addi_tl(addr, ea, 12);
            gen_qemu_st32(ctx, t, addr);
        } else {
            gen_qemu_ld32u(ctx, t, ea);
            gen_helper_vle_set_cr(tcg_env, t);
            tcg_gen_addi_tl(addr, ea, 4);
            gen_qemu_ld32u(ctx, cpu_lr, addr);
            tcg_gen_addi_tl(addr, ea, 8);
            gen_qemu_ld32u(ctx, cpu_ctr, addr);
            tcg_gen_addi_tl(addr, ea, 12);
            gen_qemu_ld32u(ctx, t, addr);
            gen_helper_vle_set_xer(tcg_env, t);
        }
        return true;
    case 4:
        spr0 = SPR_SRR0;
        spr1 = SPR_SRR1;
        break;
    case 5:
        spr0 = SPR_BOOKE_CSRR0;
        spr1 = SPR_BOOKE_CSRR1;
        break;
    case 6:
        spr0 = SPR_BOOKE_DSRR0;
        spr1 = SPR_BOOKE_DSRR1;
        break;
    case 7:
        spr0 = SPR_BOOKE_MCSRR0;
        spr1 = SPR_BOOKE_MCSRR1;
        break;
    default:
        return false;
    }

    /* The save/restore registers are supervisor only */
    REQUIRE_SV(ctx);
    tcg_gen_addi_tl(addr, ea, 4);
    if (store) {
        gen_load_spr(t, spr0);
        gen_qemu_st32(ctx, t, ea);
        gen_load_spr(t, spr1);
        gen_qemu_st32(ctx, t, addr);
    } else {
        gen_qemu_ld32u(ctx, t, ea);
        gen_store_spr(spr0, t);
        gen_qemu_ld32u(ctx, t, addr);
        gen_store_spr(spr1, t);
    }
    return true;
}

/* e_lmw / e_stmw: registers rt..r31 */
static bool vle_multiple(DisasContext *ctx, int rt, int ra, int32_t disp,
                         bool store)
{
    TCGv ea = vle_ea(ctx, ra, disp, true);
    TCGv addr = tcg_temp_new();
    int r;

    gen_set_access_type(ctx, ACCESS_INT);
    for (r = rt; r < 32; r++) {
        if (!store && r == ra) {
            continue;       /* loaded last, below */
        }
        tcg_gen_addi_tl(addr, ea, 4 * (r - rt));
        if (store) {
            gen_qemu_st32(ctx, cpu_gpr[r], addr);
        } else {
            gen_qemu_ld32u(ctx, cpu_gpr[r], addr);
        }
    }
    if (!store && ra >= rt) {
        tcg_gen_addi_tl(addr, ea, 4 * (ra - rt));
        gen_qemu_ld32u(ctx, cpu_gpr[ra], addr);
    }
    return true;
}

/* CR bit operations (e_crand and friends) */
static void vle_get_crbit(TCGv_i32 dst, int crb)
{
    int sh = 3 - (crb & 3);

    tcg_gen_shri_i32(dst, cpu_crf[crb >> 2], sh);
    tcg_gen_andi_i32(dst, dst, 1);
}

static void vle_set_crbit(int crb, TCGv_i32 val)
{
    int sh = 3 - (crb & 3);
    TCGv_i32 t = tcg_temp_new_i32();

    tcg_gen_andi_i32(t, val, 1);
    tcg_gen_shli_i32(t, t, sh);
    tcg_gen_andi_i32(cpu_crf[crb >> 2], cpu_crf[crb >> 2], ~(1 << sh));
    tcg_gen_or_i32(cpu_crf[crb >> 2], cpu_crf[crb >> 2], t);
}

static bool vle_crlogic(DisasContext *ctx, uint32_t insn, uint32_t xo)
{
    int bt = (insn >> 21) & 31;
    int ba = (insn >> 16) & 31;
    int bb = (insn >> 11) & 31;
    TCGv_i32 a = tcg_temp_new_i32();
    TCGv_i32 b = tcg_temp_new_i32();

    vle_get_crbit(a, ba);
    vle_get_crbit(b, bb);
    switch (xo) {
    case 33:  /* e_crnor */
        tcg_gen_nor_i32(a, a, b);
        break;
    case 129: /* e_crandc */
        tcg_gen_andc_i32(a, a, b);
        break;
    case 193: /* e_crxor */
        tcg_gen_xor_i32(a, a, b);
        break;
    case 225: /* e_crnand */
        tcg_gen_nand_i32(a, a, b);
        break;
    case 257: /* e_crand */
        tcg_gen_and_i32(a, a, b);
        break;
    case 289: /* e_creqv */
        tcg_gen_eqv_i32(a, a, b);
        break;
    case 417: /* e_crorc */
        tcg_gen_orc_i32(a, a, b);
        break;
    case 449: /* e_cror */
        tcg_gen_or_i32(a, a, b);
        break;
    default:
        return false;
    }
    vle_set_crbit(bt, a);
    return true;
}

#if !defined(CONFIG_USER_ONLY)
static bool vle_rfi(DisasContext *ctx, void (*helper)(TCGv_ptr))
{
    REQUIRE_SV(ctx);
    translator_io_start(&ctx->base);
    helper(tcg_env);
    ctx->base.is_jmp = DISAS_EXIT;
    return true;
}
#endif

/*
 * 16-bit instructions
 */
static bool decode_vle16(DisasContext *ctx, uint32_t insn)
{
    int rx = vle_rx(insn & 0xf);
    int ry = vle_rx((insn >> 4) & 0xf);
    uint32_t ui5 = (insn >> 4) & 0x1f;
    TCGv t0;

    switch (insn >> 12) {
    case 0x0:
        switch ((insn >> 8) & 0xf) {
        case 0x0:
            switch ((insn >> 4) & 0xf) {
            case 0x0:
                switch (insn & 0xf) {
                case 0x1: /* se_isync */
                    return true;
                case 0x2: /* se_sc */
                    /*
                     * The system call interrupt saves the address after the
                     * instruction by adding 4 (excp_helper.c): start 2 early.
                     */
                    gen_exception_err_nip(ctx, POWERPC_EXCP_SYSCALL, 0,
                                          ctx->cia - 2);
                    return true;
                case 0x4: /* se_blr */
                    vle_branch_reg(ctx, cpu_lr, false);
                    return true;
                case 0x5: /* se_blrl */
                    vle_branch_reg(ctx, cpu_lr, true);
                    return true;
                case 0x6: /* se_bctr */
                    vle_branch_reg(ctx, cpu_ctr, false);
                    return true;
                case 0x7: /* se_bctrl */
                    vle_branch_reg(ctx, cpu_ctr, true);
                    return true;
#if !defined(CONFIG_USER_ONLY)
                case 0x8: /* se_rfi */
                    return vle_rfi(ctx, gen_helper_RFI);
                case 0x9: /* se_rfci */
                    return vle_rfi(ctx, gen_helper_rfci);
                case 0xa: /* se_rfdi */
                    return vle_rfi(ctx, gen_helper_rfdi);
                case 0xb: /* se_rfmci */
                    return vle_rfi(ctx, gen_helper_rfmci);
#endif
                case 0x0: /* se_illegal (VLEPEM; e200z4RM) */
                    gen_inval_exception(ctx, POWERPC_EXCP_INVAL_INVAL);
                    return true;
                case 0xf: /* se_dnh (e200z4RM 3.11): no EDBCR[DNH_EN] model */
                    gen_inval_exception(ctx, POWERPC_EXCP_INVAL_INVAL);
                    return true;
                default:  /* reserved */
                    return false;
                }
            case 0x2: /* se_not */
                tcg_gen_not_tl(cpu_gpr[rx], cpu_gpr[rx]);
                return true;
            case 0x3: /* se_neg */
                tcg_gen_neg_tl(cpu_gpr[rx], cpu_gpr[rx]);
                return true;
            case 0x8: /* se_mflr */
                tcg_gen_mov_tl(cpu_gpr[rx], cpu_lr);
                return true;
            case 0x9: /* se_mtlr */
                tcg_gen_mov_tl(cpu_lr, cpu_gpr[rx]);
                return true;
            case 0xa: /* se_mfctr */
                tcg_gen_mov_tl(cpu_gpr[rx], cpu_ctr);
                return true;
            case 0xb: /* se_mtctr */
                tcg_gen_mov_tl(cpu_ctr, cpu_gpr[rx]);
                return true;
            case 0xc: /* se_extzb */
                tcg_gen_ext8u_tl(cpu_gpr[rx], cpu_gpr[rx]);
                return true;
            case 0xd: /* se_extsb */
                tcg_gen_ext8s_tl(cpu_gpr[rx], cpu_gpr[rx]);
                return true;
            case 0xe: /* se_extzh */
                tcg_gen_ext16u_tl(cpu_gpr[rx], cpu_gpr[rx]);
                return true;
            case 0xf: /* se_extsh */
                tcg_gen_ext16s_tl(cpu_gpr[rx], cpu_gpr[rx]);
                return true;
            default:
                return false;
            }
        case 0x1: /* se_mr */
            tcg_gen_mov_tl(cpu_gpr[rx], cpu_gpr[ry]);
            return true;
        case 0x2: /* se_mtar arx, ry */
            tcg_gen_mov_tl(cpu_gpr[vle_arx(insn & 0xf)], cpu_gpr[ry]);
            return true;
        case 0x3: /* se_mfar rx, ary */
            tcg_gen_mov_tl(cpu_gpr[rx], cpu_gpr[vle_arx((insn >> 4) & 0xf)]);
            return true;
        case 0x4: /* se_add */
            tcg_gen_add_tl(cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry]);
            return true;
        case 0x5: /* se_mullw */
            tcg_gen_mul_tl(cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry]);
            return true;
        case 0x6: /* se_sub: rx = rx - ry */
            tcg_gen_sub_tl(cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry]);
            return true;
        case 0x7: /* se_subf: rx = ry - rx */
            tcg_gen_sub_tl(cpu_gpr[rx], cpu_gpr[ry], cpu_gpr[rx]);
            return true;
        case 0xc: /* se_cmp */
            gen_op_cmp32(cpu_gpr[rx], cpu_gpr[ry], 1, 0);
            return true;
        case 0xd: /* se_cmpl */
            gen_op_cmp32(cpu_gpr[rx], cpu_gpr[ry], 0, 0);
            return true;
        case 0xe: /* se_cmph */
            vle_cmph(cpu_gpr[rx], cpu_gpr[ry], true, 0);
            return true;
        case 0xf: /* se_cmphl */
            vle_cmph(cpu_gpr[rx], cpu_gpr[ry], false, 0);
            return true;
        default:
            return false;
        }

    case 0x2:
        switch ((insn >> 9) & 7) {
        case 0: /* se_addi rx, oimm (1..32) */
            tcg_gen_addi_tl(cpu_gpr[rx], cpu_gpr[rx], ui5 + 1);
            return true;
        case 1: /* se_cmpli rx, oimm */
            gen_op_cmpi32(cpu_gpr[rx], ui5 + 1, 0, 0);
            return true;
        case 2: /* se_subi */
            tcg_gen_subi_tl(cpu_gpr[rx], cpu_gpr[rx], ui5 + 1);
            return true;
        case 3: /* se_subi. */
            tcg_gen_subi_tl(cpu_gpr[rx], cpu_gpr[rx], ui5 + 1);
            gen_set_Rc0(ctx, cpu_gpr[rx]);
            return true;
        case 5: /* se_cmpi rx, ui5 */
            gen_op_cmpi32(cpu_gpr[rx], ui5, 1, 0);
            return true;
        case 6: /* se_bmaski: ui5 low bits set, all bits for 0 */
            tcg_gen_movi_tl(cpu_gpr[rx], ui5 ? (1u << ui5) - 1 : 0xffffffffu);
            return true;
        case 7: /* se_andi */
            tcg_gen_andi_tl(cpu_gpr[rx], cpu_gpr[rx], ui5);
            return true;
        default:
            return false;
        }

    case 0x4:
        if (insn & 0x0800) { /* se_li rx, ui7 */
            tcg_gen_movi_tl(cpu_gpr[rx], (insn >> 4) & 0x7f);
            return true;
        }
        switch ((insn >> 8) & 0xf) {
        case 0x0: /* se_srw */
            vle_shift_reg(ctx, cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry], 0);
            return true;
        case 0x1: /* se_sraw */
            vle_shift_reg(ctx, cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry], 2);
            return true;
        case 0x2: /* se_slw */
            vle_shift_reg(ctx, cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry], 1);
            return true;
        case 0x4: /* se_or */
            tcg_gen_or_tl(cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry]);
            return true;
        case 0x5: /* se_andc */
            tcg_gen_andc_tl(cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry]);
            return true;
        case 0x6: /* se_and */
            tcg_gen_and_tl(cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry]);
            return true;
        case 0x7: /* se_and. */
            tcg_gen_and_tl(cpu_gpr[rx], cpu_gpr[rx], cpu_gpr[ry]);
            gen_set_Rc0(ctx, cpu_gpr[rx]);
            return true;
        default:
            return false;
        }

    case 0x6:
        switch ((insn >> 9) & 7) {
        case 0: /* se_bclri: clear bit ui5 (bit 0 is the MSB) */
            tcg_gen_andi_tl(cpu_gpr[rx], cpu_gpr[rx], ~(0x80000000u >> ui5));
            return true;
        case 1: /* se_bgeni */
            tcg_gen_movi_tl(cpu_gpr[rx], 0x80000000u >> ui5);
            return true;
        case 2: /* se_bseti */
            tcg_gen_ori_tl(cpu_gpr[rx], cpu_gpr[rx], 0x80000000u >> ui5);
            return true;
        case 3: /* se_btsti: CR0 from the tested bit */
            t0 = tcg_temp_new();
            tcg_gen_andi_tl(t0, cpu_gpr[rx], 0x80000000u >> ui5);
            gen_set_Rc0(ctx, t0);
            return true;
        case 4: /* se_srwi */
            tcg_gen_shri_tl(cpu_gpr[rx], cpu_gpr[rx], ui5);
            return true;
        case 5: /* se_srawi */
            vle_srawi(ctx, cpu_gpr[rx], cpu_gpr[rx], ui5);
            return true;
        case 6: /* se_slwi */
            tcg_gen_shli_tl(cpu_gpr[rx], cpu_gpr[rx], ui5);
            return true;
        default:
            return false;
        }

    case 0x8: case 0x9: case 0xa: case 0xb: case 0xc: case 0xd:
    {
        /* SD4 form: opcode, SD4, RZ, RX (base) */
        uint32_t sd4 = (insn >> 8) & 0xf;
        int rz = vle_rx((insn >> 4) & 0xf);
        int size = ((insn >> 12) - 8) / 2;   /* 0 byte, 1 half, 2 word */
        TCGv ea = tcg_temp_new();

        tcg_gen_addi_tl(ea, cpu_gpr[rx], sd4 << size);
        if ((insn >> 12) & 1) {
            vle_store(ctx, rz, ea, size == 2 ? VLE_W : size);
        } else {
            vle_load(ctx, rz, ea, size == 2 ? VLE_W : size);
        }
        return true;
    }

    case 0xe:
    {
        target_ulong target = ctx->cia + ((int8_t)(insn & 0xff)) * 2;

        if ((insn >> 11) == 0x1c) { /* se_bc bo16, bi16, bd8 */
            vle_bcond_cr(ctx, (insn >> 10) & 1, (insn >> 8) & 3, target,
                         false);
            return true;
        }
        if ((insn >> 9) == 0x74) { /* se_b, se_bl */
            vle_branch(ctx, target, (insn >> 8) & 1);
            return true;
        }
        return false;
    }

    default:
        return false;
    }
}

/* Opcode 6: D8 forms and SCI8 forms */
static bool decode_vle32_op6(DisasContext *ctx, uint32_t insn)
{
    int rt = (insn >> 21) & 31;
    int ra = (insn >> 16) & 31;
    uint32_t xo8 = (insn >> 8) & 0xff;
    int32_t d8 = (int8_t)(insn & 0xff);
    uint32_t sci8 = vle_sci8(insn);
    bool rc = (insn >> 11) & 1;
    TCGv imm;

    if (xo8 < 0x80) {
        switch (xo8) {
        case 0x00: /* e_lbzu */
            return vle_update(ctx, rt, ra, d8, VLE_B, false);
        case 0x01: /* e_lhzu */
            return vle_update(ctx, rt, ra, d8, VLE_H, false);
        case 0x02: /* e_lwzu */
            return vle_update(ctx, rt, ra, d8, VLE_W, false);
        case 0x03: /* e_lhau */
            return vle_update(ctx, rt, ra, d8, VLE_HA, false);
        case 0x04: /* e_stbu */
            return vle_update(ctx, rt, ra, d8, VLE_B, true);
        case 0x05: /* e_sthu */
            return vle_update(ctx, rt, ra, d8, VLE_H, true);
        case 0x06: /* e_stwu */
            return vle_update(ctx, rt, ra, d8, VLE_W, true);
        case 0x08: /* e_lmw */
            return vle_multiple(ctx, rt, ra, d8, false);
        case 0x09: /* e_stmw */
            return vle_multiple(ctx, rt, ra, d8, true);
        case 0x10: /* e_lmvgprw, e_lmvsprw, e_lmvsrrw, ... */
            return vle_volatile(ctx, rt, ra, d8, false);
        case 0x11: /* e_stmvgprw, ... */
            return vle_volatile(ctx, rt, ra, d8, true);
        default:
            return false;
        }
    }

    imm = tcg_constant_tl(sci8);
    switch (xo8 >> 3) {
    case 0x10: /* e_addi */
    case 0x11: /* e_addi. */
        tcg_gen_addi_tl(cpu_gpr[rt], cpu_gpr[ra], sci8);
        if (rc) {
            gen_set_Rc0(ctx, cpu_gpr[rt]);
        }
        return true;
    case 0x12: /* e_addic */
    case 0x13: /* e_addic. */
        gen_op_arith_add(ctx, cpu_gpr[rt], cpu_gpr[ra], imm, cpu_ca, cpu_ca32,
                         false, true, false, rc);
        return true;
    case 0x14: /* e_mulli */
        if (rc) {
            return false;
        }
        tcg_gen_muli_tl(cpu_gpr[rt], cpu_gpr[ra], sci8);
        return true;
    case 0x15: /* e_cmpi, e_cmpli: crf in bits 9:10 */
        switch ((insn >> 23) & 7) {
        case 0:
            gen_op_cmpi32(cpu_gpr[ra], sci8, 1, rt & 3);
            return true;
        case 1:
            gen_op_cmpi32(cpu_gpr[ra], sci8, 0, rt & 3);
            return true;
        default:
            return false;
        }
    case 0x16: /* e_subfic: rt = imm - ra */
    case 0x17: /* e_subfic. */
        gen_op_arith_subf(ctx, cpu_gpr[rt], cpu_gpr[ra], imm,
                          false, true, false, rc);
        return true;
    case 0x18: /* e_andi ra, rs, sci8 */
    case 0x19: /* e_andi. */
        tcg_gen_andi_tl(cpu_gpr[ra], cpu_gpr[rt], sci8);
        break;
    case 0x1a: /* e_ori */
    case 0x1b: /* e_ori. */
        tcg_gen_ori_tl(cpu_gpr[ra], cpu_gpr[rt], sci8);
        break;
    case 0x1c: /* e_xori */
    case 0x1d: /* e_xori. */
        tcg_gen_xori_tl(cpu_gpr[ra], cpu_gpr[rt], sci8);
        break;
    default:
        return false;
    }
    if (rc) {
        gen_set_Rc0(ctx, cpu_gpr[ra]);
    }
    return true;
}

/* Opcode 28: I16A, I16L and LI20 forms */
static bool decode_vle32_op28(DisasContext *ctx, uint32_t insn)
{
    int f1 = (insn >> 21) & 31;     /* RT, or the high immediate bits */
    int f2 = (insn >> 16) & 31;     /* RA, or the high immediate bits */
    uint32_t lo = insn & 0x7ff;
    uint32_t imm_a = (f1 << 11) | lo;   /* I16A: register in f2 */
    uint32_t imm_l = (f2 << 11) | lo;   /* I16L: register in f1 */
    int32_t simm_a = (int16_t)imm_a;
    TCGv t0;

    if (!(insn & 0x8000)) { /* e_li rt, li20 */
        uint32_t li20 = (((insn >> 11) & 0xf) << 16) | imm_l;

        tcg_gen_movi_tl(cpu_gpr[f1], sextract32(li20, 0, 20));
        return true;
    }

    switch ((insn >> 11) & 0x1f) {
    case 0x11: /* e_add2i. */
        tcg_gen_addi_tl(cpu_gpr[f2], cpu_gpr[f2], simm_a);
        gen_set_Rc0(ctx, cpu_gpr[f2]);
        return true;
    case 0x12: /* e_add2is */
        tcg_gen_addi_tl(cpu_gpr[f2], cpu_gpr[f2], imm_a << 16);
        return true;
    case 0x13: /* e_cmp16i */
        gen_op_cmpi32(cpu_gpr[f2], simm_a, 1, 0);
        return true;
    case 0x14: /* e_mull2i */
        tcg_gen_muli_tl(cpu_gpr[f2], cpu_gpr[f2], simm_a);
        return true;
    case 0x15: /* e_cmpl16i */
        gen_op_cmpi32(cpu_gpr[f2], imm_a, 0, 0);
        return true;
    case 0x16: /* e_cmph16i */
        t0 = tcg_temp_new();
        tcg_gen_ext16s_tl(t0, cpu_gpr[f2]);
        gen_op_cmpi32(t0, simm_a, 1, 0);
        return true;
    case 0x17: /* e_cmphl16i */
        t0 = tcg_temp_new();
        tcg_gen_ext16u_tl(t0, cpu_gpr[f2]);
        gen_op_cmpi32(t0, imm_a, 0, 0);
        return true;
    case 0x18: /* e_or2i */
        tcg_gen_ori_tl(cpu_gpr[f1], cpu_gpr[f1], imm_l);
        return true;
    case 0x19: /* e_and2i. */
        tcg_gen_andi_tl(cpu_gpr[f1], cpu_gpr[f1], imm_l);
        gen_set_Rc0(ctx, cpu_gpr[f1]);
        return true;
    case 0x1a: /* e_or2is */
        tcg_gen_ori_tl(cpu_gpr[f1], cpu_gpr[f1], imm_l << 16);
        return true;
    case 0x1c: /* e_lis */
        tcg_gen_movi_tl(cpu_gpr[f1], imm_l << 16);
        return true;
    case 0x1d: /* e_and2is. */
        tcg_gen_andi_tl(cpu_gpr[f1], cpu_gpr[f1], imm_l << 16);
        gen_set_Rc0(ctx, cpu_gpr[f1]);
        return true;
    default:
        return false;
    }
}

/* Opcode 31: the VLE-only extended opcodes; the rest is Book E */
static bool decode_vle32_op31(DisasContext *ctx, uint32_t insn, bool *handled)
{
    int rs = (insn >> 21) & 31;
    int ra = (insn >> 16) & 31;
    int rb = (insn >> 11) & 31;
    uint32_t xo = (insn >> 1) & 0x3ff;
    bool rc = insn & 1;
    TCGv t0;

    *handled = true;
    switch (xo) {
    case 14: /* e_cmph crf, ra, rb */
        vle_cmph(cpu_gpr[ra], cpu_gpr[rb], true, rs >> 2);
        return true;
    case 46: /* e_cmphl */
        vle_cmph(cpu_gpr[ra], cpu_gpr[rb], false, rs >> 2);
        return true;
    case 16: /* e_mcrf bf, bfa */
        tcg_gen_mov_i32(cpu_crf[rs >> 2], cpu_crf[ra >> 2]);
        return true;
    case 33: case 129: case 193: case 225:
    case 257: case 289: case 417: case 449:
        return vle_crlogic(ctx, insn, xo);
    case 36: /* e_sc */
        gen_exception_err(ctx, POWERPC_EXCP_SYSCALL, 0);
        return true;
    case 97: /* e_dnh (e200z4RM 3.11): illegal without EDBCR[DNH_EN] */
        gen_inval_exception(ctx, POWERPC_EXCP_INVAL_INVAL);
        return true;
    case 56: /* e_slwi ra, rs, sh */
        tcg_gen_shli_tl(cpu_gpr[ra], cpu_gpr[rs], rb);
        break;
    case 280: /* e_rlw ra, rs, rb */
        t0 = tcg_temp_new();
        tcg_gen_andi_tl(t0, cpu_gpr[rb], 0x1f);
        tcg_gen_rotl_tl(cpu_gpr[ra], cpu_gpr[rs], t0);
        break;
    case 312: /* e_rlwi ra, rs, sh */
        tcg_gen_rotli_tl(cpu_gpr[ra], cpu_gpr[rs], rb);
        break;
    case 568: /* e_srwi ra, rs, sh */
        tcg_gen_shri_tl(cpu_gpr[ra], cpu_gpr[rs], rb);
        break;
    default:
        *handled = false;
        return false;
    }
    if (rc) {
        gen_set_Rc0(ctx, cpu_gpr[ra]);
    }
    return true;
}

/*
 * 32-bit instructions
 */
static bool decode_vle32(PowerPCCPU *cpu, DisasContext *ctx, uint32_t insn)
{
    int rt = (insn >> 21) & 31;
    int ra = (insn >> 16) & 31;
    int32_t d16 = (int16_t)insn;
    bool handled;
    bool ok;

    switch (insn >> 26) {
    case 4:  /* SPE, EFPU2: Book E encodings */
        return decode_insn32(ctx, insn) || decode_legacy(cpu, ctx, insn);
    case 6:
        return decode_vle32_op6(ctx, insn);
    case 7:  /* e_add16i rt, ra, si */
        tcg_gen_addi_tl(cpu_gpr[rt], cpu_gpr[ra], d16);
        return true;
    case 12: /* e_lbz */
        vle_load(ctx, rt, vle_ea(ctx, ra, d16, true), VLE_B);
        return true;
    case 13: /* e_stb */
        vle_store(ctx, rt, vle_ea(ctx, ra, d16, true), VLE_B);
        return true;
    case 14: /* e_lha */
        vle_load(ctx, rt, vle_ea(ctx, ra, d16, true), VLE_HA);
        return true;
    case 20: /* e_lwz */
        vle_load(ctx, rt, vle_ea(ctx, ra, d16, true), VLE_W);
        return true;
    case 21: /* e_stw */
        vle_store(ctx, rt, vle_ea(ctx, ra, d16, true), VLE_W);
        return true;
    case 22: /* e_lhz */
        vle_load(ctx, rt, vle_ea(ctx, ra, d16, true), VLE_H);
        return true;
    case 23: /* e_sth */
        vle_store(ctx, rt, vle_ea(ctx, ra, d16, true), VLE_H);
        return true;
    case 28:
        return decode_vle32_op28(ctx, insn);
    case 29: /* e_rlwimi (bit 31 = 0), e_rlwinm (1): ra, rs, sh, mb, me */
    {
        uint32_t sh = (insn >> 11) & 31;
        uint32_t mask = vle_mask((insn >> 6) & 31, (insn >> 1) & 31);
        TCGv t0 = tcg_temp_new();

        tcg_gen_rotli_tl(t0, cpu_gpr[rt], sh);
        tcg_gen_andi_tl(t0, t0, mask);
        if (insn & 1) {
            tcg_gen_mov_tl(cpu_gpr[ra], t0);
        } else {
            tcg_gen_andi_tl(cpu_gpr[ra], cpu_gpr[ra], ~mask);
            tcg_gen_or_tl(cpu_gpr[ra], cpu_gpr[ra], t0);
        }
        return true;
    }
    case 30:
        if (!(insn & 0x02000000)) { /* e_b, e_bl: bd24 */
            target_ulong target = ctx->cia + sextract32(insn, 0, 25) -
                                  (insn & 1);

            vle_branch(ctx, target, insn & 1);
            return true;
        }
        if (((insn >> 22) & 0xf) == 8) { /* e_bc, e_bcl: bo32, bi32, bd15 */
            target_ulong target = ctx->cia + ((int16_t)(insn & 0xfffe));
            uint32_t bo = (insn >> 20) & 3;
            uint32_t bi = (insn >> 16) & 0xf;

            if (bo & 2) {
                vle_bcond_ctr(ctx, bo & 1, target, insn & 1);
            } else {
                vle_bcond_cr(ctx, bo & 1, bi, target, insn & 1);
            }
            return true;
        }
        return false;
    case 31:
        ok = decode_vle32_op31(ctx, insn, &handled);
        if (handled) {
            return ok;
        }
        return decode_insn32(ctx, insn) || decode_legacy(cpu, ctx, insn);
    default:
        return false;
    }
}

/* Fetch and translate one VLE instruction */
static bool vle_translate_insn(PowerPCCPU *cpu, DisasContext *ctx)
{
    CPUPPCState *env = &cpu->env;
    target_ulong pc = ctx->base.pc_next;
    uint32_t insn = translator_lduw_end(env, &ctx->base, pc, MO_BE);

    switch (insn >> 12) {
    case 1: case 3: case 5: case 7:
        insn = (insn << 16) |
               translator_lduw_end(env, &ctx->base, pc + 2, MO_BE);
        ctx->base.pc_next = pc + 4;
        ctx->opcode = insn;
        return decode_vle32(cpu, ctx, insn);
    default:
        ctx->base.pc_next = pc + 2;
        ctx->opcode = insn;
        return decode_vle16(ctx, insn);
    }
}
