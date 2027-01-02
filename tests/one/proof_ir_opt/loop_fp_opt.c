/*
 * loop_fp_opt.c: soundness and refusal unit tests for one/ir_opt_loop_fp.c.
 *
 * Exercises:
 *   - Hoisting inline-lowered Array<Double> native+uniqueness checks past pure
 *     float-literal calls and disjoint read-only Array getter slow paths.
 *   - Versioned rapid_fp_dot_FPIEEE64 / rapid_fp_dot_FPIEEE32 lowering with
 *     exact preheader guards and unmodified fallback loops.
 *   - Fused rapid_fp_matvec_FPIEEE64 lowering (requiring unique hoisted output
 *     distinct from mat/vec, zero init sum, and overflow-free m*n <= mat.count).
 *   - Fused rapid_fp_affine_map_FPIEEE64 lowering (dst[i] = src[i] * a + b).
 *   - Negative refusal cases verifying unsound transforms never fire.
 */
#include "ir_opt_loop_fp.h"
#include "ir_opt_loop.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

typedef struct LfpEnv {
    const Ty *i64_ty;
    const Ty *i1_ty;
    const Ty *rp_ty;
    const Ty *f64_ty;
    const Ty *f32_ty;
    const Ty *int_ty;
    const Ty *dbl_ty;
    const Ty *flt_ty;
    const Ty *arr_f64;
    const Ty *arr_f32;
    const Dcl *f_int;
    const Dcl *f_dbl;
    const Dcl *f_flt;
    const Dcl *f_buf;
    const Dcl *f_stor;
    const Dcl *f_raw;
} LfpEnv;

static LfpEnv make_env(World *w) {
    LfpEnv e = {0};
    e.i64_ty = ty_builtin(w->cx, "Int64");
    e.i1_ty = ty_builtin(w->cx, "Int1");
    e.rp_ty = ty_builtin(w->cx, "RawPointer");
    e.f64_ty = ty_builtin(w->cx, "FPIEEE64");
    e.f32_ty = ty_builtin(w->cx, "FPIEEE32");
    e.int_ty = tv_swift_value_struct(w, "Int", e.i64_ty, &e.f_int);
    e.dbl_ty = tv_swift_value_struct(w, "Double", e.f64_ty, &e.f_dbl);
    e.flt_ty = tv_swift_value_struct(w, "Float", e.f32_ty, &e.f_flt);
    e.arr_f64 = tv_swift_array_type(w, e.dbl_ty, &e.f_buf, &e.f_stor, &e.f_raw);
    e.arr_f32 = tv_swift_array_type(w, e.flt_ty, &e.f_buf, &e.f_stor, &e.f_raw);
    return e;
}

static IrValue *emit_bi(IrB *b, const char *name, const Ty *ty,
                        IrValue *const *ops, uint32_t n) {
    IrInst *i = irb_inst(b, IR_BUILTIN_OP, ops, n,
                         &(IrAttrs){.text = sv_from_cstr(name)}, &ty, 1);
    return i->results[0];
}

static IrValue *emit_flit(IrB *b, const Ty *fp_ty, uint64_t bits) {
    return irb_float(b, fp_ty, bits);
}

static uint32_t count_bi(const IrFunc *f, const char *name) {
    uint32_t n = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *i = f->blocks.items[bi]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, name)) n++;
        }
    }
    return n;
}

static bool run_pass_and_verify(World *w, IrFunc *f, const char *label) {
    Arena a;
    arena_init(&a, 32u * 1024u);
    (void)ir_opt_loop_fp_pass(w->m, f, &a);
    arena_free(&a);
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "FAIL loop_fp_opt verify %s: %s\n", label,
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "(no msg)");
        return false;
    }
    return true;
}

/* Build a preheader read-only Array native check diamond returning (base_rp, count). */
enum HeaderCase {
    HDR_SLOT, HDR_VALUE, HDR_FIELD, HDR_EDGE, HDR_SHARED, HDR_DIFFERENT, HDR_CARRIED,
    HDR_TRAP, HDR_NONNULL, HDR_OFFSET, HDR_EFFECT, HDR_SIZE
};

static void emit_ro_preheader(IrB *b, const LfpEnv *e, IrValue *arr_slot,
                              IrBlock *next_bb, IrValue **base_out, IrValue **cnt_out,
                              enum HeaderCase test) {
    IrBlock *nat = irb_block(b);
    IrBlock *slow = test == HDR_EDGE ? NULL : irb_block(b);
    *base_out = irb_param(b, next_bb, e->rp_ty, false, IR_NONE);
    *cnt_out = irb_param(b, next_bb, e->i64_ty, false, IR_NONE);

    IrValue *ba = irb_field(b, arr_slot, e->f_buf);
    IrValue *sa = irb_field(b, ba, e->f_stor);
    IrValue *ra = irb_field(b, sa, e->f_raw);
    IrValue *bits;
    if (arr_slot->is_addr) {
        IrValue *rp = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &ra, 1, NULL, NULL, 0)->results[0];
        IrValue *pa = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, rp, e->i64_ty);
        bits = irb_load(b, pa, IR_F_TRIVIAL);
    } else bits = emit_bi(b, "castBitPatternFromBridgeObject", e->i64_ty, &ra, 1);
    IrValue *zero = irb_int(b, e->i64_ty, 0);
    IrValue *nmask = irb_int(b, e->i64_ty, (int64_t)UINT64_C(0xC000000000000001));
    IrValue *fl = emit_bi(b, "and_Int64", e->i64_ty, (IrValue *const[]){bits, nmask}, 2);
    IrValue *ht = emit_bi(b, "cmp_ne_Int64", e->i1_ty, (IrValue *const[]){fl, zero}, 2);
    IrValue *isn = emit_bi(b, "cmp_eq_Int64", e->i1_ty, (IrValue *const[]){bits, zero}, 2);
    IrValue *nn = emit_bi(b, "or_Int1", e->i1_ty, (IrValue *const[]){ht, isn}, 2);
    if (slow) irb_cond_br(b, nn, slow, nat);
    else {
        IrValue *null = emit_bi(b, "inttoptr_RawPointer", e->rp_ty, &zero, 1);
        IrSucc edges[] = {{next_bb, 1, 2}, {nat, 3, 0}};
        irb_inst(b, IR_COND_BR_OP, (IrValue *[]){nn, null, zero}, 3,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    }

    irb_at(b, nat);
    IrValue *pm = irb_int(b, e->i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
    IrValue *pi = emit_bi(b, "and_Int64", e->i64_ty, (IrValue *const[]){bits, pm}, 2);
    IrValue *ptr = emit_bi(b, "inttoptr_RawPointer", e->rp_ty, &pi, 1);
    IrValue *o16 = irb_int(b, e->i64_ty, test == HDR_OFFSET ? 24 : 16);
    IrValue *crp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){ptr, o16}, 2, NULL, NULL, 0)->results[0];
    IrValue *cad = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, crp, e->i64_ty);
    IrValue *cnt = irb_load(b, cad, IR_F_TRIVIAL);
    IrValue *o32 = irb_int(b, e->i64_ty, 32);
    IrValue *brp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){ptr, o32}, 2, NULL, NULL, 0)->results[0];
    if (test == HDR_TRAP) irb_cond_fail(b, irb_int(b, e->i1_ty, 1), "native");
    irb_br(b, next_bb, (IrValue *const[]){brp, cnt}, 2);

    if (!slow) return;
    irb_at(b, slow);
    if (test == HDR_EFFECT) irb_cond_fail(b, irb_int(b, e->i1_ty, 1), "slow");
    IrValue *val = test == HDR_NONNULL ? irb_int(b, e->i64_ty, 32) : zero;
    IrValue *null_rp = emit_bi(b, "inttoptr_RawPointer", e->rp_ty, &val, 1);
    irb_br(b, next_bb, (IrValue *const[]){null_rp, zero}, 2);
}

/* Build a preheader unique Array native+unique check diamond returning (base_rp, count). */
static void emit_mut_guard_form(IrB *b, const LfpEnv *e, IrValue *arr_slot, IrBlock *slow,
                                IrValue **base_out, IrValue **cnt_out, bool native, bool split) {
    IrBlock *nat = irb_block(b);
    IrValue *ba = irb_field(b, arr_slot, e->f_buf);
    IrValue *sa = irb_field(b, ba, e->f_stor);
    IrValue *ra = irb_field(b, sa, e->f_raw);
    IrValue *rp = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &ra, 1, NULL, NULL, 0)->results[0];
    IrValue *pa = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, rp, e->i64_ty);
    IrValue *bits = irb_load(b, pa, IR_F_TRIVIAL);
    if (!native) {
        IrBlock *uniq = irb_block(b);
        IrValue *zero = irb_int(b, e->i64_ty, 0);
        IrValue *nmask = irb_int(b, e->i64_ty, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *fl = emit_bi(b, "and_Int64", e->i64_ty, (IrValue *const[]){bits, nmask}, 2);
        IrValue *ht = emit_bi(b, "cmp_ne_Int64", e->i1_ty, (IrValue *const[]){fl, zero}, 2);
        IrValue *isn = emit_bi(b, "cmp_eq_Int64", e->i1_ty, (IrValue *const[]){bits, zero}, 2);
        IrValue *nn = emit_bi(b, "or_Int1", e->i1_ty, (IrValue *const[]){ht, isn}, 2);
        irb_cond_br(b, nn, slow, uniq);
        irb_at(b, uniq);
    } else if (split) {
        IrBlock *check = irb_block(b);
        irb_br(b, check, NULL, 0);
        irb_at(b, check);
    }
    IrValue *iu = irb_inst(b, IR_IS_UNIQUE_OP, &ra, 1, NULL, NULL, 0)->results[0];
    irb_cond_br(b, iu, nat, slow);

    irb_at(b, nat);
    IrValue *pm = irb_int(b, e->i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
    IrValue *pi = emit_bi(b, "and_Int64", e->i64_ty, (IrValue *const[]){bits, pm}, 2);
    IrValue *ptr = emit_bi(b, "inttoptr_RawPointer", e->rp_ty, &pi, 1);
    IrValue *o16 = irb_int(b, e->i64_ty, 16);
    IrValue *crp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){ptr, o16}, 2, NULL, NULL, 0)->results[0];
    IrValue *cad = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, crp, e->i64_ty);
    IrValue *cnt = irb_load(b, cad, IR_F_TRIVIAL);
    IrValue *o32 = irb_int(b, e->i64_ty, 32);
    IrValue *brp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){ptr, o32}, 2, NULL, NULL, 0)->results[0];
    *base_out = brp;
    *cnt_out = cnt;
}

static void emit_mut_guard(IrB *b, const LfpEnv *e, IrValue *arr_slot, IrBlock *slow,
                           IrValue **base_out, IrValue **cnt_out, bool native) {
    emit_mut_guard_form(b, e, arr_slot, slow, base_out, cnt_out, native, false);
}

static void emit_mut_preheader(IrB *b, const LfpEnv *e, IrValue *arr_slot,
                               IrBlock *next_bb, IrValue **base_out, IrValue **cnt_out) {
    IrBlock *slow = irb_block(b);
    *base_out = irb_param(b, next_bb, e->rp_ty, false, IR_NONE);
    *cnt_out = irb_param(b, next_bb, e->i64_ty, false, IR_NONE);

    IrValue *brp, *cnt;
    IrValue *zero = irb_int(b, e->i64_ty, 0);
    emit_mut_guard(b, e, arr_slot, slow, &brp, &cnt, false);
    irb_br(b, next_bb, (IrValue *const[]){brp, cnt}, 2);

    irb_at(b, slow);
    IrValue *null_rp = emit_bi(b, "inttoptr_RawPointer", e->rp_ty, &zero, 1);
    irb_br(b, next_bb, (IrValue *const[]){null_rp, zero}, 2);
}

static IrFunc *decl_getter(World *w, const LfpEnv *e, const Ty *arr_ty, const Ty *elem_ty) {
    return declare(w, "$sSayxSicig", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD,
        .params = {slot(e->int_ty, IR_IN_TRIVIAL), slot(arr_ty, IR_IN_TRIVIAL)},
        .results = {slot(elem_ty, IR_OUT_TRIVIAL)}
    }), NULL);
}

static IrFunc *decl_ext_call(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
}

/* Builds a canonical dot-product function (f64 or f32) with optional extra call for negative test. */
static IrFunc *build_dot_fn(World *w, const LfpEnv *e, const char *name, bool is_f64, bool add_call) {
    const Ty *elem_ty = is_f64 ? e->dbl_ty : e->flt_ty;
    const Ty *fp_ty = is_f64 ? e->f64_ty : e->f32_ty;
    const Ty *arr_ty = is_f64 ? e->arr_f64 : e->arr_f32;
    const Dcl *f_fp = is_f64 ? e->f_dbl : e->f_flt;
    const char *fmul = is_f64 ? "fmul_FPIEEE64" : "fmul_FPIEEE32";
    const char *fadd = is_f64 ? "fadd_FPIEEE64" : "fadd_FPIEEE32";
    IrFunc *getter = decl_getter(w, e, arr_ty, elem_ty);
    IrFunc *ext = add_call ? decl_ext_call(w, "side_effect") : NULL;

    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(arr_ty, IR_IN_TRIVIAL), slot(arr_ty, IR_IN_TRIVIAL),
                   slot(e->int_ty, IR_IN_TRIVIAL), slot(e->int_ty, IR_IN_TRIVIAL)},
        .results = {slot(elem_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrFunc *f = b.f;
    IrValue *pa = b.block->params.items[0], *pb = b.block->params.items[1];
    IrValue *prow = b.block->params.items[2], *pn = b.block->params.items[3];

    IrValue *sa = irb_alloc_stack(&b, arr_ty, 0), *sb = irb_alloc_stack(&b, arr_ty, 0);
    IrValue *j_slot = irb_alloc_stack(&b, e->int_ty, 0);
    IrValue *sum_slot = irb_alloc_stack(&b, elem_ty, 0);
    irb_store(&b, pa, sa, IR_F_TRIVIAL);
    irb_store(&b, pb, sb, IR_F_TRIVIAL);
    IrValue *z64 = irb_int(&b, e->i64_ty, 0);
    irb_store(&b, irb_struct(&b, e->int_ty, &z64, 1), j_slot, IR_F_TRIVIAL);
    IrValue *zfp = emit_flit(&b, fp_ty, 0);
    irb_store(&b, irb_struct(&b, elem_ty, &zfp, 1), sum_slot, IR_F_TRIVIAL);
    IrValue *row_w = irb_field(&b, prow, e->f_int);

    IrBlock *ph2 = irb_block(&b), *ph_done = irb_block(&b), *hdr = irb_block(&b), *body = irb_block(&b);
    IrBlock *fast_a = irb_block(&b), *slow_a = irb_block(&b), *cont_a = irb_block(&b);
    IrBlock *fast_b = irb_block(&b), *slow_b = irb_block(&b), *back = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);

    IrValue *a_base = NULL, *a_cnt = NULL, *b_base = NULL, *b_cnt = NULL;
    emit_ro_preheader(&b, e, sa, ph2, &a_base, &a_cnt, HDR_SLOT);
    irb_at(&b, ph2);
    emit_ro_preheader(&b, e, sb, ph_done, &b_base, &b_cnt, HDR_SLOT);
    irb_at(&b, ph_done);
    irb_br(&b, hdr, NULL, 0);

    irb_at(&b, hdr);
    IrValue *jv = irb_field(&b, irb_load(&b, j_slot, IR_F_TRIVIAL), e->f_int);
    IrValue *nw = irb_field(&b, pn, e->f_int);
    IrValue *lt = emit_bi(&b, "cmp_slt_Int64", e->i1_ty, (IrValue *const[]){jv, nw}, 2);
    irb_cond_br(&b, lt, body, exit_bb);

    irb_at(&b, body);
    if (ext) irb_apply(&b, irb_func_ref(&b, ext), NULL, NULL, 0, 0);
    IrValue *j1 = irb_field(&b, irb_load(&b, j_slot, IR_F_TRIVIAL), e->f_int);
    IrValue *idx_a = emit_bi(&b, "add_Int64", e->i64_ty, (IrValue *const[]){row_w, j1}, 2);
    IrValue *ooba = emit_bi(&b, "cmp_uge_Int64", e->i1_ty, (IrValue *const[]){idx_a, a_cnt}, 2);
    irb_cond_br(&b, ooba, slow_a, fast_a);

    irb_at(&b, fast_a);
    IrValue *ea_b = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, a_base, elem_ty);
    IrValue *va = irb_load(&b, irb_index_addr(&b, ea_b, idx_a), IR_F_TRIVIAL);
    irb_br(&b, cont_a, &va, 1);

    irb_at(&b, slow_a);
    IrValue *ga = irb_apply(&b, irb_func_ref(&b, getter), NULL,
                            (IrValue *const[]){irb_struct(&b, e->int_ty, &idx_a, 1), pa}, 2, 0);
    irb_br(&b, cont_a, &ga, 1);

    IrValue *ra = irb_param(&b, cont_a, elem_ty, false, IR_NONE);
    irb_at(&b, cont_a);
    IrValue *j2 = irb_field(&b, irb_load(&b, j_slot, IR_F_TRIVIAL), e->f_int);
    IrValue *oobb = emit_bi(&b, "cmp_uge_Int64", e->i1_ty, (IrValue *const[]){j2, b_cnt}, 2);
    irb_cond_br(&b, oobb, slow_b, fast_b);

    irb_at(&b, fast_b);
    IrValue *eb_b = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, b_base, elem_ty);
    IrValue *vb = irb_load(&b, irb_index_addr(&b, eb_b, j2), IR_F_TRIVIAL);
    irb_br(&b, back, &vb, 1);

    irb_at(&b, slow_b);
    IrValue *gb = irb_apply(&b, irb_func_ref(&b, getter), NULL,
                            (IrValue *const[]){irb_struct(&b, e->int_ty, &j2, 1), pb}, 2, 0);
    irb_br(&b, back, &gb, 1);

    IrValue *rb = irb_param(&b, back, elem_ty, false, IR_NONE);
    irb_at(&b, back);
    IrValue *pr = emit_bi(&b, fmul, fp_ty, (IrValue *const[]){irb_field(&b, ra, f_fp), irb_field(&b, rb, f_fp)}, 2);
    IrValue *os = irb_field(&b, irb_load(&b, sum_slot, IR_F_TRIVIAL), f_fp);
    IrValue *ns = emit_bi(&b, fadd, fp_ty, (IrValue *const[]){os, pr}, 2);
    irb_store(&b, irb_struct(&b, elem_ty, &ns, 1), sum_slot, IR_F_TRIVIAL);
    IrValue *j3 = irb_field(&b, irb_load(&b, j_slot, IR_F_TRIVIAL), e->f_int);
    IrValue *one = irb_int(&b, e->i64_ty, 1);
    IrValue *nj = emit_bi(&b, "add_Int64", e->i64_ty, (IrValue *const[]){j3, one}, 2);
    irb_store(&b, irb_struct(&b, e->int_ty, &nj, 1), j_slot, IR_F_TRIVIAL);
    irb_br(&b, hdr, NULL, 0);

    irb_at(&b, exit_bb);
    IrValue *res = irb_load(&b, sum_slot, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, sum_slot);
    irb_dealloc_stack(&b, j_slot);
    irb_dealloc_stack(&b, sb);
    irb_dealloc_stack(&b, sa);
    irb_return(&b, res);

    f->stage = IR_CANONICAL;
    ir_preds(f);
    return f;
}

/* Builds a canonical affine-map loop: dst[i] = src[i] * alpha + beta. */
static IrFunc *build_affine_fn(World *w, const LfpEnv *e, const char *name, bool const_alpha) {
    IrFunc *getter = decl_getter(w, e, e->arr_f64, e->dbl_ty);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(e->arr_f64, IR_IN_TRIVIAL), slot(e->arr_f64, IR_IN_TRIVIAL),
                   slot(e->int_ty, IR_IN_TRIVIAL), slot(e->dbl_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrFunc *f = b.f;
    IrValue *psrc = b.block->params.items[0], *pdst = b.block->params.items[1];
    IrValue *pn = b.block->params.items[2], *palpha = b.block->params.items[3];
    IrValue *ssrc = irb_alloc_stack(&b, e->arr_f64, 0), *sdst = irb_alloc_stack(&b, e->arr_f64, 0);
    IrValue *i_slot = irb_alloc_stack(&b, e->int_ty, 0);
    irb_store(&b, psrc, ssrc, IR_F_TRIVIAL);
    irb_store(&b, pdst, sdst, IR_F_TRIVIAL);
    IrValue *z64 = irb_int(&b, e->i64_ty, 0);
    irb_store(&b, irb_struct(&b, e->int_ty, &z64, 1), i_slot, IR_F_TRIVIAL);

    IrBlock *ph2 = irb_block(&b), *ph_done = irb_block(&b), *hdr = irb_block(&b), *body = irb_block(&b);
    IrBlock *src_fast = irb_block(&b), *src_slow = irb_block(&b), *dst_chk = irb_block(&b);
    IrBlock *dst_fast = irb_block(&b), *dst_slow = irb_block(&b), *back = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);

    IrValue *src_base = NULL, *src_cnt = NULL, *dst_base = NULL, *dst_cnt = NULL;
    emit_ro_preheader(&b, e, ssrc, ph2, &src_base, &src_cnt, HDR_SLOT);
    irb_at(&b, ph2);
    emit_mut_preheader(&b, e, sdst, ph_done, &dst_base, &dst_cnt);
    irb_at(&b, ph_done);
    irb_br(&b, hdr, NULL, 0);

    irb_at(&b, hdr);
    IrValue *iv = irb_field(&b, irb_load(&b, i_slot, IR_F_TRIVIAL), e->f_int);
    IrValue *lt = emit_bi(&b, "cmp_slt_Int64", e->i1_ty, (IrValue *const[]){iv, irb_field(&b, pn, e->f_int)}, 2);
    irb_cond_br(&b, lt, body, exit_bb);

    irb_at(&b, body);
    IrValue *i1 = irb_field(&b, irb_load(&b, i_slot, IR_F_TRIVIAL), e->f_int);
    IrValue *oobs = emit_bi(&b, "cmp_uge_Int64", e->i1_ty, (IrValue *const[]){i1, src_cnt}, 2);
    irb_cond_br(&b, oobs, src_slow, src_fast);

    irb_at(&b, src_fast);
    IrValue *es = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, src_base, e->dbl_ty);
    IrValue *vs = irb_load(&b, irb_index_addr(&b, es, i1), IR_F_TRIVIAL);
    irb_br(&b, dst_chk, &vs, 1);

    irb_at(&b, src_slow);
    IrValue *gs = irb_apply(&b, irb_func_ref(&b, getter), NULL,
                            (IrValue *const[]){irb_struct(&b, e->int_ty, &i1, 1), psrc}, 2, 0);
    irb_br(&b, dst_chk, &gs, 1);

    IrValue *rs = irb_param(&b, dst_chk, e->dbl_ty, false, IR_NONE);
    irb_at(&b, dst_chk);
    IrValue *al = const_alpha ? emit_flit(&b, e->f64_ty, UINT64_C(0x3F50624DD2F1A9FC))
                              : irb_field(&b, palpha, e->f_dbl);
    IrValue *be = emit_flit(&b, e->f64_ty, UINT64_C(0x3FF0000000000000));
    IrValue *mu = emit_bi(&b, "fmul_FPIEEE64", e->f64_ty, (IrValue *const[]){irb_field(&b, rs, e->f_dbl), al}, 2);
    IrValue *ad = emit_bi(&b, "fadd_FPIEEE64", e->f64_ty, (IrValue *const[]){mu, be}, 2);
    IrValue *val = irb_struct(&b, e->dbl_ty, &ad, 1);
    IrValue *i2 = irb_field(&b, irb_load(&b, i_slot, IR_F_TRIVIAL), e->f_int);
    IrValue *oobd = emit_bi(&b, "cmp_uge_Int64", e->i1_ty, (IrValue *const[]){i2, dst_cnt}, 2);
    irb_cond_br(&b, oobd, dst_slow, dst_fast);

    irb_at(&b, dst_fast);
    IrValue *ed = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, dst_base, e->dbl_ty);
    irb_store(&b, val, irb_index_addr(&b, ed, i2), IR_F_TRIVIAL);
    irb_br(&b, back, NULL, 0);

    irb_at(&b, dst_slow);
    irb_cond_fail(&b, irb_int(&b, e->i1_ty, 0), "Index out of range");
    irb_br(&b, back, NULL, 0);

    irb_at(&b, back);
    IrValue *i3 = irb_field(&b, irb_load(&b, i_slot, IR_F_TRIVIAL), e->f_int);
    IrValue *nj = emit_bi(&b, "add_Int64", e->i64_ty, (IrValue *const[]){i3, irb_int(&b, e->i64_ty, 1)}, 2);
    irb_store(&b, irb_struct(&b, e->int_ty, &nj, 1), i_slot, IR_F_TRIVIAL);
    irb_br(&b, hdr, NULL, 0);

    irb_at(&b, exit_bb);
    irb_dealloc_stack(&b, i_slot);
    irb_dealloc_stack(&b, sdst);
    irb_dealloc_stack(&b, ssrc);
    irb_return(&b, NULL);

    f->stage = IR_CANONICAL;
    ir_preds(f);
    return f;
}

enum MapCase { MAP_TYPED, MAP_BYTES, MAP_BIASED, MAP_PICK, MAP_GE, MAP_WRONG_PICK, MAP_STEP, MAP_STRIDE,
               MAP_EFFECT, MAP_TRAP, MAP_STORES, MAP_OVERFLOW, MAP_REDUCTION, MAP_COLLISION,
               MAP_NE, MAP_REVERSE, MAP_WRONG_IV, MAP_COPY, MAP_FILL };

/* Exercise the canonical SSA form independently of collection lowering.
 * The result observes the final induction value, including the zero-trip case. */
