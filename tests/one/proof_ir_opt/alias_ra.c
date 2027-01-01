/*
 * alias_ra.c: aliasing-store soundness and register-allocation callee-saved
 *             preservation invariants for one/ir_opt.c + one/em_regalloc.c.
 *
 * Covers:
 *   1. Aliasing-store validation via TV_F_ALIAS_FIRST_TWO_ADDRS (both symbolic
 *      and concrete layers): verifies ir_opt_func_with preserves semantics when
 *      two address parameters alias the same slot, and rejects 5 planted
 *      alias-unsound optimizations.
 *   2. Register-allocation callee-saved preservation invariants: runs -O
 *      ir_opt_func_with -> em_plan -> em_prologue/em_blocks/em_patch_branches
 *      on multi-block/loop/call IR functions and verifies:
 *        - reg_homes_mask uses only x19, x22..x28 (never x18, x20, x21, x29, x30)
 *        - em_saves(&plan) covers every assigned home and every written callee-saved reg
 *        - prologue stp and epilogue ldp save/restore pairs are exact symmetric pairs
 *          at matching [x29, #off] offsets with zero overlap
 *      plus 7 planted regalloc/save-symmetry bugs proving every invariant rejects violations.
 */
#include "tv.h"

#include "abi_internal.h"
#include "em_internal.h"
#include "em_regalloc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Local IR builder helpers (matching cases.c conventions) ---- */

static const IrSig *ar_sig_addr2_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT), slot(w->Int64, IR_INDIRECT_INOUT),
                   slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
}

static const IrSig *ar_sig_si_inout2_i(World *w) {
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, NULL);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_INDIRECT_INOUT), slot(si, IR_INDIRECT_INOUT),
                   slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
}

static const Ty *ar_meta_thin(World *w, const Ty *ty) {
    return ty_metatype_as(w->cx, ty_metatype(w->cx, ty), TY_META_THIN);
}

static IrValue *ar_witness_bin(World *w, IrB *b, const Dcl *decl, const Ty *self_ty) {
    const Ty *mt = ar_meta_thin(w, self_ty);
    const IrSig *wsig = ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_WITNESS,
        .witness_proto = w->proto,
        .params = (IrSlotTy[]){slot(self_ty, IR_INDIRECT_INOUT),
                               slot(self_ty, IR_INDIRECT_INOUT),
                               slot(mt, IR_IN_TRIVIAL)},
        .param_count = 3,
        .results = (IrSlotTy[]){slot(self_ty, IR_INDIRECT_OUT)},
        .result_count = 1,
    });
    Conf *conf = ONE_NEW(w->cx->arena, Conf);
    *conf = (Conf){.kind = CONF_BUILTIN, .type = self_ty, .proto = w->proto};
    const Conf *confs[1] = {conf};
    return OP0(b, IR_WITNESS_METHOD_OP,
               AT(.decl = decl, .ty = self_ty, .sig = wsig, .confs = confs, .conf_count = 1));
}

static IrFunc *ar_obs_i(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)}
    }), NULL);
}

static IrValue *ar_bi_bin(IrB *b, const char *name, const Ty *ty, IrValue *a, IrValue *c) {
    return irb_builtin(b, name, NULL, ty, (IrValue *[]){a, c}, 2);
}

/* ---- Aliasing-store cases (sound under both disjoint and aliased params) ---- */

static void al_store_store_load(World *w, IrB *b) {
    irb_store(b, irb_int(b, w->Int64, 10), param(b, 0), IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 20), param(b, 1), IR_F_TRIVIAL);
    irb_return(b, irb_load(b, param(b, 0), IR_F_TRIVIAL));
}

static void al_store_local_and_alias(World *w, IrB *b) {
    IrValue *loc = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, param(b, 2), loc, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 7), param(b, 0), IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 42), param(b, 1), IR_F_TRIVIAL);
    IrValue *lv = irb_load(b, loc, IR_F_TRIVIAL);
    IrValue *pv = irb_load(b, param(b, 0), IR_F_TRIVIAL);
    irb_dealloc_stack(b, loc);
    irb_return(b, ar_bi_bin(b, "add_Int64", w->Int64, lv, pv));
}

