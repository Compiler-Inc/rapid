/*
 * spec_opt.c: soundness and planted-bug tests for one/ir_opt_spec.c.
 *
 * Uses tv_check_exec_with to differentially validate IR_before vs IR_after for
 * the linear-accumulator loop closed-form reduction (both SSA block-param and
 * local alloc_stack forms), and verifies negative / planted-bug cases
 * (trapping overflow, escaping index, opaque call, non-affine xor, -Onone) are
 * strictly refused.
 */
#include "ir_opt_spec.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

static bool dfs_cycle(const IrFunc *f, uint32_t b, uint8_t *color) {
    color[b] = 1;
    const IrBlock *bb = f->blocks.items[b];
    if (bb && bb->last) {
        for (uint32_t s = 0; s < bb->last->at.succ_count; s++) {
            const IrBlock *to = bb->last->at.succs[s].block;
            for (uint32_t j = 0; j < f->blocks.count; j++) {
                if (f->blocks.items[j] == to) {
                    if (color[j] == 1) return true;
                    if (color[j] == 0 && dfs_cycle(f, j, color)) return true;
                    break;
                }
            }
        }
    }
    color[b] = 2;
    return false;
}

static uint32_t count_backedges(const IrFunc *f) {
    if (!f || !f->blocks.count) return 0;
    uint8_t *color = calloc(f->blocks.count, 1);
    bool cyc = dfs_cycle(f, 0, color);
    free(color);
    return cyc ? 1u : 0u;
}

static bool run_spec_opt(World *w, IrFunc *f, OneLevel level, Arena *a, bool *changed_out) {
    tv_set_opt_level(w, level);
    f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [pre-verify fail in %s: %s]\n",
                f->symbol, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    bool ch = ir_opt_spec_func(w->m, f, a);
    if (changed_out) *changed_out = ch;
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [post-verify fail in %s: %s]\n",
                f->symbol, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    return true;
}

static bool check_spec_case(bool cond, const char *name, TvSpecOptStats *st, bool is_planted) {
    if (is_planted) {
        st->planted_total++;
        if (cond) st->planted_rejected++;
        else fprintf(stderr, "FAIL spec_opt planted: %s\n", name);
    } else {
        st->hand_total++;
        if (cond) st->hand_passed++;
        else fprintf(stderr, "FAIL spec_opt hand: %s\n", name);
    }
    return cond;
}

static IrFunc *build_ssa_mul_acc(World *w, const char *name, bool trap_ovf, bool escape_i,
                                 bool with_call, bool use_xor) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *pk = b.block->params.items[0];
    IrValue *pn = irb_builtin(&b, "sub_Int64", NULL, w->Int64,
                              (IrValue *[]){irb_builtin(&b, "and_Int64", NULL, w->Int64,
                                                        (IrValue *[]){b.block->params.items[1], irb_int(&b, w->Int64, 63)}, 2),
                                            irb_int(&b, w->Int64, 16)}, 2);
    IrValue *pinit = b.block->params.items[2];

    IrBlock *hdr = irb_block(&b);
    IrBlock *body = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);
    IrValue *pi = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    IrValue *pacc = irb_param(&b, hdr, w->Int64, false, IR_NONE);

    IrValue *zero = irb_int(&b, w->Int64, 0);
    irb_br(&b, hdr, (IrValue *[]){zero, pinit}, 2);

    irb_at(&b, hdr);
    IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){pi, pn}, 2);
    irb_cond_br(&b, cond, body, exit_bb);

    irb_at(&b, body);
    if (with_call) {
        IrFunc *side = declare(w, "opaque_side_effect", make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
        (void)irb_apply(&b, irb_func_ref(&b, side), NULL, NULL, 0, 0);
    }
    IrValue *term = irb_builtin(&b, "mul_Int64", NULL, w->Int64, (IrValue *[]){pi, pk}, 2);
    IrValue *nacc = NULL;
    if (use_xor) {
        nacc = irb_builtin(&b, "xor_Int64", NULL, w->Int64, (IrValue *[]){pacc, term}, 2);
    } else if (trap_ovf) {
        IrValue *f0 = irb_int(&b, w->Int1, 0);
        TyElem elems[2] = {{.type = w->Int64}, {.type = w->Int1}};
        const Ty *pair_ty = ty_tuple(w->cx, elems, 2);
        IrValue *ov = irb_builtin(&b, "sadd_with_overflow_Int64", NULL, pair_ty,
                                  (IrValue *[]){pacc, term, f0}, 3);
        nacc = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &ov, 1, &(IrAttrs){.index = 0}, NULL, 0)->results[0];
        IrValue *fl = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &ov, 1, &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        irb_cond_fail(&b, fl, "overflow");
    } else {
        nacc = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){pacc, term}, 2);
    }
    IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                              (IrValue *[]){pi, irb_int(&b, w->Int64, 1)}, 2);
    irb_br(&b, hdr, (IrValue *[]){ni, nacc}, 2);

    irb_at(&b, exit_bb);
    IrValue *ret = escape_i ? irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){pacc, pi}, 2) : pacc;
    irb_return(&b, ret);
    ir_preds(b.f);
    return b.f;
}

static IrFunc *build_stack_mul_acc(World *w, const char *name, bool use_xor) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *pk = b.block->params.items[0];
    IrValue *pn = irb_builtin(&b, "sub_Int64", NULL, w->Int64,
                              (IrValue *[]){irb_builtin(&b, "and_Int64", NULL, w->Int64,
                                                        (IrValue *[]){b.block->params.items[1], irb_int(&b, w->Int64, 63)}, 2),
                                            irb_int(&b, w->Int64, 16)}, 2);
    IrValue *pinit = b.block->params.items[2];

    IrValue *acc_s = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0, &(IrAttrs){.ty = w->Int64}, NULL, 0)->results[0];
    IrValue *i_s = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0, &(IrAttrs){.ty = w->Int64}, NULL, 0)->results[0];
    (void)irb_inst(&b, IR_STORE_OP, (IrValue *[]){pinit, acc_s}, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    (void)irb_inst(&b, IR_STORE_OP, (IrValue *[]){irb_int(&b, w->Int64, 0), i_s}, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);

    IrBlock *hdr = irb_block(&b);
    IrBlock *body = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);
    irb_br(&b, hdr, NULL, 0);

    irb_at(&b, hdr);
    IrValue *ic = irb_inst(&b, IR_LOAD_OP, &i_s, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){ic, pn}, 2);
    irb_cond_br(&b, cond, body, exit_bb);

    irb_at(&b, body);
    IrValue *ac = irb_inst(&b, IR_LOAD_OP, &acc_s, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *ib = irb_inst(&b, IR_LOAD_OP, &i_s, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *term = irb_builtin(&b, "mul_Int64", NULL, w->Int64, (IrValue *[]){ib, pk}, 2);
    IrValue *na = irb_builtin(&b, use_xor ? "xor_Int64" : "add_Int64", NULL, w->Int64,
                              (IrValue *[]){ac, term}, 2);
    (void)irb_inst(&b, IR_STORE_OP, (IrValue *[]){na, acc_s}, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                              (IrValue *[]){irb_inst(&b, IR_LOAD_OP, &i_s, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0],
                                            irb_int(&b, w->Int64, 1)}, 2);
    (void)irb_inst(&b, IR_STORE_OP, (IrValue *[]){ni, i_s}, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    irb_br(&b, hdr, NULL, 0);

    irb_at(&b, exit_bb);
    IrValue *res = irb_inst(&b, IR_LOAD_OP, &acc_s, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &i_s, 1, NULL, NULL, 0);
    (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &acc_s, 1, NULL, NULL, 0);
    irb_return(&b, res);
    ir_preds(b.f);
    return b.f;
}

static IrFunc *build_ssa_affine_acc(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                   slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *pa = b.block->params.items[0];
    IrValue *pb = b.block->params.items[1];
    IrValue *pn = irb_builtin(&b, "sub_Int64", NULL, w->Int64,
                              (IrValue *[]){irb_builtin(&b, "and_Int64", NULL, w->Int64,
                                                        (IrValue *[]){b.block->params.items[2], irb_int(&b, w->Int64, 63)}, 2),
                                            irb_int(&b, w->Int64, 16)}, 2);
    IrValue *pinit = b.block->params.items[3];
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
    IrValue *pi = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    IrValue *pacc = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0), pinit}, 2);
    irb_at(&b, hdr);
    irb_cond_br(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){pi, pn}, 2),
                body, exit_bb);
    irb_at(&b, body);
    IrValue *mul = irb_builtin(&b, "mul_Int64", NULL, w->Int64, (IrValue *[]){pi, pa}, 2);
    IrValue *aff = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){mul, pb}, 2);
    IrValue *nacc = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){pacc, aff}, 2);
    IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                              (IrValue *[]){pi, irb_int(&b, w->Int64, 1)}, 2);
    irb_br(&b, hdr, (IrValue *[]){ni, nacc}, 2);
    irb_at(&b, exit_bb);
    irb_return(&b, pacc);
    ir_preds(b.f);
    return b.f;
}