static IrFunc *build_map(World *w, const LfpEnv *e, const Ty *ty, const char *name,
                         enum MapCase test, bool fp) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(e->rp_ty, IR_IN_TRIVIAL), slot(e->rp_ty, IR_IN_TRIVIAL),
                   slot(e->i64_ty, IR_IN_TRIVIAL), slot(e->i64_ty, IR_IN_TRIVIAL),
                   slot(ty, IR_IN_TRIVIAL)},
        .results = {slot(e->i64_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, e->i64_ty, false, IR_NONE);
    IrValue *sum = test == MAP_REDUCTION ? irb_param(&b, head, ty, false, IR_NONE) : args[4];
    IrValue *start[] = {args[2], args[4]};
    irb_br(&b, head, start, head->params.count);
    irb_at(&b, head);
    bool invert = test == MAP_BYTES;
    bool reverse = test == MAP_REVERSE;
    const char *predicate = invert ? "cmp_sge_Int64" : reverse ? "cmp_ugt_Int64" :
                            test == MAP_NE ? "cmp_ne_Int64" : "cmp_slt_Int64";
    IrValue *cmp = emit_bi(&b, predicate, e->i1_ty,
                           (IrValue *[]){reverse ? args[3] : iv, reverse ? iv : args[3]}, 2);
    irb_cond_br(&b, cmp, invert ? exit : body, invert ? body : exit);
    irb_at(&b, body);
    IrValue *idx = iv;
    if (test == MAP_BIASED) {
        idx = emit_bi(&b, "add_Int64", e->i64_ty, (IrValue *[]){iv, args[2]}, 2);
        IrValue *oob = emit_bi(&b, "cmp_uge_Int64", e->i1_ty, (IrValue *[]){idx, args[3]}, 2);
        irb_cond_fail(&b, oob, "index");
    }
    IrValue *src;
    if (test == MAP_BYTES || test == MAP_STRIDE) {
        unsigned shift = ty == e->f64_ty || ty == e->i64_ty ? 3 : 2;
        IrValue *sh = irb_int(&b, e->i64_ty, test == MAP_STRIDE ? shift + 1 : shift);
        IrValue *off = emit_bi(&b, "shl_Int64", e->i64_ty, (IrValue *[]){idx, sh}, 2);
        IrValue *p = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){args[1], off}, 2,
                              NULL, NULL, 0)->results[0];
        src = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p, ty);
    } else {
        src = irb_index_addr(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[1], ty), idx);
    }
    IrValue *dst = irb_index_addr(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[0], ty), iv);
    if (test == MAP_COPY || test == MAP_FILL) {
        IrValue *v = test == MAP_COPY ? irb_load(&b, src, IR_F_TRIVIAL) : args[4];
        irb_store(&b, v, dst, IR_F_TRIVIAL);
        IrValue *next = emit_bi(&b, "add_Int64", e->i64_ty,
                                (IrValue *[]){iv, irb_int(&b, e->i64_ty, 1)}, 2);
        irb_br(&b, head, &next, 1);
        irb_at(&b, exit);
        irb_return(&b, iv);
        b.f->stage = IR_CANONICAL;
        ir_preds(b.f);
        return b.f;
    }
    IrValue *a = irb_load(&b, src, IR_F_TRIVIAL);
    IrValue *z = irb_load(&b, dst, IR_F_TRIVIAL);
    const char *mul = fp ? (ty == e->f64_ty ? "fmul_FPIEEE64" : "fmul_FPIEEE32")
                         : (ty == e->i64_ty ? "mul_Int64" : "mul_Int32");
    const char *sub = fp ? (ty == e->f64_ty ? "fsub_FPIEEE64" : "fsub_FPIEEE32")
                         : (ty == e->i64_ty ? "sub_Int64" : "sub_Int32");
    IrValue *x = emit_bi(&b, mul, ty, (IrValue *[]){a, sum}, 2);
    if (test == MAP_EFFECT)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "effect")), NULL, NULL, 0, 0);
    if (test == MAP_TRAP) irb_cond_fail(&b, cmp, "unrelated");
    if (test == MAP_OVERFLOW) {
        const TyElem parts[] = {{.type = ty}, {.type = e->i1_ty}};
        const Ty *pair = ty_tuple(w->cx, parts, 2);
        IrValue *tuple = emit_bi(&b, "sadd_with_overflow_Int64", pair,
                                 (IrValue *[]){a, sum, irb_int(&b, e->i1_ty, 0)}, 3);
        IrValue *bad = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &tuple, 1,
                                &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        irb_cond_fail(&b, bad, "overflow");
    }
    IrValue *v = emit_bi(&b, sub, ty, (IrValue *[]){z, x}, 2);
    IrValue *step = irb_int(&b, e->i64_ty, test == MAP_STEP ? 2 : 1);
    IrValue *next = emit_bi(&b, "add_Int64", e->i64_ty, (IrValue *[]){iv, step}, 2);
    bool forward = test == MAP_GE || test == MAP_WRONG_IV;
    if (test == MAP_PICK || forward || test == MAP_WRONG_PICK) {
        IrBlock *join = irb_block(&b);
        IrValue *step_param = forward ? irb_param(&b, join, e->i64_ty, false, IR_NONE) : NULL;
        IrValue *pick = irb_param(&b, join, ty, false, IR_NONE);
        const char *pred = forward ? "fcmp_oge_FPIEEE64" : fp ? "fcmp_olt_FPIEEE64" : "cmp_slt_Int32";
        IrValue *cond = emit_bi(&b, pred, e->i1_ty, (IrValue *[]){v, a}, 2);
        uint32_t count = join->params.count;
        IrSucc edges[] = {{join, 1, count}, {join, 1 + count, count}};
        IrValue *ops[] = {cond, v, test == MAP_WRONG_PICK ? z : a};
        IrValue *with_step[] = {cond, next, v, test == MAP_WRONG_IV ? iv : next, a};
        irb_inst(&b, IR_COND_BR_OP, forward ? with_step : ops, 1 + count * 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, join);
        v = pick;
        if (forward) next = step_param;
    }
    irb_store(&b, v, dst, IR_F_TRIVIAL);
    if (test == MAP_STORES) irb_store(&b, v, src, IR_F_TRIVIAL);
    irb_br(&b, head, (IrValue *[]){next, v}, head->params.count);
    irb_at(&b, exit);
    irb_return(&b, iv);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

/* A bottom-tested map with two checked edges. Only the selected getter
 * supplies the source lane. The exit can have an unrelated predecessor. */
typedef enum GuardCase {
    GUARD_IV, GUARD_OFFSET, GUARD_EFFECT, GUARD_VARIABLE_TRAP, GUARD_LIVE_OUT,
    GUARD_DUP_STORE, GUARD_WRONG_STEP, GUARD_WRONG_EDGE
} GuardCase;

static void check_guarded_map(TvArrayOptStats *stats, GuardCase test) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    IrB b = begin(w, "guarded_map", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(e.rp_ty, IR_IN_TRIVIAL), slot(e.rp_ty, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.f64_ty, IR_IN_TRIVIAL)},
        .results = {slot(e.i64_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue **a = b.block->params.items;
    IrBlock *pre = irb_block(&b), *head = irb_block(&b), *exit = irb_block(&b);
    IrBlock *get = irb_block(&b), *slow = irb_block(&b), *join = irb_block(&b);
    IrBlock *put = irb_block(&b), *miss = irb_block(&b), *tail = irb_block(&b);
    IrValue *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *lane = irb_param(&b, join, e.f64_ty, false, IR_NONE);
    IrValue *out = irb_param(&b, exit, e.i64_ty, false, IR_NONE);
    IrValue *zero = irb_int(&b, e.i64_ty, 0);
    IrValue *enter = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){zero, a[3]}, 2);
    IrValue *overflow = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){a[2], zero}, 2);
    IrSucc start[] = {{pre, 1, 0}, {exit, 1, 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){enter, zero}, 2,
             &(IrAttrs){.succs = start, .succ_count = 2}, NULL, 0);
    irb_at(&b, pre);
    irb_br(&b, head, &zero, 1);
    irb_at(&b, head);
    IrValue *step = irb_int(&b, e.i64_ty, test == GUARD_WRONG_STEP ? 2 : 1);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, step}, 2);
    IrValue *idx = irb_field(&b, irb_struct(&b, e.int_ty, &iv, 1), e.f_int);
    if (test != GUARD_IV) idx = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){a[4], idx}, 2);
    irb_cond_fail(&b, overflow, "overflow");
    IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){idx, a[2]}, 2);
    irb_cond_br(&b, bad, slow, get);
    irb_at(&b, slow);
    irb_br(&b, join, &a[5], 1);
    irb_at(&b, get);
    IrValue *src = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, a[1], e.f64_ty);
    IrValue *v = irb_load(&b, irb_index_addr(&b, src, idx), IR_F_TRIVIAL);
    irb_br(&b, join, &v, 1);
    irb_at(&b, join);
    IrValue *prod = emit_bi(&b, "fmul_FPIEEE64", e.f64_ty, (IrValue *[]){a[5], lane}, 2);
    if (test == GUARD_EFFECT)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
    if (test == GUARD_VARIABLE_TRAP)
        irb_cond_fail(&b, emit_bi(&b, "cmp_eq_Int64", e.i1_ty, (IrValue *[]){iv, a[4]}, 2), "stop");
    IrValue *late = emit_bi(&b, test == GUARD_WRONG_EDGE ? "cmp_ult_Int64" : "cmp_uge_Int64",
                            e.i1_ty, (IrValue *[]){iv, a[3]}, 2);
    irb_cond_br(&b, late, miss, put);
    irb_at(&b, miss);
    irb_br(&b, tail, NULL, 0);
    irb_at(&b, put);
    IrValue *dst = irb_index_addr(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, a[0], e.f64_ty), iv);
    IrValue *old = irb_load(&b, dst, IR_F_TRIVIAL);
    IrValue *sum = emit_bi(&b, "fadd_FPIEEE64", e.f64_ty, (IrValue *[]){old, prod}, 2);
    irb_store(&b, sum, dst, IR_F_TRIVIAL);
    if (test == GUARD_DUP_STORE) irb_store(&b, prod, dst, IR_F_TRIVIAL);
    irb_br(&b, tail, NULL, 0);
    irb_at(&b, tail);
    IrValue *more = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){next, a[3]}, 2);
    IrSucc end[] = {{head, 1, 1}, {exit, 2, 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next, test == GUARD_LIVE_OUT ? iv : a[3]},
             3, &(IrAttrs){.succs = end, .succ_count = 2}, NULL, 0);
    irb_at(&b, exit);
    irb_return(&b, out);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "guarded_map") &&
              run_pass_and_verify(w, b.f, "guarded_map");
    bool lowered = ir_find_func(w->m, "__one_map_v1_d_0x1ma") != NULL;
    if (test <= GUARD_OFFSET) {
        stats->hand_total++;
        ok &= lowered && pre->last->op == IR_COND_BR_OP && pre->last->at.succs[1].block == head &&
              count_bi(b.f, "cmp_ule_Int64") >= 3 && count_bi(b.f, "xor_Int1") == 1;
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok &= !lowered && pre->last->op == IR_BR_OP;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL guarded map %d (lowered=%d)\n", test, lowered);
    world_free(w);
}

typedef enum {
    ROW_RAW, ROW_WRAPPED, ROW_SQUARE, ROW_ESCAPE, ROW_DYNAMIC, ROW_EFFECT,
    ROW_BAD_GUARD, ROW_STEP, ROW_TRAP, ROW_REVERSE, ROW_SIZE,
    ROW_LIVE_INDEX, ROW_LIVE_TEST, ROW_REENTER
} RowCase;

typedef enum { ROW_BOTTOM, ROW_TOP_SLOT, ROW_TOP_ARG } RowForm;

static void check_guarded_dot(TvArrayOptStats *stats, RowCase test, RowForm form) {
    bool top = form != ROW_BOTTOM, arg = form == ROW_TOP_ARG;
    World *w = world_new();
    tv_set_opt_level(w, test == ROW_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    bool wrap = test == ROW_WRAPPED;
    const Ty *lane = wrap ? e.f32_ty : e.f64_ty;
    const Ty *elem = wrap ? e.flt_ty : lane;
    IrB b = begin(w, "guarded_dot", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(e.rp_ty, IR_IN_TRIVIAL), slot(e.rp_ty, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(elem, IR_IN_TRIVIAL)},
        .results = {slot(elem, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *entry = b.block, *head = irb_block(&b), *exit = irb_block(&b);
    IrValue **a = entry->params.items;
    IrValue *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *acc = arg ? irb_param(&b, head, elem, false, IR_NONE) : irb_alloc_stack(&b, elem, NULL);
    if (!arg) irb_store(&b, a[5], acc, IR_F_TRIVIAL);
    IrValue *src = test == ROW_ESCAPE
        ? irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &acc, 1, NULL, NULL, 0)->results[0] : a[0];
    IrValue *zero = irb_int(&b, e.i64_ty, 0);
    IrSucc edges[] = {{head, 1, 1}, {exit, 2, 0}};
    if (top) {
        IrBlock *body = irb_block(&b);
        irb_br(&b, head, (IrValue *[]){zero, a[5]}, 1 + arg);
        irb_at(&b, head);
        IrValue *go = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, a[3]}, 2);
        irb_cond_br(&b, go, body, exit);
        irb_at(&b, body);
    } else {
        IrValue *enter = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){zero, a[3]}, 2);
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){enter, zero}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, head);
    }
    IrValue *step = irb_int(&b, e.i64_ty, test == ROW_STEP ? 2 : 1);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, step}, 2);
    IrValue *x[2];
    for (int k = 0; k < 2; ++k) {
        IrValue *idx = k || test == ROW_SQUARE ? iv :
            emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){a[4], iv}, 2);
        const char *check = test == ROW_BAD_GUARD && k ? "cmp_ult_Int64" : "cmp_uge_Int64";
        IrValue *bad = emit_bi(&b, check, e.i1_ty, (IrValue *[]){idx, a[2]}, 2);
        if (top && !k) {
            irb_cond_fail(&b, bad, "range");
            IrValue *p = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, src, elem);
            x[k] = irb_load(&b, irb_index_addr(&b, p, idx), IR_F_TRIVIAL);
            if (wrap) x[k] = irb_field(&b, x[k], e.f_flt);
            continue;
        }
        IrBlock *slow = irb_block(&b), *fast = irb_block(&b), *join = irb_block(&b);
        irb_cond_br(&b, bad, slow, fast);
        irb_at(&b, slow);
        irb_br(&b, join, &a[5], 1);
        irb_at(&b, fast);
        IrValue *p = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, k && test != ROW_SQUARE ? a[1] : src, elem);
        IrValue *v = irb_load(&b, irb_index_addr(&b, p, idx), IR_F_TRIVIAL);
        irb_br(&b, join, &v, 1);
        irb_at(&b, join);
        x[k] = irb_param(&b, join, elem, false, IR_NONE);
        if (wrap) x[k] = irb_field(&b, x[k], e.f_flt);
    }
    if (test == ROW_EFFECT)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
    if (test == ROW_TRAP)
        irb_cond_fail(&b, emit_bi(&b, "cmp_eq_Int64", e.i1_ty, (IrValue *[]){iv, a[4]}, 2), "stop");
    IrValue *prod = emit_bi(&b, wrap ? "fmul_FPIEEE32" : "fmul_FPIEEE64", lane, x, 2);
    IrValue *addr = arg ? NULL : irb_begin_access(&b, acc, IR_ACCESS_MODIFY, test == ROW_DYNAMIC);
    IrValue *old = arg ? acc : irb_load(&b, addr, IR_F_TRIVIAL);
    if (wrap) old = irb_field(&b, old, e.f_flt);
    IrValue *add[] = {old, prod};
    if (test == ROW_REVERSE) { add[0] = prod; add[1] = old; }
    IrValue *sum = emit_bi(&b, wrap ? "fadd_FPIEEE32" : "fadd_FPIEEE64", lane, add, 2);
    if (wrap) sum = irb_struct(&b, elem, &sum, 1);
    if (!arg) {
        irb_store(&b, sum, addr, IR_F_TRIVIAL);
        irb_end_access(&b, addr);
    }
    if (top) irb_br(&b, head, (IrValue *[]){next, sum}, 1 + arg);
    else {
        IrValue *more = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){next, a[3]}, 2);
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    }
    irb_at(&b, exit);
    if (test == ROW_REENTER) {
        IrBlock *done = irb_block(&b);
        IrValue *again = emit_bi(&b, "cmp_ne_Int64", e.i1_ty, (IrValue *[]){a[2], zero}, 2);
        irb_cond_br(&b, again, head->last->at.succs[0].block, done);
        irb_at(&b, done);
    }
    if (test == ROW_LIVE_INDEX)
        irb_cond_fail(&b, emit_bi(&b, "cmp_ne_Int64", e.i1_ty, (IrValue *[]){iv, a[3]}, 2), "limit");
    if (test == ROW_LIVE_TEST) irb_cond_fail(&b, head->last->operands[0], "condition");
    IrValue *result = arg ? acc : irb_load(&b, acc, IR_F_TRIVIAL);
    if (!arg) irb_dealloc_stack(&b, acc);
    irb_return(&b, result);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "guarded_dot") &&
              run_pass_and_verify(w, b.f, "guarded_dot_again");
    unsigned n = count_bi(b.f, wrap ? "rapid_fp_dot_FPIEEE32" : "rapid_fp_dot_FPIEEE64");
    IrBlock *guard = entry->last->at.succs[0].block;
    if (test <= ROW_SQUARE || test >= ROW_LIVE_INDEX) {
        stats->hand_total++;
        ok &= n == 1 && guard != head && count_bi(b.f, wrap ? "fmul_FPIEEE32" : "fmul_FPIEEE64") == 1;
        if (ok && top && !arg && test <= ROW_SQUARE)
            ok = entry->last->at.succs[1].block == head && head->preds.count == 2 &&
                 guard->last->op == IR_BR_OP && guard->last->at.succs[0].block == exit &&
                 !guard->last->operand_count && guard->last->prev->op == IR_STORE_OP &&
                 guard->last->prev->operands[1] == acc;
        else if (ok && top)
            ok = entry->last->at.succs[1].block == head && head->preds.count == 3 &&
                 guard->last->op == IR_BR_OP && guard->last->at.succs[0].block == head &&
                 guard->last->operand_count == (unsigned)(1 + arg) && guard->last->operands[0] == a[3];
        else if (ok)
            ok = entry->last->at.succs[1].block == exit && guard->last->at.succs[1].block == head &&
                 head->preds.count == 2;
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok &= !n && guard == head;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL guarded dot %d/%d (%u products) %s\n", test, form, n,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

enum StrideCase {
    STRIDE_SUM, STRIDE_UPDATE, STRIDE_SQUARE, STRIDE_EFFECT, STRIDE_TRAP, STRIDE_OTHER_FLAG,
    STRIDE_STEP, STRIDE_MIXED, STRIDE_WRONG_INDEX, STRIDE_ESCAPE, STRIDE_DYNAMIC,
    STRIDE_OVERWRITE, STRIDE_WRONG_SUM, STRIDE_FIELD, STRIDE_BORROW, STRIDE_BAD_MASK,
    STRIDE_BAD_COUNT, STRIDE_BAD_INDEX, STRIDE_BAD_OFFSET, STRIDE_REPLACE,
    STRIDE_SIDE_EFFECT, STRIDE_EXTRA_TRAP, STRIDE_UNINITIALIZED,
    STRIDE_WRITE, STRIDE_INVARIANT, STRIDE_OTHER_GUARD,
    STRIDE_BAD_DST, STRIDE_WRITE_EFFECT, STRIDE_WRITE_TRAP, STRIDE_SIZE
};

static IrValue *stride_arith(IrB *b, LfpEnv e, const char *name, IrValue *x, IrValue *y, bool extra) {
    const Ty *ty = ty_tuple(b->m->cx, (TyElem[]){{.type = e.i64_ty}, {.type = e.i1_ty}}, 2);
    IrValue *args[] = {x, y, irb_int(b, e.i1_ty, 0)};
    IrValue *pair = emit_bi(b, name, ty, args, 3);
    IrValue *flag = extra ? emit_bi(b, name, ty, args, 3) : pair;
    irb_cond_fail(b, irb_elem(b, flag, 1), "overflow");
    return irb_elem(b, pair, 0);
}

static IrValue *checked_field_read(IrB *b, LfpEnv e, IrValue *arr, IrValue *idx,
                                   IrValue *check, enum StrideCase test) {
    IrValue *buf = irb_field(b, arr, e.f_buf);
    IrValue *raw = irb_field(b, irb_field(b, buf, e.f_stor), e.f_raw);
    IrValue *bits = emit_bi(b, "castBitPatternFromBridgeObject", e.i64_ty, &raw, 1);
    IrValue *mask = irb_int(b, e.i64_ty, test == STRIDE_BAD_MASK ? 7 : INT64_C(0x0ffffffffffffff8));
    IrValue *addr = emit_bi(b, "and_Int64", e.i64_ty, (IrValue *[]){bits, mask}, 2);
    IrValue *obj = emit_bi(b, "inttoptr_RawPointer", e.rp_ty, &addr, 1);
    IrValue *off = irb_int(b, e.i64_ty, test == STRIDE_BAD_COUNT ? 24 : 16);
    IrValue *cp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){obj, off}, 2, NULL, NULL, 0)->results[0];
    IrValue *n = irb_load(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, cp, e.i64_ty), IR_F_TRIVIAL);
    IrValue *bad = emit_bi(b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){check, n}, 2);
    irb_cond_fail(b, bad, "range");
    off = irb_int(b, e.i64_ty, test == STRIDE_BAD_OFFSET ? 40 : 32);
    IrValue *bp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){obj, off}, 2, NULL, NULL, 0)->results[0];
    IrValue *ptr = irb_cast(b, IR_POINTER_TO_ADDRESS_OP, bp, e.dbl_ty);
    IrValue *val = irb_load(b, irb_index_addr(b, ptr, idx), IR_F_TRIVIAL);
    return irb_field(b, val, e.f_dbl);
}

static void check_strided_product(TvArrayOptStats *stats, enum StrideCase test) {
    World *w = world_new();
    tv_set_opt_level(w, test == STRIDE_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    bool update = test == STRIDE_UPDATE;
    bool write = test >= STRIDE_WRITE && test < STRIDE_SIZE;
    bool native = test >= STRIDE_FIELD && test < STRIDE_SIZE;
    const Dcl *first, *second;
    const Ty *pair = tv_trivial_pair_struct(w, "Columns", e.arr_f64, &first, &second);
    const Ty *lane = update ? e.f32_ty : e.f64_ty, *elem = update ? e.flt_ty : lane;
    IrB b = begin(w, "strided_product", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(native ? pair : e.rp_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(elem, IR_IN_TRIVIAL)},
        .results = {slot(elem, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *pre = b.block, *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
    IrValue **a = pre->params.items;
    IrValue *zero = irb_int(&b, e.i64_ty, 0);
    IrValue *cnt = irb_alloc_stack(&b, e.i64_ty, NULL), *acc = irb_alloc_stack(&b, elem, NULL);
    irb_store(&b, zero, cnt, IR_F_TRIVIAL);
    irb_store(&b, a[5], acc, IR_F_TRIVIAL);
    IrValue *local = NULL;
    if (native) {
        local = irb_alloc_stack(&b, pair, NULL);
        if (test != STRIDE_UNINITIALIZED) irb_store(&b, a[0], local, IR_F_TRIVIAL);
    }
    IrValue *base = test == STRIDE_ESCAPE ?
        irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &acc, 1, NULL, NULL, 0)->results[0] : a[0];
    irb_br(&b, head, NULL, 0);
    irb_at(&b, head);
    IrValue *iv = irb_load(&b, cnt, IR_F_TRIVIAL);
    IrValue *run = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, a[2]}, 2);
    irb_cond_br(&b, run, body, exit);
    irb_at(&b, body);
    IrValue *step = irb_int(&b, e.i64_ty, test == STRIDE_STEP ? 2 : 1);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, step}, 2);
    irb_store(&b, next, cnt, IR_F_TRIVIAL);
    IrValue *values[2], *dst = NULL, *target = NULL;
    for (int k = 0; k < 2; ++k) {
        IrValue *stride = test == STRIDE_MIXED && k ? a[3] : a[1];
        IrValue *mul = stride_arith(&b, e, "smul_with_overflow_Int64", k ? stride : iv,
                                    k ? iv : stride, k && test == STRIDE_OTHER_FLAG);
        IrValue *idx = k && test != STRIDE_SQUARE ?
            stride_arith(&b, e, "sadd_with_overflow_Int64", a[4], mul, false) : mul;
        IrValue *use = test == STRIDE_WRONG_INDEX && k ? mul : idx;
        if (native) {
            IrValue *borrow = test == STRIDE_FIELD ? NULL : irb_load_borrow(&b, local);
            IrValue *arr = irb_field(&b, borrow ? borrow : a[0], first);
            IrValue *check = k && test == STRIDE_BAD_INDEX ? mul : idx;
            values[k] = checked_field_read(&b, e, arr, idx, check, test);
            target = idx;
            if (borrow) irb_end_borrow(&b, borrow);
            if (test == STRIDE_REPLACE) irb_store(&b, a[0], local, IR_F_TRIVIAL);
            if (test == STRIDE_SIDE_EFFECT)
                irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
            if (test == STRIDE_EXTRA_TRAP) irb_cond_fail(&b, run, "stop");
            continue;
        }
        IrBlock *slow = irb_block(&b), *fast = irb_block(&b), *join = irb_block(&b);
        IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){use, a[3]}, 2);
        irb_cond_br(&b, bad, slow, fast);
        irb_at(&b, slow);
        irb_br(&b, join, &a[5], 1);
        irb_at(&b, fast);
        IrValue *ptr = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, base, elem);
        IrValue *val = irb_load(&b, irb_index_addr(&b, ptr, idx), IR_F_TRIVIAL);
        irb_br(&b, join, &val, 1);
        irb_at(&b, join);
        values[k] = irb_param(&b, join, elem, false, IR_NONE);
        if (update) values[k] = irb_field(&b, values[k], e.f_flt);
        if (k && update) dst = irb_index_addr(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, base, elem), idx);
    }
    if (test == STRIDE_EFFECT)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
    if (test == STRIDE_TRAP) irb_cond_fail(&b, run, "stop");
    if (test == STRIDE_OVERWRITE) irb_store(&b, a[5], acc, IR_F_TRIVIAL);
    IrValue *scope = irb_begin_access(&b, acc, IR_ACCESS_MODIFY, test == STRIDE_DYNAMIC);
    IrValue *old = test == STRIDE_INVARIANT ? a[5] : irb_load(&b, scope, IR_F_TRIVIAL);
    IrValue *x = update ? irb_field(&b, old, e.f_flt) : write ? old : values[1];
    IrValue *mul = emit_bi(&b, update ? "fmul_FPIEEE32" : "fmul_FPIEEE64", lane,
                           (IrValue *[]){values[0], x}, 2);
    IrValue *left = update || write || test == STRIDE_WRONG_SUM ? values[1] : old;
    IrValue *sum = emit_bi(&b, update ? "fsub_FPIEEE32" : "fadd_FPIEEE64", lane,
                           (IrValue *[]){left, mul}, 2);
    if (update) irb_store(&b, irb_struct(&b, elem, &sum, 1), dst, IR_F_TRIVIAL);
    else if (!write) irb_store(&b, sum, scope, IR_F_TRIVIAL);
    irb_end_access(&b, scope);
    if (write) {
        IrBlock *slow = irb_block(&b), *join = irb_block(&b);
        IrValue *other = irb_field(&b, irb_field(&b, irb_field(&b,
            irb_field(&b, local, second), e.f_buf), e.f_stor), e.f_raw);
        IrValue *data, *count;
        IrBlock *check = b.block;
        emit_mut_guard(&b, &e, irb_field(&b, local, first), slow, &data, &count, true);
        if (test == STRIDE_OTHER_GUARD) {
            IrInst *unique = check->last->operands[0]->def;
            unique->operands[0]->uses--;
            unique->operands[0] = other;
            other->uses++;
        }
        IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){target, count}, 2);
        irb_cond_fail(&b, bad, "range");
        if (test == STRIDE_WRITE_EFFECT)
            irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
        if (test == STRIDE_WRITE_TRAP) irb_cond_fail(&b, run, "stop");
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, data, e.dbl_ty);
        IrValue *at = irb_index_addr(&b, base, test == STRIDE_BAD_DST ? iv : target);
        irb_store(&b, irb_struct(&b, e.dbl_ty, &sum, 1), at, IR_F_TRIVIAL);
        irb_br(&b, join, NULL, 0);
        irb_at(&b, slow);
        irb_cond_fail(&b, run, "shared");
        irb_br(&b, join, NULL, 0);
        irb_at(&b, join);
    }
    irb_br(&b, head, NULL, 0);
    irb_at(&b, exit);
    IrValue *result = irb_load(&b, acc, IR_F_TRIVIAL);
    if (local) irb_dealloc_stack(&b, local);
    irb_dealloc_stack(&b, acc);
    irb_dealloc_stack(&b, cnt);
    irb_return(&b, result);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "strided_product") &&
              run_pass_and_verify(w, b.f, "strided_product_again");
    unsigned products = count_bi(b.f, update ? "fmul_FPIEEE32" : "fmul_FPIEEE64");
    if (test == STRIDE_FIELD || test == STRIDE_BORROW ||
        test == STRIDE_WRITE || test == STRIDE_INVARIANT) {
        stats->hand_total++;
        ok &= products == 2 && count_bi(b.f, "cmp_ult_Int64") == 1 &&
              count_bi(b.f, "smul_with_overflow_Int64") == 3;
        if (ok) stats->hand_passed++;
    } else if (test <= STRIDE_SQUARE) {
        stats->hand_total++;
        ok &= pre->last->op == IR_COND_BR_OP && pre->last->at.succs[1].block == head &&
              head->preds.count == 3 && products == 2 && count_bi(b.f, "cmp_ult_Int64") == 1 &&
              count_bi(b.f, "smul_with_overflow_Int64") == 3;
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok &= pre->last->op == IR_BR_OP && pre->last->at.succs[0].block == head && products == 1;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL strided product %d (%u products) %s\n", test, products,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

enum FieldMapCase {
    FIELD_LINEAR, FIELD_BOX, FIELD_SEPARATE, FIELD_TOP, FIELD_TOP_BAD, FIELD_TOP_STEP,
    FIELD_SIDE_EFFECT, FIELD_INDEX,
    FIELD_TRAP, FIELD_COUNT, FIELD_LIVE_OUT, FIELD_REPLACE, FIELD_SIZE
};

static void check_field_map(TvArrayOptStats *stats, enum FieldMapCase test) {
    World *w = world_new();
    tv_set_opt_level(w, test == FIELD_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Dcl *column;
    const Ty *record = tv_trivial_pair_struct(w, "Rows", e.arr_f64, &column, NULL);
    IrB b = begin(w, "field_map", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(record, IR_IN_TRIVIAL), slot(record, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.f64_ty, IR_IN_TRIVIAL)},
        .results = {slot(e.i64_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *pre = b.block, *head = irb_block(&b), *exit = irb_block(&b);
    IrBlock *slow = irb_block(&b), *tail = irb_block(&b);
    IrValue **a = pre->params.items;
    IrValue *r = irb_alloc_stack(&b, record, NULL);
    irb_store(&b, a[0], r, IR_F_TRIVIAL);
    IrValue *zero = irb_int(&b, e.i64_ty, 0);
    irb_br(&b, head, &zero, 1);
    irb_at(&b, head);
    IrValue *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    bool top = test >= FIELD_TOP && test <= FIELD_TOP_STEP;
    if (top) {
        IrBlock *step = irb_block(&b);
        IrValue *run = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, a[2]}, 2);
        irb_cond_br(&b, run, step, exit);
        irb_at(&b, step);
    }
    IrValue *one = irb_int(&b, e.i64_ty, test == FIELD_TOP_STEP ? 2 : 1);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, one}, 2);
    IrValue *idx = iv;
    if (test == FIELD_BOX || test == FIELD_SEPARATE || top) {
        IrValue *box = irb_struct(&b, e.int_ty, &iv, 1);
        if (test == FIELD_SEPARATE || top) {
            IrBlock *body = irb_block(&b);
            irb_br(&b, body, &box, 1);
            irb_at(&b, body);
            box = irb_param(&b, body, e.int_ty, false, IR_NONE);
        }
        idx = irb_field(&b, box, e.f_int);
    }
    IrValue *src = stride_arith(&b, e, "sadd_with_overflow_Int64", idx, a[3], false);
    IrValue *dst = stride_arith(&b, e, "sadd_with_overflow_Int64", idx, a[4], false);
    IrValue *x = checked_field_read(&b, e, irb_field(&b, a[1], column), src,
                                    test == FIELD_INDEX || test == FIELD_TOP_BAD ? dst : src, STRIDE_FIELD);
    IrValue *borrow = irb_load_borrow(&b, r);
    IrValue *old = checked_field_read(&b, e, irb_field(&b, borrow, column), dst, dst,
                                      test == FIELD_COUNT ? STRIDE_BAD_COUNT : STRIDE_BORROW);
    irb_end_borrow(&b, borrow);
    IrValue *prod = emit_bi(&b, "fmul_FPIEEE64", e.f64_ty, (IrValue *[]){a[5], x}, 2);
    IrValue *sum = emit_bi(&b, "fadd_FPIEEE64", e.f64_ty, (IrValue *[]){old, prod}, 2);
    if (test == FIELD_SIDE_EFFECT)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
    if (test == FIELD_REPLACE) irb_store(&b, a[1], r, IR_F_TRIVIAL);
    IrValue *data, *count;
    emit_mut_guard(&b, &e, irb_field(&b, r, column), slow, &data, &count, true);
    IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){dst, count}, 2);
    irb_cond_fail(&b, bad, "range");
    if (test == FIELD_TRAP)
        irb_cond_fail(&b, emit_bi(&b, "cmp_eq_Int64", e.i1_ty, (IrValue *[]){iv, a[2]}, 2), "stop");
    IrValue *addr = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, data, e.dbl_ty);
    irb_store(&b, irb_struct(&b, e.dbl_ty, &sum, 1), irb_index_addr(&b, addr, dst), IR_F_TRIVIAL);
    irb_br(&b, tail, NULL, 0);
    irb_at(&b, slow);
    irb_br(&b, tail, NULL, 0);
    irb_at(&b, tail);
    if (top) irb_br(&b, head, &next, 1);
    else {
        IrValue *more = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){next, a[2]}, 2);
        IrSucc end[] = {{head, 1, 1}, {exit, 2, 1}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next, test == FIELD_LIVE_OUT ? iv : a[2]},
                 3, &(IrAttrs){.succs = end, .succ_count = 2}, NULL, 0);
    }
    irb_at(&b, exit);
    IrValue *out = top ? iv : irb_param(&b, exit, e.i64_ty, false, IR_NONE);
    irb_dealloc_stack(&b, r);
    irb_return(&b, out);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "field_map") &&
              run_pass_and_verify(w, b.f, "field_map_again");
    bool lowered = ir_find_func(w->m, "__one_map_v1_d_0x1ma") != NULL;
    if (test <= FIELD_TOP) {
        stats->hand_total++;
        ok &= lowered && count_bi(b.f, "cmp_ule_Int64") >= 3;
        if (top) ok &= pre->last->op == IR_COND_BR_OP && pre->last->at.succs[1].block == head;
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok &= !lowered;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL field map %d (%s)\n", test,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

enum TailCase { TAIL_RANGE, TAIL_BOX, TAIL_CHECK, TAIL_BOX_STEP, TAIL_STRIDE,
                TAIL_DIRECT, TAIL_LATER, TAIL_EDGE, TAIL_LIMIT };

static void check_single_block_map(TvArrayOptStats *stats, enum TailCase test) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    IrB b = begin(w, "single_block", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(e.rp_ty, IR_IN_TRIVIAL), slot(e.rp_ty, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL)},
        .results = {slot(e.i64_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *h = irb_block(&b), *exit = irb_block(&b);
    bool box = test == TAIL_BOX || test == TAIL_BOX_STEP;
    IrValue *param = irb_param(&b, h, box ? e.int_ty : e.i64_ty, false, IR_NONE);
    IrValue *result = irb_param(&b, exit, e.i64_ty, false, IR_NONE);
    IrValue *src = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[1], e.f64_ty);
    IrValue *dst = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[0], e.f64_ty);
    IrValue *start = box ? irb_struct(&b, e.int_ty, &args[2], 1) : args[2];
    irb_br(&b, h, &start, 1);
    irb_at(&b, h);
    IrValue *iv = box ? irb_field(&b, param, e.f_int) : param;
    if (test == TAIL_CHECK) {
        IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){iv, args[3]}, 2);
        irb_cond_fail(&b, bad, "index");
    }
    IrValue *addr = irb_index_addr(&b, dst, iv);
    IrValue *old = irb_load(&b, addr, IR_F_TRIVIAL);
    IrValue *idx = iv;
    if (box) idx = emit_bi(&b, "truncOrBitCast_Int64_Word", ty_builtin(w->cx, "Word"), &iv, 1);
    if (test == TAIL_STRIDE) src = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[1], e.f32_ty);
    IrValue *p = irb_index_addr(&b, src, idx);
    if (box || test == TAIL_STRIDE) {
        p = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &p, 1, NULL, NULL, 0)->results[0];
        p = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p, e.f64_ty);
    }
    IrValue *v = irb_load(&b, p, IR_F_TRIVIAL);
    IrValue *sum = emit_bi(&b, "fadd_FPIEEE64", e.f64_ty, (IrValue *[]){old, v}, 2);
    irb_store(&b, sum, addr, IR_F_TRIVIAL);
    IrValue *one = irb_int(&b, e.i64_ty, 1);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, one}, 2);
    IrValue *limit = test == TAIL_LIMIT ? iv : args[3];
    IrValue *more = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){next, limit}, 2);
    IrValue *step = test == TAIL_BOX_STEP ? iv : next;
    if (box) step = irb_struct(&b, e.int_ty, &step, 1);
    IrSucc edges[] = {{h, 1, 1}, {exit, 2, 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, step, test == TAIL_EDGE ? iv : args[3]},
             3, &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, exit);
    if (test == TAIL_LATER) {
        IrBlock *last = irb_block(&b);
        irb_br(&b, last, NULL, 0);
        irb_at(&b, last);
    }
    irb_return(&b, test == TAIL_DIRECT || test == TAIL_LATER ? iv : result);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "self") &&
              run_pass_and_verify(w, b.f, "self");
    bool lowered = ir_find_func(w->m, "__one_map_v1_d_01a") != NULL;
    if (test <= TAIL_CHECK) {
        stats->hand_total++;
        ok &= lowered && b.f->blocks.count == 4 && exit->preds.count == 2 &&
              count_bi(b.f, "cmp_ule_Int64") == 1u + (test == TAIL_CHECK);
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok &= !lowered && exit->preds.count == 1;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL single-block map %d (lowered=%d)\n", test, lowered);
    world_free(w);
}