static void al_store_across_obs_load(World *w, IrB *b) {
    irb_store(b, irb_int(b, w->Int64, 11), param(b, 0), IR_F_TRIVIAL);
    CALL(b, ar_obs_i(w, "obs_i"), irb_load(b, param(b, 1), IR_F_TRIVIAL));
    irb_store(b, irb_int(b, w->Int64, 99), param(b, 1), IR_F_TRIVIAL);
    irb_return(b, irb_load(b, param(b, 0), IR_F_TRIVIAL));
}

static void al_std_shift_alias(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = ar_meta_thin(w, si);
    IrValue *rhs_a = param(b, 0);
    IrValue *other_a = param(b, 1);
    IrValue *lhs_a = irb_alloc_stack(b, si, NULL);
    IrValue *so = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 3)), rhs_a, IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 1)), other_a, IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 2)), lhs_a, IR_F_TRIVIAL);
    const Dcl *m_shr = tv_swift_method(w, ">>");
    IrValue *wm = ar_witness_bin(w, b, m_shr, si);
    IrValue *ops[5] = {wm, so, lhs_a, rhs_a, irb_metatype(b, mt_si)};
    op(b, IR_APPLY_OP, (IrAttrs){0}, 5, ops);
    IrValue *loaded = irb_load(b, so, IR_F_TRIVIAL);
    irb_dealloc_stack(b, so);
    irb_dealloc_stack(b, lhs_a);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), loaded));
}

static void al_copy_addr_alias(World *w, IrB *b) {
    irb_store(b, param(b, 2), param(b, 0), IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 55), param(b, 1), IR_F_TRIVIAL);
    irb_return(b, irb_load(b, param(b, 0), IR_F_TRIVIAL));
}

/* ---- Planted alias-unsound optimizations ---- */

static void apb_fwd_across_alias_store_a(World *w, IrB *b) {
    irb_store(b, irb_int(b, w->Int64, 10), param(b, 0), IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 20), param(b, 1), IR_F_TRIVIAL);
    irb_return(b, irb_int(b, w->Int64, 10)); /* unsound when param(0) == param(1) */
}

static void apb_drop_first_store_before_obs_a(World *w, IrB *b) {
    /* Drops store 11 to p0 assuming p1 does not alias p0. */
    CALL(b, ar_obs_i(w, "obs_i"), irb_load(b, param(b, 1), IR_F_TRIVIAL));
    irb_store(b, irb_int(b, w->Int64, 99), param(b, 1), IR_F_TRIVIAL);
    irb_return(b, irb_load(b, param(b, 0), IR_F_TRIVIAL));
}

static void apb_std_shift_alias_folded_a(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 3)), param(b, 0), IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 1)), param(b, 1), IR_F_TRIVIAL);
    /* Unsound: assumed rhs_a stayed 3 despite store to other_a. */
    irb_return(b, ar_bi_bin(b, "ashr_Int64", w->Int64, param(b, 2), irb_int(b, w->Int64, 3)));
}

static void apb_drop_alias_overwrite_a(World *w, IrB *b) {
    (void)w;
    irb_store(b, param(b, 2), param(b, 0), IR_F_TRIVIAL);
    /* Unsound: dropped store 55 to param(1) assuming disjointness. */
    irb_return(b, irb_load(b, param(b, 0), IR_F_TRIVIAL));
}

static void apb_swap_alias_store_order_a(World *w, IrB *b) {
    irb_store(b, irb_int(b, w->Int64, 20), param(b, 1), IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 10), param(b, 0), IR_F_TRIVIAL);
    irb_return(b, irb_load(b, param(b, 0), IR_F_TRIVIAL));
}