static uint32_t count_op_in(const IrFunc *f, IrOp op) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == op) n++;
        }
    }
    return n;
}

static uint32_t count_bi_in(const IrFunc *f, const char *name) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, name)) n++;
        }
    }
    return n;
}

static uint32_t count_cond_fail_msg(const IrFunc *f, const char *msg) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_COND_FAIL_OP && sv_eq_cstr(i->at.text, msg)) n++;
        }
    }
    return n;
}

static IrFunc *build_range_ctor_fn(World *w, const char *name, bool closed,
                                   const Ty **int_out, const Dcl **lo_out, const Dcl **hi_out) {
    const Ty *i64_ty = ty_builtin(w->cx, "Int64");
    const Dcl *int_fld = NULL;
    const Ty *int_ty = tv_swift_value_struct(w, "Int", i64_ty, &int_fld);
    const Dcl *lo_fld = NULL, *hi_fld = NULL;
    const Ty *range_ty = tv_swift_range_type(w, closed ? "ClosedRange" : "Range",
                                             int_ty, &lo_fld, &hi_fld);
    if (int_out) *int_out = int_ty;
    if (lo_out) *lo_out = lo_fld;
    if (hi_out) *hi_out = hi_fld;

    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(int_ty, IR_IN_TRIVIAL), slot(int_ty, IR_IN_TRIVIAL)},
        .results = {slot(range_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *lo_a = irb_alloc_stack(&b, int_ty, NULL);
    IrValue *hi_a = irb_alloc_stack(&b, int_ty, NULL);
    IrValue *r_a = irb_alloc_stack(&b, range_ty, NULL);
    irb_store(&b, b.block->params.items[0], lo_a, IR_F_TRIVIAL);
    irb_store(&b, b.block->params.items[1], hi_a, IR_F_TRIVIAL);
    IrFunc *ctor = declare(w, closed ? "$sSLsE3zzzoiySNyxGx_xtFZ" : "$sSLsE3zzloiySnyxGx_xtFZ",
                           make_sig(w, &(SigText){
                               .rep = IR_REP_METHOD,
                               .params = {slot(range_ty, IR_INDIRECT_OUT),
                                          slot(int_ty, IR_INDIRECT_IN_GUARANTEED),
                                          slot(int_ty, IR_INDIRECT_IN_GUARANTEED)}
                           }), NULL);
    IrValue *fn = irb_func_ref(&b, ctor);
    IrValue *ops[4] = {fn, r_a, lo_a, hi_a};
    (void)irb_inst(&b, IR_APPLY_OP, ops, 4, NULL, NULL, 0);
    IrValue *rv = irb_load(&b, r_a, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, r_a);
    irb_dealloc_stack(&b, hi_a);
    irb_dealloc_stack(&b, lo_a);
    irb_return(&b, rv);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static IrFunc *build_range_loop_fn(World *w, const char *name, bool closed) {
    const Ty *i64_ty = ty_builtin(w->cx, "Int64");
    const Ty *i1_ty = ty_builtin(w->cx, "Int1");
    const Dcl *int_fld = NULL, *lo_fld = NULL, *hi_fld = NULL;
    const Ty *int_ty = tv_swift_value_struct(w, "Int", i64_ty, &int_fld);
    const Ty *range_ty = tv_swift_range_type(w, closed ? "ClosedRange" : "Range",
                                             int_ty, &lo_fld, &hi_fld);
    const Ty *it_ty = tv_swift_indexing_iter_type(w, range_ty);
    const Dcl *some_d = NULL, *none_d = NULL;
    const Ty *opt_ty = tv_swift_opt_int_type(w, int_ty, &some_d, &none_d);
    const Dcl *mk_decl = tv_swift_proto_method(w, "Sequence", "makeIterator");
    IrFunc *nx_fn = declare(w, "$ss16IndexingIteratorV4next7ElementQzSgyF",
                            make_sig(w, &(SigText){
                                .rep = IR_REP_METHOD,
                                .params = {slot(opt_ty, IR_INDIRECT_OUT), slot(it_ty, IR_INDIRECT_INOUT)}
                            }), NULL);

    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(int_ty, IR_IN_TRIVIAL), slot(int_ty, IR_IN_TRIVIAL)},
        .results = {slot(int_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *p_lo = b.block->params.items[0];
    IrValue *p_hi = b.block->params.items[1];
    IrValue *acc_a = irb_alloc_stack(&b, int_ty, NULL);
    IrValue *z = irb_struct(&b, int_ty, (IrValue *[]){irb_int(&b, i64_ty, 0)}, 1);
    irb_store(&b, z, acc_a, IR_F_TRIVIAL);

    IrValue *lo_a = irb_alloc_stack(&b, int_ty, NULL);
    IrValue *hi_a = irb_alloc_stack(&b, int_ty, NULL);
    IrValue *r_a = irb_alloc_stack(&b, range_ty, NULL);
    IrValue *it_a = irb_alloc_stack(&b, it_ty, NULL);
    irb_store(&b, p_lo, lo_a, IR_F_TRIVIAL);
    irb_store(&b, p_hi, hi_a, IR_F_TRIVIAL);
    IrFunc *ctor = declare(w, closed ? "$sSLsE3zzzoiySNyxGx_xtFZ" : "$sSLsE3zzloiySnyxGx_xtFZ",
                           make_sig(w, &(SigText){
                               .rep = IR_REP_METHOD,
                               .params = {slot(range_ty, IR_INDIRECT_OUT),
                                          slot(int_ty, IR_INDIRECT_IN_GUARANTEED),
                                          slot(int_ty, IR_INDIRECT_IN_GUARANTEED)}
                           }), NULL);
    (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, ctor), r_a, lo_a, hi_a}, 4, NULL, NULL, 0);
    const IrSig *mk_sig = ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_WITNESS,
        .params = (IrSlotTy[]){slot(it_ty, IR_INDIRECT_OUT), slot(range_ty, IR_INDIRECT_IN)},
        .param_count = 2,
    });
    Conf *mk_conf = ONE_NEW(w->cx->arena, Conf);
    *mk_conf = (Conf){.kind = CONF_BUILTIN, .type = range_ty, .proto = w->proto};
    const Conf *mk_confs[1] = {mk_conf};
    IrValue *wm = irb_inst(&b, IR_WITNESS_METHOD_OP, NULL, 0,
                           &(IrAttrs){.ty = range_ty, .decl = mk_decl,
                                      .sig = mk_sig, .confs = mk_confs, .conf_count = 1},
                           NULL, 0)->results[0];
    (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){wm, it_a, r_a}, 3, NULL, NULL, 0);

    IrBlock *hdr = irb_block(&b);
    IrBlock *sw_bb = irb_block(&b);
    IrBlock *body = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);
    IrValue *elem = irb_param(&b, body, int_ty, false, IR_NONE);
    irb_br(&b, hdr, NULL, 0);

    irb_at(&b, hdr);
    IrValue *opt_a = irb_alloc_stack(&b, opt_ty, NULL);
    (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, nx_fn), opt_a, it_a}, 3, NULL, NULL, 0);
    irb_br(&b, sw_bb, NULL, 0);

    irb_at(&b, sw_bb);
    IrValue *opt_v = irb_load(&b, opt_a, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, opt_a);
    (void)i1_ty;
    IrCase cs[2] = {{.decl = some_d}, {.decl = none_d}};
    IrSucc ss[2] = {{.block = body, .first = 1, .count = 0}, {.block = exit_bb, .first = 1, .count = 0}};
    (void)irb_inst(&b, IR_SWITCH_ENUM_OP, &opt_v, 1,
                   &(IrAttrs){.cases = cs, .case_count = 2, .succs = ss, .succ_count = 2}, NULL, 0);

    irb_at(&b, body);
    IrValue *cur_acc = irb_load(&b, acc_a, IR_F_TRIVIAL);
    IrValue *a64 = irb_field(&b, cur_acc, int_fld);
    IrValue *e64 = irb_field(&b, elem, int_fld);
    IrValue *sum64 = irb_builtin(&b, "add_Int64", NULL, i64_ty, (IrValue *[]){a64, e64}, 2);
    irb_store(&b, irb_struct(&b, int_ty, &sum64, 1), acc_a, IR_F_TRIVIAL);
    irb_br(&b, hdr, NULL, 0);

    irb_at(&b, exit_bb);
    irb_inst(&b, IR_DESTROY_ADDR_OP, &it_a, 1, NULL, NULL, 0);
    irb_dealloc_stack(&b, it_a);
    irb_dealloc_stack(&b, r_a);
    irb_dealloc_stack(&b, hi_a);
    irb_dealloc_stack(&b, lo_a);
    IrValue *res = irb_load(&b, acc_a, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, acc_a);
    irb_return(&b, res);

    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static IrFunc *build_i32_divrem_fn(World *w, const char *name, bool is_rem) {
    const Ty *i32_ty = ty_builtin(w->cx, "Int32");
    const Dcl *fld = NULL;
    const Ty *int32_ty = tv_swift_value_struct(w, "Int32", i32_ty, &fld);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(int32_ty, IR_IN_TRIVIAL), slot(int32_ty, IR_IN_TRIVIAL)},
        .results = {slot(int32_ty, IR_OUT_TRIVIAL)}
    }), NULL);
    const Ty *mt_ty = ty_metatype_as(w->cx, ty_metatype(w->cx, int32_ty), TY_META_THIN);
    IrFunc *op_fn = declare(w, is_rem ? "$ss5Int32V1roiyA2B_ABtFZ" : "$ss5Int32V1doiyA2B_ABtFZ",
                            make_sig(w, &(SigText){
                                .rep = IR_REP_THIN,
                                .params = {slot(int32_ty, IR_IN_TRIVIAL), slot(int32_ty, IR_IN_TRIVIAL),
                                           slot(mt_ty, IR_IN_TRIVIAL)},
                                .results = {slot(int32_ty, IR_OUT_TRIVIAL)}
                            }), NULL);
    IrValue *mt = irb_metatype(&b, mt_ty);
    IrValue *rv = irb_inst(&b, IR_APPLY_OP,
                           (IrValue *[]){irb_func_ref(&b, op_fn), b.block->params.items[0],
                                         b.block->params.items[1], mt},
                           4, NULL, NULL, 0)->results[0];
    irb_return(&b, rv);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static IrFunc *build_signed_neg_witness_fn(World *w, const char *name, const char *type_name,
                                           const char *bi_name) {
    const Ty *bi_ty = ty_builtin(w->cx, bi_name);
    const Dcl *fld = NULL;
    const Ty *ty = tv_swift_value_struct(w, type_name, bi_ty, &fld);
    const Dcl *neg_m = tv_swift_proto_method(w, "SignedNumeric", "-");
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(ty, IR_IN_TRIVIAL)},
        .results = {slot(ty, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *in_a = irb_alloc_stack(&b, ty, NULL);
    IrValue *out_a = irb_alloc_stack(&b, ty, NULL);
    irb_store(&b, b.block->params.items[0], in_a, IR_F_TRIVIAL);
    const Ty *mt_ty = ty_metatype_as(w->cx, ty_metatype(w->cx, ty), TY_META_THICK);
    const IrSig *neg_sig = ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_WITNESS,
        .params = (IrSlotTy[]){slot(ty, IR_INDIRECT_OUT), slot(ty, IR_INDIRECT_IN_GUARANTEED),
                               slot(mt_ty, IR_IN_TRIVIAL)},
        .param_count = 3,
    });
    Conf *neg_conf = ONE_NEW(w->cx->arena, Conf);
    *neg_conf = (Conf){.kind = CONF_BUILTIN, .type = ty, .proto = w->proto};
    const Conf *neg_confs[1] = {neg_conf};
    IrValue *wm = irb_inst(&b, IR_WITNESS_METHOD_OP, NULL, 0,
                           &(IrAttrs){.ty = ty, .decl = neg_m,
                                      .sig = neg_sig, .confs = neg_confs, .conf_count = 1},
                           NULL, 0)->results[0];
    IrValue *mt = irb_metatype(&b, mt_ty);
    (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){wm, out_a, in_a, mt}, 4, NULL, NULL, 0);
    IrValue *rv = irb_load(&b, out_a, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, out_a);
    irb_dealloc_stack(&b, in_a);
    irb_return(&b, rv);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