enum WindowCase {
    WIN_DOUBLE, WIN_FLOAT, WIN_FIELD, WIN_CHOICE, WIN_MOVING_CHOICE, WIN_INDEX,
    WIN_STEP, WIN_HEAD_CALL, WIN_STORE_CALL, WIN_EXTRA, WIN_VALUE, WIN_COUNT, WIN_MOVING,
    WIN_EXIT, WIN_DYNAMIC, WIN_FIELD_WRITE, WIN_BAD_TRAP, WIN_SIZE
};

static void check_window_products(TvArrayOptStats *stats, enum WindowCase test) {
    World *w = world_new();
    tv_set_opt_level(w, test == WIN_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Ty *word = e.i64_ty, *bit = e.i1_ty, *fp = test == WIN_FLOAT ? e.f32_ty : e.f64_ty;
    const Dcl *field;
    const Ty *record = tv_ref_record(w, "Shape", e.int_ty, &field);
    bool local = test == WIN_FIELD || test == WIN_DYNAMIC || test == WIN_FIELD_WRITE;
    IrB b = begin(w, "sliding", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(e.rp_ty, IR_IN_TRIVIAL), slot(e.rp_ty, IR_IN_TRIVIAL),
                   slot(e.rp_ty, IR_IN_TRIVIAL), slot(e.rp_ty, IR_IN_TRIVIAL),
                   slot(word, IR_IN_TRIVIAL), slot(word, IR_IN_TRIVIAL)}
    }), NULL);
    IrValue *a[8];
    memcpy(a, b.block->params.items, sizeof(IrValue *) * 6);
    a[6] = irb_int(&b, word, 37);
    a[7] = irb_int(&b, word, 3);
    IrBlock *outer = irb_block(&b), *head = irb_block(&b), *body = irb_block(&b);
    IrBlock *write = irb_block(&b), *fast = irb_block(&b), *latch = irb_block(&b);
    IrBlock *fail = irb_block(&b), *done = irb_block(&b);
    IrValue *row = irb_param(&b, outer, word, false, IR_NONE);
    IrValue *iv = irb_param(&b, head, word, false, IR_NONE);
    IrValue *sum = irb_param(&b, head, fp, false, IR_NONE);
    IrValue *zero = irb_int(&b, word, 0), *one = irb_int(&b, word, 1);
    IrValue *step = test == WIN_STEP ? irb_int(&b, word, 2) : one;
    IrValue *init = emit_flit(&b, fp, 0);
    IrValue *slot = NULL;
    if (local) {
        slot = irb_alloc_stack(&b, record, NULL);
        IrValue *v = irb_struct(&b, e.int_ty, &a[7], 1);
        irb_store(&b, irb_struct(&b, record, &v, 1), slot, IR_F_TRIVIAL);
    }
    irb_br(&b, outer, &zero, 1);
    irb_at(&b, outer);
    IrValue *next = emit_bi(&b, "add_Int64", word, (IrValue *[]){row, step}, 2);
    if (test == WIN_HEAD_CALL)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
    if (test == WIN_CHOICE || test == WIN_MOVING_CHOICE) {
        IrBlock *slow = irb_block(&b), *direct = irb_block(&b), *join = irb_block(&b);
        IrValue *cond = emit_bi(&b, "cmp_uge_Int64", bit,
                                (IrValue *[]){test == WIN_CHOICE ? a[4] : row, a[5]}, 2);
        irb_cond_br(&b, cond, slow, direct);
        irb_at(&b, slow);
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "slow")), NULL, NULL, 0, 0);
        irb_br(&b, join, NULL, 0);
        irb_at(&b, direct);
        irb_br(&b, join, NULL, 0);
        irb_at(&b, join);
    }
    irb_br(&b, head, (IrValue *[]){zero, init}, 2);
    irb_at(&b, head);
    IrValue *lt = emit_bi(&b, "cmp_slt_Int64", bit,
                          (IrValue *[]){iv, test == WIN_MOVING ? row : a[4]}, 2);
    irb_cond_br(&b, lt, body, write);
    irb_at(&b, body);
    IrValue *v[3];
    for (unsigned k = 0; k < 3; ++k) {
        const Ty *elem = k == 1 ? word : fp;
        IrValue *index = k == 2 ? v[1] : iv;
        if (k == 1) index = emit_bi(&b, "add_Int64", word,
                                    (IrValue *[]){test == WIN_INDEX ? next : row, iv}, 2);
        IrValue *bad = emit_bi(&b, "cmp_uge_Int64", bit, (IrValue *[]){index, a[5]}, 2);
        irb_cond_fail(&b, bad, "range");
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, a[k], elem);
        v[k] = irb_load(&b, irb_index_addr(&b, base, index), IR_F_TRIVIAL);
    }
    IrValue *prod = emit_bi(&b, fp == e.f32_ty ? "fmul_FPIEEE32" : "fmul_FPIEEE64", fp,
                            (IrValue *[]){v[fp == e.f32_ty ? 2 : 0], v[fp == e.f32_ty ? 0 : 2]}, 2);
    IrValue *s = emit_bi(&b, fp == e.f32_ty ? "fadd_FPIEEE32" : "fadd_FPIEEE64", fp,
                         (IrValue *[]){sum, prod}, 2);
    IrValue *inc = emit_bi(&b, "add_Int64", word, (IrValue *[]){iv, one}, 2);
    irb_br(&b, head, (IrValue *[]){inc, s}, 2);
    irb_at(&b, write);
    IrValue *stride = a[7];
    if (local) {
        IrValue *r = irb_begin_access(&b, slot, IR_ACCESS_READ, test == WIN_DYNAMIC);
        IrValue *val = irb_load(&b, irb_field(&b, r, field), IR_F_TRIVIAL);
        irb_end_access(&b, r);
        stride = irb_field(&b, val, e.f_int);
        if (test == WIN_FIELD_WRITE) irb_store(&b, val, irb_field(&b, slot, field), IR_F_TRIVIAL);
    }
    IrValue *off = emit_bi(&b, "mul_Int64", word, (IrValue *[]){row, stride}, 2);
    IrValue *idx = emit_bi(&b, "add_Int64", word, (IrValue *[]){off, one}, 2);
    IrValue *bad = emit_bi(&b, "cmp_uge_Int64", bit, (IrValue *[]){test == WIN_COUNT ? off : idx, a[5]}, 2);
    if (test == WIN_BAD_TRAP || test == WIN_FIELD) {
        const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = word}, {.type = bit}}, 2);
        IrValue *add = emit_bi(&b, "sadd_with_overflow_Int64", pair,
                               (IrValue *[]){off, test == WIN_FIELD ? one : stride, irb_int(&b, bit, 0)}, 3);
        irb_cond_fail(&b, irb_elem(&b, add, 1), "overflow");
    }
    if (test == WIN_EXTRA)
        irb_cond_fail(&b, emit_bi(&b, "cmp_eq_Int64", bit, (IrValue *[]){row, one}, 2), "stop");
    irb_cond_br(&b, bad, fail, fast);
    irb_at(&b, fail);
    irb_cond_fail(&b, bad, "range");
    irb_br(&b, latch, NULL, 0);
    irb_at(&b, fast);
    if (test == WIN_STORE_CALL)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "update")), NULL, NULL, 0, 0);
    IrValue *dst = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, a[3], fp);
    irb_store(&b, test == WIN_VALUE ? init : sum, irb_index_addr(&b, dst, idx), IR_F_TRIVIAL);
    irb_br(&b, latch, NULL, 0);
    irb_at(&b, latch);
    IrValue *more = emit_bi(&b, "cmp_slt_Int64", bit, (IrValue *[]){next, a[6]}, 2);
    IrSucc edges[] = {{outer, 1, 1}, {done, 2, 0}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, done);
    if (test == WIN_EXIT) irb_cond_fail(&b, more, "exit");
    if (local) irb_dealloc_stack(&b, slot);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "windows") &&
              run_pass_and_verify(w, b.f, "windows");
    bool expect = test <= WIN_CHOICE;
    unsigned packed = count_bi(b.f, test == WIN_FLOAT ? "rapid_fp_matvec_windows_l_FPIEEE32" :
                                                       "rapid_fp_matvec_windows_r_FPIEEE64");
    ok &= packed == (unsigned)expect;
    if (expect) {
        ok &= count_bi(b.f, test == WIN_FLOAT ? "rapid_fp_dot_indexed_l_FPIEEE32" :
                                              "rapid_fp_dot_indexed_r_FPIEEE64") == 1;
        /* Both directions of interval overlap are guarded for every input.
         * The checked output and the index scan must also survive re-entry. */
        ok &= count_bi(b.f, "cmp_uge_Int64") >= 10 && count_bi(b.f, "cmp_ult_Int64") >= 4 &&
              count_bi(b.f, "smul_with_overflow_Int64") == 1;
        stats->hand_total++;
        stats->hand_passed += ok;
    } else {
        stats->planted_total++;
        stats->planted_rejected += ok;
    }
    if (!ok) fprintf(stderr, "FAIL windows %u packed=%u %s\n", test, packed,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

enum DotPath { DOT_DIRECT_FIRST, DOT_INDEX_FIRST, DOT_INLINE_ONE, DOT_INLINE_ALL,
               DOT_HEADER, DOT_HEADER_TABLE, DOT_EFFECT, DOT_BAD_INDEX, DOT_EXTRA_TRAP,
               DOT_DIFFERENT_STEP, DOT_SUBTRACT, DOT_WRONG_LOAD, DOT_INLINE_MISMATCH,
               DOT_INLINE_UNRELATED, DOT_INLINE_LATE, DOT_HEADER_MASK, DOT_HEADER_OFFSET,
               DOT_HEADER_OTHER, DOT_HEADER_EFFECT };

static void check_indexed_dot(TvArrayOptStats *stats, enum DotPath test) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    bool narrow = test == DOT_INDEX_FIRST || test == DOT_INLINE_ALL;
    bool header = test == DOT_HEADER || test == DOT_HEADER_TABLE || test >= DOT_HEADER_MASK;
    const Ty *ty = narrow ? e.f32_ty : e.f64_ty;
    IrB b = begin(w, "indexed_dot", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(header && test != DOT_HEADER_TABLE ? e.arr_f64 : e.rp_ty, IR_IN_TRIVIAL),
                   slot(e.rp_ty, IR_IN_TRIVIAL),
                   slot(test == DOT_HEADER_TABLE ? e.arr_f64 : e.rp_ty, IR_IN_TRIVIAL),
                   slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL)},
        .results = {slot(ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue **a = b.block->params.items;
    IrBlock *pre = b.block, *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *sum = irb_param(&b, head, ty, false, IR_NONE);
    IrValue *zero = irb_int(&b, e.i64_ty, 0);
    IrValue *seed = emit_flit(&b, ty, narrow ? 0x80000000u : UINT64_C(0x8000000000000000));
    IrValue *step = irb_int(&b, e.i64_ty, test == DOT_DIFFERENT_STEP ? 2 : 1);
    irb_br(&b, head, (IrValue *[]){zero, seed}, 2);
    irb_at(&b, head);
    IrValue *lt = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, a[4]}, 2);
    irb_cond_br(&b, lt, body, exit);
    irb_at(&b, body);
    IrValue *vals[3];
    for (unsigned k = 0; k < 3; ++k) {
        const Ty *elem = k == 1 ? e.i64_ty : ty;
        IrValue *idx = k == 2 && test != DOT_BAD_INDEX ? vals[1] : iv;
        if (k != 0) idx = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){a[5], idx}, 2);
        bool local = header && k == (test == DOT_HEADER_TABLE ? 2 : 0);
        bool direct = local || test == DOT_INLINE_ALL ||
                      (k == 1 && (test == DOT_INLINE_ONE ||
                       (test >= DOT_INLINE_MISMATCH && test <= DOT_INLINE_LATE)));
        IrValue *ptr = a[k], *count = a[3];
        if (local) {
            IrValue *buf = irb_field(&b, a[k], e.f_buf);
            IrValue *raw = irb_field(&b, irb_field(&b, buf, e.f_stor), e.f_raw);
            IrValue *bits = emit_bi(&b, "castBitPatternFromBridgeObject", e.i64_ty, &raw, 1);
            IrValue *mask = irb_int(&b, e.i64_ty, test == DOT_HEADER_MASK ? 7 : INT64_C(0x0ffffffffffffff8));
            IrValue *addr = emit_bi(&b, "and_Int64", e.i64_ty, (IrValue *[]){bits, mask}, 2);
            IrValue *storage = emit_bi(&b, "inttoptr_RawPointer", e.rp_ty, &addr, 1);
            IrValue *cp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){
                test == DOT_HEADER_OTHER ? a[1] : storage, irb_int(&b, e.i64_ty, 16)}, 2, NULL, NULL, 0)->results[0];
            count = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, cp, e.i64_ty), IR_F_TRIVIAL);
            ptr = storage;
        }
        IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){idx, count}, 2);
        if (direct) {
            if (test != DOT_INLINE_LATE) irb_cond_fail(&b, bad, "bounds");
            if (local) {
                IrValue *off = irb_int(&b, e.i64_ty, test == DOT_HEADER_OFFSET ? 40 : 32);
                ptr = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){ptr, off}, 2, NULL, NULL, 0)->results[0];
                if (test == DOT_HEADER_EFFECT)
                    irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "consume")), NULL, NULL, 0, 0);
            }
            IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, ptr, local ? e.dbl_ty : elem);
            IrValue *v = irb_load(&b, irb_index_addr(&b, base, test == DOT_INLINE_MISMATCH ? iv : idx),
                                  IR_F_TRIVIAL);
            vals[k] = local ? irb_field(&b, v, e.f_dbl) : v;
            if (test == DOT_INLINE_LATE) irb_cond_fail(&b, bad, "bounds");
            if (test == DOT_INLINE_UNRELATED) irb_cond_fail(&b, bad, "extra");
            continue;
        }
        IrBlock *slow = irb_block(&b), *fast = irb_block(&b), *join = irb_block(&b);
        vals[k] = irb_param(&b, join, elem, false, IR_NONE);
        irb_cond_br(&b, bad, slow, fast);
        irb_at(&b, slow);
        irb_br(&b, join, k == 1 ? &zero : &seed, 1);
        irb_at(&b, fast);
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, a[k], elem);
        IrValue *pos = test == DOT_WRONG_LOAD && k == 2 ? iv : idx;
        IrValue *v = irb_load(&b, irb_index_addr(&b, base, pos), IR_F_TRIVIAL);
        irb_br(&b, join, &v, 1);
        irb_at(&b, join);
    }
    if (test == DOT_EFFECT)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
    if (test == DOT_EXTRA_TRAP)
        irb_cond_fail(&b, emit_bi(&b, "cmp_eq_Int64", e.i1_ty, (IrValue *[]){iv, a[5]}, 2), "stop");
    IrValue *prod = emit_bi(&b, narrow ? "fmul_FPIEEE32" : "fmul_FPIEEE64", ty,
                            (IrValue *[]){vals[narrow ? 2 : 0], vals[narrow ? 0 : 2]}, 2);
    const char *op = narrow ? "fadd_FPIEEE32" : test == DOT_SUBTRACT ? "fsub_FPIEEE64" : "fadd_FPIEEE64";
    IrValue *result = emit_bi(&b, op, ty, (IrValue *[]){sum, prod}, 2);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, step}, 2);
    irb_br(&b, head, (IrValue *[]){next, result}, 2);
    irb_at(&b, exit);
    irb_return(&b, sum);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "indexed_dot") &&
              run_pass_and_verify(w, b.f, "indexed_dot");
    if (test <= DOT_HEADER_TABLE) {
        if (header) {
            IrInst *t = pre->last;
            ok &= t->op == IR_COND_BR_OP;
            if (ok) pre = t->at.succs[1].block->last->at.succs[0].block;
        }
        stats->hand_total++;
        ok = ok && pre->last->op == IR_COND_BR_OP && pre->last->at.succs[1].block == head &&
              pre->last->operands[1] == zero && pre->last->operands[2] == seed &&
              count_bi(b.f, "cmp_ult_Int64") == 1 && count_bi(b.f, op) == 1 &&
              count_bi(b.f, narrow ? "rapid_fp_dot_indexed_l_FPIEEE32" : "rapid_fp_dot_indexed_r_FPIEEE64") == 1;
        if (ok) {
            IrInst *br = pre->last->at.succs[0].block->last;
            ok &= br->op == IR_BR_OP && br->at.succs[0].block == head && br->operand_count == 2;
            IrInst *sub = ok ? br->operands[0]->def : NULL, *sum = ok ? br->operands[1]->def : NULL;
            ok &= sub && sub->op == IR_BUILTIN_OP && sv_eq_cstr(sub->at.text, "sub_Int64") &&
                  sub->operands[0] == a[4] && sum && sum->op == IR_TUPLE_EXTRACT_OP && sum->at.index == 1 &&
                  sub->operands[1]->def && sub->operands[1]->def->op == IR_TUPLE_EXTRACT_OP &&
                  sub->operands[1]->def->at.index == 0 && sub->operands[1]->def->operands[0] == sum->operands[0];
        }
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok &= pre->last->op == IR_BR_OP && count_bi(b.f, op) == 1;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL indexed dot %d count=%u %s\n", test,
                     count_bi(b.f, narrow ? "rapid_fp_dot_indexed_l_FPIEEE32" : "rapid_fp_dot_indexed_r_FPIEEE64"),
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

static void check_maps(TvArrayOptStats *stats) {
    static const struct { const char *name; char lane; enum MapCase test; bool accept; } cases[] = {
        {"map_d", 'd', MAP_TYPED, true}, {"map_f", 'f', MAP_BYTES, true},
        {"map_i", 'i', MAP_BIASED, true}, {"map_l", 'l', MAP_TYPED, true},
        {"map_copy", 'd', MAP_COPY, true}, {"map_fill", 'i', MAP_FILL, true},
        {"map_min", 'i', MAP_PICK, true}, {"map_ordered", 'd', MAP_PICK, true},
        {"map_ge", 'd', MAP_GE, true}, {"map_collision", 'd', MAP_COLLISION, false},
        {"map_wrong_iv", 'd', MAP_WRONG_IV, false}, {"map_ne", 'l', MAP_NE, true},
        {"map_rev", 'f', MAP_REVERSE, true},
        {"map_non_min", 'i', MAP_WRONG_PICK, false},
        {"map_step", 'd', MAP_STEP, false}, {"map_stride", 'f', MAP_STRIDE, false},
        {"map_effect", 'd', MAP_EFFECT, false}, {"map_trap", 'i', MAP_TRAP, false},
        {"map_stores", 'l', MAP_STORES, false}, {"map_overflow", 'l', MAP_OVERFLOW, false},
        {"map_reduction", 'd', MAP_REDUCTION, false}
    };
    for (size_t k = 0; k < sizeof cases / sizeof *cases; ++k) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        LfpEnv e = make_env(w);
        char lane = cases[k].lane;
        const Ty *ty = lane == 'd' ? e.f64_ty : lane == 'f' ? e.f32_ty :
                       lane == 'i' ? ty_builtin(w->cx, "Int32") : e.i64_ty;
        IrFunc *f = build_map(w, &e, ty, cases[k].name, cases[k].test, lane == 'd' || lane == 'f');
        if (cases[k].test == MAP_COLLISION) decl_ext_call(w, "__one_map_v1_d_01xms");
        bool ok = w->cx->options->verify_each && ir_verify_func(w->m, f) &&
                  run_pass_and_verify(w, f, cases[k].name) && run_pass_and_verify(w, f, cases[k].name);
        unsigned calls = 0;
        bool ge = cases[k].test == MAP_GE || cases[k].test == MAP_WRONG_IV;
        bool pick = ge || cases[k].test == MAP_PICK || cases[k].test == MAP_WRONG_PICK;
        const char *sym = ge ? "__one_map_v1_d_101xmsG" :
                          one_printf(w->cx->arena, "__one_map_v1_%c_01xms%s", lane, pick ? "1l" : "");
        bool direct = cases[k].test == MAP_COPY || cases[k].test == MAP_FILL;
        if (direct) sym = cases[k].test == MAP_COPY ? "__one_map_v1_d_1" : "__one_map_v1_i_x";
        for (uint32_t b = 0; b < f->blocks.count; ++b) {
            for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->op != IR_APPLY_OP) continue;
                IrInst *ref = i->operands[0]->def;
                if (ref && ref->op == IR_FUNCTION_REF_OP && ref->at.func->is_thunk) {
                    ++calls;
                    ok &= !strcmp(ref->at.func->symbol, sym) && i->operand_count == (direct ? 4u : 5u);
                }
            }
        }
        if (cases[k].accept) {
            stats->hand_total++;
            ok &= calls == 1 && f->blocks.count == 5u + pick && count_bi(f, "cmp_ule_Int64") >= 1;
            if (ok) stats->hand_passed++;
        } else {
            stats->planted_total++;
            ok &= calls == 0 && f->blocks.count == 4u + pick;
            if (ok) stats->planted_rejected++;
        }
        if (!ok) fprintf(stderr, "FAIL %s (%u map calls)\n", cases[k].name, calls);
        world_free(w);
    }
}