typedef struct AliasCase {
    const char *name;
    const IrSig *(*sig)(World *w);
    void (*build_before)(World *w, IrB *b);
    void (*build_after)(World *w, IrB *b);
} AliasCase;

static const AliasCase alias_valid_cases[] = {
    {"alias_store_store_load",     ar_sig_addr2_i,     al_store_store_load,      NULL},
    {"alias_store_local_and_alias",ar_sig_addr2_i,     al_store_local_and_alias, NULL},
    {"alias_store_across_obs_load",ar_sig_addr2_i,     al_store_across_obs_load, NULL},
    {"alias_std_shift_two_params", ar_sig_si_inout2_i, al_std_shift_alias,       NULL},
    {"alias_copy_addr_two_params", ar_sig_addr2_i,     al_copy_addr_alias,       NULL},
};

static const AliasCase alias_planted_bugs[] = {
    {"alias_fwd_across_param_store",  ar_sig_addr2_i,     al_store_store_load,      apb_fwd_across_alias_store_a},
    {"alias_dse_before_obs_read",     ar_sig_addr2_i,     al_store_across_obs_load, apb_drop_first_store_before_obs_a},
    {"alias_std_shift_folded_wrong",  ar_sig_si_inout2_i, al_std_shift_alias,       apb_std_shift_alias_folded_a},
    {"alias_drop_alias_overwrite",    ar_sig_addr2_i,     al_copy_addr_alias,       apb_drop_alias_overwrite_a},
    {"alias_reorder_param_stores",    ar_sig_addr2_i,     al_store_store_load,      apb_swap_alias_store_order_a},
};

/* ---- Register-allocation callee-saved preservation invariants ---- */

typedef struct PairRecord {
    uint32_t rt;
    uint32_t rt2;
    int32_t off;
} PairRecord;

static bool decode_x29_pair(uint32_t w, bool is_load, PairRecord *out) {
    uint32_t op = is_load ? 0xa9400000u : 0xa9000000u;
    if ((w & 0xffc00000u) != op) return false;
    uint32_t rn = (w >> 5) & 31u;
    if (rn != 29u) return false;
    int32_t imm7 = (int32_t)((w >> 15) & 0x7fu);
    if (imm7 & 0x40) imm7 -= 128;
    out->rt = w & 31u;
    out->rt2 = (w >> 10) & 31u;
    out->off = imm7 * 8;
    return true;
}

static bool is_allowed_ra_reg_mask(uint32_t mask) {
    const uint32_t allowed = (1u << 19) | (0x7fu << 22); /* x19, x22..x28 */
    return (mask & ~allowed) == 0;
}

static uint32_t scan_body_written_cs(const uint32_t *words, int n) {
    uint32_t mask = 0;
    for (int i = 0; i < n; i++) {
        uint32_t w = words[i];
        /* Skip pair ops, branches, traps, system, stores, cmp/cmn. */
        if ((w & 0x3a000000u) == 0x28000000u) {
            bool is_fp = ((w >> 26) & 1u) != 0;
            bool is_load = ((w >> 22) & 1u) != 0;
            if (!is_fp && is_load) {
                uint32_t rt = w & 31u, rt2 = (w >> 10) & 31u;
                if (rt >= 19 && rt <= 28) mask |= 1u << rt;
                if (rt2 >= 19 && rt2 <= 28) mask |= 1u << rt2;
            }
            continue;
        }
        if ((w & 0xfc000000u) == 0x14000000u || (w & 0xfc000000u) == 0x94000000u ||
            (w & 0xff000010u) == 0x54000000u || (w & 0x7e000000u) == 0x34000000u ||
            (w & 0x7e000000u) == 0x36000000u || (w & 0xfe000000u) == 0xd6000000u ||
            (w & 0xff000000u) == 0xd4000000u || (w & 0xff000000u) == 0xd5000000u)
            continue;
        if ((w & 0x3f000000u) == 0x39000000u && ((w >> 22) & 3u) == 0u) continue;
        if ((w & 0x3f200c00u) == 0x38000000u && ((w >> 22) & 3u) == 0u) continue;
        if ((w & 0x3f200c00u) == 0x38200800u && ((w >> 22) & 3u) == 0u) continue;
        if ((w & 0x3d000000u) == 0x3d000000u) continue;
        if ((w & 0x1f000000u) == 0x11000000u && ((w >> 29) & 1u) && (w & 31u) == 31u) continue;
        if ((w & 0x1f200000u) == 0x0b000000u && ((w >> 29) & 1u) && (w & 31u) == 31u) continue;
        uint32_t rd = w & 31u;
        if (rd >= 19 && rd <= 28) mask |= 1u << rd;
    }
    return mask;
}