bool tv_run_spec_opt_suite(TvSpecOptStats *stats) {
    memset(stats, 0, sizeof *stats);
    bool ok = true;

    /* 1. SSA linear accumulator loop (acc += i * k) folds to O(1) with exact parity. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *before = build_ssa_mul_acc(w, "ssa_mul_acc_before", false, false, false, false);
        IrFunc *after = build_ssa_mul_acc(w, "ssa_mul_acc_after", false, false, false, false);
        before->stage = IR_CANONICAL;
        bool ch = false;
        bool pass = run_spec_opt(w, after, ONE_LEVEL_SPEED, &a, &ch) &&
                    ch && count_backedges(after) == 0;
        if (pass) {
            TvResult tr = tv_check_exec_with(w, before, after, 32, UINT64_C(0x13579bdf), TV_F_OPT_DEFAULT);
            pass = tr.ok;
            if (!pass) fprintf(stderr, "  [exec mismatch ssa_mul_acc: %s]\n", tr.why);
        }
        ok &= check_spec_case(pass, "ssa_mul_acc", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 2. SSA affine accumulator loop (acc += i * k + b) folds to O(1) with exact parity. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *before = build_ssa_affine_acc(w, "ssa_affine_before");
        IrFunc *after = build_ssa_affine_acc(w, "ssa_affine_after");
        before->stage = IR_CANONICAL;
        bool ch = false;
        bool pass = run_spec_opt(w, after, ONE_LEVEL_SPEED, &a, &ch) &&
                    ch && count_backedges(after) == 0;
        if (pass) {
            TvResult tr = tv_check_exec_with(w, before, after, 32, UINT64_C(0x2468ace0), TV_F_OPT_DEFAULT);
            pass = tr.ok;
            if (!pass) fprintf(stderr, "  [exec mismatch ssa_affine_acc: %s]\n", tr.why);
        }
        ok &= check_spec_case(pass, "ssa_affine_acc", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 3. Stack-allocated linear accumulator loop folds to O(1) with exact parity. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *before = build_stack_mul_acc(w, "stack_mul_before", false);
        IrFunc *after = build_stack_mul_acc(w, "stack_mul_after", false);
        before->stage = IR_CANONICAL;
        bool ch = false;
        bool pass = run_spec_opt(w, after, ONE_LEVEL_SPEED, &a, &ch) &&
                    ch && count_backedges(after) == 0;
        if (pass) {
            TvResult tr = tv_check_exec_with(w, before, after, 32, UINT64_C(0xfedcba98), TV_F_OPT_DEFAULT);
            pass = tr.ok;
            if (!pass) fprintf(stderr, "  [exec mismatch stack_mul_acc: %s]\n", tr.why);
        }
        ok &= check_spec_case(pass, "stack_mul_acc", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Planted 1: trapping overflow loop must NOT fold. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *f = build_ssa_mul_acc(w, "planted_trap_ovf", true, false, false, false);
        bool ch = false;
        bool pass = run_spec_opt(w, f, ONE_LEVEL_SPEED, &a, &ch) && !ch && count_backedges(f) == 1;
        ok &= check_spec_case(pass, "trap_ovf_refused", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted 2: escaping loop index must NOT fold. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *f = build_ssa_mul_acc(w, "planted_escape_i", false, true, false, false);
        bool ch = false;
        bool pass = run_spec_opt(w, f, ONE_LEVEL_SPEED, &a, &ch) && !ch && count_backedges(f) == 1;
        ok &= check_spec_case(pass, "escape_i_refused", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted 3: opaque call in loop body must NOT fold. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *f = build_ssa_mul_acc(w, "planted_call", false, false, true, false);
        bool ch = false;
        bool pass = run_spec_opt(w, f, ONE_LEVEL_SPEED, &a, &ch) && !ch && count_backedges(f) == 1;
        ok &= check_spec_case(pass, "opaque_call_refused", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted 4: non-affine xor accumulation (both SSA and stack) must NOT fold. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *f1 = build_ssa_mul_acc(w, "planted_xor_ssa", false, false, false, true);
        IrFunc *f2 = build_stack_mul_acc(w, "planted_xor_stack", true);
        bool ch1 = false, ch2 = false;
        bool pass = run_spec_opt(w, f1, ONE_LEVEL_SPEED, &a, &ch1) && !ch1 && count_backedges(f1) == 1 &&
                    run_spec_opt(w, f2, ONE_LEVEL_SPEED, &a, &ch2) && !ch2 && count_backedges(f2) == 1;
        ok &= check_spec_case(pass, "xor_non_affine_refused", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Planted 5: -Onone must NOT transform. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *f = build_ssa_mul_acc(w, "planted_onone", false, false, false, false);
        bool ch = false;
        bool pass = run_spec_opt(w, f, ONE_LEVEL_NONE, &a, &ch) && !ch && count_backedges(f) == 1;
        ok &= check_spec_case(pass, "onone_refused", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* Hand 4: Range<Int> ..< ctor lowered to checked cmp_sgt_Int64 + cond_fail. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *f = build_range_ctor_fn(w, "hand_range_half_open_ctor", false, NULL, NULL, NULL);
        bool ch = false;
        bool pass = run_spec_opt(w, f, ONE_LEVEL_SPEED, &a, &ch) && ch &&
                    count_op_in(f, IR_APPLY_OP) == 0 &&
                    count_bi_in(f, "cmp_sgt_Int64") == 1 &&
                    count_cond_fail_msg(f, "Range requires lowerBound <= upperBound") == 1;
        ok &= check_spec_case(pass, "range_half_open_ctor", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Hand 5: ClosedRange<Int> ... ctor lowered to checked cmp_sgt_Int64 + cond_fail. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *f = build_range_ctor_fn(w, "hand_range_closed_ctor", true, NULL, NULL, NULL);
        bool ch = false;
        bool pass = run_spec_opt(w, f, ONE_LEVEL_SPEED, &a, &ch) && ch &&
                    count_op_in(f, IR_APPLY_OP) == 0 &&
                    count_bi_in(f, "cmp_sgt_Int64") == 1 &&
                    count_cond_fail_msg(f, "Range requires lowerBound <= upperBound") == 1;
        ok &= check_spec_case(pass, "range_closed_ctor", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Hand 6: Range<Int> loop fused (zero apply, zero switch_enum, direct cmp_slt + add). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *f = build_range_loop_fn(w, "hand_range_half_open_loop", false);
        bool ch = false;
        bool rok = run_spec_opt(w, f, ONE_LEVEL_SPEED, &a, &ch);
        uint32_t nap = count_op_in(f, IR_APPLY_OP);
        uint32_t nsw = count_op_in(f, IR_SWITCH_ENUM_OP);
        uint32_t nlt = count_bi_in(f, "cmp_slt_Int64");
        uint32_t ngt = count_bi_in(f, "cmp_sgt_Int64");
        uint32_t ncf = count_cond_fail_msg(f, "Range requires lowerBound <= upperBound");
        bool pass = rok && ch && nap == 0 && nsw == 0 && nlt == 1 && ngt == 1 && ncf == 1;
        if (!pass) fprintf(stderr, "  [half_open: rok=%d ch=%d ap=%u sw=%u lt=%u gt=%u cf=%u]\n",
                           rok, ch, nap, nsw, nlt, ngt, ncf);
        ok &= check_spec_case(pass, "range_half_open_loop", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Hand 7: ClosedRange<Int> loop fused (zero apply, zero switch_enum, single cmp_eq + add). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        IrFunc *f = build_range_loop_fn(w, "hand_range_closed_loop", true);
        bool ch = false;
        bool rok = run_spec_opt(w, f, ONE_LEVEL_SPEED, &a, &ch);
        uint32_t nap = count_op_in(f, IR_APPLY_OP);
        uint32_t nsw = count_op_in(f, IR_SWITCH_ENUM_OP);
        uint32_t neq = count_bi_in(f, "cmp_eq_Int64");
        uint32_t ncf = count_cond_fail_msg(f, "Range requires lowerBound <= upperBound");
        bool pass = rok && ch && nap == 0 && nsw == 0 && neq == 1 && ncf == 1;
        if (!pass) fprintf(stderr, "  [closed: rok=%d ch=%d ap=%u sw=%u eq=%u cf=%u]\n",
                           rok, ch, nap, nsw, neq, ncf);
        ok &= check_spec_case(pass, "range_closed_loop", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Hand 8: Int32 div/rem lowered with exact div-by-zero and MIN/-1 overflow traps. */
    {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrFunc *fd = build_i32_divrem_fn(w, "hand_i32_div", false);
        IrFunc *fr = build_i32_divrem_fn(w, "hand_i32_rem", true);
        bool ok_d = ir_opt_func(w->m, fd) && ir_verify_func(w->m, fd) &&
                    count_op_in(fd, IR_APPLY_OP) == 0 &&
                    count_bi_in(fd, "sdiv_Int32") == 1 &&
                    count_cond_fail_msg(fd, "division by zero") == 1 &&
                    count_cond_fail_msg(fd, "arithmetic overflow") == 1;
        bool ok_r = ir_opt_func(w->m, fr) && ir_verify_func(w->m, fr) &&
                    count_op_in(fr, IR_APPLY_OP) == 0 &&
                    count_bi_in(fr, "srem_Int32") == 1 &&
                    count_cond_fail_msg(fr, "division by zero") == 1 &&
                    count_cond_fail_msg(fr, "arithmetic overflow") == 1;
        ok &= check_spec_case(ok_d && ok_r, "i32_div_rem_traps", stats, false);
        world_free(w);
    }

    /* Hand 9: SignedNumeric.prefix(-) witness lowered on Int64, Int32 (trapping) & Double (fneg). */
    {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrFunc *f64 = build_signed_neg_witness_fn(w, "hand_neg_i64", "Int64", "Int64");
        IrFunc *f32 = build_signed_neg_witness_fn(w, "hand_neg_i32", "Int32", "Int32");
        IrFunc *fdbl = build_signed_neg_witness_fn(w, "hand_neg_dbl", "Double", "FPIEEE64");
        bool ok64 = ir_opt_func(w->m, f64) && ir_verify_func(w->m, f64) &&
                    count_op_in(f64, IR_APPLY_OP) == 0 &&
                    count_bi_in(f64, "ssub_with_overflow_Int64") == 1 &&
                    count_cond_fail_msg(f64, "arithmetic overflow") == 1;
        bool ok32 = ir_opt_func(w->m, f32) && ir_verify_func(w->m, f32) &&
                    count_op_in(f32, IR_APPLY_OP) == 0 &&
                    count_bi_in(f32, "ssub_with_overflow_Int32") == 1 &&
                    count_cond_fail_msg(f32, "arithmetic overflow") == 1;
        bool okd = ir_opt_func(w->m, fdbl) && ir_verify_func(w->m, fdbl) &&
                   count_op_in(fdbl, IR_APPLY_OP) == 0 &&
                   count_bi_in(fdbl, "fneg_FPIEEE64") == 1;
        ok &= check_spec_case(ok64 && ok32 && okd, "signed_numeric_neg_witness", stats, false);
        world_free(w);
    }

    /* Hand 10: min/max preserve exact Swift tie-breaking and IEEE-754 NaN / -0.0 order. */
    {
        bool ok_fm = false, ok_fx = false, ok_im = false, ok_ux = false;
        {
            World *w = world_new();
            Arena a; arena_init(&a, 32 * 1024);
            const Ty *f32_bi = ty_builtin(w->cx, "FPIEEE32");
            const Ty *flt_ty = tv_swift_value_struct(w, "Float", f32_bi, NULL);
            IrFunc *mm_f = declare(w, "$ss3minyxx_xtSLRzlF", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(flt_ty, IR_INDIRECT_OUT), slot(flt_ty, IR_INDIRECT_IN_GUARANTEED),
                           slot(flt_ty, IR_INDIRECT_IN_GUARANTEED)},
            }), NULL);
            IrFunc *fmin = begin(w, "hand_fmin", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(flt_ty, IR_IN_TRIVIAL), slot(flt_ty, IR_IN_TRIVIAL)},
                .results = {slot(flt_ty, IR_OUT_TRIVIAL)},
            }), NULL).f;
            IrB b = {.m = w->m, .f = fmin, .block = fmin->blocks.items[0]};
            IrValue *xa = irb_alloc_stack(&b, flt_ty, NULL);
            IrValue *ya = irb_alloc_stack(&b, flt_ty, NULL);
            IrValue *oa = irb_alloc_stack(&b, flt_ty, NULL);
            irb_store(&b, b.block->params.items[0], xa, IR_F_TRIVIAL);
            irb_store(&b, b.block->params.items[1], ya, IR_F_TRIVIAL);
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, mm_f), oa, xa, ya}, 4, NULL, NULL, 0);
            IrValue *r = irb_load(&b, oa, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, oa); irb_dealloc_stack(&b, ya); irb_dealloc_stack(&b, xa);
            irb_return(&b, r); ir_preds(fmin);
            bool ch = false;
            ok_fm = run_spec_opt(w, fmin, ONE_LEVEL_SPEED, &a, &ch) && ch &&
                    count_op_in(fmin, IR_APPLY_OP) == 0 &&
                    count_bi_in(fmin, "fcmp_olt_FPIEEE32") == 1 &&
                    count_bi_in(fmin, "int_minnum_FPIEEE32") == 0;
            arena_free(&a); world_free(w);
        }
        {
            World *w = world_new();
            Arena a; arena_init(&a, 32 * 1024);
            const Ty *f32_bi = ty_builtin(w->cx, "FPIEEE32");
            const Ty *flt_ty = tv_swift_value_struct(w, "Float", f32_bi, NULL);
            IrFunc *mx_f = declare(w, "$ss3maxyxx_xtSLRzlF", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(flt_ty, IR_INDIRECT_OUT), slot(flt_ty, IR_INDIRECT_IN_GUARANTEED),
                           slot(flt_ty, IR_INDIRECT_IN_GUARANTEED)},
            }), NULL);
            IrFunc *fmax = begin(w, "hand_fmax", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(flt_ty, IR_IN_TRIVIAL), slot(flt_ty, IR_IN_TRIVIAL)},
                .results = {slot(flt_ty, IR_OUT_TRIVIAL)},
            }), NULL).f;
            IrB b = {.m = w->m, .f = fmax, .block = fmax->blocks.items[0]};
            IrValue *xa = irb_alloc_stack(&b, flt_ty, NULL);
            IrValue *ya = irb_alloc_stack(&b, flt_ty, NULL);
            IrValue *oa = irb_alloc_stack(&b, flt_ty, NULL);
            irb_store(&b, b.block->params.items[0], xa, IR_F_TRIVIAL);
            irb_store(&b, b.block->params.items[1], ya, IR_F_TRIVIAL);
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, mx_f), oa, xa, ya}, 4, NULL, NULL, 0);
            IrValue *r = irb_load(&b, oa, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, oa); irb_dealloc_stack(&b, ya); irb_dealloc_stack(&b, xa);
            irb_return(&b, r); ir_preds(fmax);
            bool ch = false;
            ok_fx = run_spec_opt(w, fmax, ONE_LEVEL_SPEED, &a, &ch) && ch &&
                    count_op_in(fmax, IR_APPLY_OP) == 0 &&
                    count_bi_in(fmax, "fcmp_oge_FPIEEE32") == 1 &&
                    count_bi_in(fmax, "int_maxnum_FPIEEE32") == 0;
            arena_free(&a); world_free(w);
        }
        {
            World *w = world_new();
            Arena a; arena_init(&a, 32 * 1024);
            const Ty *i64_bi = ty_builtin(w->cx, "Int64");
            const Ty *int_ty = tv_swift_value_struct(w, "Int", i64_bi, NULL);
            IrFunc *mm_i = declare(w, "$ss3minyxx_xtSLRzlF", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(int_ty, IR_INDIRECT_OUT), slot(int_ty, IR_INDIRECT_IN_GUARANTEED),
                           slot(int_ty, IR_INDIRECT_IN_GUARANTEED)},
            }), NULL);
            IrFunc *imin = begin(w, "hand_imin", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(int_ty, IR_IN_TRIVIAL), slot(int_ty, IR_IN_TRIVIAL)},
                .results = {slot(int_ty, IR_OUT_TRIVIAL)},
            }), NULL).f;
            IrB b = {.m = w->m, .f = imin, .block = imin->blocks.items[0]};
            IrValue *xa = irb_alloc_stack(&b, int_ty, NULL);
            IrValue *ya = irb_alloc_stack(&b, int_ty, NULL);
            IrValue *oa = irb_alloc_stack(&b, int_ty, NULL);
            irb_store(&b, b.block->params.items[0], xa, IR_F_TRIVIAL);
            irb_store(&b, b.block->params.items[1], ya, IR_F_TRIVIAL);
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, mm_i), oa, xa, ya}, 4, NULL, NULL, 0);
            IrValue *r = irb_load(&b, oa, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, oa); irb_dealloc_stack(&b, ya); irb_dealloc_stack(&b, xa);
            irb_return(&b, r); ir_preds(imin);
            bool ch = false;
            ok_im = run_spec_opt(w, imin, ONE_LEVEL_SPEED, &a, &ch) && ch &&
                    count_op_in(imin, IR_APPLY_OP) == 0 &&
                    count_bi_in(imin, "cmp_slt_Int64") == 1;
            arena_free(&a); world_free(w);
        }
        {
            World *w = world_new();
            Arena a; arena_init(&a, 32 * 1024);
            const Ty *i32_bi = ty_builtin(w->cx, "Int32");
            const Ty *u32_ty = tv_swift_value_struct(w, "UInt32", i32_bi, NULL);
            IrFunc *mx_u = declare(w, "$ss3maxyxx_xtSLRzlF", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(u32_ty, IR_INDIRECT_OUT), slot(u32_ty, IR_INDIRECT_IN_GUARANTEED),
                           slot(u32_ty, IR_INDIRECT_IN_GUARANTEED)},
            }), NULL);
            IrFunc *umax = begin(w, "hand_umax", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(u32_ty, IR_IN_TRIVIAL), slot(u32_ty, IR_IN_TRIVIAL)},
                .results = {slot(u32_ty, IR_OUT_TRIVIAL)},
            }), NULL).f;
            IrB b = {.m = w->m, .f = umax, .block = umax->blocks.items[0]};
            IrValue *xa = irb_alloc_stack(&b, u32_ty, NULL);
            IrValue *ya = irb_alloc_stack(&b, u32_ty, NULL);
            IrValue *oa = irb_alloc_stack(&b, u32_ty, NULL);
            irb_store(&b, b.block->params.items[0], xa, IR_F_TRIVIAL);
            irb_store(&b, b.block->params.items[1], ya, IR_F_TRIVIAL);
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, mx_u), oa, xa, ya}, 4, NULL, NULL, 0);
            IrValue *r = irb_load(&b, oa, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, oa); irb_dealloc_stack(&b, ya); irb_dealloc_stack(&b, xa);
            irb_return(&b, r); ir_preds(umax);
            bool ch = false;
            ok_ux = run_spec_opt(w, umax, ONE_LEVEL_SPEED, &a, &ch) && ch &&
                    count_op_in(umax, IR_APPLY_OP) == 0 &&
                    count_bi_in(umax, "cmp_uge_Int32") == 1;
            arena_free(&a); world_free(w);
        }
        ok &= check_spec_case(ok_fm && ok_fx && ok_im && ok_ux, "minmax_exact_order", stats, false);
    }

    /* Hand 11: abs(_:) lowers Double to int_fabs and signed Int64/Int32 with INT_MIN trap. */
    {
        bool ok_d = false, ok_i = false, ok_i32 = false;
        {
            World *w = world_new();
            tv_set_opt_level(w, ONE_LEVEL_SPEED);
            const Ty *f64_bi = ty_builtin(w->cx, "FPIEEE64");
            const Ty *dbl_ty = tv_swift_value_struct(w, "Double", f64_bi, NULL);
            IrFunc *cal = declare(w, "$ss3absyxxSLRzs13SignedNumericRzlF", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(dbl_ty, IR_INDIRECT_OUT), slot(dbl_ty, IR_INDIRECT_IN_GUARANTEED)},
            }), NULL);
            IrFunc *fa_d = begin(w, "hand_abs_dbl", make_sig(w, &(SigText){
                .rep = IR_REP_THIN, .params = {slot(dbl_ty, IR_IN_TRIVIAL)},
                .results = {slot(dbl_ty, IR_OUT_TRIVIAL)},
            }), NULL).f;
            IrB b = {.m = w->m, .f = fa_d, .block = fa_d->blocks.items[0]};
            IrValue *ia = irb_alloc_stack(&b, dbl_ty, NULL);
            IrValue *oa = irb_alloc_stack(&b, dbl_ty, NULL);
            irb_store(&b, b.block->params.items[0], ia, IR_F_TRIVIAL);
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cal), oa, ia}, 3, NULL, NULL, 0);
            IrValue *r = irb_load(&b, oa, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, oa); irb_dealloc_stack(&b, ia);
            irb_return(&b, r); fa_d->stage = IR_CANONICAL; ir_preds(fa_d);
            ok_d = ir_opt_func(w->m, fa_d) && ir_verify_func(w->m, fa_d) &&
                   count_op_in(fa_d, IR_APPLY_OP) == 0 &&
                   count_bi_in(fa_d, "int_fabs_FPIEEE64") == 1;
            world_free(w);
        }
        {
            World *w = world_new();
            tv_set_opt_level(w, ONE_LEVEL_SPEED);
            const Ty *i64_bi = ty_builtin(w->cx, "Int64");
            const Ty *int_ty = tv_swift_value_struct(w, "Int", i64_bi, NULL);
            IrFunc *cal = declare(w, "$ss3absyxxSLRzs13SignedNumericRzlF", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(int_ty, IR_INDIRECT_OUT), slot(int_ty, IR_INDIRECT_IN_GUARANTEED)},
            }), NULL);
            IrFunc *fa_i = begin(w, "hand_abs_i64", make_sig(w, &(SigText){
                .rep = IR_REP_THIN, .params = {slot(int_ty, IR_IN_TRIVIAL)},
                .results = {slot(int_ty, IR_OUT_TRIVIAL)},
            }), NULL).f;
            IrB b = {.m = w->m, .f = fa_i, .block = fa_i->blocks.items[0]};
            IrValue *ia = irb_alloc_stack(&b, int_ty, NULL);
            IrValue *oa = irb_alloc_stack(&b, int_ty, NULL);
            irb_store(&b, b.block->params.items[0], ia, IR_F_TRIVIAL);
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cal), oa, ia}, 3, NULL, NULL, 0);
            IrValue *r = irb_load(&b, oa, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, oa); irb_dealloc_stack(&b, ia);
            irb_return(&b, r); fa_i->stage = IR_CANONICAL; ir_preds(fa_i);
            ok_i = ir_opt_func(w->m, fa_i) && ir_verify_func(w->m, fa_i) &&
                   count_op_in(fa_i, IR_APPLY_OP) == 0 &&
                   count_bi_in(fa_i, "cmp_eq_Int64") == 1 &&
                   count_cond_fail_msg(fa_i, "arithmetic overflow") == 1 &&
                   count_bi_in(fa_i, "ashr_Int64") == 1;
            world_free(w);
        }
        {
            World *w = world_new();
            tv_set_opt_level(w, ONE_LEVEL_SPEED);
            const Ty *i32_bi = ty_builtin(w->cx, "Int32");
            const Ty *i32_ty = tv_swift_value_struct(w, "Int32", i32_bi, NULL);
            IrFunc *cal = declare(w, "$ss3absyxxSLRzs13SignedNumericRzlF", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(i32_ty, IR_INDIRECT_OUT), slot(i32_ty, IR_INDIRECT_IN_GUARANTEED)},
            }), NULL);
            IrFunc *fa_i32 = begin(w, "hand_abs_i32", make_sig(w, &(SigText){
                .rep = IR_REP_THIN, .params = {slot(i32_ty, IR_IN_TRIVIAL)},
                .results = {slot(i32_ty, IR_OUT_TRIVIAL)},
            }), NULL).f;
            IrB b = {.m = w->m, .f = fa_i32, .block = fa_i32->blocks.items[0]};
            IrValue *ia = irb_alloc_stack(&b, i32_ty, NULL);
            IrValue *oa = irb_alloc_stack(&b, i32_ty, NULL);
            irb_store(&b, b.block->params.items[0], ia, IR_F_TRIVIAL);
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cal), oa, ia}, 3, NULL, NULL, 0);
            IrValue *r = irb_load(&b, oa, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, oa); irb_dealloc_stack(&b, ia);
            irb_return(&b, r); fa_i32->stage = IR_CANONICAL; ir_preds(fa_i32);
            ok_i32 = ir_opt_func(w->m, fa_i32) && ir_verify_func(w->m, fa_i32) &&
                     count_op_in(fa_i32, IR_APPLY_OP) == 0 &&
                     count_bi_in(fa_i32, "cmp_eq_Int32") == 1 &&
                     count_cond_fail_msg(fa_i32, "arithmetic overflow") == 1;
            world_free(w);
        }
        ok &= check_spec_case(ok_d && ok_i && ok_i32, "abs_fp_and_int_trap", stats, false);
    }

    /* Hand 12: FP literal inits, FP <-> FP casts, and truncatingIfNeeded lower cleanly. */
    {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *f64_bi = ty_builtin(w->cx, "FPIEEE64");
        const Ty *f32_bi = ty_builtin(w->cx, "FPIEEE32");
        const Ty *i64_bi = ty_builtin(w->cx, "Int64");
        const Ty *i32_bi = ty_builtin(w->cx, "Int32");
        const Ty *il_bi = ty_builtin(w->cx, "IntLiteral");
        const Ty *flt_ty = tv_swift_value_struct(w, "Float", f32_bi, NULL);
        const Ty *dbl_ty = tv_swift_value_struct(w, "Double", f64_bi, NULL);
        const Ty *int_ty = tv_swift_value_struct(w, "Int", i64_bi, NULL);
        const Ty *i32_ty = tv_swift_value_struct(w, "Int32", i32_bi, NULL);
        const Ty *f_mt = ty_metatype_as(w->cx, ty_metatype(w->cx, flt_ty), TY_META_THIN);
        const Ty *d_mt = ty_metatype_as(w->cx, ty_metatype(w->cx, dbl_ty), TY_META_THIN);
        const Ty *i32_mt = ty_metatype_as(w->cx, ty_metatype(w->cx, i32_ty), TY_META_THICK);

        IrFunc *f_flit = begin(w, "hand_f_flit64", make_sig(w, &(SigText){
            .rep = IR_REP_THIN, .results = {slot(flt_ty, IR_OUT_TRIVIAL)},
        }), NULL).f;
        {
            IrFunc *cal = declare(w, "$sSf20_builtinFloatLiteralSfBf64__tcfC", make_sig(w, &(SigText){
                .rep = IR_REP_THIN, .params = {slot(f64_bi, IR_IN_TRIVIAL), slot(f_mt, IR_IN_TRIVIAL)},
                .results = {slot(flt_ty, IR_OUT_TRIVIAL)},
            }), NULL);
            IrB b = {.m = w->m, .f = f_flit, .block = f_flit->blocks.items[0]};
            double dv = 1.5; uint64_t dbits = 0; memcpy(&dbits, &dv, sizeof dbits);
            IrValue *lit = irb_float(&b, f64_bi, dbits);
            IrValue *r = CALL(&b, cal, lit, irb_metatype(&b, f_mt));
            irb_return(&b, r); f_flit->stage = IR_CANONICAL; ir_preds(f_flit);
        }
        IrFunc *f_dilit = begin(w, "hand_d_ilit", make_sig(w, &(SigText){
            .rep = IR_REP_THIN, .results = {slot(dbl_ty, IR_OUT_TRIVIAL)},
        }), NULL).f;
        {
            IrFunc *cal = declare(w, "$sSd22_builtinIntegerLiteralSdBI_tcfC", make_sig(w, &(SigText){
                .rep = IR_REP_THIN, .params = {slot(il_bi, IR_IN_TRIVIAL), slot(d_mt, IR_IN_TRIVIAL)},
                .results = {slot(dbl_ty, IR_OUT_TRIVIAL)},
            }), NULL);
            IrB b = {.m = w->m, .f = f_dilit, .block = f_dilit->blocks.items[0]};
            IrValue *lit = irb_inst(&b, IR_INTEGER_LITERAL_OP, NULL, 0,
                                    &(IrAttrs){.ty = il_bi, .text = sv_from_cstr("-42")}, NULL, 0)->results[0];
            IrValue *r = CALL(&b, cal, lit, irb_metatype(&b, d_mt));
            irb_return(&b, r); f_dilit->stage = IR_CANONICAL; ir_preds(f_dilit);
        }
        IrFunc *f_trunc = begin(w, "hand_trunc_if_needed", make_sig(w, &(SigText){
            .rep = IR_REP_THIN, .params = {slot(int_ty, IR_IN_TRIVIAL)},
            .results = {slot(i32_ty, IR_OUT_TRIVIAL)},
        }), NULL).f;
        {
            IrFunc *cal = declare(w, "$ss17FixedWidthIntegerPsE18truncatingIfNeededxqd___tcSzRd__lufC", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(i32_ty, IR_INDIRECT_OUT), slot(int_ty, IR_INDIRECT_IN_GUARANTEED),
                           slot(i32_mt, IR_IN_TRIVIAL)},
            }), NULL);
            IrB b = {.m = w->m, .f = f_trunc, .block = f_trunc->blocks.items[0]};
            IrValue *sa = irb_alloc_stack(&b, int_ty, NULL);
            IrValue *oa = irb_alloc_stack(&b, i32_ty, NULL);
            irb_store(&b, b.block->params.items[0], sa, IR_F_TRIVIAL);
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cal), oa, sa, irb_metatype(&b, i32_mt)},
                           4, NULL, NULL, 0);
            IrValue *r = irb_load(&b, oa, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, oa); irb_dealloc_stack(&b, sa);
            irb_return(&b, r); f_trunc->stage = IR_CANONICAL; ir_preds(f_trunc);
        }
        bool ok_fl = ir_opt_func(w->m, f_flit) && ir_verify_func(w->m, f_flit) &&
                     count_op_in(f_flit, IR_APPLY_OP) == 0 &&
                     count_op_in(f_flit, IR_FLOAT_LITERAL_OP) == 1;
        bool ok_di = ir_opt_func(w->m, f_dilit) && ir_verify_func(w->m, f_dilit) &&
                     count_op_in(f_dilit, IR_APPLY_OP) == 0 &&
                     count_op_in(f_dilit, IR_FLOAT_LITERAL_OP) == 1;
        bool ok_tr = ir_opt_func(w->m, f_trunc) && ir_verify_func(w->m, f_trunc) &&
                     count_op_in(f_trunc, IR_APPLY_OP) == 0 &&
                     count_bi_in(f_trunc, "trunc_Int64_Int32") == 1 &&
                     count_op_in(f_trunc, IR_COND_FAIL_OP) == 0;
        ok &= check_spec_case(ok_fl && ok_di && ok_tr, "fp_lit_and_trunc_conv", stats, false);
        world_free(w);
    }

    /* Hand 13: Array<Int>.indices lowers to native count fast path + Array.count slow path (no generic witnesses). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *i64_bi = ty_builtin(w->cx, "Int64");
        const Ty *int_ty = tv_swift_value_struct(w, "Int", i64_bi, NULL);
        const Ty *arr_ty = tv_swift_array_type(w, int_ty, NULL, NULL, NULL);
        const Ty *rng_ty = tv_swift_range_type(w, "Range", int_ty, NULL, NULL);
        IrFunc *cal = declare(w, "$sSksSx5IndexRpzSnyABG7IndicesRtzSiAA_6StrideRTzrlE7indicesACvg", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(arr_ty, IR_INDIRECT_IN_GUARANTEED)},
            .results = {slot(rng_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        IrFunc *fi = begin(w, "hand_arr_indices", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(arr_ty, IR_INDIRECT_IN_GUARANTEED)},
            .results = {slot(rng_ty, IR_OUT_TRIVIAL)},
        }), NULL).f;
        {
            IrB b = {.m = w->m, .f = fi, .block = fi->blocks.items[0]};
            IrValue *r = CALL(&b, cal, b.block->params.items[0]);
            irb_return(&b, r); ir_preds(fi);
        }
        bool ch = false;
        bool ok_i = run_spec_opt(w, fi, ONE_LEVEL_SPEED, &a, &ch) && ch &&
                    count_bi_in(fi, "inttoptr_Word") == 1 &&
                    count_op_in(fi, IR_APPLY_OP) == 1;
        /* Verify the retained slow-path apply calls $sSa5countSivg, NOT generic indices. */
        bool calls_count = false;
        for (uint32_t b = 0; b < fi->blocks.count; b++) {
            for (const IrInst *ins = fi->blocks.items[b]->first; ins; ins = ins->next) {
                if (ins->op == IR_APPLY_OP && ins->operands[0]->def &&
                    ins->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                    ins->operands[0]->def->at.func &&
                    strcmp(ins->operands[0]->def->at.func->symbol, "$sSa5countSivg") == 0) {
                    calls_count = true;
                }
            }
        }
        ok &= check_spec_case(ok_i && calls_count, "array_indices_fast_path", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: Array.indices refused on ClosedRange<Int> result type. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        const Ty *i64_bi = ty_builtin(w->cx, "Int64");
        const Ty *int_ty = tv_swift_value_struct(w, "Int", i64_bi, NULL);
        const Ty *arr_ty = tv_swift_array_type(w, int_ty, NULL, NULL, NULL);
        const Ty *cr_ty = tv_swift_range_type(w, "ClosedRange", int_ty, NULL, NULL);
        IrFunc *cal = declare(w, "$sSksSx5IndexRpzSnyABG7IndicesRtzSiAA_6StrideRTzrlE7indicesACvg", make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(arr_ty, IR_INDIRECT_IN_GUARANTEED)},
            .results = {slot(cr_ty, IR_OUT_TRIVIAL)},
        }), NULL);
        IrFunc *fi = begin(w, "planted_indices_closed", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(arr_ty, IR_INDIRECT_IN_GUARANTEED)},
            .results = {slot(cr_ty, IR_OUT_TRIVIAL)},
        }), NULL).f;
        {
            IrB b = {.m = w->m, .f = fi, .block = fi->blocks.items[0]};
            IrValue *r = CALL(&b, cal, b.block->params.items[0]);
            irb_return(&b, r); ir_preds(fi);
        }
        bool ch = false;
        bool refused = run_spec_opt(w, fi, ONE_LEVEL_SPEED, &a, &ch) && !ch &&
                       count_op_in(fi, IR_APPLY_OP) == 1;
        ok &= check_spec_case(refused, "planted_indices_closed_range", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* A stack closure and a bound static method can both supply the map
     * body. A heap closure capturing ordinary data must keep its context. */
    for (unsigned variant = 0; variant < 5; ++variant) {
        const bool stack = variant == 0, factory = variant >= 3;
        const bool method = variant == 1 || factory;
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Ty *f64_bi = ty_builtin(w->cx, "FPIEEE64");
        const Ty *i1_bi = ty_builtin(w->cx, "Int1");
        const Dcl *vfs[4] = {0};
        const Ty *vec4_ty = tv_struct_4f64(w, "Vec4", f64_bi, vfs);
        const Ty *arr_ty = tv_swift_array_type(w, vec4_ty, NULL, NULL, NULL);
        Dcl *swift_mod = ONE_NEW(w->cx->arena, Dcl);
        *swift_mod = (Dcl){.kind = DCL_MODULE, .name = sv_from_cstr("Swift")};
        Dcl *nvr_d = ONE_NEW(w->cx->arena, Dcl);
        *nvr_d = (Dcl){.kind = DCL_ENUM, .name = sv_from_cstr("Never"), .parent = swift_mod};
        const Ty *nvr_ty = ty_nominal(w->cx, nvr_d, NULL, 0);

        const Ty *capture_ty = method
            ? ty_metatype_as(w->cx, ty_metatype(w->cx, vec4_ty), TY_META_THICK) : vec4_ty;
        IrB bcl = begin(w, "map_diamond_cl", make_sig(w, &(SigText){
            .rep = method ? IR_REP_METHOD : IR_REP_THIN,
            .params = {slot(vec4_ty, IR_INDIRECT_OUT), slot(nvr_ty, IR_INDIRECT_OUT),
                       slot(vec4_ty, IR_INDIRECT_IN_GUARANTEED), slot(capture_ty, IR_IN_TRIVIAL)},
        }), NULL);
        IrBlock *bb_lo = irb_block(&bcl);
        IrBlock *bb_hi = irb_block(&bcl);
        IrBlock *bb_ret = irb_block(&bcl);
        IrValue *out_p = bcl.block->params.items[0];
        IrValue *in_v = irb_load(&bcl, bcl.block->params.items[2], IR_F_TRIVIAL);
        IrValue *cap_v = method ? in_v : bcl.block->params.items[3];
        IrValue *in_x = irb_inst(&bcl, IR_STRUCT_EXTRACT_OP, &in_v, 1,
                                 &(IrAttrs){.decl = vfs[0]}, NULL, 0)->results[0];
        IrValue *cap_x = irb_inst(&bcl, IR_STRUCT_EXTRACT_OP, &cap_v, 1,
                                  &(IrAttrs){.decl = vfs[0]}, NULL, 0)->results[0];
        IrValue *lt = irb_builtin(&bcl, "fcmp_olt_FPIEEE64", NULL, i1_bi, (IrValue *[]){in_x, cap_x}, 2);
        irb_cond_br(&bcl, lt, bb_lo, bb_hi);
        irb_at(&bcl, bb_lo); irb_store(&bcl, cap_v, out_p, IR_F_TRIVIAL); irb_br(&bcl, bb_ret, NULL, 0);
        irb_at(&bcl, bb_hi); irb_store(&bcl, in_v, out_p, IR_F_TRIVIAL); irb_br(&bcl, bb_ret, NULL, 0);
        irb_at(&bcl, bb_ret); irb_return_all(&bcl, NULL, 0);
        bcl.f->stage = IR_CANONICAL; ir_preds(bcl.f);

        uint32_t dcnt[3] = {1, 1, 1};
        GenParam gp[3] = {0};
        const GenSig *mgs = ty_sig(w->cx, dcnt, 3, gp, NULL, 0);
        const IrSig *pa_sig = make_sig(w, &(SigText){
            .rep = stack ? IR_REP_THIN : IR_REP_THICK, .noescape = stack,
            .params = {slot(vec4_ty, IR_INDIRECT_OUT), slot(nvr_ty, IR_INDIRECT_OUT),
                       slot(vec4_ty, IR_INDIRECT_IN_GUARANTEED)},
        });
        const Ty *cl_ty = ty_lfunc(w->cx, pa_sig);
        IrFunc *map_fn = declare(w, "$sSlsE3mapySayqd__Gqd__7ElementQzqd_0_YKXEqd_0_YKs5ErrorRd_0_r0_lF",
                                 ir_sig(w->cx, &(IrSig){
                                     .rep = IR_REP_METHOD, .generics = mgs,
                                     .error = &(IrSlotTy){.ty = nvr_ty, .conv = IR_INDIRECT_OUT},
                                     .params = (IrSlotTy[]){slot(cl_ty, IR_IN_GUARANTEED),
                                                            slot(arr_ty, IR_INDIRECT_IN_GUARANTEED)},
                                     .param_count = 2,
                                     .results = (IrSlotTy[]){slot(arr_ty, IR_OUT_OWNED)},
                                     .result_count = 1,
                                 }), NULL);
        IrB bc = begin(w, "hand_map_diamond", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(arr_ty, IR_INDIRECT_IN_GUARANTEED), slot(vec4_ty, IR_IN_TRIVIAL)},
            .results = {slot(arr_ty, IR_OUT_OWNED)},
        }), NULL);
        IrValue *arr_addr = bc.block->params.items[0];
        IrValue *err_slot = irb_alloc_stack(&bc, nvr_ty, NULL);
        IrValue *capture = method ? irb_metatype(&bc, capture_ty) : bc.block->params.items[1];
        IrValue *pa = NULL;
        if (factory) {
            IrB bind = begin(w, "bind_method", make_sig(w, &(SigText){
                .rep = IR_REP_THIN, .params = {slot(capture_ty, IR_IN_TRIVIAL)},
                .results = {slot(cl_ty, IR_OUT_OWNED)},
            }), NULL);
            /* A matching type alone cannot identify the captured parameter. */
            IrValue *bound = variant == 3 ? bind.block->params.items[0]
                                          : irb_metatype(&bind, capture_ty);
            IrValue *closure = irb_partial_apply(&bind, irb_func_ref(&bind, bcl.f),
                                                  NULL, NULL, &bound, 1, pa_sig, false);
            irb_return(&bind, closure);
            bind.f->stage = IR_CANONICAL;
            ir_preds(bind.f);
            ok &= ir_verify_func(w->m, bind.f);
            pa = CALL(&bc, bind.f, capture);
        } else {
            pa = irb_partial_apply(&bc, irb_func_ref(&bc, bcl.f), NULL, NULL,
                                   &capture, 1, pa_sig, stack);
        }
        const Ty *mtys[3] = {arr_ty, vec4_ty, nvr_ty};
        const Substs *msubs = ty_substs(w->cx, mgs, mtys, NULL);
        IrValue *mres = irb_inst(&bc, IR_APPLY_OP,
                                 (IrValue *[]){irb_func_ref(&bc, map_fn), err_slot, pa, arr_addr}, 4,
                                 &(IrAttrs){.flags = IR_F_NOTHROW, .subs = msubs}, NULL, 0)->results[0];
        if (stack) irb_dealloc_stack(&bc, pa);
        else irb_destroy(&bc, pa);
        irb_dealloc_stack(&bc, err_slot);
        irb_return(&bc, mres);
        bc.f->stage = IR_CANONICAL; ir_preds(bc.f);

        bool ch = false;
        bool pass = run_spec_opt(w, bc.f, ONE_LEVEL_SPEED, &a, &ch);
        const bool fuse = stack || (method && variant != 4);
        if (fuse) {
            pass &= ch && count_bi_in(bc.f, "inttoptr_Word") >= 1 &&
                    count_bi_in(bc.f, "cmp_slt_Word") >= 1 &&
                    count_bi_in(bc.f, "fcmp_olt_FPIEEE64") == 1;
        } else {
            pass &= !ch && !count_bi_in(bc.f, "fcmp_olt_FPIEEE64");
        }
        if (!pass) {
            fprintf(stderr, "  hand_map_diamond debug: ch=%d ptr=%u slt=%u ap=%u\n",
                    (int)ch, count_bi_in(bc.f, "inttoptr_Word"),
                    count_bi_in(bc.f, "cmp_slt_Int64"), count_op_in(bc.f, IR_APPLY_OP));
        }
        const char *name = stack ? "array_map_multiblock_closure" :
                           variant == 3 ? "array_map_curried_method" :
                           variant == 4 ? "array_map_unrelated_capture" :
                           method ? "array_map_bound_method" : "array_map_heap_capture";
        ok &= check_spec_case(pass, name, stats, !fuse);
        arena_free(&a);
        world_free(w);
    }

    /* Planted negative: cyclic closure inside Array<Int>.map must be refused. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Ty *i64_bi = ty_builtin(w->cx, "Int64");
        const Ty *i1_bi = ty_builtin(w->cx, "Int1");
        const Ty *int_ty = tv_swift_value_struct(w, "Int", i64_bi, NULL);
        const Ty *arr_ty = tv_swift_array_type(w, int_ty, NULL, NULL, NULL);
        Dcl *swift_mod = ONE_NEW(w->cx->arena, Dcl);
        *swift_mod = (Dcl){.kind = DCL_MODULE, .name = sv_from_cstr("Swift")};
        Dcl *nvr_d = ONE_NEW(w->cx->arena, Dcl);
        *nvr_d = (Dcl){.kind = DCL_ENUM, .name = sv_from_cstr("Never"), .parent = swift_mod};
        const Ty *nvr_ty = ty_nominal(w->cx, nvr_d, NULL, 0);

        IrB bcl = begin(w, "map_cyclic_cl", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(int_ty, IR_INDIRECT_OUT), slot(nvr_ty, IR_INDIRECT_OUT),
                       slot(int_ty, IR_INDIRECT_IN_GUARANTEED)},
        }), NULL);
        IrValue *cl_out = bcl.block->params.items[0];
        IrValue *cl_in = bcl.block->params.items[2];
        IrBlock *bb_lp = irb_block(&bcl);
        IrBlock *bb_ret = irb_block(&bcl);
        irb_br(&bcl, bb_lp, NULL, 0);
        irb_at(&bcl, bb_lp);
        IrValue *z = irb_int(&bcl, i1_bi, 0);
        irb_cond_br(&bcl, z, bb_lp, bb_ret);
        irb_at(&bcl, bb_ret);
        IrValue *in_v = irb_load(&bcl, cl_in, IR_F_TRIVIAL);
        irb_store(&bcl, in_v, cl_out, IR_F_TRIVIAL);
        irb_return_all(&bcl, NULL, 0);
        bcl.f->stage = IR_CANONICAL; ir_preds(bcl.f);

        uint32_t dcnt[3] = {1, 1, 1};
        GenParam gp[3] = {0};
        const GenSig *mgs = ty_sig(w->cx, dcnt, 3, gp, NULL, 0);
        const Ty *cl_ty = ty_lfunc(w->cx, make_sig(w, &(SigText){
            .rep = IR_REP_THIN, .noescape = true,
            .params = {slot(int_ty, IR_INDIRECT_OUT), slot(nvr_ty, IR_INDIRECT_OUT),
                       slot(int_ty, IR_INDIRECT_IN_GUARANTEED)},
        }));
        IrFunc *map_fn = declare(w, "$sSlsE3mapySayqd__Gqd__7ElementQzqd_0_YKXEqd_0_YKs5ErrorRd_0_r0_lF",
                                 ir_sig(w->cx, &(IrSig){
                                     .rep = IR_REP_METHOD, .generics = mgs,
                                     .error = &(IrSlotTy){.ty = nvr_ty, .conv = IR_INDIRECT_OUT},
                                     .params = (IrSlotTy[]){slot(cl_ty, IR_IN_GUARANTEED),
                                                            slot(arr_ty, IR_INDIRECT_IN_GUARANTEED)},
                                     .param_count = 2,
                                     .results = (IrSlotTy[]){slot(arr_ty, IR_OUT_OWNED)},
                                     .result_count = 1,
                                 }), NULL);
        IrB bc = begin(w, "planted_map_cyclic", make_sig(w, &(SigText){
            .rep = IR_REP_THIN, .params = {slot(arr_ty, IR_INDIRECT_IN_GUARANTEED)},
            .results = {slot(arr_ty, IR_OUT_OWNED)},
        }), NULL);
        IrValue *arr_addr = bc.block->params.items[0];
        IrValue *err_slot = irb_alloc_stack(&bc, nvr_ty, NULL);
        IrValue *cf_ref = irb_func_ref(&bc, bcl.f);
        IrValue *th = irb_inst(&bc, IR_THIN_TO_THICK_OP, &cf_ref, 1,
                               &(IrAttrs){.sig = cl_ty->as.lfunc}, NULL, 0)->results[0];
        const Ty *mtys[3] = {arr_ty, int_ty, nvr_ty};
        const Substs *msubs = ty_substs(w->cx, mgs, mtys, NULL);
        IrValue *mres = irb_inst(&bc, IR_APPLY_OP,
                                 (IrValue *[]){irb_func_ref(&bc, map_fn), err_slot, th, arr_addr}, 4,
                                 &(IrAttrs){.flags = IR_F_NOTHROW, .subs = msubs}, NULL, 0)->results[0];
        irb_dealloc_stack(&bc, err_slot);
        irb_return(&bc, mres);
        bc.f->stage = IR_CANONICAL; ir_preds(bc.f);

        bool ch = false;
        bool refused = run_spec_opt(w, bc.f, ONE_LEVEL_SPEED, &a, &ch) && !ch &&
                       count_op_in(bc.f, IR_APPLY_OP) == 1;
        ok &= check_spec_case(refused, "planted_map_cyclic_closure", stats, true);
        arena_free(&a);
        world_free(w);
    }

    return ok;
}