static void check_affine_index(TvArrayOptStats *stats, bool escape) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const char *name = escape ? "index_escape" : "index_twice";
    IrFunc *f = build_affine_fn(w, &e, name, true);
    IrInst *last = NULL;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (i->op == IR_STORE_OP && i->operands[1]->ty == e.int_ty) last = i;
    }
    stats->planted_total++;
    IrInst *extra = NULL;
    if (last && escape)
        extra = ir_insert_before(last, IR_ADDRESS_TO_POINTER_OP, last->operands + 1, 1, NULL, NULL, 0);
    else if (last)
        extra = ir_insert_before(last, IR_STORE_OP, last->operands, 2, &last->at, NULL, 0);
    if (extra && ir_verify_func(w->m, f) && run_pass_and_verify(w, f, name) &&
        !ir_find_func(w->m, "__one_map_v1_d_1xmya"))
        stats->planted_rejected++;
    else fprintf(stderr, "FAIL %s accepted or malformed\n", name);
    world_free(w);
}

/* Stores must consume the original fields in declaration order, including
 * signed zero and a NaN payload. A shared aggregate must stay intact. */
/* Reads through both the value and its address must see a sibling mutation
 * independently. An overwrite or an escaped address defeats this proof. */
static void check_record_fields(TvArrayOptStats *stats, unsigned test) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Dcl *x, *y;
    const Ty *pair = tv_trivial_pair_struct(w, "Point", e.dbl_ty, &x, &y);
    IrB b = begin(w, "read_fields", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(pair, IR_IN_TRIVIAL), slot(pair, IR_IN_TRIVIAL)},
        .results = {slot(e.f64_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrValue *root = irb_alloc_stack(&b, pair, NULL);
    irb_store(&b, args[0], root, IR_F_TRIVIAL);
    IrBlock *body = irb_block(&b);
    irb_br(&b, body, NULL, 0);
    irb_at(&b, body);
    IrValue *modify = irb_begin_access(&b, root, IR_ACCESS_MODIFY, false);
    IrValue *a = irb_field(&b, irb_load(&b, modify, IR_F_TRIVIAL), x);
    IrValue *field = irb_field(&b, modify, test == 1 ? x : y);
    if (test == 2) {
        irb_store(&b, args[1], modify, IR_F_TRIVIAL);
    } else {
        if (test == 3) {
            IrValue *p = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &field, 1, NULL, NULL, 0)->results[0];
            field = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p, e.dbl_ty);
        }
        irb_store(&b, irb_field(&b, args[1], x), field, IR_F_TRIVIAL);
    }
    IrValue *read = irb_begin_access(&b, modify, IR_ACCESS_READ, false);
    IrValue *c = irb_load(&b, irb_field(&b, read, x), IR_F_TRIVIAL);
    irb_end_access(&b, read);
    irb_end_access(&b, modify);
    IrValue *lhs = irb_field(&b, a, e.f_dbl), *rhs = irb_field(&b, c, e.f_dbl);
    irb_dealloc_stack(&b, root);
    irb_return(&b, emit_bi(&b, "fadd_FPIEEE64", e.f64_ty, (IrValue *[]){lhs, rhs}, 2));
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "read_fields");
    IrValue *v = lhs->def->operands[0];
    if (!test) {
        stats->hand_total++;
        ok &= v == rhs->def->operands[0] && v->def && v->def->op == IR_STRUCT_EXTRACT_OP &&
              v->def->operands[0] == args[0] && v->def->at.decl == x &&
              v->def->block == b.f->blocks.items[0];
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok &= v == a && rhs->def->operands[0] == c;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL record fields %u (%s)\n", test,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected rewrite");
    world_free(w);
}

static void check_field_store(TvArrayOptStats *stats, bool shared, bool integer) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Ty *lane = integer ? e.i64_ty : e.dbl_ty;
    const Dcl *fields[2];
    const Ty *pair = tv_trivial_pair_struct(w, "Point", lane, &fields[0], &fields[1]);
    IrB b = begin(w, "field_store", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(e.rp_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrValue *dest = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, b.block->params.items[0], pair);
    IrValue *values[2];
    for (unsigned j = 0; j < 2; ++j) {
        if (integer) values[j] = irb_int(&b, lane, j);
        else {
            IrValue *bits = emit_flit(&b, e.f64_ty, j ? UINT64_C(0x7ff8000000000081)
                                                       : UINT64_C(0x8000000000000000));
            values[j] = irb_struct(&b, lane, &bits, 1);
        }
    }
    IrValue *v = irb_struct(&b, pair, values, 2);
    irb_store(&b, v, dest, IR_F_TRIVIAL | IR_F_IMPLICIT);
    if (shared) irb_store(&b, v, dest, IR_F_TRIVIAL);
    irb_return_all(&b, NULL, 0);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool split = !shared && !integer;
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "field_store");
    unsigned n = 0;
    for (IrInst *i = b.f->blocks.items[0]->first; i; i = i->next) {
        if (i->op != IR_STORE_OP) continue;
        IrValue *addr = i->operands[1];
        if (split)
            ok &= n < 2 && i->operands[0] == values[n] && addr->def &&
                  addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP && addr->def->operands[0] == dest &&
                  addr->def->at.decl == fields[n] && (i->at.flags & IR_F_TRIVIAL);
        else
            ok &= i->operands[0] == v && addr == dest;
        ++n;
    }
    ok &= n == (split || shared ? 2u : 1u);
    if (split) {
        stats->hand_total++;
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL field_store (shared=%d integer=%d stores=%u)\n", shared, integer, n);
    world_free(w);
}

typedef struct SnapshotSite {
    IrValue *bits, *count, *p, *base;
} SnapshotSite;

static SnapshotSite emit_snapshot_site(World *w, IrB b, LfpEnv e, IrValue *arr, IrValue *iv,
                                       IrValue *zero, IrBlock *back, IrValue *getter, bool effect) {
    IrBlock *fast = irb_block(&b), *slow = irb_block(&b);
    IrValue *slot = getter ? irb_alloc_stack(&b, e.dbl_ty, NULL) : NULL;
    IrValue *idx = getter ? irb_struct(&b, e.int_ty, &iv, 1) : NULL;
    IrValue *buf = irb_field(&b, arr, e.f_buf);
    IrValue *raw = irb_field(&b, irb_field(&b, buf, e.f_stor), e.f_raw);
    IrValue *bits = emit_bi(&b, "castBitPatternFromBridgeObject", e.i64_ty, &raw, 1);
    IrValue *mask = irb_int(&b, e.i64_ty, (int64_t)UINT64_C(0xc000000000000001));
    IrValue *tag = emit_bi(&b, "and_Int64", e.i64_ty, (IrValue *[]){bits, mask}, 2);
    IrValue *a = emit_bi(&b, "cmp_ne_Int64", e.i1_ty, (IrValue *[]){tag, zero}, 2);
    IrValue *z = emit_bi(&b, "cmp_eq_Int64", e.i1_ty, (IrValue *[]){bits, zero}, 2);
    irb_cond_br(&b, emit_bi(&b, "or_Int1", e.i1_ty, (IrValue *[]){a, z}, 2), slow, fast);
    irb_at(&b, slow);
    if (getter) irb_apply(&b, getter, NULL, (IrValue *[]){slot, idx, arr}, 3, 0);
    if (effect) irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "effect")), NULL, NULL, 0, 0);
    irb_br(&b, back, NULL, 0);
    irb_at(&b, fast);
    IrValue *pm = irb_int(&b, e.i64_ty, (int64_t)UINT64_C(0x0ffffffffffffff8));
    IrValue *addr = emit_bi(&b, "and_Int64", e.i64_ty, (IrValue *[]){bits, pm}, 2);
    IrValue *ptr = emit_bi(&b, "inttoptr_RawPointer", e.rp_ty, &addr, 1);
    IrValue *cp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
        (IrValue *[]){ptr, irb_int(&b, e.i64_ty, 16)}, 2, NULL, NULL, 0)->results[0];
    IrValue *count = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, cp, e.i64_ty), IR_F_TRIVIAL);
    irb_cond_fail(&b, emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){iv, count}, 2), "bounds");
    IrValue *base = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
        (IrValue *[]){ptr, irb_int(&b, e.i64_ty, 32)}, 2, NULL, NULL, 0)->results[0];
    IrValue *p = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, base, e.dbl_ty);
    irb_load(&b, irb_index_addr(&b, p, iv), IR_F_TRIVIAL);
    irb_br(&b, back, NULL, 0);
    irb_at(&b, back);
    if (slot) irb_dealloc_stack(&b, slot);
    return (SnapshotSite){bits, count, p, base};
}

static bool snapshot_hoisted(SnapshotSite s) {
    return !s.bits->def->block && !s.count->def->block && s.p->def->operands[0] != s.base;
}

/* The fast edge may reuse an immutable parameter's header. A backedge
 * replacement or a side effect in the slow path prevents hoisting. */
static void check_array_snapshot(TvArrayOptStats *stats, bool carried, bool effect) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    IrB b = begin(w, "snapshot", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(e.arr_f64, IR_IN_TRIVIAL),
            slot(e.arr_f64, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *head = irb_block(&b), *body = irb_block(&b);
    IrBlock *back = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *arr = carried ? irb_param(&b, head, e.arr_f64, false, IR_NONE) : args[0];
    IrValue *zero = irb_int(&b, e.i64_ty, 0);
    irb_br(&b, head, (IrValue *[]){zero, args[0]}, head->params.count);
    irb_at(&b, head);
    IrValue *lt = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, args[2]}, 2);
    irb_cond_br(&b, lt, body, exit);
    irb_at(&b, body);
    SnapshotSite site = emit_snapshot_site(w, b, e, arr, iv, zero, back, NULL, effect);
    irb_at(&b, back);
    IrValue *one = irb_int(&b, e.i64_ty, 1);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, one}, 2);
    irb_br(&b, head, (IrValue *[]){next, args[1]}, head->params.count);
    irb_at(&b, exit);
    irb_return_all(&b, NULL, 0);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "snapshot");
    bool hoisted = snapshot_hoisted(site);
    unsigned checks = 0;
    for (uint32_t k = 0; k < b.f->blocks.count; ++k)
        for (IrInst *i = b.f->blocks.items[k]->first; i; i = i->next)
            if (i->op == IR_COND_FAIL_OP && sv_eq_cstr(i->at.text, "bounds")) ++checks;
    ok &= checks == 1 && count_bi(b.f, "castBitPatternFromBridgeObject") == 1;
    if (carried || effect) {
        stats->planted_total++;
        if (ok && !hoisted) stats->planted_rejected++;
    } else {
        stats->hand_total++;
        if (ok && hoisted) stats->hand_passed++;
    }
    if (!ok || hoisted == (carried || effect))
        fprintf(stderr, "FAIL snapshot (carried=%d effect=%d hoisted=%d)\n", carried, effect, hoisted);
    world_free(w);
}

static void check_read_header(TvArrayOptStats *stats, enum HeaderCase test) {
    World *w = world_new();
    tv_set_opt_level(w, test == HDR_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Dcl *x, *y;
    const Ty *pair = tv_trivial_pair_struct(w, "Inputs", e.arr_f64, &x, &y);
    IrB b = begin(w, "read_header", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(pair, IR_IN_TRIVIAL), slot(e.arr_f64, IR_IN_TRIVIAL),
                                      slot(e.i64_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *arr = test == HDR_CARRIED ? irb_param(&b, head, e.arr_f64, false, IR_NONE) : args[1];
    IrValue *zero = irb_int(&b, e.i64_ty, 0);
    irb_br(&b, head, (IrValue *[]){zero, args[1]}, head->params.count);
    irb_at(&b, head);
    IrValue *more = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, args[2]}, 2);
    irb_cond_br(&b, more, body, exit);
    irb_at(&b, body);
    uint32_t n = (test == HDR_SHARED || test == HDR_DIFFERENT) ? 2 : 1;
    IrInst *bounds[2], *addresses[2];
    IrValue *base[2], *count[2];
    for (uint32_t k = 0; k < n; ++k) {
        IrBlock *done = irb_block(&b);
        IrValue *a = test == HDR_FIELD || n == 2
            ? irb_field(&b, args[0], k && test == HDR_DIFFERENT ? y : x) : arr;
        emit_ro_preheader(&b, &e, a, done, &base[k], &count[k], test);
        irb_at(&b, done);
        addresses[k] = emit_bi(&b, "ptrtoint_Int64", e.i64_ty, &base[k], 1)->def;
        IrValue *empty = emit_bi(&b, "cmp_eq_Int64", e.i1_ty,
                                 (IrValue *[]){addresses[k]->results[0], zero}, 2);
        irb_cond_fail(&b, empty, "missing base");
        bounds[k] = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){iv, count[k]}, 2)->def;
        irb_cond_fail(&b, bounds[k]->results[0], "bounds");
    }
    IrValue *one = irb_int(&b, e.i64_ty, 1);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, one}, 2);
    IrValue *other = test == HDR_CARRIED ? irb_field(&b, args[0], y) : NULL;
    irb_br(&b, head, (IrValue *[]){next, other}, head->params.count);
    irb_at(&b, exit);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "read_header") &&
              run_pass_and_verify(w, b.f, "read_header");
    bool moved = test < HDR_CARRIED;
    for (uint32_t k = 0; k < n; ++k) {
        ok &= (addresses[k]->operands[0] != base[k]) == moved;
        ok &= (bounds[k]->operands[1] != count[k]) == moved;
    }
    if (n == 2) {
        ok &= (addresses[0]->operands[0] == addresses[1]->operands[0]) == (test == HDR_SHARED);
        ok &= (bounds[0]->operands[1] == bounds[1]->operands[1]) == (test == HDR_SHARED);
    }
    ok &= count_bi(b.f, "castBitPatternFromBridgeObject") == (test == HDR_DIFFERENT ? 2u : 1u);
    if (!ok) fprintf(stderr, "FAIL read header %d\n", test);
    if (moved) { stats->hand_total++; stats->hand_passed += ok; }
    else { stats->planted_total++; stats->planted_rejected += ok; }
    world_free(w);
}

enum FieldLoop { TWO_SITES, ONE_SITE, FORWARD_VALUE, BEFORE_INNER, FORWARD_BEFORE_INNER };

static void check_snapshot_fields(TvArrayOptStats *stats, bool same, bool effect, enum FieldLoop mode) {
    bool single = mode != TWO_SITES;
    bool forward = mode == FORWARD_VALUE || mode == FORWARD_BEFORE_INNER;
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Dcl *x, *y;
    const Ty *pair = tv_trivial_pair_struct(w, "Point", e.arr_f64, &x, &y);
    IrFunc *get = declare(w, "$sSayxSicig", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD, .params = {slot(e.dbl_ty, IR_INDIRECT_OUT),
            slot(e.int_ty, IR_IN_TRIVIAL), slot(e.arr_f64, IR_IN_TRIVIAL)}
    }), NULL);
    IrB b = begin(w, "field_arrays", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(pair, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *head = irb_block(&b), *body = irb_block(&b), *second = irb_block(&b);
    IrBlock *back = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *zero = irb_int(&b, e.i64_ty, 0), *getter = irb_func_ref(&b, get);
    irb_br(&b, head, &zero, 1);
    irb_at(&b, head);
    IrValue *lt = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, args[1]}, 2);
    irb_cond_br(&b, lt, body, exit);
    irb_at(&b, body);
    IrValue *a = irb_field(&b, args[0], x);
    SnapshotSite first = emit_snapshot_site(w, b, e, a, iv, zero, second, getter, single && effect);
    irb_at(&b, second);
    SnapshotSite last = first;
    if (forward) {
        IrBlock *slow = body->last->at.succs[0].block;
        IrValue *slot = slow->first->operands[1];
        ir_insert_before(slow->last, IR_LOAD_OP, &slot, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    }
    if (mode == BEFORE_INNER || mode == FORWARD_BEFORE_INNER) {
        IrBlock *inner = irb_block(&b);
        IrValue *j = irb_param(&b, inner, e.i64_ty, false, IR_NONE);
        irb_br(&b, inner, &zero, 1);
        irb_at(&b, inner);
        IrValue *inc = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){j, irb_int(&b, e.i64_ty, 1)}, 2);
        IrValue *more = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){inc, args[1]}, 2);
        IrSucc edges[] = {{inner, 1, 1}, {back, 2, 0}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, inc}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    } else if (single) irb_br(&b, back, NULL, 0);
    else {
        IrValue *c = irb_field(&b, args[0], same ? x : y);
        last = emit_snapshot_site(w, b, e, c, iv, zero, back, getter, effect);
    }
    irb_at(&b, back);
    IrValue *one = irb_int(&b, e.i64_ty, 1);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, one}, 2);
    irb_br(&b, head, &next, 1);
    irb_at(&b, exit);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "field_arrays");
    if (effect || mode == FORWARD_BEFORE_INNER) {
        stats->planted_total++;
        ok &= !snapshot_hoisted(first) && !snapshot_hoisted(last);
        if (ok) stats->planted_rejected++;
    } else {
        stats->hand_total++;
        ok &= snapshot_hoisted(first) && snapshot_hoisted(last) &&
              (first.p->def->operands[0] == last.p->def->operands[0]) == same;
        if (ok) stats->hand_passed++;
    }
    if (!ok) fprintf(stderr, "FAIL field arrays %d %d %d (%s)\n", same, effect, mode,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected rewrite");
    world_free(w);
}

static void check_guard_reentry(TvArrayOptStats *stats, bool count, bool size) {
    World *w = world_new();
    tv_set_opt_level(w, size ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Ty *point = tv_trivial_pair_struct(w, "Point", e.dbl_ty, NULL, NULL);
    const Ty *arr = tv_swift_array_type(w, point, NULL, NULL, NULL);
    IrFunc *call = count ? declare(w, "$sSa5countSivg", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD, .params = {slot(arr, IR_IN_TRIVIAL)},
        .results = {slot(e.int_ty, IR_OUT_TRIVIAL)}
    }), NULL) : decl_getter(w, &e, arr, point);
    IrB b = begin(w, "guard_reentry", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(e.int_ty, IR_IN_TRIVIAL), slot(arr, IR_IN_TRIVIAL)},
        .results = {slot(count ? e.int_ty : point, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrValue *result = irb_apply(&b, irb_func_ref(&b, call), NULL,
                                count ? &args[1] : args, count ? 1 : 2, 0);
    irb_return(&b, result);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "guard_reentry");
    uint32_t blocks = b.f->blocks.count;
    ok = ok && blocks > 1 && run_pass_and_verify(w, b.f, "guard_reentry") &&
         run_pass_and_verify(w, b.f, "guard_reentry") && b.f->blocks.count == blocks &&
         count_bi(b.f, "castBitPatternFromBridgeObject") == 1;
    stats->hand_total++;
    if (ok) stats->hand_passed++;
    else fprintf(stderr, "FAIL guard reentry (count=%d size=%d)\n", count, size);
    world_free(w);
}