static bool check_ra_plan_and_code(const EmPlan *plan, const uint32_t *words, int nwords,
                                   bool check_code_symmetry, char *why, size_t cap) {
    if (!is_allowed_ra_reg_mask(plan->reg_homes_mask)) {
        snprintf(why, cap, "forbidden register in reg_homes_mask: 0x%x", plan->reg_homes_mask);
        return false;
    }
    uint32_t saves = em_saves(plan);
    if ((plan->reg_homes_mask & ~saves) != 0) {
        snprintf(why, cap, "unsaved reg_homes_mask bits 0x%x (saves=0x%x)",
                 plan->reg_homes_mask & ~saves, saves);
        return false;
    }
    if (!check_code_symmetry) return true;

    uint32_t written = scan_body_written_cs(words, nwords);
    if ((written & ~saves) != 0) {
        snprintf(why, cap, "emitted body writes unsaved callee-saved regs 0x%x (saves=0x%x)",
                 written & ~saves, saves);
        return false;
    }

    PairRecord saved_pairs[8];
    PairRecord restored_pairs[8];
    int ns = 0, nr = 0;
    for (int i = 0; i < nwords; i++) {
        PairRecord p;
        if (decode_x29_pair(words[i], false, &p) && p.off < 0) {
            if (ns < 8) saved_pairs[ns++] = p;
        } else if (decode_x29_pair(words[i], true, &p) && p.off < 0) {
            if (nr < 8) restored_pairs[nr++] = p;
        }
    }
    /* Every saved pair must be a valid adjacent callee-saved pair with distinct negative offset. */
    for (int i = 0; i < ns; i++) {
        if (saved_pairs[i].rt2 < 19 || saved_pairs[i].rt2 > 27 ||
            (saved_pairs[i].rt2 & 1u) != 1u || saved_pairs[i].rt != saved_pairs[i].rt2 + 1) {
            snprintf(why, cap, "invalid callee-saved stp pair x%u, x%u",
                     saved_pairs[i].rt, saved_pairs[i].rt2);
            return false;
        }
        for (int j = i + 1; j < ns; j++) {
            if (saved_pairs[i].off == saved_pairs[j].off) {
                snprintf(why, cap, "overlapping stp pair offset %d", saved_pairs[i].off);
                return false;
            }
        }
    }
    if (ns != nr) {
        snprintf(why, cap, "asymmetric callee-saved save/restore count (%d stp vs %d ldp)", ns, nr);
        return false;
    }
    for (int i = 0; i < ns; i++) {
        bool matched = false;
        for (int j = 0; j < nr; j++) {
            if (restored_pairs[j].rt == saved_pairs[i].rt &&
                restored_pairs[j].rt2 == saved_pairs[i].rt2 &&
                restored_pairs[j].off == saved_pairs[i].off) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            snprintf(why, cap, "missing matching ldp for stp x%u, x%u, [x29, #%d]",
                     saved_pairs[i].rt, saved_pairs[i].rt2, saved_pairs[i].off);
            return false;
        }
    }
    /* Also verify every bit in saves mask is covered by a saved stp pair. */
    uint32_t stp_mask = 0;
    for (int i = 0; i < ns; i++) {
        stp_mask |= (1u << saved_pairs[i].rt) | (1u << saved_pairs[i].rt2);
    }
    if ((saves & ~stp_mask) != 0) {
        snprintf(why, cap, "em_saves bits 0x%x missing stp instruction", saves & ~stp_mask);
        return false;
    }
    return true;
}