static void check_unused_snapshot(TvArrayOptStats *stats, unsigned test) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    IrFunc *observe = declare(w, "observe", make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
    IrB b = begin(w, "snapshot", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(e.arr_f64, IR_INDIRECT_INOUT),
            slot(e.int_ty, test == 3 ? IR_INDIRECT_ALIASABLE : IR_INDIRECT_INOUT)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrValue *tmp = irb_alloc_stack(&b, e.arr_f64, NULL);
    IrValue *read = irb_begin_access(&b, args[0], IR_ACCESS_READ, false);
    irb_copy_addr(&b, read, tmp, IR_F_INIT);
    irb_end_access(&b, read);
    if (test == 1) {
        IrValue *borrow = irb_load_borrow(&b, tmp);
        irb_end_borrow(&b, borrow);
    }
    if (test == 2) irb_apply(&b, irb_func_ref(&b, observe), NULL, NULL, 0, 0);
    IrValue *idx = irb_begin_access(&b, args[1], IR_ACCESS_MODIFY, false);
    IrValue *v = irb_field(&b, irb_load(&b, idx, IR_F_TRIVIAL), e.f_int);
    IrValue *one = irb_int(&b, w->Int64, 1);
    IrValue *next = emit_bi(&b, "add_Int64", w->Int64, (IrValue *[]){v, one}, 2);
    irb_store(&b, irb_struct(&b, e.int_ty, &next, 1), idx, IR_F_TRIVIAL);
    IrInst *store = b.block->last;
    irb_end_access(&b, idx);
    irb_destroy_addr(&b, tmp);
    irb_dealloc_stack(&b, tmp);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "snapshot") &&
              store->block == b.f->blocks.items[0] && count_bi(b.f, "add_Int64") == 1;
    if (test) {
        stats->planted_total++;
        ok &= tmp->def->block == b.f->blocks.items[0];
        if (ok) stats->planted_rejected++;
    } else {
        stats->hand_total++;
        ok &= !tmp->def->block && !tmp->uses;
        if (ok) stats->hand_passed++;
    }
    if (!ok) fprintf(stderr, "FAIL unused snapshot %u %s\n", test,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

enum SwapCase { SWAP_DIRECT, SWAP_EARLY, SWAP_SIZE, SWAP_ACCESS, SWAP_REPLACE, SWAP_EFFECT,
                SWAP_PROTO, SWAP_PRIOR, SWAP_ALIAS, SWAP_INDEX, SWAP_MANAGED };

static void check_swap(TvArrayOptStats *stats, enum SwapCase test) {
    World *w = world_new();
    tv_set_opt_level(w, test == SWAP_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Ty *arr = test == SWAP_MANAGED ? tv_swift_array_type(w, w->Obj, NULL, NULL, NULL) : e.arr_f64;
    const Dcl *method = tv_swift_proto_method(w, test == SWAP_PROTO ? "Other" : "MutableCollection", "swapAt");
    IrSlotTy idx = slot(e.int_ty, IR_INDIRECT_IN_GUARANTEED);
    IrFunc *swap = declare(w, "exchange", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD, .params = {idx, idx, slot(arr, IR_INDIRECT_INOUT)}
    }), method);
    swap->is_dynamic_replaceable = test == SWAP_REPLACE;
    IrB b = begin(w, "permute", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(arr, test == SWAP_ALIAS ? IR_INDIRECT_ALIASABLE : IR_INDIRECT_INOUT),
                                       slot(e.int_ty, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL),
                                       slot(e.i1_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *head = irb_block(&b), *exit = irb_block(&b);
    if (test == SWAP_PRIOR) {
        IrValue *a = irb_begin_access(&b, args[0], IR_ACCESS_READ, false);
        irb_end_access(&b, a);
    }
    irb_br(&b, head, NULL, 0);
    irb_at(&b, head);
    if (test == SWAP_EFFECT) {
        IrFunc *obs = declare(w, "observe", make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
        irb_apply(&b, irb_func_ref(&b, obs), NULL, NULL, 0, 0);
    }
    IrValue *access = irb_begin_access(&b, args[0], IR_ACCESS_MODIFY, test == SWAP_ACCESS);
    IrValue *ref = irb_func_ref(&b, swap);
    IrValue *x = irb_alloc_stack(&b, e.int_ty, NULL);
    irb_store(&b, args[1], x, IR_F_TRIVIAL);
    if (test == SWAP_INDEX) irb_store(&b, args[2], x, IR_F_TRIVIAL);
    IrValue *y = irb_alloc_stack(&b, e.int_ty, NULL);
    irb_store(&b, args[2], y, IR_F_TRIVIAL);
    irb_apply(&b, ref, NULL, (IrValue *[]){x, y, access}, 3, 0);
    IrInst *call = b.block->last;
    irb_dealloc_stack(&b, y);
    irb_dealloc_stack(&b, x);
    irb_end_access(&b, access);
    irb_cond_br(&b, args[3], head, exit);
    irb_at(&b, exit);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f);
    if (test == SWAP_EARLY || test == SWAP_SIZE) {
        Arena arena;
        arena_init(&arena, 32768);
        ok = ok && ir_opt_fp_intrinsics(w->m, b.f, &arena, true) && ir_verify_func(w->m, b.f);
        arena_free(&arena);
        ok = ok && count_bi(b.f, "cmp_eq_Int64") == 1 && head->last->op == IR_COND_BR_OP &&
             head->last->at.succs[1].block == call->block &&
             head->last->at.succs[0].block == call->block->last->at.succs[0].block;
    }
    ok = ok && run_pass_and_verify(w, b.f, "exchange") && run_pass_and_verify(w, b.f, "exchange_again");
    unsigned unique = 0, writes = 0;
    for (uint32_t k = 0; k < b.f->blocks.count; ++k) {
        for (IrInst *i = b.f->blocks.items[k]->first; i; i = i->next) {
            if (i->op == IR_IS_UNIQUE_OP) ++unique;
            if (i->op == IR_STORE_OP && i->operands[1]->def &&
                i->operands[1]->def->op == IR_INDEX_ADDR_OP) ++writes;
        }
    }
    if (test <= SWAP_EARLY) {
        stats->hand_total++;
        ok = ok && unique == 1 && writes == 2 && count_bi(b.f, "cmp_ult_Int64") == 2 &&
             call->block && call->block->preds.count == 1 &&
             call->block->preds.items[0]->last->at.succs[1].block == call->block;
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok = ok && !unique && !writes && call->block;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL exchange %d guards=%u writes=%u %s\n", test, unique, writes,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

static void check_witness_update(TvArrayOptStats *stats, unsigned test) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Dcl *proto = tv_swift_proto_method(w, test == 1 ? "Other" : "MutableCollection", "method")->parent;
    Dcl sub = {.kind = DCL_SUBSCRIPT, .name = sv_from_cstr("subscript"), .parent = proto};
    Dcl acc = {.kind = DCL_ACCESSOR, .parent = &sub, .acc = DCL_MODIFY};
    Conf conf = {.kind = CONF_BUILTIN, .type = e.arr_f64, .proto = proto};
    const IrSig *sig = ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_WITNESS, .coro = IR_CORO_YIELD_ONCE, .witness_proto = proto,
        .params = (IrSlotTy[]){slot(e.int_ty, IR_INDIRECT_IN_GUARANTEED), slot(e.arr_f64, IR_INDIRECT_INOUT)},
        .param_count = 2, .yields = (IrSlotTy[]){slot(e.dbl_ty, IR_INDIRECT_INOUT)}, .yield_count = 1
    });
    IrB b = begin(w, "witness_update", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(e.arr_f64, IR_INDIRECT_INOUT),
            slot(e.int_ty, IR_INDIRECT_IN_GUARANTEED), slot(e.dbl_ty, IR_INDIRECT_INOUT)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrValue *wm = irb_inst(&b, IR_WITNESS_METHOD_OP, NULL, 0, &(IrAttrs){
        .ty = e.arr_f64, .decl = &acc, .sig = sig, .confs = (const Conf *[]){&conf}, .conf_count = 1
    }, NULL, 0)->results[0];
    IrInst *ba = irb_inst(&b, IR_BEGIN_APPLY_OP, (IrValue *[]){wm, args[1], args[0]}, 3, NULL, NULL, 0);
    IrValue *v = irb_load(&b, ba->results[0], IR_F_TRIVIAL);
    IrValue *x = irb_field(&b, v, e.f_dbl);
    IrValue *sum = emit_bi(&b, "fadd_FPIEEE64", e.f64_ty, (IrValue *[]){x, x}, 2);
    IrValue *out = irb_struct(&b, e.dbl_ty, &sum, 1);
    irb_store(&b, out, test == 2 ? args[2] : ba->results[0], IR_F_TRIVIAL);
    irb_inst(&b, IR_END_APPLY_OP, &ba->results[1], 1, NULL, NULL, 0);
    if (test == 3) {
        IrBlock *tail = irb_block(&b);
        irb_br(&b, tail, NULL, 0);
        irb_at(&b, tail);
        irb_store(&b, out, args[2], IR_F_TRIVIAL);
    }
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "modify") &&
              run_pass_and_verify(w, b.f, "modify_again");
    uint32_t checks = count_bi(b.f, "cmp_uge_Int64");
    if (test) {
        stats->planted_total++;
        ok &= !checks && ba->block == b.f->blocks.items[0];
        if (ok) stats->planted_rejected++;
    } else {
        stats->hand_total++;
        IrInst *br = b.f->blocks.items[0]->last;
        ok &= checks == 1 && count_bi(b.f, "fadd_FPIEEE64") == 2 &&
              br->op == IR_COND_BR_OP && br->at.succs[0].block == ba->block &&
              br->at.succs[1].block->first->op == IR_IS_UNIQUE_OP &&
              br->at.succs[1].block->last->at.succs[1].block == ba->block;
        if (ok) stats->hand_passed++;
    }
    if (!ok) fprintf(stderr, "FAIL witness update %u (%u checks) %s\n", test, checks,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

static void check_buffer_iteration(TvArrayOptStats *stats, bool observe, bool reverse) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Ty *buf = tv_buffer_type(w, e.dbl_ty, e.int_ty);
    const Ty *it = tv_trivial_pair_struct(w, "Iterator", e.rp_ty, NULL, NULL);
    const Dcl *some, *none;
    const Ty *opt = tv_swift_opt_int_type(w, e.dbl_ty, &some, &none);
    IrFunc *make = declare(w, "$sSR12makeIteratorSR0B0Vyx_GyF", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD, .params = {slot(buf, IR_IN_TRIVIAL)},
        .results = {slot(it, IR_OUT_TRIVIAL)}
    }), NULL);
    IrFunc *next = declare(w, "$sSR8IteratorV4nextxSgyF", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD, .params = {slot(opt, IR_INDIRECT_OUT), slot(it, IR_INDIRECT_INOUT)}
    }), NULL);
    IrB b = begin(w, "buffer_walk", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(buf, IR_IN_TRIVIAL), slot(e.dbl_ty, IR_INDIRECT_INOUT)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *pre = b.block, *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
    IrValue *elem = irb_param(&b, body, e.dbl_ty, false, IR_NONE);
    IrValue *iter = irb_alloc_stack(&b, it, NULL);
    IrValue *init = irb_apply(&b, irb_func_ref(&b, make), NULL, args, 1, 0);
    irb_store(&b, init, iter, IR_F_TRIVIAL);
    irb_br(&b, head, NULL, 0);
    irb_at(&b, head);
    IrValue *ref = irb_func_ref(&b, next);
    IrValue *slot = irb_alloc_stack(&b, opt, NULL);
    irb_apply(&b, ref, NULL, (IrValue *[]){slot, iter}, 2, 0);
    IrValue *v = irb_load(&b, slot, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, slot);
    IrCase cases[] = {{.decl = reverse ? none : some}, {.decl = reverse ? some : none}};
    irb_switch_enum(&b, v, cases, (IrBlock *[]){reverse ? exit : body, reverse ? body : exit}, 2);
    irb_at(&b, body);
    if (observe) irb_load(&b, iter, IR_F_TRIVIAL);
    irb_store(&b, elem, args[1], IR_F_TRIVIAL);
    irb_br(&b, head, NULL, 0);
    irb_at(&b, exit);
    irb_dealloc_stack(&b, iter);
    irb_return_all(&b, NULL, 0);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    Arena a;
    arena_init(&a, 16384);
    bool ok = ir_verify_func(w->m, b.f);
    bool changed = ok && ir_opt_fp_intrinsics(w->m, b.f, &a, true);
    arena_free(&a);
    ok &= ir_verify_func(w->m, b.f) && body->first && body->last->at.succs[0].block == head;
    if (observe) {
        stats->planted_total++;
        ok &= !changed && head->last->op == IR_SWITCH_ENUM_OP && iter->def->block == pre;
        if (ok) stats->planted_rejected++;
    } else {
        stats->hand_total++;
        ok &= changed && count_bi(b.f, "cmp_ult_Int64") == 1 && !iter->def->block &&
              pre->last->op == IR_SWITCH_ENUM_OP && pre->last->at.succs[1].block == exit &&
              head->last->op == IR_COND_BR_OP && head->last->at.succs[1].block == exit &&
              body->first->op == IR_STORE_OP && body->first->operands[0] == elem;
        if (ok) stats->hand_passed++;
    }
    if (!ok) fprintf(stderr, "FAIL buffer_walk (observe=%d reverse=%d) %s\n", observe, reverse,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

static void check_slice_load(TvArrayOptStats *stats, bool mismatch) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *elem = tv_swift_value_struct(w, "Int64", w->Int64, NULL);
    const Ty *raw = ty_builtin(w->cx, mismatch ? "Vec2xInt32" : "Vec2xInt64");
    const Ty *box = tv_swift_value_struct(w, "PairStorage", raw, NULL);
    const Ty *base = tv_swift_value_struct(w, "SIMD2", box, NULL);
    const Ty *vec = ty_nominal(w->cx, ty_decl(base), &elem, 1);
    const Ty *index = tv_swift_value_struct(w, "Int", w->Int64, NULL);
    const Ty *buf = tv_buffer_type(w, elem, index);
    const Ty *slice = tv_slice_type(w, buf, index);
    const Ty *meta = ty_metatype_as(w->cx, ty_metatype(w->cx, vec), TY_META_THICK);
    IrFunc *init = declare(w, "$ss4SIMDPsEyxqd__cSTRd__7ElementQyd__6ScalarRtzlufC",
        make_sig(w, &(SigText){.rep = IR_REP_METHOD,
            .params = {slot(vec, IR_INDIRECT_OUT), slot(slice, IR_INDIRECT_IN_GUARANTEED),
                       slot(meta, IR_IN_TRIVIAL)}}), NULL);
    IrB b = begin(w, "slice_load", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(slice, IR_IN_TRIVIAL)},
        .results = {slot(vec, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *entry = b.block;
    IrValue *tmp = irb_alloc_stack(&b, vec, NULL);
    IrValue *src = irb_alloc_stack(&b, slice, NULL);
    IrValue *args[] = {tmp, src, irb_metatype(&b, meta)};
    IrValue *ref = irb_func_ref(&b, init);
    irb_store(&b, entry->params.items[0], src, IR_F_TRIVIAL);
    irb_apply(&b, ref, NULL, args, 3, 0);
    IrInst *call = entry->last;
    IrValue *v = irb_load(&b, tmp, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, src);
    irb_dealloc_stack(&b, tmp);
    irb_return(&b, v);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    Arena a;
    arena_init(&a, 16384);
    bool ok = ir_verify_func(w->m, b.f);
    bool changed = ok && ir_opt_fp_intrinsics(w->m, b.f, &a, true);
    arena_free(&a);
    ok &= ir_verify_func(w->m, b.f) && changed == !mismatch;
    if (mismatch) {
        stats->planted_total++;
        ok &= call->block == entry && b.f->blocks.count == 1;
        if (ok) stats->planted_rejected++;
    } else {
        stats->hand_total++;
        ok &= count_bi(b.f, "cmp_eq_Int64") == 1 && count_bi(b.f, "cmp_sge_Int64") == 2 &&
              count_bi(b.f, "cmp_sle_Int64") == 1 && entry->last->op == IR_COND_BR_OP &&
              entry->last->at.succs[1].block == call->block;
        if (ok) {
            IrInst *sw = entry->last->at.succs[0].block->last;
            ok &= sw->op == IR_SWITCH_ENUM_OP && sw->at.succs[1].block == call->block &&
                  sw->at.succs[0].block->last->prev->op == IR_STORE_OP &&
                  sw->at.succs[0].block->last->prev->operands[1] == tmp;
        }
        if (ok) stats->hand_passed++;
    }
    if (!ok) fprintf(stderr, "FAIL slice load (mismatch=%d) %s\n", mismatch,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

typedef enum ChunkCase {
    CHUNK_FULL, CHUNK_WIDE, CHUNK_WIDEST, CHUNK_STEP, CHUNK_TRAP, CHUNK_STORE, CHUNK_INDEX, CHUNK_INPUT, CHUNK_EXIT,
    CHUNK_REDUCE, CHUNK_REVERSE, CHUNK_REPEAT, CHUNK_PARTIAL, CHUNK_LIVE, CHUNK_SEED,
    CHUNK_SUB, CHUNK_EFFECT,
    CHUNK_ONCE, CHUNK_MUTABLE, CHUNK_EXTERNAL, CHUNK_OTHER, CHUNK_PLAIN, CHUNK_MISSING_TOKEN
} ChunkCase;

static void check_chunk_fold(TvArrayOptStats *stats, ChunkCase t) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Ty *elem = tv_swift_value_struct(w, "Int32", ty_builtin(w->cx, "Int32"), NULL);
    unsigned lanes = t == CHUNK_WIDE ? 32 : t == CHUNK_WIDEST ? 64 : 4;
    const char *type = one_printf(w->cx->arena, "Vec%uxInt32", lanes);
    const char *mul = one_printf(w->cx->arena, "mul_%s", type);
    const Ty *raw = ty_builtin(w->cx, type);
    const Dcl *value, *storage;
    const Ty *box = tv_swift_value_struct(w, "PairStorage", raw, &value);
    const Ty *base = tv_swift_value_struct(w, one_printf(w->cx->arena, "SIMD%u", lanes), box, &storage);
    const Ty *vec = ty_nominal(w->cx, ty_decl(base), &elem, 1);
    const Ty *buf = tv_buffer_type(w, elem, e.int_ty);
    DclList fields, cases, ptr_fields;
    dcl_fields(w->cx, ty_decl(buf), &fields);
    const Ty *opt = ty_of_member(w->cx, buf, fields.items[0], NULL);
    const Ty *ptr = opt->as.nominal.args[0];
    dcl_cases(w->cx, ty_decl(opt), &cases);
    dcl_fields(w->cx, ty_decl(ptr), &ptr_fields);
    bool reduce = t >= CHUNK_REDUCE && t < CHUNK_ONCE;
    const Ty *i32 = ty_builtin(w->cx, "Int32");
    IrB b = begin(w, "chunk_fold", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(buf, IR_IN_TRIVIAL), slot(vec, IR_IN_TRIVIAL),
            slot(vec, IR_INDIRECT_INOUT), slot(buf, IR_IN_TRIVIAL)},
        .results = {slot(reduce ? i32 : vec, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *pre = b.block, *head = irb_block(&b), *check = irb_block(&b);
    IrBlock *body = irb_block(&b), *exit = irb_block(&b);
    IrValue **args = pre->params.items;
    IrValue *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *p = irb_param(&b, body, ptr, false, IR_NONE);
    IrValue *acc = irb_alloc_stack(&b, vec, NULL);
    IrValue *seed = args[1];
    if (reduce && t != CHUNK_SEED) {
        IrValue *init = emit_bi(&b, "zeroInitializer", raw, NULL, 0);
        IrValue *inner = irb_struct(&b, box, &init, 1);
        seed = irb_struct(&b, vec, &inner, 1);
    }
    irb_store(&b, seed, acc, IR_F_TRIVIAL);
    IrGlobal *g = NULL;
    IrValue *owner = args[0];
    if (t >= CHUNK_ONCE) {
        g = ir_global(w->m, "chunk_data", IR_PRIVATE, buf, NULL);
        g->is_let = t != CHUNK_MUTABLE;
        g->is_declaration = t == CHUNK_EXTERNAL;
        g->token = t == CHUNK_MISSING_TOKEN ? NULL : "chunk_token";
        g->addressor = ir_func(w->m, "chunk_address", IR_PRIVATE,
                                make_sig(w, &(SigText){.rep = IR_REP_THIN,
                                    .results = {slot(w->Pointer, IR_OUT_TRIVIAL)}}), NULL);
        g->init_once = ir_func(w->m, "chunk_init", IR_PRIVATE,
                               make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
        owner = irb_global_addr(&b, g, true);
    }
    IrValue *count = irb_field(&b, owner, fields.items[1]);
    if (g) count = irb_load(&b, count, IR_F_TRIVIAL);
    IrValue *limit = irb_field(&b, count, e.f_int);
    IrValue *zero = irb_int(&b, e.i64_ty, 0);
    IrValue *step = irb_int(&b, e.i64_ty, t == CHUNK_STEP ? 2 : lanes);
    IrValue *empty = emit_bi(&b, "cmp_sle_Int64", w->Int1, (IrValue *[]){limit, zero}, 2);
    IrSucc edges[] = {{exit, 1, 0}, {head, 1, 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){empty, zero}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, head);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, step}, 2);
    IrValue *full = emit_bi(&b, "cmp_sle_Int64", w->Int1, (IrValue *[]){next, limit}, 2);
    irb_cond_br(&b, full, check, exit);
    irb_at(&b, check);
    if (t == CHUNK_OTHER) {
        IrGlobal *other = ir_global(w->m, "chunk_other", IR_PRIVATE, buf, NULL);
        other->addressor = g->addressor;
        g = other;
    }
    if (g) owner = irb_global_addr(&b, g, t != CHUNK_PLAIN);
    IrValue *pos = irb_field(&b, t == CHUNK_INPUT ? args[3] : owner, fields.items[0]);
    if (g) pos = irb_load(&b, pos, IR_F_TRIVIAL);
    irb_switch_enum(&b, pos, (IrCase[]){{.decl = cases.items[0]}, {.decl = cases.items[1]}},
                    (IrBlock *[]){body, exit}, 2);
    irb_at(&b, body);
    IrValue *origin = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, irb_field(&b, p, ptr_fields.items[0]), elem);
    IrValue *idx = irb_index_addr(&b, origin, t == CHUNK_INDEX ? zero : iv);
    IrValue *v = irb_load(&b, irb_cast(&b, IR_UNCHECKED_ADDR_CAST_OP, idx, vec), IR_F_TRIVIAL);
    IrValue *x = irb_field(&b, irb_field(&b, v, storage), value);
    if (t == CHUNK_TRAP) irb_cond_fail(&b, full, "trap");
    if (t == CHUNK_STORE) irb_store(&b, v, args[2], IR_F_TRIVIAL);
    IrValue *prod = emit_bi(&b, mul, raw, (IrValue *[]){x, x}, 2);
    IrValue *access = irb_begin_access(&b, acc, IR_ACCESS_MODIFY, false);
    IrValue *old = irb_load(&b, irb_field(&b, irb_field(&b, access, storage), value), IR_F_TRIVIAL);
    IrValue *sum = emit_bi(&b, one_printf(w->cx->arena, "add_%s", type), raw, (IrValue *[]){prod, old}, 2);
    IrValue *wrapped = irb_struct(&b, box, &sum, 1);
    irb_store(&b, irb_struct(&b, vec, &wrapped, 1), access, IR_F_TRIVIAL);
    irb_end_access(&b, access);
    IrValue *done = emit_bi(&b, "cmp_sge_Int64", w->Int1, (IrValue *[]){next, limit}, 2);
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){t == CHUNK_EXIT ? full : done, next}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, exit);
    IrValue *read = t == CHUNK_REVERSE ? irb_begin_access(&b, acc, IR_ACCESS_READ, false) : acc;
    IrValue *ret = irb_load(&b, read, IR_F_TRIVIAL);
    if (read != acc) irb_end_access(&b, read);
    if (reduce) {
        IrValue *inner = irb_field(&b, ret, storage);
        if (t == CHUNK_REVERSE || t == CHUNK_EFFECT) {
            IrValue *ref = irb_func_ref(&b, decl_ext_call(w, "observe"));
            if (t == CHUNK_EFFECT) irb_apply(&b, ref, NULL, NULL, 0, 0);
        }
        IrValue *lanes = irb_field(&b, inner, value);
        for (int k = 0; k < (t == CHUNK_PARTIAL ? 3 : 4); ++k) {
            int lane = t == CHUNK_REVERSE ? 3 - k : t == CHUNK_REPEAT && k == 3 ? 0 : k;
            IrValue *index = irb_int(&b, i32, lane);
            IrValue *part = emit_bi(&b, "extractelement_Vec4xInt32_Int32", i32,
                                    (IrValue *[]){lanes, index}, 2);
            if (!k) ret = part;
            else ret = emit_bi(&b, t == CHUNK_SUB ? "sub_Int32" : "add_Int32", i32,
                               (IrValue *[]){part, ret}, 2);
        }
        if (t == CHUNK_LIVE) irb_store(&b, irb_load(&b, acc, IR_F_TRIVIAL), args[2], IR_F_TRIVIAL);
    }
    irb_dealloc_stack(&b, acc);
    irb_return(&b, ret);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "chunk") &&
              run_pass_and_verify(w, b.f, "chunk_again");
    uint32_t n = count_bi(b.f, one_printf(w->cx->arena, "rapid_fp_dot_%s", type));
    uint32_t scalar = count_bi(b.f, "rapid_fp_dot_Int32");
    if (t == CHUNK_REDUCE || t == CHUNK_REVERSE) {
        stats->hand_total++;
        ok &= n == 0 && scalar == 1 && count_bi(b.f, "lshr_Int64") == 0 &&
              pre->last->at.succs[0].block != exit && head->preds.count == 2 &&
              seed->def->block != pre && count_bi(b.f, mul) == 1;
        if (ok) stats->hand_passed++;
    } else if (reduce) {
        stats->planted_total++;
        ok &= n == 1 && scalar == 0 && pre->last->at.succs[0].block == exit;
        if (ok) stats->planted_rejected++;
    } else if (t <= CHUNK_WIDEST || t == CHUNK_ONCE) {
        stats->hand_total++;
        ok &= n == 1 && count_bi(b.f, "and_Int64") == 1 && count_bi(b.f, "lshr_Int64") == 1 &&
              pre->last->at.succs[0].block == exit && pre->last->at.succs[1].block != head &&
              head->preds.count == 2 && count_bi(b.f, mul) == 1;
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok &= n == 0 && pre->last->at.succs[1].block == head;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL chunk fold %d (%u reductions) %s\n", t, n,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

typedef enum FoldCase {
    FOLD_SQUARE, FOLD_TWO, FOLD_SUM, FOLD_SCALE,
    FOLD_TRAP, FOLD_STORE, FOLD_STEP, FOLD_START, FOLD_STRAY
} FoldCase;

static void check_integer_fold(TvArrayOptStats *stats, FoldCase test, bool signed_limit) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *ty = ty_builtin(w->cx, "Int16");
    IrB b = begin(w, "fold", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Pointer, IR_IN_TRIVIAL), slot(w->Pointer, IR_IN_TRIVIAL),
                   slot(w->Int64, IR_IN_TRIVIAL), slot(ty, IR_IN_TRIVIAL), slot(ty, IR_IN_TRIVIAL)},
        .results = {slot(ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *pre = b.block, *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, w->Int64, false, IR_NONE);
    IrValue *acc = irb_param(&b, head, ty, false, IR_NONE);
    IrValue *result = irb_param(&b, exit, ty, false, IR_NONE);
    IrValue *start = irb_int(&b, w->Int64, test == FOLD_START);
    IrValue *a = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[0], ty);
    IrValue *c = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[1], ty);
    irb_br(&b, head, (IrValue *[]){start, args[3]}, 2);
    irb_at(&b, head);
    IrValue *more = emit_bi(&b, signed_limit ? "cmp_slt_Int64" : "cmp_ult_Int64",
                            w->Int1, (IrValue *[]){iv, args[2]}, 2);
    IrSucc edges[] = {{body, 1, 0}, {exit, 1, 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, acc}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, body);
    IrValue *x = irb_load(&b, irb_index_addr(&b, a, iv), IR_F_TRIVIAL);
    IrValue *y = x;
    if (test == FOLD_TWO) y = irb_load(&b, irb_index_addr(&b, c, iv), IR_F_TRIVIAL);
    if (test == FOLD_SCALE) y = args[4];
    if (test == FOLD_TRAP) irb_cond_fail(&b, more, "overflow");
    if (test == FOLD_STORE) irb_store(&b, x, c, IR_F_TRIVIAL);
    IrValue *prod = test == FOLD_SUM ? x : emit_bi(&b, "mul_Int16", ty, (IrValue *[]){x, y}, 2);
    IrValue *sum = emit_bi(&b, "add_Int16", ty, (IrValue *[]){prod, acc}, 2);
    IrValue *step = irb_int(&b, w->Int64, test == FOLD_STEP ? 2 : 1);
    IrValue *next = emit_bi(&b, "add_Int64", w->Int64, (IrValue *[]){iv, step}, 2);
    irb_br(&b, head, (IrValue *[]){next, sum}, 2);
    irb_at(&b, exit);
    if (test == FOLD_STRAY) irb_store(&b, acc, c, IR_F_TRIVIAL);
    irb_return(&b, result);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "fold") &&
              run_pass_and_verify(w, b.f, "fold_again");
    unsigned n = count_bi(b.f, "rapid_fp_dot_Int16");
    if (test >= FOLD_TRAP) {
        stats->planted_total++;
        ok &= n == 0;
        if (ok) stats->planted_rejected++;
    } else {
        stats->hand_total++;
        IrInst *guard = pre->last;
        ok &= n == 1 && b.f->blocks.count == (signed_limit ? 3u : 2u) &&
              count_bi(b.f, "mul_Int16") == 0 && count_bi(b.f, "add_Int64") == 0;
        if (signed_limit) {
            IrInst *cmp = guard->prev;
            ok &= guard->op == IR_COND_BR_OP && guard->at.succs[1].block == exit &&
                  guard->operand_count == 2 && guard->operands[1] == args[3] &&
                  cmp && cmp->op == IR_BUILTIN_OP && sv_eq_cstr(cmp->at.text, "cmp_sgt_Int64") &&
                  cmp->operands[0] == args[2] && cmp->operands[1] == start &&
                  guard->operands[0] == cmp->results[0];
        } else ok &= guard->op == IR_BR_OP && guard->at.succs[0].block == exit;
        if (ok) {
            IrInst *dot = signed_limit ? guard->at.succs[0].block->last->prev : guard->prev;
            ok &= dot && dot->op == IR_BUILTIN_OP && dot->operand_count == 4 &&
                  dot->operands[0] == args[0] && dot->operands[2] == args[2] &&
                  dot->operands[3] == args[3];
            if (ok && test == FOLD_SUM)
                ok &= dot->operands[1]->def && sv_eq_cstr(dot->operands[1]->def->at.text, "1");
            else if (ok)
                ok &= dot->operands[1] == args[test == FOLD_SQUARE ? 0 : test == FOLD_TWO ? 1 : 4];
        }
        if (ok) stats->hand_passed++;
    }
    if (!ok) fprintf(stderr, "FAIL integer fold %d signed=%d (%u reductions)\n", test, signed_limit, n);
    world_free(w);
}

typedef enum {
    PTR_SUM, PTR_BROADCAST, PTR_SWAP, PTR_UNSIGNED, PTR_DOUBLE_USE,
    PTR_OFFSET, PTR_ACC_INDEX, PTR_LIMIT, PTR_COUNTER, PTR_HEADER_EFFECT,
    PTR_LOAD_TYPE, PTR_FACTOR, PTR_STRIDE, PTR_BODY_EFFECT
} PointerFoldCase;

static bool match_projection(IrValue *v, IrValue *base) {
    return v->def && v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operands[0] == base;
}

/* Exercise converted indices, projections and an exit that uses the
 * accumulator directly. Every accepted input has a full-width counter. */
static void check_pointer_fold(TvArrayOptStats *stats, PointerFoldCase test) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Dcl *field;
    const Ty *ptr = tv_trivial_pair_struct(w, "Buffer", w->Pointer, &field, NULL);
    IrSlotTy word = slot(e.int_ty, IR_IN_TRIVIAL);
    IrB b = begin(w, "pointer_fold", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(ptr, IR_IN_TRIVIAL), word, word},
        .results = {slot(e.i64_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *pre = b.block, *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
    IrValue *acc = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *counter = irb_param(&b, head, e.int_ty, false, IR_NONE);
    IrValue *zero = irb_int(&b, w->Int64, 0);
    IrValue *start = irb_struct(&b, e.int_ty, &zero, 1);
    IrValue *seed = irb_field(&b, args[2], e.f_int);
    irb_br(&b, head, (IrValue *[]){seed, start}, 2);
    irb_at(&b, head);
    IrValue *iv = irb_field(&b, counter, e.f_int);
    IrValue *limit = test == PTR_LIMIT ? acc : irb_field(&b, args[1], e.f_int);
    if (test == PTR_HEADER_EFFECT) irb_cond_fail(&b, irb_int(&b, w->Int1, 1), "stop");
    IrValue *more = emit_bi(&b, test == PTR_UNSIGNED ? "cmp_ult_Int64" : "cmp_slt_Int64",
                            w->Int1, (IrValue *[]){iv, limit}, 2);
    irb_cond_br(&b, more, body, exit);
    irb_at(&b, body);
    IrValue *base = irb_field(&b, args[0], field);
    const Ty *element = test == PTR_LOAD_TYPE ? ty_builtin(w->cx, "Int32") : e.i64_ty;
    IrValue *p = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, base, element);
    IrValue *one = irb_int(&b, w->Int64, 1);
    IrValue *idx = test == PTR_ACC_INDEX ? acc : iv;
    if (test == PTR_OFFSET) idx = emit_bi(&b, "add_Int64", w->Int64, (IrValue *[]){iv, one}, 2);
    idx = emit_bi(&b, "truncOrBitCast_Int64_Word", w->Word, &idx, 1);
    IrValue *address = irb_index_addr(&b, p, idx);
    IrValue *raw = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &address, 1, NULL, NULL, 0)->results[0];
    IrValue *back = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, raw, e.i64_ty);
    IrValue *x = irb_load(&b, back, IR_F_TRIVIAL);
    if (test == PTR_BODY_EFFECT) irb_store(&b, acc, back, IR_F_TRIVIAL);
    if (test == PTR_BROADCAST || test == PTR_SWAP || test == PTR_FACTOR) {
        IrValue *y = test == PTR_FACTOR ? acc : irb_field(&b, args[2], e.f_int);
        IrValue *ops[] = {test == PTR_SWAP ? y : x, test == PTR_SWAP ? x : y};
        x = emit_bi(&b, "mul_Int64", e.i64_ty, ops, 2);
    }
    IrValue *sum = emit_bi(&b, "add_Int64", w->Int64, (IrValue *[]){acc, x}, 2);
    IrValue *step = test == PTR_STRIDE ? irb_int(&b, w->Int64, 2) : one;
    IrValue *inc = emit_bi(&b, "add_Int64", w->Int64, (IrValue *[]){iv, step}, 2);
    IrValue *next = irb_struct(&b, e.int_ty, &inc, 1);
    irb_br(&b, head, (IrValue *[]){sum, next}, 2);
    irb_at(&b, exit);
    IrValue *result = test == PTR_COUNTER ? iv : acc;
    if (test == PTR_DOUBLE_USE) result = emit_bi(&b, "add_Int64", w->Int64, (IrValue *[]){acc, acc}, 2);
    irb_return(&b, result);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "pointer_fold") &&
              run_pass_and_verify(w, b.f, "pointer_fold_again");
    unsigned count = count_bi(b.f, "rapid_fp_dot_Int64");
    if (test >= PTR_OFFSET) {
        stats->planted_total++;
        if (ok && !count) stats->planted_rejected++;
        else ok = false;
    } else {
        stats->hand_total++;
        ok &= count == 1 && exit->params.count == 1 && exit->first && exit->first->operand_count &&
              exit->first->operands[0] == exit->params.items[0] &&
              b.f->blocks.count == (test == PTR_UNSIGNED ? 2u : 3u);
        if (ok && test == PTR_DOUBLE_USE)
            ok &= exit->first->operand_count == 2 && exit->first->operands[1] == exit->params.items[0];
        if (ok) {
            IrInst *dot = test == PTR_UNSIGNED ? pre->last->prev :
                          pre->last->at.succs[0].block->last->prev;
            ok &= dot && dot->op == IR_BUILTIN_OP && dot->operand_count == 4 &&
                  match_projection(dot->operands[0], args[0]) &&
                  match_projection(dot->operands[2], args[1]) && dot->operands[3] == seed;
            if (ok && (test == PTR_BROADCAST || test == PTR_SWAP))
                ok &= match_projection(dot->operands[1], args[2]);
        }
        if (ok) stats->hand_passed++;
    }
    if (!ok) fprintf(stderr, "FAIL pointer fold %d (%u reductions) %s\n", test, count,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

enum RetryStore { RETRY_COPY, RETRY_OTHER, RETRY_FLIP, RETRY_DYNAMIC, RETRY_READ, RETRY_EFFECT,
                  RETRY_RELOAD, RETRY_SIZE };

static void check_retry_store(TvArrayOptStats *stats, enum RetryStore test) {
    World *w = world_new();
    tv_set_opt_level(w, test == RETRY_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    IrFunc *modify = declare(w, "$sSayxSiciM", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD, .coro = IR_CORO_YIELD_ONCE,
        .params = {slot(e.int_ty, IR_IN_TRIVIAL), slot(e.arr_f64, IR_INDIRECT_INOUT)},
        .yields = {slot(e.dbl_ty, IR_INDIRECT_INOUT)}
    }), NULL);
    IrB b = begin(w, "retry_store", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(e.arr_f64, IR_IN_TRIVIAL), slot(e.dbl_ty, IR_IN_TRIVIAL),
                                      slot(e.i64_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrBlock *entry = b.block, *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
    IrValue **p = entry->params.items, *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *a = irb_alloc_stack(&b, e.arr_f64, NULL);
    IrValue *other = irb_alloc_stack(&b, e.arr_f64, NULL);
    irb_store(&b, p[0], other, IR_F_TRIVIAL);
    IrValue *initial = test == RETRY_RELOAD ? irb_load(&b, other, IR_F_TRIVIAL) : p[0];
    irb_store(&b, initial, a, IR_F_TRIVIAL);
    IrValue *fn = irb_func_ref(&b, modify);
    IrValue *zero = irb_int(&b, e.i64_ty, 0), *one = irb_int(&b, e.i64_ty, 1);
    IrValue *buf = irb_field(&b, test == RETRY_OTHER ? other : a, e.f_buf);
    IrValue *raw = irb_field(&b, irb_field(&b, buf, e.f_stor), e.f_raw);
    IrValue *u = irb_inst(&b, IR_IS_UNIQUE_OP, &raw, 1, NULL, NULL, 0)->results[0];
    IrSucc edges[] = {{exit, 1, 0}, {head, 1, 1}};
    if (test == RETRY_FLIP) {
        edges[0] = (IrSucc){head, 1, 1};
        edges[1] = (IrSucc){exit, 2, 0};
    }
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){u, zero}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, head);
    IrValue *more = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, p[2]}, 2);
    irb_cond_br(&b, more, body, exit);
    irb_at(&b, body);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, one}, 2);
    IrValue *idx = irb_struct(&b, e.int_ty, &iv, 1);
    IrValue *access = irb_begin_access(&b, a, IR_ACCESS_MODIFY, test == RETRY_DYNAMIC);
    IrInst *call = irb_inst(&b, IR_BEGIN_APPLY_OP, (IrValue *[]){fn, idx, access}, 3, NULL, NULL, 0);
    if (test == RETRY_READ) irb_load(&b, call->results[0], IR_F_TRIVIAL);
    irb_store(&b, p[1], call->results[0], IR_F_TRIVIAL);
    irb_inst(&b, IR_END_APPLY_OP, &call->results[1], 1, NULL, NULL, 0);
    irb_end_access(&b, access);
    if (test == RETRY_EFFECT) irb_store(&b, p[0], a, IR_F_TRIVIAL);
    irb_br(&b, head, &next, 1);
    irb_at(&b, exit);
    irb_dealloc_stack(&b, other);
    irb_dealloc_stack(&b, a);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "retry_store") &&
              run_pass_and_verify(w, b.f, "retry_store");
    if (test == RETRY_COPY) {
        IrBlock *check = body->last->op == IR_COND_BR_OP ? body->last->at.succs[1].block : NULL;
        ok = ok && check && check->first->op == IR_IS_UNIQUE_OP && check->last->op == IR_COND_BR_OP &&
             check->last->at.succs[1].block == call->block && body->last->at.succs[0].block == call->block &&
             check->last->at.succs[0].block->last->prev->op == IR_STORE_OP &&
             count_bi(b.f, "cmp_uge_Int64") == 1 && entry->last->operands[0] == u;
        stats->hand_total++;
        stats->hand_passed += ok;
    } else {
        ok = ok && call->block == body && body->last->op == IR_BR_OP && !count_bi(b.f, "cmp_uge_Int64");
        stats->planted_total++;
        stats->planted_rejected += ok;
    }
    if (!ok) fprintf(stderr, "FAIL retry store %d (%s)\n", test,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected rewrite");
    world_free(w);
}

enum OutputCase {
    OUTPUT_PRIVATE, OUTPUT_COPY, OUTPUT_ADDR, OUTPUT_INDEX, OUTPUT_VALUE, OUTPUT_TRAP,
    OUTPUT_UNKNOWN, OUTPUT_REPLACE, OUTPUT_DYNAMIC, OUTPUT_SIZE
};

static void check_output_store(TvArrayOptStats *stats, enum OutputCase test, unsigned direct, bool native) {
    World *w = world_new();
    tv_set_opt_level(w, test == OUTPUT_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Dcl *x, *y;
    const Ty *pair = tv_trivial_pair_struct(w, "Point", e.arr_f64, &x, &y);
    if (direct) pair = e.arr_f64;
    IrFunc *modify = declare(w, "$sSayxSiciM", make_sig(w, &(SigText){
        .rep = IR_REP_METHOD, .coro = IR_CORO_YIELD_ONCE,
        .params = {slot(e.int_ty, IR_IN_TRIVIAL), slot(e.arr_f64, IR_INDIRECT_INOUT)},
        .yields = {slot(e.dbl_ty, IR_INDIRECT_INOUT)}
    }), NULL);
    IrB b = begin(w, "output_field", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(pair, IR_IN_TRIVIAL), slot(e.dbl_ty, IR_IN_TRIVIAL),
            slot(e.dbl_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrBlock *entry = b.block;
    IrValue **args = entry->params.items;
    IrValue *r = irb_alloc_stack(&b, pair, NULL);
    irb_store(&b, args[0], r, IR_F_TRIVIAL);
    IrValue *fn = irb_func_ref(&b, modify);
    IrBlock *head = irb_block(&b), *body = irb_block(&b), *slow = irb_block(&b);
    IrBlock *back = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, e.i64_ty, false, IR_NONE);
    IrValue *zero = irb_int(&b, e.i64_ty, 0);
    if (test == OUTPUT_ADDR) {
        IrValue *alias = direct ? r : irb_field(&b, r, x);
        irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &alias, 1, NULL, NULL, 0);
    }
    irb_br(&b, head, &zero, 1);
    irb_at(&b, head);
    IrValue *more = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, args[3]}, 2);
    irb_cond_br(&b, more, body, exit);
    irb_at(&b, body);
    if (test == OUTPUT_COPY) irb_load(&b, r, IR_F_TRIVIAL);
    if (test == OUTPUT_REPLACE) irb_store(&b, args[0], r, IR_F_TRIVIAL);
    if (test == OUTPUT_UNKNOWN)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
    IrValue *value = args[1];
    if (direct) {
        IrFunc *math = declare(w, "cos", make_sig(w, &(SigText){
            .rep = IR_REP_C, .params = {slot(e.dbl_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        value = irb_apply(&b, irb_func_ref(&b, math), NULL, &value, 1, 0);
    }
    IrValue *a = irb_begin_access(&b, r, IR_ACCESS_MODIFY, test == OUTPUT_DYNAMIC);
    IrValue *arr = direct ? a : irb_field(&b, a, x), *idx = test == OUTPUT_INDEX ? zero : iv;
    IrValue *wrapped = irb_struct(&b, e.int_ty, &idx, 1);
    if (direct == 3) {
        body = irb_block(&b);
        irb_br(&b, body, &wrapped, 1);
        irb_at(&b, body);
        wrapped = irb_param(&b, body, e.int_ty, false, IR_NONE);
    }
    IrValue *checked = direct >= 2 && test != OUTPUT_INDEX ? irb_field(&b, wrapped, e.f_int) : iv;
    IrValue *base, *count;
    emit_mut_guard(&b, &e, arr, slow, &base, &count, native);
    IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){checked, count}, 2);
    irb_cond_fail(&b, bad, "index");
    if (test == OUTPUT_TRAP) irb_cond_fail(&b, more, "other");
    IrValue *data = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, base, e.dbl_ty);
    IrBlock *fast = b.block;
    irb_store(&b, value, irb_index_addr(&b, data, checked), IR_F_TRIVIAL);
    irb_br(&b, back, NULL, 0);
    irb_at(&b, slow);
    IrInst *call = irb_inst(&b, IR_BEGIN_APPLY_OP, (IrValue *[]){fn, wrapped, arr}, 3, NULL, NULL, 0);
    irb_store(&b, test == OUTPUT_VALUE ? args[2] : value, call->results[0], IR_F_TRIVIAL);
    irb_inst(&b, IR_END_APPLY_OP, &call->results[1], 1, NULL, NULL, 0);
    irb_br(&b, back, NULL, 0);
    irb_at(&b, back);
    irb_end_access(&b, a);
    IrValue *one = irb_int(&b, e.i64_ty, 1);
    IrValue *next = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){iv, one}, 2);
    if (direct == 2) {
        IrValue *done = emit_bi(&b, "cmp_eq_Int64", e.i1_ty, (IrValue *[]){next, args[3]}, 2);
        IrSucc edges[] = {{exit, 1, 0}, {head, 1, 1}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){done, next}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    } else irb_br(&b, head, &next, 1);
    irb_at(&b, exit);
    irb_dealloc_stack(&b, r);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f) && run_pass_and_verify(w, b.f, "output_field") &&
              run_pass_and_verify(w, b.f, "output_field");
    bool moved = !count->def->block && !bad->def->block;
    if (!direct) ok &= moved == (test == OUTPUT_PRIVATE);
    else {
        bool cached = head->params.count == 2 && back->params.count == 1;
        ok = ok && !moved && cached == (test == OUTPUT_PRIVATE);
        if (cached) {
            IrBlock *gate = native ? body : body->last->at.succs[1].block;
            IrValue *no = entry->last->operands[1], *yes = fast->last->operands[0];
            ok = ok && no->def && yes->def && sv_eq_cstr(no->def->at.text, "0") &&
                 sv_eq_cstr(yes->def->at.text, "1") && slow->last->operands[0] == no &&
                 gate->last->operands[0] == head->params.items[1] &&
                 gate->last->at.succs[0].block == fast &&
                 gate->last->at.succs[1].block->first->op == IR_IS_UNIQUE_OP &&
                 back->last->operands[back->last->operand_count - 1] == back->params.items[0];
        }
    }
    if (!ok) fprintf(stderr, "FAIL output store %d form %u native %d (%s)\n", test, direct, native,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected rewrite");
    if (test == OUTPUT_PRIVATE) { stats->hand_total++; stats->hand_passed += ok; }
    else { stats->planted_total++; stats->planted_rejected += ok; }
    world_free(w);
}

enum WordCase {
    WORD_XOR, WORD_AND, WORD_OR, WORD_CARRY, WORD_EDGE, WORD_RESET, WORD_SHIFT, WORD_REPEAT, WORD_REVERSE, WORD_ADD,
    WORD_STEP, WORD_COUNT, WORD_CHECK, WORD_STALE, WORD_INITIAL, WORD_ALIAS, WORD_SHARED,
    WORD_TRAP, WORD_CALL, WORD_DYNAMIC, WORD_SIZE
};

enum WordGuard { WG_TAGGED, WG_DIRECT, WG_COUNT, WG_SPLIT, WG_MASK, WG_OFFSET, WG_OTHER, WG_GUARD };

static IrValue *word_limit(IrB *b, const LfpEnv *e, IrValue *array, enum WordGuard guard) {
    const Ty *i64 = e->i64_ty;
    const Ty *word = ty_builtin(b->m->cx, "Word");
    IrValue *v = irb_load_borrow(b, array);
    IrValue *buf = irb_field(b, v, e->f_buf);
    IrValue *raw = irb_field(b, irb_field(b, buf, e->f_stor), e->f_raw);
    IrValue *bits = emit_bi(b, "castBitPatternFromBridgeObject", word, &raw, 1);
    IrValue *mask = irb_int(b, word, guard == WG_MASK ? 7 : INT64_C(0x0ffffffffffffff8));
    IrValue *masked = emit_bi(b, "and_Word", word, (IrValue *[]){bits, mask}, 2);
    IrValue *ptr = emit_bi(b, "inttoptr_Word", e->rp_ty, &masked, 1);
    IrValue *off = irb_int(b, word, guard == WG_OFFSET ? 24 : 16);
    IrValue *cp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){ptr, off}, 2, NULL, NULL, 0)->results[0];
    IrValue *end = irb_load(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, cp, i64), IR_F_TRIVIAL);
    irb_end_borrow(b, v);
    return end;
}

static bool check_word_update(enum WordCase mode, enum WordGuard guard) {
    World *w = world_new();
    tv_set_opt_level(w, mode == WORD_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Ty *i64 = e.i64_ty, *i32 = ty_builtin(w->cx, "Int32");
    const Dcl *member;
    const Ty *elt = tv_ref_record(w, "Int32", i32, &member);
    const Ty *arr = ty_nominal(w->cx, ty_decl(e.arr_f64), &elt, 1);
    IrFunc *observe = decl_ext_call(w, "observe");
    IrB b = begin(w, "apply_slices", make_sig(w, &(SigText){.rep = IR_REP_THIN, .params = {
        slot(arr, mode == WORD_SHARED ? IR_INDIRECT_ALIASABLE : IR_INDIRECT_INOUT),
        slot(i64, mode == WORD_ALIAS ? IR_INDIRECT_ALIASABLE : IR_INDIRECT_INOUT),
        slot(i64, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL), slot(arr, IR_INDIRECT_INOUT)}}), NULL);
    IrValue **args = b.block->params.items;
    IrBlock *head = irb_block(&b), *test = irb_block(&b), *body = irb_block(&b);
    IrBlock *slow = irb_block(&b), *back = irb_block(&b), *done = irb_block(&b);
    IrValue *iv = irb_param(&b, head, i64, false, IR_NONE);
    IrValue *zero = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1), *two = irb_int(&b, i64, 2);
    IrValue *initial = irb_load(&b, args[1], IR_F_TRIVIAL);
    bool carry = mode >= WORD_CARRY && mode <= WORD_RESET;
    IrValue *state = carry ? irb_param(&b, head, i64, false, IR_NONE) : NULL;
    IrValue *last = carry ? irb_param(&b, back, i64, false, IR_NONE) : NULL;
    irb_br(&b, head, (IrValue *[]){zero, initial}, 1 + carry);
    irb_at(&b, head);
    IrValue *cursor = carry ? state : irb_load(&b, args[1], IR_F_TRIVIAL);
    IrValue *end = args[2];
    if (guard >= WG_COUNT) end = word_limit(&b, &e, guard == WG_OTHER ? args[4] : args[0], guard);
    IrValue *more = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){cursor, end}, 2);
    irb_cond_br(&b, more, test, done);
    irb_at(&b, test);
    IrValue *limit = mode == WORD_COUNT ? one : two;
    IrValue *again = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){iv, limit}, 2);
    irb_cond_br(&b, again, body, done);
    irb_at(&b, body);
    IrValue *k = mode == WORD_REVERSE ? emit_bi(&b, "sub_Int64", i64, (IrValue *[]){one, iv}, 2) : iv;
    IrValue *width = irb_int(&b, i64, mode == WORD_SHIFT ? 31 : 32);
    IrValue *by = emit_bi(&b, "mul_Int64", i64, (IrValue *[]){k, width}, 2);
    IrValue *bits = emit_bi(&b, "lshr_Int64", i64, (IrValue *[]){args[3], mode == WORD_REPEAT ? zero : by}, 2);
    IrValue *part = emit_bi(&b, carry ? "truncOrBitCast_Int64_Int32" : "trunc_Int64_Int32", i32, &bits, 1);
    IrValue *access = irb_begin_access(&b, args[0], IR_ACCESS_MODIFY, mode == WORD_DYNAMIC);
    IrValue *base, *count;
    IrValue *other = NULL;
    if (guard == WG_GUARD) {
        IrValue *buf = irb_field(&b, args[4], e.f_buf);
        other = irb_field(&b, irb_field(&b, buf, e.f_stor), e.f_raw);
    }
    emit_mut_guard_form(&b, &e, access, slow, &base, &count, guard != WG_TAGGED, guard == WG_SPLIT);
    if (other) {
        IrInst *u = body->last->operands[0]->def;
        u->operands[0]->uses--;
        u->operands[0] = other;
        other->uses++;
    }
    IrBlock *fast = b.block;
    IrValue *idx = mode == WORD_STALE ? initial : cursor;
    IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){idx, count}, 2);
    if (mode != WORD_CHECK) irb_cond_fail(&b, bad, "index");
    IrValue *data = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, base, elt);
    IrValue *dest = irb_index_addr(&b, data, idx);
    IrValue *old = irb_field(&b, irb_load(&b, dest, IR_F_TRIVIAL), member);
    const char *op = mode == WORD_AND ? "and_Int32" : mode == WORD_OR ? "or_Int32" :
                     mode == WORD_ADD ? "add_Int32" : "xor_Int32";
    IrValue *out = emit_bi(&b, op, i32, (IrValue *[]){old, part}, 2);
    irb_store(&b, irb_struct(&b, elt, &out, 1), dest, IR_F_TRIVIAL);
    IrValue *edge = mode == WORD_EDGE ? initial : cursor;
    irb_br(&b, back, &edge, carry);
    irb_at(&b, slow);
    irb_apply(&b, irb_func_ref(&b, observe), NULL, NULL, 0, 0);
    irb_br(&b, back, &cursor, carry);
    irb_at(&b, back);
    irb_end_access(&b, access);
    if (mode == WORD_CALL) irb_apply(&b, irb_func_ref(&b, observe), NULL, NULL, 0, 0);
    if (mode == WORD_TRAP) irb_cond_fail(&b, again, "other");
    IrValue *value = mode == WORD_INITIAL ? initial : carry ? last : cursor;
    IrValue *step = mode == WORD_STEP ? two : one;
    IrValue *pos = emit_bi(&b, "add_Int64", i64, (IrValue *[]){value, step}, 2);
    irb_store(&b, pos, args[1], IR_F_TRIVIAL);
    IrValue *next = emit_bi(&b, "add_Int64", i64, (IrValue *[]){iv, one}, 2);
    irb_br(&b, head, (IrValue *[]){next, mode == WORD_RESET ? initial : pos}, 1 + carry);
    irb_at(&b, done);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f);
    for (int k = 0; k < 2 && ok; ++k) {
        ir_opt_loop_pass_with(w->m, b.f, w->cx->arena, IR_LOOP_IDIOM);
        ok = ir_verify_func(w->m, b.f) && !b.f->refused;
    }
    bool fold = mode <= WORD_CARRY && guard <= WG_SPLIT;
    ok = ok && back->params.count == (unsigned)fold + carry &&
         count_bi(b.f, "cmp_ule_Int64") == (fold ? 2u : 0u);
    if (ok && fold) {
        IrBlock *wide = fast->last->at.succs[0].block, *narrow = fast->last->at.succs[1].block;
        const char *expected = mode == WORD_AND ? "and_Int64" : mode == WORD_OR ? "or_Int64" : "xor_Int64";
        ok = pos->def->operands[1] == back->params.items[carry] && next->def->operands[1] == back->params.items[carry] &&
             wide->last->prev->op == IR_STORE_OP && wide->last->prev->operands[0]->ty == i64 &&
             sv_eq_cstr(wide->last->prev->operands[0]->def->at.text, expected) &&
             sv_eq_cstr(wide->last->operands[carry]->def->at.text, "2") &&
             sv_eq_cstr(narrow->last->operands[carry]->def->at.text, "1") &&
             slow->last->operands[carry] == narrow->last->operands[carry];
    }
    if (!ok) fprintf(stderr, "FAIL word update mode %d guard %d\n", mode, guard);
    world_free(w);
    return ok;
}

enum RunCase {
    RUN_XOR, RUN_OR, RUN_AND, RUN_ORDER, RUN_MIX, RUN_SHORT, RUN_COUNT, RUN_START, RUN_LINK, RUN_EXIT,
    RUN_CALL, RUN_ALIAS, RUN_OTHER, RUN_STEP, RUN_INDEX, RUN_ALIGN, RUN_MASK, RUN_TAIL, RUN_OBSERVER, RUN_SIZE
};

/* Two successive checked updates of an exclusive buffer. The native
 * edge stores one full word when its alignment and limits permit it. */
static bool check_word_run(enum RunCase mode) {
    World *w = world_new();
    tv_set_opt_level(w, mode == RUN_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Ty *i64 = e.i64_ty, *i32 = ty_builtin(w->cx, "Int32"), *bit = e.i1_ty;
    const Dcl *member;
    const Ty *elt = tv_ref_record(w, "Int32", i32, &member);
    const Ty *arr = ty_nominal(w->cx, ty_decl(e.arr_f64), &elt, 1);
    TyElem fields[] = {{.type = i64}, {.type = i64}, {.type = i64}};
    const Ty *record = ty_tuple(w->cx, fields, mode == RUN_SHORT ? 3 : 2);
    IrFunc *observe = decl_ext_call(w, "observe");
    IrB b = begin(w, "apply_record", make_sig(w, &(SigText){.rep = IR_REP_THIN, .params = {
        slot(arr, mode == RUN_ALIAS ? IR_INDIRECT_ALIASABLE : IR_INDIRECT_INOUT),
        slot(i64, IR_INDIRECT_INOUT), slot(record, IR_IN_TRIVIAL), slot(arr, IR_INDIRECT_INOUT)}}), NULL);
    IrValue **args = b.block->params.items;
    IrValue *zero = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1), *two = irb_int(&b, i64, 2);
    IrBlock *done = irb_block(&b);
    IrValue *start = NULL;
    for (unsigned k = 0; k < 2; ++k) {
        IrBlock *head = irb_block(&b), *test = irb_block(&b), *gate = irb_block(&b), *wide = irb_block(&b);
        IrBlock *tail = irb_block(&b), *slow = irb_block(&b), *back = irb_block(&b), *exit = irb_block(&b);
        IrValue *iv = irb_param(&b, head, i64, false, IR_NONE);
        IrValue *cur = irb_param(&b, head, i64, false, IR_NONE);
        IrValue *step = irb_param(&b, back, i64, false, IR_NONE);
        IrValue *prev = irb_param(&b, back, i64, false, IR_NONE);
        IrValue *word = irb_elem(&b, args[2], mode == RUN_ORDER ? 1 - k : k);
        IrValue *array = irb_begin_access(&b, args[k && mode == RUN_OTHER ? 3 : 0], IR_ACCESS_MODIFY, false);
        IrValue *pos = irb_begin_access(&b, args[1], IR_ACCESS_MODIFY, false);
        if (!k) start = irb_load(&b, pos, IR_F_TRIVIAL);
        IrValue *initial[] = {k && mode == RUN_START ? one : zero, k && mode == RUN_LINK ? zero : start};
        irb_br(&b, head, initial, 2);
        irb_at(&b, head);
        IrValue *limit = word_limit(&b, &e, array, WG_COUNT);
        IrValue *more = emit_bi(&b, "cmp_slt_Int64", bit, (IrValue *[]){cur, limit}, 2);
        irb_cond_br(&b, more, test, exit);
        irb_at(&b, test);
        IrValue *again = emit_bi(&b, "cmp_slt_Int64", bit, (IrValue *[]){iv, two}, 2);
        irb_cond_br(&b, again, gate, exit);
        irb_at(&b, gate);
        IrValue *base, *count;
        emit_mut_guard_form(&b, &e, array, slow, &base, &count, true, false);
        IrValue *index = k && mode == RUN_INDEX ? start : cur;
        IrValue *bad = emit_bi(&b, "cmp_uge_Int64", bit, (IrValue *[]){index, count}, 2);
        irb_cond_fail(&b, bad, "index");
        IrValue *a = irb_index_addr(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, base, elt), index);
        IrValue *rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &a, 1, NULL, NULL, 0)->results[0];
        IrValue *ptr = emit_bi(&b, "ptrtoint_Int64", i64, &rp, 1);
        IrValue *mask = irb_int(&b, i64, k && mode == RUN_MASK ? 15 : 7);
        IrValue *low = emit_bi(&b, "and_Int64", i64, (IrValue *[]){ptr, mask}, 2);
        IrValue *flags = emit_bi(&b, "or_Int64", i64, (IrValue *[]){low, iv}, 2);
        IrValue *ok = emit_bi(&b, "cmp_eq_Int64", bit, (IrValue *[]){flags, k && mode == RUN_ALIGN ? one : zero}, 2);
        IrValue *end = emit_bi(&b, "add_Int64", i64, (IrValue *[]){cur, k && mode == RUN_TAIL ? one : two}, 2);
        IrValue *limits[] = {limit, k && mode == RUN_COUNT ? one : count};
        for (unsigned j = 0; j < 2; ++j) {
            IrValue *fits = emit_bi(&b, "cmp_ule_Int64", bit, (IrValue *[]){end, limits[j]}, 2);
            ok = emit_bi(&b, "and_Int1", bit, (IrValue *[]){ok, fits}, 2);
        }
        irb_cond_br(&b, ok, wide, tail);
        irb_at(&b, wide);
        IrValue *dst = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, rp, i64);
        IrValue *x = irb_load(&b, dst, IR_F_TRIVIAL);
        const char *op = mode == RUN_AND ? "and_Int64" : mode == RUN_OR || (k && mode == RUN_MIX) ?
                         "or_Int64" : "xor_Int64";
        IrValue *result = emit_bi(&b, op, i64, (IrValue *[]){x, word}, 2);
        irb_store(&b, result, dst, IR_F_TRIVIAL);
        if (k && mode == RUN_OBSERVER) irb_apply(&b, irb_func_ref(&b, observe), NULL, NULL, 0, 0);
        irb_br(&b, back, (IrValue *[]){k && mode == RUN_STEP ? one : two, cur}, 2);
        irb_at(&b, tail);
        irb_br(&b, back, (IrValue *[]){one, cur}, 2);
        irb_at(&b, slow);
        irb_apply(&b, irb_func_ref(&b, observe), NULL, NULL, 0, 0);
        irb_br(&b, back, (IrValue *[]){one, cur}, 2);
        irb_at(&b, back);
        IrValue *advance = emit_bi(&b, "add_Int64", i64, (IrValue *[]){prev, step}, 2);
        irb_store(&b, advance, pos, IR_F_TRIVIAL);
        IrValue *next = emit_bi(&b, "add_Int64", i64, (IrValue *[]){iv, step}, 2);
        irb_br(&b, head, (IrValue *[]){next, advance}, 2);
        irb_at(&b, exit);
        irb_end_access(&b, pos);
        irb_end_access(&b, array);
        if (k) irb_br(&b, done, NULL, 0);
        else {
            if (mode == RUN_CALL) irb_apply(&b, irb_func_ref(&b, observe), NULL, NULL, 0, 0);
            start = irb_load(&b, args[1], IR_F_TRIVIAL);
            IrValue *stop = emit_bi(&b, "cmp_eq_Int64", bit, (IrValue *[]){start, mode == RUN_EXIT ? two : limit}, 2);
            IrBlock *link = irb_block(&b);
            irb_cond_br(&b, stop, done, link);
            irb_at(&b, link);
        }
    }
    irb_at(&b, done);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f);
    for (int k = 0; k < 2 && ok; ++k) {
        ir_opt_loop_pass_with(w->m, b.f, w->cx->arena, IR_LOOP_IDIOM);
        ok = ir_verify_func(w->m, b.f) && !b.f->refused;
    }
    const char *name = mode == RUN_AND ? "and" : mode == RUN_OR ? "or" : "xor";
    const char *map = one_printf(w->cx->arena, "rapid_fp_affine_map_binary_%s_Vec2xInt64", name);
    ok = ok && count_bi(b.f, map) == (mode <= RUN_AND) && count_bi(b.f, "cmp_ule_Int64") == 4u + (mode <= RUN_AND);
    if (!ok) fprintf(stderr, "FAIL word run mode %d maps %u\n", mode, count_bi(b.f, map));
    world_free(w);
    return ok;
}