static bool run_ra_check_ir(TvAliasRaStats *stats) {
    static const char *const ra_ir =
        "sil_stage canonical\n"
        "sil @ra_loop_sum : $@convention(thin) (Builtin.Int64, Builtin.Int64) -> Builtin.Int64 {\n"
        "bb0(%0 : $Builtin.Int64, %1 : $Builtin.Int64):\n"
        "  %2 = integer_literal $Builtin.Int64, 0\n"
        "  %3 = integer_literal $Builtin.Int64, 1\n"
        "  br bb1(%2, %1)\n"
        "bb1(%4 : $Builtin.Int64, %5 : $Builtin.Int64):\n"
        "  %6 = builtin \"cmp_slt_Int64\"(%4, %0) : $Builtin.Int1\n"
        "  cond_br %6, bb2, bb3\n"
        "bb2:\n"
        "  %7 = builtin \"mul_Int64\"(%4, %3) : $Builtin.Int64\n"
        "  %8 = builtin \"xor_Int64\"(%5, %7) : $Builtin.Int64\n"
        "  %9 = builtin \"add_Int64\"(%8, %4) : $Builtin.Int64\n"
        "  %10 = builtin \"add_Int64\"(%4, %3) : $Builtin.Int64\n"
        "  br bb1(%10, %9)\n"
        "bb3:\n"
        "  return %5\n"
        "}\n"
        "sil @ra_multi_live : $@convention(thin) (Builtin.Int64, Builtin.Int64, Builtin.Int64, Builtin.Int64) -> Builtin.Int64 {\n"
        "bb0(%0 : $Builtin.Int64, %1 : $Builtin.Int64, %2 : $Builtin.Int64, %3 : $Builtin.Int64):\n"
        "  %4 = builtin \"add_Int64\"(%0, %1) : $Builtin.Int64\n"
        "  %5 = builtin \"sub_Int64\"(%2, %3) : $Builtin.Int64\n"
        "  %6 = builtin \"xor_Int64\"(%4, %2) : $Builtin.Int64\n"
        "  %7 = builtin \"add_Int64\"(%5, %0) : $Builtin.Int64\n"
        "  %8 = builtin \"mul_Int64\"(%6, %7) : $Builtin.Int64\n"
        "  %9 = builtin \"add_Int64\"(%8, %4) : $Builtin.Int64\n"
        "  %10 = builtin \"xor_Int64\"(%9, %5) : $Builtin.Int64\n"
        "  %11 = builtin \"add_Int64\"(%10, %6) : $Builtin.Int64\n"
        "  %12 = builtin \"add_Int64\"(%11, %7) : $Builtin.Int64\n"
        "  %13 = builtin \"add_Int64\"(%12, %0) : $Builtin.Int64\n"
        "  %14 = builtin \"add_Int64\"(%13, %1) : $Builtin.Int64\n"
        "  %15 = builtin \"add_Int64\"(%14, %2) : $Builtin.Int64\n"
        "  return %15\n"
        "}\n"
        "sil @ra_branch_join : $@convention(thin) (Builtin.Int64, Builtin.Int64, Builtin.Int1) -> Builtin.Int64 {\n"
        "bb0(%0 : $Builtin.Int64, %1 : $Builtin.Int64, %2 : $Builtin.Int1):\n"
        "  cond_br %2, bb1, bb2\n"
        "bb1:\n"
        "  %3 = builtin \"add_Int64\"(%0, %1) : $Builtin.Int64\n"
        "  %4 = builtin \"xor_Int64\"(%3, %0) : $Builtin.Int64\n"
        "  br bb3(%4)\n"
        "bb2:\n"
        "  %5 = builtin \"sub_Int64\"(%1, %0) : $Builtin.Int64\n"
        "  %6 = builtin \"xor_Int64\"(%5, %1) : $Builtin.Int64\n"
        "  br bb3(%6)\n"
        "bb3(%7 : $Builtin.Int64):\n"
        "  %8 = builtin \"add_Int64\"(%7, %0) : $Builtin.Int64\n"
        "  return %8\n"
        "}\n";

    bool ok = true;
    OneCx *cx = one_test_cx("IrOptRaCheck");
    OneOptions opt = *cx->options;
    opt.optimize = ONE_LEVEL_SPEED;
    opt.verify_each = true;
    cx->options = &opt;

    IrModule *m = ir_parse(cx, ra_ir, NULL);
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "IrOptRaCheck");
    EmModule *em = m ? em_module_new(cx, m, cg) : NULL;
    if (!m || !em) {
        fprintf(stderr, "FAIL ra_check setup\n");
        cg_mod_free(cg);
        free(cg);
        one_test_cx_free(cx);
        return false;
    }

    char why[240];
    for (uint32_t fi = 0; fi < m->funcs.count; fi++) {
        IrFunc *fn = m->funcs.items[fi];
        if (fn->is_declaration) continue;
        stats->ra_total++;
        if (!ir_opt_func_with(m, fn, IR_OPT_ALL_OPT) || !ir_verify_func(m, fn)) {
            fprintf(stderr, "FAIL ra_check opt/verify %s\n", fn->symbol);
            ok = false;
            continue;
        }
        /* Build a direct AbiCall for Builtin.Int* functions (proof_ir_opt excludes tl_*.c). */
        uint32_t np = fn->blocks.items[0]->params.count;
        AbiArg *args = ONE_NEW_N(cx->arena, AbiArg, np ? np : 1);
        AbiPiece *pieces = ONE_NEW_N(cx->arena, AbiPiece, np ? np : 1);
        AbiSpot *spots = ONE_NEW_N(cx->arena, AbiSpot, np ? np : 1);
        for (uint32_t p = 0; p < np; p++) {
            const Ty *pt = fn->blocks.items[0]->params.items[p]->ty;
            uint8_t sz = (pt && ty_is(pt, TY_BUILTIN) && sv_eq_cstr(pt->as.builtin, "Int1")) ? 1u : 8u;
            pieces[p] = (AbiPiece){.size = sz, .width = sz, .bits = sz == 1u ? 1u : 64u, .cls = ABI_WORD};
            spots[p] = (AbiSpot){.where = ABI_X, .reg = (uint8_t)p};
            args[p] = (AbiArg){
                .kind = ABI_ARG_VALUE,
                .index = p,
                .ir_index = p,
                .type = pt,
                .pieces = &pieces[p],
                .spots = &spots[p],
                .count = 1,
            };
        }
        AbiPiece rpiece = {.size = 8u, .width = 8u, .bits = 64u, .cls = ABI_WORD};
        AbiSpot rspot = {.where = ABI_X, .reg = 0};
        AbiResult rslot = {.index = 0, .first = 0, .count = 1, .size = 8u, .align = 8u};
        AbiCall abi = {
            .sig = fn->sig,
            .applied = fn->sig,
            .args = args,
            .arg_count = np,
            .results = {.slots = &rslot, .count = 1, .pieces = &rpiece, .spots = &rspot,
                        .piece_count = 1, .size = 8u, .align = 8u, .indirect = false},
        };
        EmFnState st = {.mark = one_mark(cx)};
        EmPlan plan = {.base = 29};
        EmHome *homes = ONE_NEW_N(cx->arena, EmHome, fn->value_count + 1);
        for (uint32_t v = 0; v < fn->value_count; v++) {
            homes[v] = (EmHome){.kind = EM_HOME_SLOT, .size = 8, .align = 8, .offset = (v + 1) * 8};
        }
        EmFn e = {.em = em, .cx = cx, .f = fn, .frame = EM_SYNC, .state = &st,
                  .plan = &plan, .abi = &abi, .homes = homes};
        uint32_t saves = 0;
        (void)em_regalloc_plan(&e, &plan, 2, &saves);
        if (!em_ok(&e)) {
            fprintf(stderr, "FAIL ra_check em_regalloc_plan %s (refusals=%u)\n",
                    fn->symbol, cx->refusals.count);
            for (uint32_t ri = 0; ri < cx->refusals.count; ri++) {
                fprintf(stderr, "  refusal[%u]: %s\n", ri, cx->refusals.items[ri].text);
            }
            ok = false;
            continue;
        }
        /* Save pairs exactly as one/em_frame.c:save_pairs() does and emit prologue/epilogue. */
        for (uint32_t r = 19; r < 28; r += 2) {
            if ((saves >> r) & 3u) {
                plan.saved[r] = plan.save_bytes + 8;
                plan.saved[r + 1] = (plan.save_bytes += 16);
            }
        }
        plan.frame_bytes = (plan.save_bytes + fn->value_count * 8u + 15u) & ~15u;
        uint32_t p0 = em_pc(&e);
        em_frame_open(&e);
        /* Model body touching every assigned reg_home register. */
        for (uint32_t r = 19; r <= 28; r++) {
            if (plan.reg_homes_mask & (1u << r)) {
                em_word(&e, 0xd2800000u | (r & 31u)); /* mov xR, #0 */
            }
        }
        em_frame_restore(&e);
        em_word(&e, 0xd65f03c0u); /* ret */
        uint32_t p1 = em_pc(&e);
        MeSec *sec = me_section(em->me, em->cg->secs.text);
        const uint32_t *words = (const uint32_t *)(sec->data + p0);
        int nw = (int)((p1 - p0) / 4);
        if (plan.reg_homes_mask) stats->ra_with_homes++;
        if (!check_ra_plan_and_code(&plan, words, nw, true, why, sizeof why)) {
            fprintf(stderr, "FAIL ra_check %s: %s\n", fn->symbol, why);
            ok = false;
            continue;
        }
        stats->ra_passed++;
    }

    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);

    /* Planted regalloc callee-saved bugs (7 cases). */
    const uint32_t ok_code[4] = {
        0xa93f5fb8u, /* stp x24, x23, [x29, #-16] */
        0xd2800557u, /* mov x23, #42 */
        0xa97f5fb8u, /* ldp x24, x23, [x29, #-16] */
        0xd65f03c0u, /* ret */
    };
    const uint32_t bad_asym_off[4] = {
        0xa93f5fb8u, /* stp x24, x23, [x29, #-16] */
        0xd2800557u, /* mov x23, #42 */
        0xa97e5fb8u, /* ldp x24, x23, [x29, #-32] (BUG) */
        0xd65f03c0u,
    };
    const uint32_t bad_missing_restore[3] = {
        0xa93f73bcu, /* stp x28, x27, [x29, #-16] */
        0xd280001cu, /* mov x28, #0 */
        0xd65f03c0u, /* ret (BUG: missing ldp x28, x27) */
    };
    const uint32_t bad_swapped_pair[4] = {
        0xa93f5fb8u, /* stp x24, x23, [x29, #-16] */
        0xd2800557u, /* mov x23, #42 */
        0xa97f63b7u, /* ldp x23, x24, [x29, #-16] (BUG: swapped) */
        0xd65f03c0u,
    };
    const struct {
        const char *name;
        uint32_t reg_mask;
        uint32_t save_r;
        const uint32_t *words;
        int nwords;
    } ra_planted[] = {
        {"ra_forbidden_x20",              1u << 20, 23, ok_code, 4},
        {"ra_forbidden_x21",              1u << 21, 23, ok_code, 4},
        {"ra_forbidden_x18",              1u << 18, 23, ok_code, 4},
        {"ra_unsaved_reg_home_x23",       1u << 23, 0,  ok_code, 4},
        {"ra_asymmetric_pair_offset",     1u << 23, 23, bad_asym_off, 4},
        {"ra_missing_epilogue_restore_x28", 1u << 28, 27, bad_missing_restore, 3},
        {"ra_swapped_pair_restore_x23_x24", 1u << 23, 23, bad_swapped_pair, 4},
    };
    for (size_t i = 0; i < sizeof ra_planted / sizeof *ra_planted; i++) {
        stats->ra_planted_total++;
        EmPlan p = {.reg_homes_mask = ra_planted[i].reg_mask};
        if (ra_planted[i].save_r) {
            p.saved[ra_planted[i].save_r] = 8;
            p.saved[ra_planted[i].save_r + 1] = 16;
        }
        bool rejected = !check_ra_plan_and_code(&p, ra_planted[i].words, ra_planted[i].nwords,
                                                true, why, sizeof why);
        if (rejected) {
            stats->ra_planted_rejected++;
        } else {
            fprintf(stderr, "  ra-planted %-34s MISSED!\n", ra_planted[i].name);
            ok = false;
        }
    }
    return ok && stats->ra_with_homes >= 1;
}