enum MaskScope {
    MS_MASK, MS_EXTEND, MS_MARKERS, MS_DYNAMIC, MS_SPLIT, MS_CALL, MS_UNBOUNDED, MS_VARIANT,
    MS_LARGE, MS_SIZE
};

static void check_mask_scope(TvArrayOptStats *stats, enum MaskScope test) {
    World *w = world_new();
    tv_set_opt_level(w, test == MS_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    const Dcl *field, *inner;
    const Ty *box = tv_ref_record(w, "Box", ty_builtin(w->cx, "NativeObject"), &field);
    const Ty *ref = tv_ref_record(w, "Holder", box, &inner);
    IrB b = begin(w, "bounded", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(ref, IR_INDIRECT_INOUT),
            slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.i64_ty, IR_IN_TRIVIAL),
            slot(e.i1_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrValue **a = b.block->params.items;
    IrBlock *loop = irb_block(&b), *done = irb_block(&b);
    irb_br(&b, loop, NULL, 0);
    irb_at(&b, loop);
    IrValue *addr = irb_begin_access(&b, a[0], IR_ACCESS_READ, test == MS_DYNAMIC);
    IrValue *borrow = irb_load_borrow(&b, addr);
    irb_field(&b, irb_field(&b, borrow, inner), field);
    IrValue *ix = a[1];
    if (test == MS_LARGE)
        for (unsigned k = 0; k < 128; ++k)
            ix = emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){ix, a[1]}, 2);
    IrValue *mask = irb_int(&b, e.i64_ty, 255);
    if (test == MS_EXTEND) {
        IrValue *lo = emit_bi(&b, "trunc_Int64_Int8", ty_builtin(w->cx, "Int8"), &ix, 1);
        ix = emit_bi(&b, "zext_Int8_Int64", e.i64_ty, &lo, 1);
    } else if (test != MS_UNBOUNDED) {
        ix = emit_bi(&b, "and_Int64", e.i64_ty, (IrValue *[]){ix, mask}, 2);
    }
    IrValue *cnt = test == MS_VARIANT
        ? emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){a[2], ix}, 2) : a[2];
    IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){ix, cnt}, 2);
    irb_cond_fail(&b, bad, "range");
    /* This wider index still needs a trap on both paths. */
    bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){a[1], a[2]}, 2);
    irb_cond_fail(&b, bad, "other");
    if (test == MS_SPLIT) {
        IrBlock *tail = irb_block(&b);
        irb_br(&b, tail, NULL, 0);
        irb_at(&b, tail);
    }
    irb_end_borrow(&b, borrow);
    irb_end_access(&b, addr);
    if (test == MS_CALL)
        irb_apply(&b, irb_func_ref(&b, decl_ext_call(w, "observe")), NULL, NULL, 0, 0);
    if (test == MS_MARKERS) {
        for (unsigned k = 0; k < 64; ++k)
            irb_end_access(&b, irb_begin_access(&b, a[0], IR_ACCESS_READ, false));
    }
    irb_cond_br(&b, a[3], loop, done);
    irb_at(&b, done);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f);
    for (unsigned pass = 0; ok && pass < 2; ++pass) {
        ir_opt_loop_pass_with(w->m, b.f, w->cx->arena, IR_LOOP_UNSWITCH);
        ok = ir_verify_func(w->m, b.f);
    }
    unsigned fast = 0, checked = 0;
    for (uint32_t k = 0; k < b.f->blocks.count; ++k) {
        IrBlock *bb = b.f->blocks.items[k];
        unsigned traps = 0, starts = 0, ends = 0;
        for (IrInst *i = bb->first; i; i = i->next) {
            traps += i->op == IR_COND_FAIL_OP;
            starts += i->op == IR_LOAD_BORROW_OP || i->op == IR_BEGIN_ACCESS_OP;
            ends += i->op == IR_END_BORROW_OP || i->op == IR_END_ACCESS_OP;
        }
        if (test != MS_SPLIT) ok &= starts == ends;
        if (traps) ok &= starts == (test == MS_MARKERS ? 66u : 2u);
        fast += traps == 1;
        checked += traps == 2;
    }
    bool expect = test <= MS_MARKERS;
    ok &= count_bi(b.f, "cmp_ugt_Int64") == (unsigned)expect && fast == (unsigned)expect && checked == 1;
    if (expect) { stats->hand_total++; stats->hand_passed += ok; }
    else { stats->planted_total++; stats->planted_rejected += ok; }
    if (!ok) fprintf(stderr, "FAIL scoped bound %u fast=%u checked=%u %s\n", test, fast, checked,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

enum UpdateCase {
    UP_PAIR, UP_ALIASABLE, UP_CALL, UP_INDEX, UP_COUNT, UP_HEADER, UP_DYNAMIC, UP_SIZE
};

enum UpdateMode { UP_TAGGED, UP_DIRECT, UP_LOCAL, UP_MIXED, UP_NO_INIT, UP_OTHER_FIELD };

static void check_update_path(TvArrayOptStats *stats, enum UpdateCase test, enum UpdateMode mode) {
    World *w = world_new();
    tv_set_opt_level(w, test == UP_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    IrFunc *observe = declare(w, "observe", make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
    bool local = mode >= UP_LOCAL;
    const Dcl *column;
    const Ty *record = tv_trivial_pair_struct(w, "Columns", e.arr_f64, &column, NULL);
    IrB b = begin(w, "paired", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(e.arr_f64, local ? IR_IN_TRIVIAL : IR_INDIRECT_INOUT),
            slot(local ? record : e.arr_f64, local ? IR_IN_TRIVIAL :
                 test == UP_ALIASABLE ? IR_INDIRECT_ALIASABLE : IR_INDIRECT_INOUT),
            slot(e.i64_ty, IR_IN_TRIVIAL), slot(e.i1_ty, IR_IN_TRIVIAL)}
    }), NULL);
    IrValue **args = b.block->params.items;
    IrValue *roots[] = {args[0], args[1]}, *storage = NULL;
    if (local) {
        roots[0] = irb_alloc_stack(&b, e.arr_f64, NULL);
        storage = irb_alloc_stack(&b, record, NULL);
        if (mode != UP_NO_INIT) irb_store(&b, args[0], roots[0], IR_F_TRIVIAL);
        irb_store(&b, args[1], storage, IR_F_TRIVIAL);
        roots[1] = irb_field(&b, storage, column);
    }
    IrBlock *head = irb_block(&b), *done = irb_block(&b);
    irb_br(&b, head, NULL, 0);
    irb_at(&b, head);
    for (uint32_t n = 0; n < 2; ++n) {
        IrBlock *slow = irb_block(&b), *join = irb_block(&b);
        IrValue *base, *count;
        IrValue *arr = irb_begin_access(&b, roots[n], IR_ACCESS_MODIFY, n && test == UP_DYNAMIC);
        bool direct = mode != UP_TAGGED && (mode != UP_MIXED || n);
        IrBlock *check = b.block;
        IrValue *other = NULL;
        if (mode == UP_OTHER_FIELD && n) {
            IrValue *buf = irb_field(&b, roots[0], e.f_buf);
            other = irb_field(&b, irb_field(&b, buf, e.f_stor), e.f_raw);
        }
        emit_mut_guard(&b, &e, arr, slow, &base, &count, direct);
        if (other) {
            IrInst *u = check->last->operands[0]->def;
            u->operands[0]->uses--;
            u->operands[0] = other;
            other->uses++;
        }
        IrValue *zero = irb_int(&b, e.i64_ty, 0);
        IrValue *idx = n && test == UP_INDEX ? zero : args[2];
        IrValue *bound = n && test == UP_COUNT ? args[2] : count;
        IrValue *bad = emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){idx, bound}, 2);
        irb_cond_fail(&b, bad, "index");
        IrValue *data = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, base, e.dbl_ty);
        IrValue *dest = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *[]){data, args[2]}, 2,
                                 NULL, NULL, 0)->results[0];
        IrValue *val = irb_load(&b, dest, IR_F_TRIVIAL);
        if (n && test == UP_CALL) irb_apply(&b, irb_func_ref(&b, observe), NULL, NULL, 0, 0);
        if (n && test == UP_HEADER) irb_store(&b, zero, count->def->operands[0], IR_F_TRIVIAL);
        irb_store(&b, val, dest, IR_F_TRIVIAL);
        irb_br(&b, join, NULL, 0);
        irb_at(&b, slow);
        irb_apply(&b, irb_func_ref(&b, observe), NULL, NULL, 0, 0);
        irb_br(&b, join, NULL, 0);
        irb_at(&b, join);
        irb_end_access(&b, arr);
    }
    irb_cond_br(&b, args[3], head, done);
    irb_at(&b, done);
    if (local) {
        irb_dealloc_stack(&b, storage);
        irb_dealloc_stack(&b, roots[0]);
    }
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f);
    if (ok) ir_opt_loop_pass_with(w->m, b.f, w->cx->arena, IR_LOOP_UNSWITCH);
    ok = ok && ir_verify_func(w->m, b.f);
    unsigned paths = 0;
    for (uint32_t k = 0; k < b.f->blocks.count; ++k) {
        IrBlock *bb = b.f->blocks.items[k];
        if (bb->last->op != IR_COND_BR_OP || bb->last->at.succs[0].block != bb) continue;
        unsigned stores = 0, checks = 0;
        for (IrInst *i = bb->first; i; i = i->next) {
            stores += i->op == IR_STORE_OP;
            checks += i->op == IR_COND_FAIL_OP;
            ok &= i->op != IR_IS_UNIQUE_OP && i->op != IR_APPLY_OP;
        }
        if (stores == 2 && checks == 2) ++paths;
    }
    if (test == UP_PAIR && mode <= UP_MIXED) {
        stats->hand_total++;
        ok &= paths == 1;
        if (ok) stats->hand_passed++;
    } else {
        stats->planted_total++;
        ok &= paths == 0;
        if (ok) stats->planted_rejected++;
    }
    if (!ok) fprintf(stderr, "FAIL paired update %u mode %u paths %u %s\n", test, mode, paths,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
}

enum MapCheck {
    MC_ALIGNED, MC_OFFSET, MC_REJOIN, MC_SMALL, MC_OTHER_COUNT, MC_NO_COUNT, MC_NO_SIGN, MC_WRAPPED,
    MC_OTHER_SUM, MC_EITHER, MC_UNCHECKED, MC_STRIDE, MC_RAW, MC_ALIAS, MC_EFFECT, MC_LATE, MC_HEADER,
    MC_ACQUIRE, MC_SIZE
};

/* Two guarded destinations feed a nested update. The fallback can change
 * either array. It must invalidate any facts reaching the next iteration. */
static bool check_map_flags(enum MapCheck mode) {
    World *w = world_new();
    tv_set_opt_level(w, mode == MC_SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    LfpEnv e = make_env(w);
    bool small = mode == MC_SMALL;
    const Ty *arr = small ? e.arr_f32 : e.arr_f64, *lane = small ? e.f32_ty : e.f64_ty;
    const Ty *bit = e.i1_ty, *word = e.i64_ty, *ptr = e.rp_ty;
    IrFunc *observer = decl_ext_call(w, "observe");
    IrB b = begin(w, "repeated", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(arr, IR_INDIRECT_INOUT),
            slot(arr, mode == MC_ALIAS ? IR_INDIRECT_ALIASABLE : IR_INDIRECT_INOUT),
            slot(ptr, IR_IN_TRIVIAL), slot(word, IR_IN_TRIVIAL),
            slot(word, IR_IN_TRIVIAL), slot(bit, IR_IN_TRIVIAL)}
    }), NULL);
    IrBlock *pre = b.block, *head = irb_block(&b), *slow = irb_block(&b);
    IrBlock *h = irb_block(&b), *body = irb_block(&b), *join = irb_block(&b), *done = irb_block(&b);
    IrValue **args = pre->params.items, *n = args[3], *bias = args[4];
    IrValue *zero = irb_int(&b, word, 0), *one = irb_int(&b, word, 1);
    IrValue *width = irb_int(&b, word, small ? 4 : 8);
    IrValue *scale = emit_flit(&b, lane, small ? 0x3f000000u : UINT64_C(0x3fe0000000000000));
    irb_br(&b, head, NULL, 0);
    irb_at(&b, head);
    IrValue *base[2], *counts[2];
    emit_mut_guard(&b, &e, args[0], slow, &base[0], &counts[0], true);
    IrBlock *middle = NULL, *side = NULL;
    if (mode == MC_REJOIN) {
        middle = irb_block(&b);
        side = irb_block(&b);
        irb_cond_br(&b, args[5], middle, side);
        irb_at(&b, side);
        irb_apply(&b, irb_func_ref(&b, observer), NULL, NULL, 0, 0);
        irb_br(&b, middle, NULL, 0);
        irb_at(&b, middle);
    }
    if (mode == MC_SMALL) {
        IrValue *src = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[2], lane);
        scale = irb_load(&b, src, IR_F_TRIVIAL);
        scale->def->at.flags |= IR_F_IMPLICIT;
    }
    if (mode == MC_EFFECT) irb_apply(&b, irb_func_ref(&b, observer), NULL, NULL, 0, 0);
    if (mode == MC_HEADER) irb_store(&b, zero, counts[0]->def->operands[0], IR_F_TRIVIAL);
    if (mode == MC_ACQUIRE) {
        IrValue *v = irb_begin_access(&b, args[0], IR_ACCESS_MODIFY, true);
        irb_end_access(&b, v);
    }
    emit_mut_guard(&b, &e, args[1], slow, &base[1], &counts[1], true);

    bool offset = mode == MC_OFFSET || (mode >= MC_NO_SIGN && mode <= MC_UNCHECKED);
    IrValue *initial[] = {zero, NULL, NULL, args[2]};
    for (unsigned j = 0; j < 2; ++j) {
        IrValue *start = j || !offset ? zero : bias;
        IrValue *stride = !j && mode == MC_STRIDE ? one : width;
        IrValue *bytes = emit_bi(&b, "mul_Int64", word, (IrValue *[]){start, stride}, 2);
        IrValue *raw = !j && mode == MC_RAW ? args[2] : base[j];
        initial[j + 1] = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){raw, bytes},
                                  2, NULL, NULL, 0)->results[0];
    }
    IrValue *iv = irb_param(&b, h, word, false, IR_NONE), *p[3], *addr[3], *next[4];
    for (unsigned j = 0; j < 3; ++j) p[j] = irb_param(&b, h, ptr, false, IR_NONE);
    if (offset) {
        const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = word}, {.type = bit}}, 2);
        IrValue *sign = emit_bi(&b, "cmp_sge_Int64", bit, (IrValue *[]){bias, zero}, 2);
        IrValue *limit = mode == MC_OTHER_SUM ? one : n;
        IrValue *sum = emit_bi(&b, "sadd_with_overflow_Int64", pair,
                               (IrValue *[]){bias, limit, irb_int(&b, bit, 0)}, 3);
        IrValue *end = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &sum, 1, NULL, NULL, 0)->results[0];
        IrValue *ov = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &sum, 1, &(IrAttrs){.index = 1},
                               NULL, 0)->results[0];
        IrValue *safe = emit_bi(&b, "xor_Int1", bit, (IrValue *[]){ov, irb_int(&b, bit, 1)}, 2);
        IrValue *ok = emit_bi(&b, "and_Int1", bit, (IrValue *[]){sign, safe}, 2);
        if (mode == MC_NO_SIGN) ok = safe;
        if (mode == MC_WRAPPED) ok = sign;
        IrValue *le = emit_bi(&b, "cmp_sle_Int64", bit, (IrValue *[]){end, counts[0]}, 2);
        if (mode != MC_UNCHECKED)
            ok = emit_bi(&b, mode == MC_EITHER ? "or_Int1" : "and_Int1", bit, (IrValue *[]){ok, le}, 2);
        IrSucc edges[] = {{h, 1, 4}, {slow, 5, 0}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){ok, zero, initial[1], initial[2], args[2]},
                 5, &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    } else irb_br(&b, h, initial, 4);

    irb_at(&b, h);
    IrValue *more = emit_bi(&b, "cmp_slt_Int64", bit, (IrValue *[]){iv, n}, 2);
    irb_cond_br(&b, more, body, join);
    irb_at(&b, body);
    for (unsigned j = 0; j < 3; ++j) addr[j] = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[j], lane);
    for (unsigned j = 0; j < 2; ++j) {
        if (j || (!offset && mode != MC_NO_COUNT)) {
            IrValue *bound = counts[mode == MC_OTHER_COUNT ? 1 : j];
            IrValue *bad = emit_bi(&b, "cmp_uge_Int64", bit, (IrValue *[]){iv, bound}, 2);
            irb_cond_fail(&b, bad, "index");
        }
        IrValue *dst = irb_load(&b, addr[j], IR_F_TRIVIAL);
        IrValue *src = irb_load(&b, addr[j + 1], IR_F_TRIVIAL);
        IrValue *prod = emit_bi(&b, small ? "fmul_FPIEEE32" : "fmul_FPIEEE64", lane,
                                (IrValue *[]){src, scale}, 2);
        IrValue *sum = emit_bi(&b, small ? "fadd_FPIEEE32" : "fadd_FPIEEE64", lane,
                               (IrValue *[]){dst, prod}, 2);
        irb_store(&b, sum, addr[j], IR_F_TRIVIAL);
    }
    next[0] = emit_bi(&b, "add_Int64", word, (IrValue *[]){iv, one}, 2);
    for (unsigned j = 0; j < 3; ++j)
        next[j + 1] = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){p[j], width}, 2,
                               NULL, NULL, 0)->results[0];
    irb_br(&b, h, next, 4);
    irb_at(&b, slow);
    irb_apply(&b, irb_func_ref(&b, observer), NULL, NULL, 0, 0);
    irb_br(&b, join, NULL, 0);
    irb_at(&b, join);
    if (mode == MC_LATE) irb_apply(&b, irb_func_ref(&b, observer), NULL, NULL, 0, 0);
    irb_cond_br(&b, args[5], head, done);
    irb_at(&b, done);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f);
    for (unsigned pass = 0; ok && pass < 2; ++pass) {
        Arena a;
        arena_init(&a, 65536);
        ir_opt_loop_pass_with(w->m, b.f, &a, IR_LOOP_IDIOM);
        arena_free(&a);
        ok = ir_verify_func(w->m, b.f);
    }
    unsigned tests = 0;
    for (unsigned j = 0; j < b.f->blocks.count; ++j)
        for (IrInst *i = b.f->blocks.items[j]->first; i; i = i->next)
            tests += i->op == IR_IS_UNIQUE_OP;
    const char *name = small ? "rapid_fp_affine_map_pair_arar_FPIEEE32"
                             : "rapid_fp_affine_map_pair_arar_FPIEEE64";
    ok = ok && tests == 2 && count_bi(b.f, name) == (unsigned)(mode != MC_SIZE);
    if (mode <= MC_SMALL) {
        ok = ok && head->params.count == 1 && join->params.count == 1 &&
             pre->last->operand_count == 1 && slow->last->operand_count == 1 &&
             pre->last->operands[0] == slow->last->operands[0] &&
             sv_eq_cstr(pre->last->operands[0]->def->at.text, "0") &&
             join->last->operand_count == 2 && join->last->operands[1] == join->params.items[0] &&
             head->last->operands[0] == head->params.items[0];
        if (middle) {
            IrInst *valid = middle->last->operands[0]->def;
            ok = ok && middle->params.count == 1 && side->last->operand_count == 1 &&
                 side->last->operands[0] == pre->last->operands[0] && valid &&
                 valid->op == IR_BUILTIN_OP && sv_eq_cstr(valid->at.text, "and_Int1") &&
                 valid->operands[0] == head->params.items[0] && valid->operands[1] == middle->params.items[0];
        }
    } else ok = ok && !head->params.count && !join->params.count;
    if (!ok) fprintf(stderr, "FAIL repeated map %d tests %u maps %u flags %u %s\n", mode, tests,
                     count_bi(b.f, name), head->params.count,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
    return ok;
}

bool tv_run_loop_fp_opt_suite(TvArrayOptStats *stats) {
    memset(stats, 0, sizeof *stats);
    for (enum MapCheck t = MC_ALIGNED; t <= MC_SIZE; ++t) {
        bool ok = check_map_flags(t);
        if (t <= MC_SMALL) { stats->hand_total++; stats->hand_passed += ok; }
        else { stats->planted_total++; stats->planted_rejected += ok; }
    }
    for (enum RunCase t = RUN_XOR; t <= RUN_SIZE; ++t) {
        bool ok = check_word_run(t);
        if (t <= RUN_AND) { stats->hand_total++; stats->hand_passed += ok; }
        else { stats->planted_total++; stats->planted_rejected += ok; }
    }
    for (enum WordCase t = WORD_XOR; t <= WORD_SIZE; ++t) {
        for (enum WordGuard g = WG_TAGGED; g <= (t == WORD_CARRY ? WG_GUARD : WG_SPLIT); ++g) {
            bool ok = check_word_update(t, g);
            if (t <= WORD_CARRY && g <= WG_SPLIT) { stats->hand_total++; stats->hand_passed += ok; }
            else { stats->planted_total++; stats->planted_rejected += ok; }
        }
    }
    for (enum MaskScope t = MS_MASK; t <= MS_SIZE; ++t) check_mask_scope(stats, t);
    for (enum UpdateCase t = UP_PAIR; t <= UP_SIZE; ++t) {
        check_update_path(stats, t, UP_TAGGED);
        check_update_path(stats, t, UP_DIRECT);
        if (t != UP_ALIASABLE) check_update_path(stats, t, UP_LOCAL);
    }
    for (enum UpdateMode m = UP_MIXED; m <= UP_OTHER_FIELD; ++m) check_update_path(stats, UP_PAIR, m);
    for (enum RetryStore t = RETRY_COPY; t <= RETRY_SIZE; ++t) check_retry_store(stats, t);
    for (enum OutputCase t = OUTPUT_PRIVATE; t <= OUTPUT_SIZE; ++t) {
        for (unsigned direct = 0; direct < 4; ++direct) {
            check_output_store(stats, t, direct, false);
            check_output_store(stats, t, direct, true);
        }
    }
    for (PointerFoldCase t = PTR_SUM; t <= PTR_BODY_EFFECT; ++t) check_pointer_fold(stats, t);
    for (FoldCase t = FOLD_SQUARE; t <= FOLD_STRAY; ++t) {
        check_integer_fold(stats, t, false);
        check_integer_fold(stats, t, true);
    }
    for (ChunkCase t = CHUNK_FULL; t <= CHUNK_MISSING_TOKEN; ++t) check_chunk_fold(stats, t);
    check_slice_load(stats, false);
    for (unsigned k = 0; k < 4; ++k) check_witness_update(stats, k);
    for (enum SwapCase t = SWAP_DIRECT; t <= SWAP_MANAGED; ++t) check_swap(stats, t);
    for (unsigned k = 0; k < 4; ++k) check_unused_snapshot(stats, k);
    check_slice_load(stats, true);
    check_buffer_iteration(stats, false, false);
    check_buffer_iteration(stats, false, true);
    check_buffer_iteration(stats, true, false);
    check_array_snapshot(stats, false, false);
    check_array_snapshot(stats, true, false);
    check_array_snapshot(stats, false, true);
    for (enum HeaderCase t = HDR_VALUE; t <= HDR_SIZE; ++t) check_read_header(stats, t);
    check_snapshot_fields(stats, true, false, TWO_SITES);
    check_snapshot_fields(stats, false, false, TWO_SITES);
    check_snapshot_fields(stats, false, true, TWO_SITES);
    check_snapshot_fields(stats, true, true, ONE_SITE);
    check_snapshot_fields(stats, true, false, ONE_SITE);
    check_snapshot_fields(stats, true, false, FORWARD_VALUE);
    check_snapshot_fields(stats, true, false, BEFORE_INNER);
    check_snapshot_fields(stats, true, false, FORWARD_BEFORE_INNER);
    for (unsigned k = 0; k < 4; ++k) check_guard_reentry(stats, k & 1u, k & 2u);
    for (unsigned k = 0; k < 4; ++k) check_record_fields(stats, k);
    check_field_store(stats, false, false);
    check_field_store(stats, true, false);
    check_field_store(stats, false, true);
    for (enum TailCase t = TAIL_RANGE; t <= TAIL_LIMIT; ++t) check_single_block_map(stats, t);
    check_maps(stats);
    for (GuardCase t = GUARD_IV; t <= GUARD_WRONG_EDGE; ++t) check_guarded_map(stats, t);
    for (RowCase t = ROW_RAW; t <= ROW_SIZE; ++t) {
        check_guarded_dot(stats, t, ROW_BOTTOM);
        check_guarded_dot(stats, t, ROW_TOP_SLOT);
        if (t != ROW_ESCAPE && t != ROW_DYNAMIC) check_guarded_dot(stats, t, ROW_TOP_ARG);
    }
    check_guarded_dot(stats, ROW_LIVE_INDEX, ROW_TOP_SLOT);
    check_guarded_dot(stats, ROW_LIVE_TEST, ROW_TOP_SLOT);
    check_guarded_dot(stats, ROW_REENTER, ROW_TOP_SLOT);
    for (enum FieldMapCase t = FIELD_LINEAR; t <= FIELD_SIZE; ++t) check_field_map(stats, t);
    for (enum StrideCase t = STRIDE_SUM; t <= STRIDE_SIZE; ++t) check_strided_product(stats, t);
    for (enum WindowCase t = WIN_DOUBLE; t <= WIN_SIZE; ++t) check_window_products(stats, t);
    for (enum DotPath t = DOT_DIRECT_FIRST; t <= DOT_HEADER_EFFECT; ++t) check_indexed_dot(stats, t);
    check_affine_index(stats, false);
    check_affine_index(stats, true);
    {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        LfpEnv e = make_env(w);
        IrFunc *f = build_affine_fn(w, &e, "affine_map_speed", true);
        stats->hand_total++;
        if (run_pass_and_verify(w, f, "affine_map_speed") &&
            ir_find_func(w->m, "__one_map_v1_d_1xmya"))
            stats->hand_passed++;
        else
            fprintf(stderr, "FAIL affine map vector path\n");
        world_free(w);
    }

    /* Positive 1: Double dot-product versioning. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        stats->hand_total++;
        IrFunc *f = build_dot_fn(w, &e, "dot_f64", true, false);
        if (run_pass_and_verify(w, f, "dot_f64") && count_bi(f, "rapid_fp_dot_FPIEEE64") == 1)
            stats->hand_passed++;
        else
            fprintf(stderr, "FAIL loop_fp_opt dot_f64 expected 1 rapid_fp_dot_FPIEEE64\n");
        world_free(w);
    }

    /* Positive 2: Float dot-product versioning. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        stats->hand_total++;
        IrFunc *f = build_dot_fn(w, &e, "dot_f32", false, false);
        if (run_pass_and_verify(w, f, "dot_f32") && count_bi(f, "rapid_fp_dot_FPIEEE32") == 1)
            stats->hand_passed++;
        else
            fprintf(stderr, "FAIL loop_fp_opt dot_f32 expected 1 rapid_fp_dot_FPIEEE32\n");
        world_free(w);
    }

    /* Positive 3: Double affine-map loop fusion. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        stats->hand_total++;
        IrFunc *f = build_affine_fn(w, &e, "affine_f64", true);
        if (run_pass_and_verify(w, f, "affine_f64") && count_bi(f, "rapid_fp_affine_map_FPIEEE64") == 1)
            stats->hand_passed++;
        else
            fprintf(stderr, "FAIL loop_fp_opt affine_f64 expected 1 rapid_fp_affine_map_FPIEEE64\n");
        world_free(w);
    }

    /* Negative 1: side-effecting call inside dot loop must NOT transform. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        stats->planted_total++;
        IrFunc *f = build_dot_fn(w, &e, "dot_f64_side_effect", true, true);
        if (run_pass_and_verify(w, f, "dot_f64_side_effect") &&
            count_bi(f, "rapid_fp_dot_FPIEEE64") == 0) {
            stats->planted_rejected++;
        } else {
            fprintf(stderr, "FAIL loop_fp_opt dot_f64_side_effect should have refused\n");
        }
        world_free(w);
    }

    /* Negative 2: non-constant alpha in affine map loop must NOT transform. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        stats->planted_total++;
        IrFunc *f = build_affine_fn(w, &e, "affine_f64_dyn_alpha", false);
        if (run_pass_and_verify(w, f, "affine_f64_dyn_alpha") &&
            count_bi(f, "rapid_fp_affine_map_FPIEEE64") == 0) {
            stats->planted_rejected++;
        } else {
            fprintf(stderr, "FAIL loop_fp_opt affine_f64_dyn_alpha should have refused\n");
        }
        world_free(w);
    }

    /* Positive 4: Array<Struct4Doubles> subscript getter lowers to checked fast path. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        const Dcl *vf[4] = {0};
        const Ty *vec4_ty = tv_struct_4f64(w, "Vec4", e.f64_ty, vf);
        const Ty *arr_vec4 = tv_swift_array_type(w, vec4_ty, &e.f_buf, &e.f_stor, &e.f_raw);
        if (!arr_vec4) return false;
        const TlInfo *vi = tl_info(w->cx, vec4_ty, NULL);
        (void)vi;
        IrFunc *get_fn = declare(w, "$sSayxSicig", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(vec4_ty, IR_INDIRECT_OUT), slot(e.int_ty, IR_IN_TRIVIAL),
                       slot(arr_vec4, IR_IN_TRIVIAL)}
        }), NULL);
        IrB b = begin(w, "vec4_arr_read", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(arr_vec4, IR_IN_TRIVIAL), slot(e.int_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *tmp = irb_alloc_stack(&b, vec4_ty, NULL);
        (void)irb_inst(&b, IR_APPLY_OP,
                       (IrValue *[]){irb_func_ref(&b, get_fn), tmp,
                                     b.block->params.items[1], b.block->params.items[0]},
                       4, NULL, NULL, 0);
        IrValue *sv = irb_load(&b, tmp, IR_F_TRIVIAL);
        IrValue *xf = irb_field(&b, sv, vf[0]);
        IrValue *ret_d = irb_struct(&b, e.dbl_ty, &xf, 1);
        irb_dealloc_stack(&b, tmp);
        irb_return(&b, ret_d);
        b.f->stage = IR_CANONICAL;
        ir_preds(b.f);

        stats->hand_total++;
        if (run_pass_and_verify(w, b.f, "vec4_arr_read") &&
            count_bi(b.f, "cmp_uge_Int64") >= 1 &&
            count_bi(b.f, "inttoptr_RawPointer") >= 1) {
            stats->hand_passed++;
        } else {
            fprintf(stderr, "FAIL loop_fp_opt vec4_arr_read expected checked fast path\n");
        }
        world_free(w);
    }

    /* Positive 5: witness-dispatched FloatingPoint.squareRoot() lowers to int_sqrt_FPIEEE64. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        const Dcl *sq_m = tv_swift_proto_method(w, "FloatingPoint", "squareRoot");
        IrB b = begin(w, "dbl_sqrt_witness", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.dbl_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)}
        }), NULL);
        IrValue *in_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
        IrValue *out_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
        irb_store(&b, b.block->params.items[0], in_a, IR_F_TRIVIAL);
        const IrSig *sq_sig = ir_sig(w->cx, &(IrSig){
            .rep = IR_REP_WITNESS,
            .params = (IrSlotTy[]){slot(e.dbl_ty, IR_INDIRECT_OUT),
                                   slot(e.dbl_ty, IR_INDIRECT_IN_GUARANTEED)},
            .param_count = 2,
        });
        Conf *sq_conf = ONE_NEW(w->cx->arena, Conf);
        *sq_conf = (Conf){.kind = CONF_BUILTIN, .type = e.dbl_ty, .proto = w->proto};
        const Conf *sq_confs[1] = {sq_conf};
        IrValue *wm = irb_inst(&b, IR_WITNESS_METHOD_OP, NULL, 0,
                               &(IrAttrs){.ty = e.dbl_ty, .decl = sq_m,
                                          .sig = sq_sig, .confs = sq_confs, .conf_count = 1},
                               NULL, 0)->results[0];
        (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){wm, out_a, in_a}, 3, NULL, NULL, 0);
        IrValue *rv = irb_load(&b, out_a, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, out_a);
        irb_dealloc_stack(&b, in_a);
        irb_return(&b, rv);
        b.f->stage = IR_CANONICAL;
        ir_preds(b.f);

        stats->hand_total++;
        if (run_pass_and_verify(w, b.f, "dbl_sqrt_witness") &&
            count_bi(b.f, "int_sqrt_FPIEEE64") == 1) {
            stats->hand_passed++;
        } else {
            fprintf(stderr, "FAIL loop_fp_opt dbl_sqrt_witness expected 1 int_sqrt_FPIEEE64\n");
        }
        world_free(w);
    }

    /* Positive 6: Float.init(_builtinFloatLiteral:) with Bf64_ lowers to float_literal FPIEEE32. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        const Ty *f_mt = ty_metatype_as(w->cx, ty_metatype(w->cx, e.flt_ty), TY_META_THIN);
        IrFunc *cal = declare(w, "$sSf20_builtinFloatLiteralSfBf64__tcfC", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.f64_ty, IR_IN_TRIVIAL), slot(f_mt, IR_IN_TRIVIAL)},
            .results = {slot(e.flt_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        IrB b = begin(w, "flt_lit_bf64", make_sig(w, &(SigText){
            .rep = IR_REP_THIN, .results = {slot(e.flt_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        double dv = -2.25; uint64_t dbits = 0; memcpy(&dbits, &dv, sizeof dbits);
        IrValue *r = CALL(&b, cal, irb_float(&b, e.f64_ty, dbits), irb_metatype(&b, f_mt));
        irb_return(&b, r);
        b.f->stage = IR_CANONICAL;
        ir_preds(b.f);

        stats->hand_total++;
        uint32_t applies = 0, flits = 0;
        uint64_t got_bits = 0;
        bool rok = run_pass_and_verify(w, b.f, "flt_lit_bf64");
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            for (const IrInst *i = b.f->blocks.items[bi]->first; i; i = i->next) {
                if (i->op == IR_APPLY_OP) applies++;
                if (i->op == IR_FLOAT_LITERAL_OP && i->result_count == 1 &&
                    i->results[0]->ty == e.f32_ty) {
                    flits++;
                    got_bits = i->at.number;
                }
            }
        }
        float want_f = -2.25f; uint32_t want_bits = 0; memcpy(&want_bits, &want_f, sizeof want_bits);
        if (rok && applies == 0 && flits == 1 && got_bits == (uint64_t)want_bits) {
            stats->hand_passed++;
        } else {
            fprintf(stderr, "FAIL loop_fp_opt flt_lit_bf64 (rok=%d ap=%u fl=%u bits=0x%llx want=0x%x)\n",
                    rok, applies, flits, (unsigned long long)got_bits, want_bits);
        }
        world_free(w);
    }

    /* Planted negative: mismatched operand width (FPIEEE32 into SdBf64_) is refused. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        const Ty *d_mt = ty_metatype_as(w->cx, ty_metatype(w->cx, e.dbl_ty), TY_META_THIN);
        IrFunc *cal = declare(w, "$sSd20_builtinFloatLiteralSdBf64__tcfC", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.f32_ty, IR_IN_TRIVIAL), slot(d_mt, IR_IN_TRIVIAL)},
            .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        IrB b = begin(w, "planted_dbl_lit_bad_width", make_sig(w, &(SigText){
            .rep = IR_REP_THIN, .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        float fv = 1.0f; uint32_t fbits = 0; memcpy(&fbits, &fv, sizeof fbits);
        IrValue *r = CALL(&b, cal, irb_float(&b, e.f32_ty, (uint64_t)fbits), irb_metatype(&b, d_mt));
        irb_return(&b, r);
        b.f->stage = IR_CANONICAL;
        ir_preds(b.f);

        stats->planted_total++;
        uint32_t applies = 0;
        Arena a; arena_init(&a, 32 * 1024);
        bool ch = ir_opt_loop_fp_pass(w->m, b.f, &a);
        arena_free(&a);
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++)
            for (const IrInst *i = b.f->blocks.items[bi]->first; i; i = i->next)
                if (i->op == IR_APPLY_OP) applies++;
        if (!ch && applies == 1) {
            stats->planted_rejected++;
        } else {
            fprintf(stderr, "FAIL loop_fp_opt planted_dbl_lit_bad_width (ch=%d ap=%u)\n", ch, applies);
        }
        world_free(w);
    }

    /* Positive 7: rounded() default + explicit FloatingPointRoundingRule cases. */
    {
        static const struct { const char *case_name; const char *want_bi; } k_rules[] = {
            {NULL,                      "int_round_FPIEEE64"},
            {"toNearestOrAwayFromZero", "int_round_FPIEEE64"},
            {"toNearestOrEven",         "int_rint_FPIEEE64"},
            {"up",                      "int_ceil_FPIEEE64"},
            {"down",                    "int_floor_FPIEEE64"},
            {"towardZero",              "int_trunc_FPIEEE64"},
        };
        for (size_t k = 0; k < sizeof(k_rules) / sizeof(k_rules[0]); k++) {
            World *w = world_new();
            LfpEnv e = make_env(w);
            Dcl *rule_enum = ONE_NEW(w->cx->arena, Dcl);
            *rule_enum = (Dcl){.kind = DCL_ENUM, .name = sv_from_cstr("FloatingPointRoundingRule")};
            const Ty *rule_ty = ty_nominal(w->cx, rule_enum, NULL, 0);
            Dcl *case_d = NULL;
            if (k_rules[k].case_name) {
                case_d = ONE_NEW(w->cx->arena, Dcl);
                *case_d = (Dcl){.kind = DCL_CASE, .name = sv_from_cstr(k_rules[k].case_name),
                                .parent = rule_enum};
            }
            const IrSig *rsig = k_rules[k].case_name
                ? make_sig(w, &(SigText){.rep = IR_REP_THIN,
                    .params = {slot(e.dbl_ty, IR_INDIRECT_OUT),
                               slot(rule_ty, IR_INDIRECT_IN_GUARANTEED),
                               slot(e.dbl_ty, IR_INDIRECT_IN_GUARANTEED)}})
                : make_sig(w, &(SigText){.rep = IR_REP_THIN,
                    .params = {slot(e.dbl_ty, IR_INDIRECT_OUT),
                               slot(e.dbl_ty, IR_INDIRECT_IN_GUARANTEED)}});
            IrFunc *cal = declare(w, k_rules[k].case_name
                ? "$sSFsE7roundedyxs25FloatingPointRoundingRuleOF"
                : "$sSFsE7roundedxyF", rsig, NULL);
            IrB b = begin(w, "fp_round_case", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(e.dbl_ty, IR_IN_TRIVIAL)},
                .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)},
            }), NULL);
            IrValue *in_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
            IrValue *out_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
            irb_store(&b, b.block->params.items[0], in_a, IR_F_TRIVIAL);
            if (k_rules[k].case_name) {
                IrValue *ra = irb_alloc_stack(&b, rule_ty, NULL);
                (void)irb_inst(&b, IR_INJECT_ENUM_ADDR_OP, &ra, 1,
                               &(IrAttrs){.decl = case_d}, NULL, 0);
                (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cal), out_a, ra, in_a},
                               4, NULL, NULL, 0);
                irb_dealloc_stack(&b, ra);
            } else {
                (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cal), out_a, in_a},
                               3, NULL, NULL, 0);
            }
            IrValue *rv = irb_load(&b, out_a, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, out_a);
            irb_dealloc_stack(&b, in_a);
            irb_return(&b, rv);
            b.f->stage = IR_CANONICAL;
            ir_preds(b.f);

            stats->hand_total++;
            if (run_pass_and_verify(w, b.f, "fp_round_case") &&
                count_bi(b.f, k_rules[k].want_bi) == 1) {
                stats->hand_passed++;
            } else {
                fprintf(stderr, "FAIL loop_fp_opt fp_round_case(%s) expected %s\n",
                        k_rules[k].case_name ? k_rules[k].case_name : "default",
                        k_rules[k].want_bi);
            }
            world_free(w);
        }
    }

    /* Planted negative: .awayFromZero is NOT lowered to a single frint instruction. */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        Dcl *rule_enum = ONE_NEW(w->cx->arena, Dcl);
        *rule_enum = (Dcl){.kind = DCL_ENUM, .name = sv_from_cstr("FloatingPointRoundingRule")};
        const Ty *rule_ty = ty_nominal(w->cx, rule_enum, NULL, 0);
        Dcl *away = ONE_NEW(w->cx->arena, Dcl);
        *away = (Dcl){.kind = DCL_CASE, .name = sv_from_cstr("awayFromZero"), .parent = rule_enum};
        IrFunc *cal = declare(w, "$sSFsE7roundedyxs25FloatingPointRoundingRuleOF",
                              make_sig(w, &(SigText){.rep = IR_REP_THIN,
                                  .params = {slot(e.dbl_ty, IR_INDIRECT_OUT),
                                             slot(rule_ty, IR_INDIRECT_IN_GUARANTEED),
                                             slot(e.dbl_ty, IR_INDIRECT_IN_GUARANTEED)}}), NULL);
        IrB b = begin(w, "planted_round_away", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.dbl_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *in_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
        IrValue *out_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
        IrValue *ra = irb_alloc_stack(&b, rule_ty, NULL);
        irb_store(&b, b.block->params.items[0], in_a, IR_F_TRIVIAL);
        (void)irb_inst(&b, IR_INJECT_ENUM_ADDR_OP, &ra, 1, &(IrAttrs){.decl = away}, NULL, 0);
        (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cal), out_a, ra, in_a},
                       4, NULL, NULL, 0);
        IrValue *rv = irb_load(&b, out_a, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, ra); irb_dealloc_stack(&b, out_a); irb_dealloc_stack(&b, in_a);
        irb_return(&b, rv);
        b.f->stage = IR_CANONICAL;
        ir_preds(b.f);

        stats->planted_total++;
        Arena a; arena_init(&a, 32 * 1024);
        bool ch = ir_opt_loop_fp_pass(w->m, b.f, &a);
        arena_free(&a);
        if (!ch) stats->planted_rejected++;
        else fprintf(stderr, "FAIL loop_fp_opt planted_round_away unexpectedly lowered\n");
        world_free(w);
    }

    /* Positive 8: Double(signOf:magnitudeOf:) -> int_copysign_FPIEEE64(magnitude, sign). */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        const Ty *d_mt = ty_metatype_as(w->cx, ty_metatype(w->cx, e.dbl_ty), TY_META_THIN);
        IrFunc *cal = declare(w, "$sSd6signOf09magnitudeB0S2d_SdtcfC", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.dbl_ty, IR_IN_TRIVIAL), slot(e.dbl_ty, IR_IN_TRIVIAL),
                       slot(d_mt, IR_IN_TRIVIAL)},
            .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        IrB b = begin(w, "dbl_copysign", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.dbl_ty, IR_IN_TRIVIAL), slot(e.dbl_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *s_p = b.block->params.items[0];
        IrValue *m_p = b.block->params.items[1];
        IrValue *r = CALL(&b, cal, s_p, m_p, irb_metatype(&b, d_mt));
        irb_return(&b, r);
        b.f->stage = IR_CANONICAL;
        ir_preds(b.f);

        stats->hand_total++;
        bool rok = run_pass_and_verify(w, b.f, "dbl_copysign");
        bool order_ok = false;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            for (const IrInst *i = b.f->blocks.items[bi]->first; i; i = i->next) {
                if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, "int_copysign_FPIEEE64") &&
                    i->operand_count == 2 &&
                    i->operands[0]->def && i->operands[0]->def->op == IR_STRUCT_EXTRACT_OP &&
                    i->operands[0]->def->operands[0] == m_p &&
                    i->operands[1]->def && i->operands[1]->def->op == IR_STRUCT_EXTRACT_OP &&
                    i->operands[1]->def->operands[0] == s_p) {
                    order_ok = true;
                }
            }
        }
        if (rok && count_bi(b.f, "int_copysign_FPIEEE64") == 1 && order_ok) {
            stats->hand_passed++;
        } else {
            fprintf(stderr, "FAIL loop_fp_opt dbl_copysign (rok=%d ord=%d)\n", rok, order_ok);
        }
        world_free(w);
    }

    /* Positive 9: Double.addingProduct(lhs, rhs) -> int_fma_FPIEEE64(lhs, rhs, self). */
    {
        World *w = world_new();
        LfpEnv e = make_env(w);
        IrFunc *cal = declare(w, "$sSFsE13addingProductyxx_xtF", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.dbl_ty, IR_INDIRECT_OUT),
                       slot(e.dbl_ty, IR_INDIRECT_IN_GUARANTEED),
                       slot(e.dbl_ty, IR_INDIRECT_IN_GUARANTEED),
                       slot(e.dbl_ty, IR_INDIRECT_IN_GUARANTEED)},
        }), NULL);
        IrB b = begin(w, "dbl_fma", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.dbl_ty, IR_IN_TRIVIAL), slot(e.dbl_ty, IR_IN_TRIVIAL),
                       slot(e.dbl_ty, IR_IN_TRIVIAL)},
            .results = {slot(e.dbl_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *self_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
        IrValue *lhs_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
        IrValue *rhs_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
        IrValue *out_a = irb_alloc_stack(&b, e.dbl_ty, NULL);
        irb_store(&b, b.block->params.items[0], self_a, IR_F_TRIVIAL);
        irb_store(&b, b.block->params.items[1], lhs_a, IR_F_TRIVIAL);
        irb_store(&b, b.block->params.items[2], rhs_a, IR_F_TRIVIAL);
        (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cal), out_a, lhs_a, rhs_a, self_a},
                       5, NULL, NULL, 0);
        IrValue *rv = irb_load(&b, out_a, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, out_a); irb_dealloc_stack(&b, rhs_a);
        irb_dealloc_stack(&b, lhs_a); irb_dealloc_stack(&b, self_a);
        irb_return(&b, rv);
        b.f->stage = IR_CANONICAL;
        ir_preds(b.f);

        stats->hand_total++;
        bool rok = run_pass_and_verify(w, b.f, "dbl_fma");
        bool order_ok = false;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            for (const IrInst *i = b.f->blocks.items[bi]->first; i; i = i->next) {
                if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, "int_fma_FPIEEE64") &&
                    i->operand_count == 3 &&
                    i->operands[0]->def && i->operands[0]->def->op == IR_STRUCT_EXTRACT_OP &&
                    i->operands[0]->def->operands[0]->def->operands[0] == lhs_a &&
                    i->operands[1]->def && i->operands[1]->def->op == IR_STRUCT_EXTRACT_OP &&
                    i->operands[1]->def->operands[0]->def->operands[0] == rhs_a &&
                    i->operands[2]->def && i->operands[2]->def->op == IR_STRUCT_EXTRACT_OP &&
                    i->operands[2]->def->operands[0]->def->operands[0] == self_a) {
                    order_ok = true;
                }
            }
        }
        if (rok && count_bi(b.f, "int_fma_FPIEEE64") == 1 && order_ok) {
            stats->hand_passed++;
        } else {
            fprintf(stderr, "FAIL loop_fp_opt dbl_fma (rok=%d ord=%d)\n", rok, order_ok);
        }
        world_free(w);
    }

    /* Helper macro-free builder for flat cond_fail/index_raw_pointer matvec loop tests. */
    for (int neg = 0; neg < 2; neg++) {
        World *w = world_new();
        LfpEnv e = make_env(w);
        IrB b = begin(w, neg ? "flat_mv_alias_neg" : "flat_mv_pos", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(e.i64_ty, IR_IN_TRIVIAL)},
        }), NULL);
        IrValue *n_v = b.block->params.items[0];
        IrValue *mat_s = irb_alloc_stack(&b, e.arr_f64, NULL);
        IrValue *vec_s = irb_alloc_stack(&b, e.arr_f64, NULL);
        IrValue *out_s = neg ? mat_s : irb_alloc_stack(&b, e.arr_f64, NULL);

        IrValue *pmask = irb_int(&b, e.i64_ty, INT64_C(0x0FFFFFFFFFFFFFF8));
        IrValue *off16 = irb_int(&b, e.i64_ty, 16);
        IrValue *off32 = irb_int(&b, e.i64_ty, 32);
        IrValue *sh3 = irb_int(&b, e.i64_ty, 3);
        IrValue *zero_i = irb_int(&b, e.i64_ty, 0);
        IrValue *one_i = irb_int(&b, e.i64_ty, 1);
        IrValue *z1 = irb_int(&b, e.i1_ty, 0);
        IrValue *zero_is = irb_struct(&b, e.int_ty, &zero_i, 1);
        const TyElem te[2] = {{.type = e.i64_ty}, {.type = e.i1_ty}};
        const Ty *tup_ty = ty_tuple(w->cx, te, 2);

        IrValue *bases[3] = {0}, *cnts[3] = {0};
        IrValue *slots[3] = {mat_s, vec_s, out_s};
        for (int k = 0; k < 3; k++) {
            IrValue *ra = irb_field(&b, irb_field(&b, irb_field(&b, slots[k], e.f_buf), e.f_stor), e.f_raw);
            IrValue *rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &ra, 1, NULL, NULL, 0)->results[0];
            IrValue *bits = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, rp, e.i64_ty), IR_F_TRIVIAL);
            IrValue *pi = emit_bi(&b, "and_Int64", e.i64_ty, (IrValue *[]){bits, pmask}, 2);
            IrValue *ptr = emit_bi(&b, "inttoptr_RawPointer", e.rp_ty, &pi, 1);
            IrValue *crp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){ptr, off16}, 2, NULL, NULL, 0)->results[0];
            cnts[k] = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, crp, e.i64_ty), IR_F_TRIVIAL);
            bases[k] = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){ptr, off32}, 2, NULL, NULL, 0)->results[0];
        }

        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *ihdr = irb_block(&b);
        IrBlock *ibody = irb_block(&b);
        IrBlock *olatch = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *i_p = irb_param(&b, hdr, e.int_ty, false, IR_NONE);
        IrValue *j_p = irb_param(&b, ihdr, e.int_ty, false, IR_NONE);

        irb_br(&b, hdr, &zero_is, 1);

        irb_at(&b, hdr);
        IrValue *i_v = irb_field(&b, i_p, e.f_int);
        IrValue *ic = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){i_v, n_v}, 2);
        irb_cond_br(&b, ic, body, exit_bb);

        irb_at(&b, body);
        IrValue *sum_s = irb_alloc_stack(&b, e.dbl_ty, NULL);
        IrValue *zfp = irb_struct(&b, e.dbl_ty, (IrValue *[]){emit_flit(&b, e.f64_ty, 0)}, 1);
        irb_store(&b, zfp, sum_s, IR_F_TRIVIAL);
        IrValue *rtup = emit_bi(&b, "smul_with_overflow_Int64", tup_ty, (IrValue *[]){i_v, n_v, z1}, 3);
        IrValue *row_v = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &rtup, 1, &(IrAttrs){.index = 0}, NULL, 0)->results[0];
        IrValue *ro = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &rtup, 1, &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        irb_cond_fail(&b, ro, "overflow");
        irb_br(&b, ihdr, &zero_is, 1);

        irb_at(&b, ihdr);
        IrValue *j_v = irb_field(&b, j_p, e.f_int);
        IrValue *jc = emit_bi(&b, "cmp_slt_Int64", e.i1_ty, (IrValue *[]){j_v, n_v}, 2);
        irb_cond_br(&b, jc, ibody, olatch);

        irb_at(&b, ibody);
        IrValue *mtup = emit_bi(&b, "sadd_with_overflow_Int64", tup_ty, (IrValue *[]){row_v, j_v, z1}, 3);
        IrValue *midx = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &mtup, 1, &(IrAttrs){.index = 0}, NULL, 0)->results[0];
        IrValue *mo = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &mtup, 1, &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        irb_cond_fail(&b, mo, "overflow");
        irb_cond_fail(&b, emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){midx, cnts[0]}, 2), "oob");
        IrValue *mrp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){bases[0], emit_bi(&b, "shl_Int64", e.i64_ty, (IrValue *[]){midx, sh3}, 2)},
                                2, NULL, NULL, 0)->results[0];
        IrValue *mv = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, mrp, e.dbl_ty), IR_F_TRIVIAL);
        irb_cond_fail(&b, emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){j_v, cnts[1]}, 2), "oob");
        IrValue *vrp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){bases[1], emit_bi(&b, "shl_Int64", e.i64_ty, (IrValue *[]){j_v, sh3}, 2)},
                                2, NULL, NULL, 0)->results[0];
        IrValue *vv = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, vrp, e.dbl_ty), IR_F_TRIVIAL);
        IrValue *prod = emit_bi(&b, "fmul_FPIEEE64", e.f64_ty,
                                (IrValue *[]){irb_field(&b, mv, e.f_dbl), irb_field(&b, vv, e.f_dbl)}, 2);
        IrValue *sv = irb_load(&b, sum_s, IR_F_TRIVIAL);
        IrValue *nsum = emit_bi(&b, "fadd_FPIEEE64", e.f64_ty,
                                (IrValue *[]){irb_field(&b, sv, e.f_dbl), prod}, 2);
        irb_store(&b, irb_struct(&b, e.dbl_ty, &nsum, 1), sum_s, IR_F_TRIVIAL);
        IrValue *jn = irb_struct(&b, e.int_ty, (IrValue *[]){emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){j_v, one_i}, 2)}, 1);
        irb_br(&b, ihdr, &jn, 1);

        irb_at(&b, olatch);
        IrValue *fsum = irb_load(&b, sum_s, IR_F_TRIVIAL);
        irb_cond_fail(&b, emit_bi(&b, "cmp_uge_Int64", e.i1_ty, (IrValue *[]){i_v, cnts[2]}, 2), "oob");
        IrValue *orp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                (IrValue *[]){bases[2], emit_bi(&b, "shl_Int64", e.i64_ty, (IrValue *[]){i_v, sh3}, 2)},
                                2, NULL, NULL, 0)->results[0];
        irb_store(&b, fsum, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, orp, e.dbl_ty), IR_F_TRIVIAL);
        irb_inst(&b, IR_DEALLOC_STACK_OP, &sum_s, 1, NULL, NULL, 0);
        IrValue *in = irb_struct(&b, e.int_ty, (IrValue *[]){emit_bi(&b, "add_Int64", e.i64_ty, (IrValue *[]){i_v, one_i}, 2)}, 1);
        irb_br(&b, hdr, &in, 1);

        irb_at(&b, exit_bb);
        if (!neg) irb_inst(&b, IR_DEALLOC_STACK_OP, &out_s, 1, NULL, NULL, 0);
        irb_inst(&b, IR_DEALLOC_STACK_OP, &vec_s, 1, NULL, NULL, 0);
        irb_inst(&b, IR_DEALLOC_STACK_OP, &mat_s, 1, NULL, NULL, 0);
        irb_return_all(&b, NULL, 0);
        b.f->stage = IR_CANONICAL;
        ir_preds(b.f);

        bool rok = run_pass_and_verify(w, b.f, neg ? "flat_mv_alias_neg" : "flat_mv_pos");
        uint32_t mvc = count_bi(b.f, "rapid_fp_matvec_FPIEEE64");
        if (!neg) {
            stats->hand_total++;
            if (rok && mvc == 1) stats->hand_passed++;
            else fprintf(stderr, "FAIL loop_fp_opt flat_mv_pos (rok=%d mvc=%u)\n", rok, mvc);
        } else {
            stats->planted_total++;
            if (rok && mvc == 0) stats->planted_rejected++;
            else fprintf(stderr, "FAIL loop_fp_opt flat_mv_alias_neg (rok=%d mvc=%u)\n", rok, mvc);
        }
        world_free(w);
    }

    return stats->hand_passed == stats->hand_total &&
           stats->planted_rejected == stats->planted_total;
}