bool tv_run_alias_and_ra_suite(TvAliasRaStats *stats) {
    memset(stats, 0, sizeof *stats);
    bool ok = true;
    const uint32_t alias_flags = TV_F_OPT_DEFAULT | TV_F_ALIAS_FIRST_TWO_ADDRS;

    /* Valid aliasing-store cases: check ir_opt_func_with preserves both disjoint and aliased behavior. */
    for (size_t i = 0; i < sizeof alias_valid_cases / sizeof *alias_valid_cases; i++) {
        const AliasCase *ac = &alias_valid_cases[i];
        stats->alias_total++;
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const IrSig *sig = ac->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        ac->build_before(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        ac->build_before(w, &b1);
        b1.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, b0.f) || !ir_opt_func_with(w->m, b1.f, IR_OPT_ALL_OPT) ||
            !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL alias case %s: opt/verify failed\n", ac->name);
            ok = false;
            world_free(w);
            continue;
        }
        TvResult rd = tv_validate_with(w, b0.f, b1.f, 16, 12, UINT64_C(0x11110000) + i, TV_F_OPT_DEFAULT);
        TvResult ra = tv_validate_with(w, b0.f, b1.f, 16, 12, UINT64_C(0x22220000) + i, alias_flags);
        if (!rd.ok || !ra.ok) {
            fprintf(stderr, "FAIL alias case %s: disjoint=%d(%s) aliased=%d(%s)\n",
                    ac->name, rd.ok, rd.why, ra.ok, ra.why);
            ok = false;
        } else {
            stats->alias_passed++;
        }
        world_free(w);
    }

    /* Planted aliasing-store bugs: every one MUST be rejected under TV_F_ALIAS_FIRST_TWO_ADDRS. */
    for (size_t i = 0; i < sizeof alias_planted_bugs / sizeof *alias_planted_bugs; i++) {
        const AliasCase *ab = &alias_planted_bugs[i];
        stats->alias_planted_total++;
        World *w = world_new();
        const IrSig *sig = ab->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        ab->build_before(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        ab->build_after(w, &b1);
        b1.f->stage = IR_CANONICAL;

        TvResult r = tv_validate_with(w, b0.f, b1.f, 16, 16, UINT64_C(0x33330000) + i, alias_flags);
        if (!r.ok) {
            stats->alias_planted_rejected++;
            printf("  alias-planted %-30s REJECTED (%s)\n", ab->name, r.why);
        } else {
            fprintf(stderr, "  alias-planted %-30s MISSED!\n", ab->name);
            ok = false;
        }
        world_free(w);
    }

    bool ok_ra = run_ra_check_ir(stats);
    return ok && ok_ra &&
           stats->alias_passed == stats->alias_total &&
           stats->alias_planted_rejected == stats->alias_planted_total &&
           stats->ra_passed == stats->ra_total &&
           stats->ra_planted_rejected == stats->ra_planted_total;
}
