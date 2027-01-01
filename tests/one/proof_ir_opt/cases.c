/*
 * cases.c: hand-crafted IR optimization cases, 14 planted-bug negative tests,
 *          and randomized valid IR generators exercising one/ir_opt.c end to end.
 */
#include "tv.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* ---- Common external helper declarations ---- */

static IrFunc *fn_obs_i(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)}
    }), NULL);
}

static IrFunc *fn_obs_o(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Obj, IR_IN_GUARANTEED)}
    }), NULL);
}

static IrFunc *fn_make_o(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .results = {slot(w->Obj, IR_OUT_OWNED)}
    }), NULL);
}

static IrFunc *fn_ret_i(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
}

static IrFunc *fn_throw_i(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        .error = slot(w->Error, IR_OUT_OWNED)
    }), NULL);
}

static IrValue *bi_bin(IrB *b, const char *name, const Ty *res, IrValue *a, IrValue *c) {
    return irb_builtin(b, name, NULL, res, (IrValue *[]){a, c}, 2);
}

static IrValue *bi_un(IrB *b, const char *name, const Ty *res, IrValue *a) {
    return irb_builtin(b, name, NULL, res, (IrValue *[]){a}, 1);
}

/* ---- Hand-crafted IR builders ---- */

typedef struct HandCase {
    const char *name;
    bool expect_change;
    const IrSig *(*sig)(World *w);
    void (*build)(World *w, IrB *b);
} HandCase;

static const IrSig *sig_i_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
}
static const IrSig *sig_ii_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
}
static const IrSig *sig_i1i_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
}
static const IrSig *sig_o_o(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Obj, IR_IN_OWNED)},
        .results = {slot(w->Obj, IR_OUT_OWNED)}
    });
}
static const IrSig *sig_og_v(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Obj, IR_IN_GUARANTEED)}
    });
}
static const IrSig *sig_r_r(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Root, IR_IN_OWNED)},
        .results = {slot(w->Root, IR_OUT_OWNED)}
    });
}
static const IrSig *sig_v(World *w) {
    return make_sig(w, &(SigText){.rep = IR_REP_THIN});
}
static const IrSig *sig_i_err(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        .error = slot(w->Error, IR_OUT_OWNED)
    });
}
static const IrSig *sig_addr_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
}
static const IrSig *sig_pair_v(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Pair, IR_INDIRECT_INOUT)}
    });
}

static void hc_fwd_copy_trivial(World *w, IrB *b) {
    (void)w;
    IrValue *c = OP(b, IR_COPY_VALUE_OP, AT(0), param(b, 0));
    irb_return(b, c);
}

static void hc_fwd_borrow_trivial(World *w, IrB *b) {
    (void)w;
    IrValue *br = OP(b, IR_BEGIN_BORROW_OP, AT(0), param(b, 0));
    OP(b, IR_END_BORROW_OP, AT(0), br);
    irb_return(b, br);
}

static void hc_fwd_unchecked_ownership(World *w, IrB *b) {
    (void)w;
    IrValue *u = OP(b, IR_UNCHECKED_OWNERSHIP_OP, AT(.number = IR_NONE), param(b, 0));
    irb_return(b, u);
}

static void hc_fwd_unchecked_bitcast(World *w, IrB *b) {
    IrValue *c = irb_cast(b, IR_UNCHECKED_BITCAST_OP, param(b, 0), w->Int64);
    irb_return(b, c);
}

static void hc_fwd_move_owned(World *w, IrB *b) {
    IrValue *mv = OP(b, IR_MOVE_VALUE_OP, AT(0), param(b, 0));
    CALL(b, fn_obs_o(w, "obs_o"), mv);
    irb_return(b, mv);
}

static void hc_fwd_move_trivial(World *w, IrB *b) {
    (void)w;
    IrValue *mv = OP(b, IR_MOVE_VALUE_OP, AT(0), param(b, 0));
    irb_return(b, mv);
}

static void hc_fwd_upcast_owned(World *w, IrB *b) {
    IrValue *u = irb_cast(b, IR_UPCAST_OP, param(b, 0), w->Root);
    irb_return(b, u);
}

static void hc_fwd_unchecked_ref_cast(World *w, IrB *b) {
    IrValue *u = irb_cast(b, IR_UNCHECKED_REF_CAST_OP, param(b, 0), w->Obj);
    CALL(b, fn_obs_o(w, "obs_o"), u);
    irb_return(b, NULL);
}

static void hc_fwd_value_cast(World *w, IrB *b) {
    IrValue *u = irb_cast(b, IR_VALUE_CAST_OP, param(b, 0), w->Obj);
    irb_return(b, u);
}

static void hc_fwd_addr_cast_no_lb(World *w, IrB *b) {
    IrValue *a = irb_cast(b, IR_UNCHECKED_ADDR_CAST_OP, param(b, 0), w->Int64);
    IrValue *v = irb_load(b, a, IR_F_TRIVIAL);
    irb_return(b, v);
}

static void hc_fwd_addr_cast_with_lb(World *w, IrB *b) {
    IrValue *slot_o = irb_alloc_stack(b, w->Obj, NULL);
    irb_store(b, CALL0(b, fn_make_o(w, "make_o")), slot_o, IR_F_INIT);
    IrValue *lb = irb_load_borrow(b, slot_o);
    CALL(b, fn_obs_o(w, "obs_o"), lb);
    irb_end_borrow(b, lb);
    irb_destroy_addr(b, slot_o);
    irb_dealloc_stack(b, slot_o);
    IrValue *ac = irb_cast(b, IR_UNCHECKED_ADDR_CAST_OP, param(b, 0), w->Int64);
    irb_return(b, irb_load(b, ac, IR_F_TRIVIAL));
}

static void hc_fwd_bi_bitcast(World *w, IrB *b) {
    IrValue *c = bi_un(b, "bitcast_Int64_Int64", w->Int64, param(b, 0));
    irb_return(b, c);
}

static void hc_fwd_bi_assume_nonneg(World *w, IrB *b) {
    IrValue *c = bi_un(b, "assumeNonNegative_Int64", w->Int64, param(b, 0));
    irb_return(b, c);
}

static void hc_fwd_bi_assume_align(World *w, IrB *b) {
    IrValue *al = irb_int(b, w->Int64, 8);
    IrValue *c = bi_bin(b, "assumeAlignment", w->Int64, param(b, 0), al);
    irb_return(b, c);
}

static void hc_fwd_bi_expect(World *w, IrB *b) {
    IrValue *ex = irb_int(b, w->Int64, 1);
    IrValue *c = bi_bin(b, "int_expect_Int64", w->Int64, param(b, 0), ex);
    irb_return(b, c);
}

static void hc_fwd_bi_ext_same(World *w, IrB *b) {
    IrValue *s = bi_un(b, "sext_Int64_Int64", w->Int64, param(b, 0));
    IrValue *z = bi_un(b, "zext_Int64_Int64", w->Int64, s);
    IrValue *t = bi_un(b, "trunc_Int64_Int64", w->Int64, z);
    irb_return(b, t);
}

static void hc_fwd_chain(World *w, IrB *b) {
    IrValue *v1 = OP(b, IR_COPY_VALUE_OP, AT(0), param(b, 0));
    IrValue *v2 = irb_cast(b, IR_UNCHECKED_BITCAST_OP, v1, w->Int64);
    IrValue *v3 = bi_un(b, "assumeNonNegative_Int64", w->Int64, v2);
    IrValue *v4 = OP(b, IR_MOVE_VALUE_OP, AT(0), v3);
    irb_return(b, v4);
}

static void hc_cse_int_lit(World *w, IrB *b) {
    IrValue *a = irb_int(b, w->Int64, 42);
    IrValue *c = irb_int(b, w->Int64, 42);
    IrValue *d = irb_int(b, w->Int64, 7);
    IrValue *s = bi_bin(b, "add_Int64", w->Int64, a, c);
    irb_return(b, bi_bin(b, "add_Int64", w->Int64, s, d));
}

static void hc_cse_float_lit(World *w, IrB *b) {
    IrValue *a = irb_float(b, w->Int64, UINT64_C(0x3ff0000000000000));
    IrValue *c = irb_float(b, w->Int64, UINT64_C(0x3ff0000000000000));
    IrValue *d = irb_float(b, w->Int64, UINT64_C(0x4000000000000000));
    CALL(b, fn_obs_i(w, "obs_i"), a);
    CALL(b, fn_obs_i(w, "obs_i"), c);
    irb_return(b, d);
}

static void hc_cse_string_lit(World *w, IrB *b) {
    IrValue *a = irb_string(b, sv_from_cstr("hello"), IR_STR_UTF8);
    IrValue *c = irb_string(b, sv_from_cstr("hello"), IR_STR_UTF8);
    IrValue *d = irb_string(b, sv_from_cstr("hello"), IR_STR_C);
    IrValue *x = bi_un(b, "ptrtoint_Word", w->Int64, a);
    IrValue *y = bi_un(b, "ptrtoint_Word", w->Int64, c);
    IrValue *z = bi_un(b, "ptrtoint_Word", w->Int64, d);
    irb_return(b, bi_bin(b, "xor_Int64", w->Int64, bi_bin(b, "add_Int64", w->Int64, x, y), z));
}

static void hc_cse_func_ref(World *w, IrB *b) {
    IrFunc *obs = fn_obs_i(w, "obs_i");
    IrValue *f1 = irb_func_ref(b, obs);
    IrValue *f2 = irb_func_ref(b, obs);
    op(b, IR_APPLY_OP, (IrAttrs){0}, 2, (IrValue *[]){f1, irb_int(b, w->Int64, 1)});
    op(b, IR_APPLY_OP, (IrAttrs){0}, 2, (IrValue *[]){f2, irb_int(b, w->Int64, 2)});
    irb_return(b, NULL);
}

static void hc_cse_metatype(World *w, IrB *b) {
    const Ty *mt = ty_metatype_as(w->cx, ty_metatype(w->cx, w->Int64), TY_META_THICK);
    IrValue *m1 = irb_metatype(b, mt);
    IrValue *m2 = irb_metatype(b, mt);
    IrValue *eq = bi_bin(b, "is_same_metatype", w->Int1, m1, m2);
    IrValue *ext = bi_un(b, "zext_Int1_Int64", w->Int64, eq);
    irb_return(b, ext);
}

static void hc_cse_struct_elem_across_store(World *w, IrB *b) {
    IrValue *fx1 = irb_field(b, param(b, 0), w->pair_x);
    IrValue *o1 = CALL0(b, fn_make_o(w, "make_o"));
    irb_store(b, o1, fx1, IR_F_ASSIGN);
    IrValue *fx2 = irb_field(b, param(b, 0), w->pair_x);
    IrValue *o2 = CALL0(b, fn_make_o(w, "make_o"));
    irb_store(b, o2, fx2, IR_F_ASSIGN);
    irb_return(b, NULL);
}

static void hc_cse_tuple_elem_across_store(World *w, IrB *b) {
    IrValue *slot_t = irb_alloc_stack(b, w->Tuple, NULL);
    IrValue *e0a = irb_elem(b, slot_t, 0);
    IrValue *e1 = irb_elem(b, slot_t, 1);
    irb_store(b, CALL0(b, fn_make_o(w, "make_o")), e0a, IR_F_INIT);
    irb_store(b, CALL0(b, fn_make_o(w, "make_o")), e1, IR_F_INIT);
    IrValue *e0b = irb_elem(b, slot_t, 0);
    irb_store(b, CALL0(b, fn_make_o(w, "make_o")), e0b, IR_F_ASSIGN);
    irb_destroy_addr(b, slot_t);
    irb_dealloc_stack(b, slot_t);
    irb_return(b, NULL);
}

static void hc_cse_ref_elem_no_lb(World *w, IrB *b) {
    IrValue *p1 = irb_field(b, param(b, 0), w->root_fields[2]);
    irb_store(b, irb_int(b, w->Int64, 11), p1, IR_F_TRIVIAL);
    IrValue *p2 = irb_field(b, param(b, 0), w->root_fields[2]);
    irb_store(b, irb_int(b, w->Int64, 22), p2, IR_F_TRIVIAL);
    irb_return(b, param(b, 0));
}

static void hc_cse_ref_elem_with_lb(World *w, IrB *b) {
    IrValue *p1 = irb_field(b, param(b, 0), w->root_fields[2]);
    irb_store(b, irb_int(b, w->Int64, 11), p1, IR_F_TRIVIAL);
    IrValue *slot_o = irb_alloc_stack(b, w->Obj, NULL);
    irb_store(b, CALL0(b, fn_make_o(w, "make_o")), slot_o, IR_F_INIT);
    IrValue *lb = irb_load_borrow(b, slot_o);
    CALL(b, fn_obs_o(w, "obs_o"), lb);
    irb_end_borrow(b, lb);
    irb_destroy_addr(b, slot_o);
    irb_dealloc_stack(b, slot_o);
    IrValue *p2 = irb_field(b, param(b, 0), w->root_fields[2]);
    irb_store(b, irb_int(b, w->Int64, 22), p2, IR_F_TRIVIAL);
    irb_return(b, param(b, 0));
}

static void hc_cse_intra_block_only(World *w, IrB *b) {
    IrBlock *yes = irb_block(b), *no = irb_block(b);
    irb_cond_br(b, param(b, 0), yes, no);
    irb_at(b, yes);
    IrValue *a = irb_int(b, w->Int64, 99);
    irb_return(b, bi_bin(b, "add_Int64", w->Int64, a, param(b, 1)));
    irb_at(b, no);
    IrValue *c = irb_int(b, w->Int64, 99);
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, c, param(b, 1)));
}

static void hc_dce_pure_chain(World *w, IrB *b) {
    IrValue *k1 = irb_int(b, w->Int64, 12);
    IrValue *k2 = irb_int(b, w->Int64, 34);
    IrValue *t1 = bi_bin(b, "add_Int64", w->Int64, param(b, 0), k1);
    IrValue *t2 = bi_bin(b, "mul_Int64", w->Int64, t1, k2);
    IrValue *t3 = bi_bin(b, "xor_Int64", w->Int64, t2, param(b, 0));
    (void)bi_bin(b, "cmp_slt_Int64", w->Int1, t3, k1);
    irb_return(b, param(b, 0));
}

static void hc_dce_preserves_sdiv(World *w, IrB *b) {
    (void)bi_bin(b, "sdiv_Int64", w->Int64, param(b, 0), param(b, 1));
    irb_return(b, param(b, 0));
}

static void hc_dce_preserves_cond_fail(World *w, IrB *b) {
    IrValue *zero = irb_int(b, w->Int64, 0);
    IrValue *neg = bi_bin(b, "cmp_slt_Int64", w->Int1, param(b, 0), zero);
    irb_cond_fail(b, neg, "negative");
    irb_return(b, param(b, 0));
}

static void hc_dce_preserves_call(World *w, IrB *b) {
    (void)CALL(b, fn_ret_i(w, "side_eff"), param(b, 0));
    irb_return(b, param(b, 0));
}

static void hc_dce_preserves_debug_pinned(World *w, IrB *b) {
    IrValue *dead = bi_bin(b, "add_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 5));
    IrScope *sc = ONE_NEW(w->cx->arena, IrScope);
    *sc = (IrScope){.var = w->a_let, .value = dead, .id = b->f->scopes.count};
    *ONE_PUSH(w->cx->arena, &b->f->scopes) = sc;
    irb_return(b, param(b, 0));
}

static void hc_cfg_diamond(World *w, IrB *b) {
    IrBlock *yes = irb_block(b), *no = irb_block(b), *merge = irb_block(b);
    IrValue *res = irb_param(b, merge, w->Int64, false, IR_NONE);
    IrValue *k1 = irb_int(b, w->Int64, 10);
    IrValue *k2 = irb_int(b, w->Int64, 10);
    (void)bi_bin(b, "mul_Int64", w->Int64, param(b, 1), k1); /* dead */
    irb_cond_br(b, param(b, 0), yes, no);
    irb_at(b, yes);
    IrValue *yv = bi_bin(b, "add_Int64", w->Int64, irb_copy(b, param(b, 1)), k2);
    CALL(b, fn_obs_i(w, "obs_i"), yv);
    irb_br(b, merge, (IrValue *[]){yv}, 1);
    irb_at(b, no);
    IrValue *nv = bi_bin(b, "sub_Int64", w->Int64, irb_copy(b, param(b, 1)), k1);
    irb_br(b, merge, (IrValue *[]){nv}, 1);
    irb_at(b, merge);
    irb_return(b, bi_un(b, "assumeNonNegative_Int64", w->Int64, res));
}

static void hc_cfg_bounded_loop(World *w, IrB *b) {
    IrBlock *head = irb_block(b), *body = irb_block(b), *done = irb_block(b);
    IrValue *i_p = irb_param(b, head, w->Int64, false, IR_NONE);
    IrValue *acc_p = irb_param(b, head, w->Int64, false, IR_NONE);
    IrValue *zero = irb_int(b, w->Int64, 0);
    IrValue *three = irb_int(b, w->Int64, 3);
    IrValue *n = bi_bin(b, "and_Int64", w->Int64, param(b, 0), three);
    irb_br(b, head, (IrValue *[]){n, zero}, 2);
    irb_at(b, head);
    IrValue *z = irb_int(b, w->Int64, 0);
    IrValue *cond = bi_bin(b, "cmp_sgt_Int64", w->Int1, i_p, z);
    irb_cond_br(b, cond, body, done);
    irb_at(b, body);
    IrValue *one_a = irb_int(b, w->Int64, 1);
    IrValue *one_b = irb_int(b, w->Int64, 1);
    (void)bi_bin(b, "xor_Int64", w->Int64, i_p, acc_p); /* dead */
    IrValue *ni = bi_bin(b, "sub_Int64", w->Int64, irb_copy(b, i_p), one_a);
    IrValue *na = bi_bin(b, "add_Int64", w->Int64, acc_p, bi_bin(b, "add_Int64", w->Int64, i_p, one_b));
    irb_br(b, head, (IrValue *[]){ni, na}, 2);
    irb_at(b, done);
    irb_return(b, bi_un(b, "bitcast_Int64_Int64", w->Int64, acc_p));
}

static void hc_cfg_try_apply_throw(World *w, IrB *b) {
    IrValue *o = CALL0(b, fn_make_o(w, "make_o"));
    IrValue *mv = OP(b, IR_MOVE_VALUE_OP, AT(0), o);
    Tried tr = try_call(b, fn_throw_i(w, "may_fail"), 1, (IrValue *[]){param(b, 0)});
    /* normal */
    CALL(b, fn_obs_o(w, "obs_o"), mv);
    irb_destroy(b, mv);
    (void)bi_bin(b, "add_Int64", w->Int64, tr.result, irb_int(b, w->Int64, 1)); /* dead */
    irb_return(b, irb_copy(b, tr.result));
    /* error */
    irb_at(b, tr.error);
    irb_destroy(b, mv);
    irb_throw(b, tr.thrown);
}

static void hc_cfg_switch_enum(World *w, IrB *b) {
    IrValue *slot_o = CALL0(b, fn_make_o(w, "make_o"));
    IrValue *e = irb_enum(b, w->Choice, w->case_one, slot_o);
    IrBlock *b_one = irb_block(b), *b_num = irb_block(b), *b_none = irb_block(b);
    IrValue *p_o = irb_param(b, b_one, w->Obj, false, IR_OWNED);
    IrValue *p_n = irb_param(b, b_num, w->Int64, false, IR_NONE);
    IrCase cases[3] = {{.decl = w->case_one}, {.decl = w->case_num}, {.decl = w->case_none}};
    irb_switch_enum(b, e, cases, (IrBlock *[]){b_one, b_num, b_none}, 3);
    irb_at(b, b_one);
    IrValue *mv = OP(b, IR_MOVE_VALUE_OP, AT(0), p_o);
    CALL(b, fn_obs_o(w, "obs_o"), mv);
    irb_destroy(b, mv);
    irb_return(b, irb_int(b, w->Int64, 1));
    irb_at(b, b_num);
    irb_return(b, irb_copy(b, p_n));
    irb_at(b, b_none);
    irb_return(b, irb_int(b, w->Int64, 0));
}

static void hc_mem_box_pair(World *w, IrB *b) {
    (void)w;
    IrValue *box = irb_alloc_box(b, w->Pair, NULL);
    IrValue *p1 = irb_project_box(b, box, w->Pair);
    IrValue *p2 = irb_project_box(b, box, w->Pair);
    irb_store(b, CALL0(b, fn_make_o(w, "make_o")), irb_field(b, p1, w->pair_x), IR_F_INIT);
    irb_store(b, CALL0(b, fn_make_o(w, "make_o")), irb_field(b, p2, w->pair_y), IR_F_INIT);
    IrValue *fx = irb_field(b, p1, w->pair_x);
    CALL(b, fn_obs_o(w, "obs_o"), irb_load_borrow(b, fx));
    irb_end_borrow(b, b->block->last->operands[1]);
    irb_destroy_addr(b, p1);
    OP(b, IR_DEALLOC_BOX_OP, AT(.ty = w->Pair), box);
    irb_return(b, NULL);
}

static void hc_own_multi_release(World *w, IrB *b) {
    (void)w;
    IrValue *a = CALL0(b, fn_make_o(w, "make_o"));
    IrValue *c = CALL0(b, fn_make_o(w, "make_o"));
    IrValue *a2 = OP(b, IR_MOVE_VALUE_OP, AT(0), a);
    IrValue *a_copy = irb_copy(b, a2);
    IrValue *c_br = irb_borrow(b, c);
    CALL(b, fn_obs_o(w, "obs_o"), c_br);
    irb_end_borrow(b, c_br);
    irb_destroy(b, a_copy);
    irb_destroy(b, c);
    irb_destroy(b, a2);
    irb_return(b, NULL);
}

static void hc_ovf_cond_fail(World *w, IrB *b) {
    IrValue *rep = irb_int(b, w->Int1, 0);
    IrValue *tup = irb_builtin(b, "sadd_with_overflow_Int64", NULL,
                               ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int1}}, 2),
                               (IrValue *[]){param(b, 0), param(b, 1), rep}, 3);
    IrValue *sum = irb_elem(b, tup, 0);
    IrValue *ovf = irb_elem(b, tup, 1);
    irb_cond_fail(b, ovf, "overflow");
    (void)bi_bin(b, "add_Int64", w->Int64, sum, irb_int(b, w->Int64, 0)); /* dead */
    irb_return(b, bi_un(b, "bitcast_Int64_Int64", w->Int64, sum));
}

static const HandCase hand_cases[] = {
    {"fwd_copy_trivial",           true,  sig_i_i,    hc_fwd_copy_trivial},
    {"fwd_borrow_trivial",         true,  sig_i_i,    hc_fwd_borrow_trivial},
    {"fwd_unchecked_ownership",    true,  sig_i_i,    hc_fwd_unchecked_ownership},
    {"fwd_unchecked_bitcast",      true,  sig_i_i,    hc_fwd_unchecked_bitcast},
    {"fwd_move_owned",             true,  sig_o_o,    hc_fwd_move_owned},
    {"fwd_move_trivial",           true,  sig_i_i,    hc_fwd_move_trivial},
    {"fwd_upcast_owned",           true,  sig_r_r,    hc_fwd_upcast_owned},
    {"fwd_unchecked_ref_cast",     true,  sig_og_v,   hc_fwd_unchecked_ref_cast},
    {"fwd_value_cast",             true,  sig_o_o,    hc_fwd_value_cast},
    {"fwd_addr_cast_no_lb",        true,  sig_addr_i, hc_fwd_addr_cast_no_lb},
    {"fwd_addr_cast_with_lb",      false, sig_addr_i, hc_fwd_addr_cast_with_lb},
    {"fwd_bi_bitcast",             true,  sig_i_i,    hc_fwd_bi_bitcast},
    {"fwd_bi_assume_nonneg",       true,  sig_i_i,    hc_fwd_bi_assume_nonneg},
    {"fwd_bi_assume_align",        true,  sig_i_i,    hc_fwd_bi_assume_align},
    {"fwd_bi_expect",              true,  sig_i_i,    hc_fwd_bi_expect},
    {"fwd_bi_ext_same",            true,  sig_i_i,    hc_fwd_bi_ext_same},
    {"fwd_chain",                  true,  sig_i_i,    hc_fwd_chain},
    {"cse_int_lit",                true,  sig_i_i,    hc_cse_int_lit},
    {"cse_float_lit",              true,  sig_i_i,    hc_cse_float_lit},
    {"cse_string_lit",             true,  sig_i_i,    hc_cse_string_lit},
    {"cse_func_ref",               true,  sig_v,      hc_cse_func_ref},
    {"cse_metatype",               true,  sig_i_i,    hc_cse_metatype},
    {"cse_struct_elem_x_store",    true,  sig_pair_v, hc_cse_struct_elem_across_store},
    {"cse_tuple_elem_x_store",     true,  sig_v,      hc_cse_tuple_elem_across_store},
    {"cse_ref_elem_no_lb",         true,  sig_r_r,    hc_cse_ref_elem_no_lb},
    {"cse_ref_elem_with_lb",       false, sig_r_r,    hc_cse_ref_elem_with_lb},
    {"cse_intra_block_only",       false, sig_i1i_i,  hc_cse_intra_block_only},
    {"dce_pure_chain",             true,  sig_i_i,    hc_dce_pure_chain},
    {"dce_preserves_sdiv",         false, sig_ii_i,   hc_dce_preserves_sdiv},
    {"dce_preserves_cond_fail",    false, sig_i_i,    hc_dce_preserves_cond_fail},
    {"dce_preserves_call",         false, sig_i_i,    hc_dce_preserves_call},
    {"dce_preserves_debug_pinned", false, sig_i_i,    hc_dce_preserves_debug_pinned},
    {"cfg_diamond",                true,  sig_i1i_i,  hc_cfg_diamond},
    {"cfg_bounded_loop",           true,  sig_i_i,    hc_cfg_bounded_loop},
    {"cfg_try_apply_throw",        true,  sig_i_err,  hc_cfg_try_apply_throw},
    {"cfg_switch_enum",            true,  sig_i_i,    hc_cfg_switch_enum},
    {"mem_box_pair",               false, sig_v,      hc_mem_box_pair},
    {"own_multi_release",          true,  sig_v,      hc_own_multi_release},
    {"ovf_cond_fail",              true,  sig_ii_i,   hc_ovf_cond_fail},
};

bool tv_run_handcrafted(TvSuiteStats *stats) {
    memset(stats, 0, sizeof *stats);
    const uint32_t n = (uint32_t)(sizeof hand_cases / sizeof *hand_cases);
    for (uint32_t i = 0; i < n; i++) {
        const HandCase *hc = &hand_cases[i];
        stats->total++;
        World *w = world_new();
        const IrSig *sig = hc->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        hc->build(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        hc->build(w, &b1);
        b1.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, b0.f)) {
            fprintf(stderr, "FAIL handcrafted %s: before failed ir_verify_func\n", hc->name);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t before_n = tv_count_insts(b0.f);
        if (!ir_opt_func(w->m, b1.f) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL handcrafted %s: after failed ir_opt_func/ir_verify_func\n", hc->name);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t after_n = tv_count_insts(b1.f);
        stats->insts_before += before_n;
        stats->insts_after += after_n;
        if (after_n < before_n) stats->transformed++;

        TvResult r = tv_validate(w, b0.f, b1.f, 32, 16, UINT64_C(0x12345678) + i);
        stats->sym_proofs += r.sym_proofs;
        stats->bv_checks += r.bv_checks;
        stats->exec_runs += 16;

        if (!r.ok) {
            fprintf(stderr, "FAIL handcrafted %s: %s\n", hc->name, r.why);
            stats->failed++;
            world_free(w);
            continue;
        }
        if (hc->expect_change && after_n >= before_n) {
            fprintf(stderr, "FAIL handcrafted %s: expected ir_opt_func to simplify (%u -> %u)\n",
                    hc->name, before_n, after_n);
            stats->failed++;
            world_free(w);
            continue;
        }
        fflush(stderr);

        /* Idempotence check: opt(opt(f)) == before and no further shrinkage */
        if (!ir_opt_func(w->m, b1.f) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL handcrafted %s: second ir_opt_func failed verify\n", hc->name);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t after2_n = tv_count_insts(b1.f);
        TvResult r2 = tv_validate(w, b0.f, b1.f, 16, 8, UINT64_C(0x87654321) + i);
        if (!r2.ok || after2_n != after_n) {
            fprintf(stderr, "FAIL handcrafted %s: not idempotent (%u -> %u, %s)\n",
                    hc->name, after_n, after2_n, r2.why);
            stats->failed++;
            world_free(w);
            continue;
        }
        stats->idempotent_ok++;
        stats->passed++;
        world_free(w);
    }
    return stats->failed == 0;
}

/* ---- 14 Planted-bug negative tests ---- */

typedef struct PlantedBug {
    const char *name;
    const IrSig *(*sig)(World *w);
    void (*build_before)(World *w, IrB *b);
    void (*build_after)(World *w, IrB *b);
} PlantedBug;

static IrInst *find_op(IrFunc *f, IrOp op_kind, uint32_t nth) {
    uint32_t seen = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (IrInst *i = f->blocks.items[bi]->first; i; i = i->next) {
            if (i->op == op_kind && seen++ == nth) return i;
        }
    }
    return NULL;
}

static void pb_dropped_call_b(World *w, IrB *b) {
    CALL(b, fn_obs_i(w, "obs_i"), param(b, 0));
    irb_return(b, param(b, 0));
}
static void pb_dropped_call_a(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 0));
}

static void pb_reordered_call_b(World *w, IrB *b) {
    CALL(b, fn_obs_i(w, "obs_i"), irb_int(b, w->Int64, 1));
    CALL(b, fn_obs_i(w, "obs_i"), irb_int(b, w->Int64, 2));
    irb_return(b, NULL);
}
static void pb_reordered_call_a(World *w, IrB *b) {
    CALL(b, fn_obs_i(w, "obs_i"), irb_int(b, w->Int64, 2));
    CALL(b, fn_obs_i(w, "obs_i"), irb_int(b, w->Int64, 1));
    irb_return(b, NULL);
}

static void pb_wrong_call_arg_b(World *w, IrB *b) {
    CALL(b, fn_obs_i(w, "obs_i"), bi_bin(b, "add_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 1)));
    irb_return(b, NULL);
}
static void pb_wrong_call_arg_a(World *w, IrB *b) {
    CALL(b, fn_obs_i(w, "obs_i"), bi_bin(b, "add_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 2)));
    irb_return(b, NULL);
}

static void pb_reordered_write_b(World *w, IrB *b) {
    IrValue *s1 = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *s2 = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, irb_int(b, w->Int64, 10), s1, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 20), s2, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s2);
    irb_dealloc_stack(b, s1);
    irb_return(b, NULL);
}
static void pb_reordered_write_a(World *w, IrB *b) {
    IrValue *s1 = irb_alloc_stack(b, w->Int64, NULL);
    IrValue *s2 = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, irb_int(b, w->Int64, 20), s2, IR_F_TRIVIAL);
    irb_store(b, irb_int(b, w->Int64, 10), s1, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s2);
    irb_dealloc_stack(b, s1);
    irb_return(b, NULL);
}

static void pb_dropped_trap_b(World *w, IrB *b) {
    IrValue *neg = bi_bin(b, "cmp_slt_Int64", w->Int1, param(b, 0), irb_int(b, w->Int64, 0));
    irb_cond_fail(b, neg, "must_be_nonneg");
    irb_return(b, param(b, 0));
}
static void pb_dropped_trap_a(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 0));
}

static void pb_wrong_const_fold_b(World *w, IrB *b) {
    IrValue *sum = bi_bin(b, "add_Int64", w->Int64, irb_int(b, w->Int64, 2), irb_int(b, w->Int64, 3));
    irb_return(b, sum);
}
static void pb_wrong_const_fold_a(World *w, IrB *b) {
    irb_return(b, irb_int(b, w->Int64, 6));
}

static void pb_wrong_alg_identity_b(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 0)));
}
static void pb_wrong_alg_identity_a(World *w, IrB *b) {
    irb_return(b, irb_int(b, w->Int64, 0));
}

static void pb_unsound_copy_fwd_b(World *w, IrB *b) {
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, irb_int(b, w->Int64, 1), s, IR_F_TRIVIAL);
    IrValue *v1 = irb_load(b, s, IR_F_TRIVIAL);
    CALL(b, fn_obs_i(w, "obs_i"), v1);
    irb_store(b, irb_int(b, w->Int64, 2), s, IR_F_TRIVIAL);
    IrValue *v2 = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, v2);
}
static void pb_unsound_copy_fwd_a(World *w, IrB *b) {
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, irb_int(b, w->Int64, 1), s, IR_F_TRIVIAL);
    IrValue *v1 = irb_load(b, s, IR_F_TRIVIAL);
    CALL(b, fn_obs_i(w, "obs_i"), v1);
    irb_store(b, irb_int(b, w->Int64, 2), s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, v1); /* unsound: forwarded v1 across store of 2! */
}

static void pb_dropped_destroy_b(World *w, IrB *b) {
    IrValue *o = CALL0(b, fn_make_o(w, "make_o"));
    CALL(b, fn_obs_o(w, "obs_o"), o);
    irb_destroy(b, o);
    irb_return(b, NULL);
}
static void pb_dropped_destroy_a(World *w, IrB *b) {
    IrValue *o = CALL0(b, fn_make_o(w, "make_o"));
    CALL(b, fn_obs_o(w, "obs_o"), o);
    irb_return(b, NULL); /* leak! */
}

static void pb_double_destroy_b(World *w, IrB *b) {
    IrValue *o = CALL0(b, fn_make_o(w, "make_o"));
    CALL(b, fn_obs_o(w, "obs_o"), o);
    irb_destroy(b, o);
    irb_return(b, NULL);
}
static void pb_double_destroy_a(World *w, IrB *b) {
    IrValue *o = CALL0(b, fn_make_o(w, "make_o"));
    CALL(b, fn_obs_o(w, "obs_o"), o);
    irb_destroy(b, o);
    irb_return(b, NULL);
    IrInst *d = find_op(b->f, IR_DESTROY_VALUE_OP, 0);
    if (d && d->next) edit_again(d, d->next); /* double destroy! */
}

static void pb_wrong_return_b(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "add_Int64", w->Int64, param(b, 0), param(b, 1)));
}
static void pb_wrong_return_a(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, param(b, 0), param(b, 1)));
}

static void pb_dropped_throw_b(World *w, IrB *b) {
    Tried tr = try_call(b, fn_throw_i(w, "may_fail"), 1, (IrValue *[]){param(b, 0)});
    irb_return(b, tr.result);
    irb_at(b, tr.error);
    irb_throw(b, tr.thrown);
}
static void pb_dropped_throw_a(World *w, IrB *b) {
    Tried tr = try_call(b, fn_throw_i(w, "may_fail"), 1, (IrValue *[]){param(b, 0)});
    irb_return(b, tr.result);
    irb_at(b, tr.error);
    irb_destroy(b, tr.thrown);
    irb_return(b, irb_int(b, w->Int64, 0)); /* swallowed throw! */
}

static void pb_reordered_destroy_b(World *w, IrB *b) {
    IrValue *a = CALL0(b, fn_make_o(w, "make_o"));
    IrValue *c = CALL0(b, fn_make_o(w, "make_o"));
    irb_destroy(b, a);
    irb_destroy(b, c);
    irb_return(b, NULL);
}
static void pb_reordered_destroy_a(World *w, IrB *b) {
    IrValue *a = CALL0(b, fn_make_o(w, "make_o"));
    IrValue *c = CALL0(b, fn_make_o(w, "make_o"));
    irb_destroy(b, c);
    irb_destroy(b, a);
    irb_return(b, NULL);
}

static void pb_unsound_dce_div_b(World *w, IrB *b) {
    (void)bi_bin(b, "sdiv_Int64", w->Int64, param(b, 0), param(b, 1));
    irb_return(b, param(b, 0));
}
static void pb_unsound_dce_div_a(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 0));
}

static const PlantedBug planted_bugs[] = {
    {"dropped_call",                      sig_i_i,  pb_dropped_call_b,       pb_dropped_call_a},
    {"reordered_call",                    sig_v,    pb_reordered_call_b,     pb_reordered_call_a},
    {"wrong_call_arg",                    sig_i_i,  pb_wrong_call_arg_b,     pb_wrong_call_arg_a},
    {"reordered_write",                   sig_v,    pb_reordered_write_b,    pb_reordered_write_a},
    {"dropped_trap",                      sig_i_i,  pb_dropped_trap_b,       pb_dropped_trap_a},
    {"wrong_const_fold",                  sig_i_i,  pb_wrong_const_fold_b,   pb_wrong_const_fold_a},
    {"wrong_alg_identity",                sig_i_i,  pb_wrong_alg_identity_b, pb_wrong_alg_identity_a},
    {"unsound_copy_forward_across_write", sig_i_i,  pb_unsound_copy_fwd_b,   pb_unsound_copy_fwd_a},
    {"dropped_destroy_leak",              sig_v,    pb_dropped_destroy_b,    pb_dropped_destroy_a},
    {"double_destroy",                    sig_v,    pb_double_destroy_b,     pb_double_destroy_a},
    {"wrong_return_value",                sig_ii_i, pb_wrong_return_b,       pb_wrong_return_a},
    {"dropped_error_throw",               sig_i_err,pb_dropped_throw_b,      pb_dropped_throw_a},
    {"reordered_destroy",                 sig_v,    pb_reordered_destroy_b,  pb_reordered_destroy_a},
    {"unsound_dce_div_by_zero",           sig_ii_i, pb_unsound_dce_div_b,    pb_unsound_dce_div_a},
};

bool tv_run_planted_bugs(uint32_t *rejected_out, uint32_t *total_out) {
    uint32_t total = (uint32_t)(sizeof planted_bugs / sizeof *planted_bugs);
    uint32_t rejected = 0;
    for (uint32_t i = 0; i < total; i++) {
        const PlantedBug *pb = &planted_bugs[i];
        World *w = world_new();
        const IrSig *sig = pb->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        pb->build_before(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        pb->build_after(w, &b1);
        b1.f->stage = IR_CANONICAL;

        TvResult r = tv_validate(w, b0.f, b1.f, 16, 16, UINT64_C(0xdeadbeef) + i);
        if (!r.ok) {
            rejected++;
            printf("  planted %-34s REJECTED (%s)\n", pb->name, r.why);
        } else {
            fprintf(stderr, "  planted %-34s MISSED!\n", pb->name);
        }
        world_free(w);
    }
    *rejected_out = rejected;
    *total_out = total;
    return rejected == total;
}

/* ---- Randomized valid IR program generator (arithmetic + branches + loops + mem + calls + ownership) ---- */

static uint32_t rpick(uint64_t *rng, uint32_t n) {
    return n ? (uint32_t)(tv_rng_next(rng) % n) : 0;
}

static void build_random_prog(World *w, IrB *b, uint64_t seed) {
    uint64_t rng = seed ? seed : 1;
    static const char *const bin_ops[] = {
        "add_Int64", "sub_Int64", "mul_Int64", "and_Int64", "or_Int64", "xor_Int64"
    };
    static const char *const noop_ops[] = {
        "bitcast_Int64_Int64", "assumeNonNegative_Int64", "sext_Int64_Int64", "zext_Int64_Int64"
    };

    IrValue *ints[16];
    uint32_t ni = 0;
    ints[ni++] = param(b, 0);
    ints[ni++] = param(b, 1);

    /* Stack slot for Int64 + optional Pair ownership slot */
    IrValue *s_int = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, ints[0], s_int, IR_F_TRIVIAL);

    bool use_pair = rpick(&rng, 2) == 0;
    IrValue *s_pair = NULL;
    if (use_pair) {
        s_pair = irb_alloc_stack(b, w->Pair, NULL);
        IrValue *fx = irb_field(b, s_pair, w->pair_x);
        IrValue *fy = irb_field(b, s_pair, w->pair_y);
        irb_store(b, CALL0(b, fn_make_o(w, "make_o")), fx, IR_F_INIT);
        irb_store(b, CALL0(b, fn_make_o(w, "make_o")), fy, IR_F_INIT);
    }

    /* Random straight-line mix of pure arithmetic, noop casts, CSE-able literals, dead chains, calls, stores */
    uint32_t nsteps = 4 + rpick(&rng, 6);
    for (uint32_t s = 0; s < nsteps && ni < 14; s++) {
        uint32_t kind = rpick(&rng, 7);
        if (kind == 0) {
            IrValue *x = ints[rpick(&rng, ni)];
            IrValue *y = ints[rpick(&rng, ni)];
            ints[ni++] = bi_bin(b, bin_ops[rpick(&rng, 6)], w->Int64, x, y);
        } else if (kind == 1) {
            IrValue *x = ints[rpick(&rng, ni)];
            ints[ni++] = bi_un(b, noop_ops[rpick(&rng, 4)], w->Int64, x);
        } else if (kind == 2) {
            IrValue *k = irb_int(b, w->Int64, (int64_t)(rpick(&rng, 4) * 7));
            (void)irb_int(b, w->Int64, (int64_t)(rpick(&rng, 4) * 7));
            ints[ni++] = k;
        } else if (kind == 3) {
            /* Dead pure chain */
            IrValue *x = ints[rpick(&rng, ni)];
            IrValue *k = irb_int(b, w->Int64, 13);
            IrValue *t = bi_bin(b, "add_Int64", w->Int64, x, k);
            (void)bi_bin(b, "mul_Int64", w->Int64, t, k);
        } else if (kind == 4) {
            /* Copy + borrow trivial */
            IrValue *x = irb_copy(b, ints[rpick(&rng, ni)]);
            IrValue *br = irb_borrow(b, x);
            irb_end_borrow(b, br);
            ints[ni++] = br;
        } else if (kind == 5) {
            /* Write + read stack */
            IrValue *x = ints[rpick(&rng, ni)];
            irb_store(b, x, s_int, IR_F_TRIVIAL);
            if (rpick(&rng, 2)) CALL(b, fn_obs_i(w, "obs_i"), irb_load(b, s_int, IR_F_TRIVIAL));
        } else {
            /* Pair CSE + owned move + destroy */
            if (use_pair) {
                IrValue *fx = irb_field(b, s_pair, w->pair_x);
                IrValue *o = CALL0(b, fn_make_o(w, "make_o"));
                IrValue *mv = OP(b, IR_MOVE_VALUE_OP, AT(0), o);
                irb_store(b, mv, fx, IR_F_ASSIGN);
            } else if (rpick(&rng, 3) == 0) {
                IrValue *o = CALL0(b, fn_make_o(w, "make_o"));
                IrValue *mv = OP(b, IR_MOVE_VALUE_OP, AT(0), o);
                CALL(b, fn_obs_o(w, "obs_o"), mv);
                irb_destroy(b, mv);
            }
        }
    }

    /* Optional branch or bounded countdown loop */
    uint32_t cf = rpick(&rng, 3);
    IrValue *acc = ints[ni - 1];
    if (cf == 1) {
        IrBlock *yes = irb_block(b), *no = irb_block(b), *join = irb_block(b);
        IrValue *jp = irb_param(b, join, w->Int64, false, IR_NONE);
        IrValue *cond = bi_bin(b, "cmp_slt_Int64", w->Int1, ints[0], ints[1]);
        irb_cond_br(b, cond, yes, no);
        irb_at(b, yes);
        IrValue *yv = bi_bin(b, "add_Int64", w->Int64, acc, irb_int(b, w->Int64, 5));
        (void)irb_int(b, w->Int64, 5);
        irb_br(b, join, (IrValue *[]){yv}, 1);
        irb_at(b, no);
        IrValue *nv = bi_bin(b, "xor_Int64", w->Int64, acc, irb_int(b, w->Int64, 9));
        irb_br(b, join, (IrValue *[]){nv}, 1);
        irb_at(b, join);
        acc = jp;
    } else if (cf == 2) {
        IrBlock *head = irb_block(b), *body = irb_block(b), *done = irb_block(b);
        IrValue *ip = irb_param(b, head, w->Int64, false, IR_NONE);
        IrValue *ap = irb_param(b, head, w->Int64, false, IR_NONE);
        IrValue *cnt = bi_bin(b, "and_Int64", w->Int64, ints[0], irb_int(b, w->Int64, 3));
        irb_br(b, head, (IrValue *[]){cnt, acc}, 2);
        irb_at(b, head);
        IrValue *c = bi_bin(b, "cmp_sgt_Int64", w->Int1, ip, irb_int(b, w->Int64, 0));
        irb_cond_br(b, c, body, done);
        irb_at(b, body);
        IrValue *one = irb_int(b, w->Int64, 1);
        IrValue *one2 = irb_int(b, w->Int64, 1);
        (void)bi_bin(b, "add_Int64", w->Int64, ap, one);
        IrValue *ni2 = bi_bin(b, "sub_Int64", w->Int64, irb_copy(b, ip), one2);
        IrValue *na2 = bi_bin(b, "add_Int64", w->Int64, ap, ip);
        irb_br(b, head, (IrValue *[]){ni2, na2}, 2);
        irb_at(b, done);
        acc = ap;
    }

    if (use_pair) {
        irb_destroy_addr(b, s_pair);
        irb_dealloc_stack(b, s_pair);
    }
    irb_dealloc_stack(b, s_int);
    irb_return(b, bi_un(b, "bitcast_Int64_Int64", w->Int64, acc));
}

bool tv_run_random_suite(uint32_t count, uint64_t seed, TvSuiteStats *stats) {
    memset(stats, 0, sizeof *stats);
    for (uint32_t i = 0; i < count; i++) {
        uint64_t s = seed + i * UINT64_C(0x9e3779b97f4a7c15);
        stats->total++;
        World *w = world_new();
        const IrSig *sig = sig_ii_i(w);
        IrB b0 = begin(w, "before", sig, NULL);
        build_random_prog(w, &b0, s);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        build_random_prog(w, &b1, s);
        b1.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, b0.f)) {
            fprintf(stderr, "FAIL random[%u] (seed=%" PRIu64 "): before failed verify\n", i, s);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t bn = tv_count_insts(b0.f);
        if (!ir_opt_func(w->m, b1.f) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL random[%u] (seed=%" PRIu64 "): opt/verify failed\n", i, s);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t an = tv_count_insts(b1.f);
        stats->insts_before += bn;
        stats->insts_after += an;
        if (an < bn) stats->transformed++;

        TvResult r = tv_validate(w, b0.f, b1.f, 16, 12, s ^ UINT64_C(0x55aa55aa));
        stats->sym_proofs += r.sym_proofs;
        stats->bv_checks += r.bv_checks;
        stats->exec_runs += 12;
        if (!r.ok) {
            fprintf(stderr, "FAIL random[%u] (seed=%" PRIu64 "): %s\n", i, s, r.why);
            stats->failed++;
        } else {
            stats->passed++;
        }
        world_free(w);
    }
    return stats->failed == 0;
}

bool tv_run_p08_random_suite(uint32_t count, uint64_t seed, TvSuiteStats *stats) {
    memset(stats, 0, sizeof *stats);
    for (uint32_t i = 0; i < count; i++) {
        World *w = world_new();
        IrFunc *f0 = random_function(w, seed + i, 0);
        IrFunc *f1 = random_function(w, seed + i, 1);
        if (!ir_verify_func(w->m, f0) || !ir_init_pass(w->m, f0) || !ir_verify_func(w->m, f0) ||
            !ir_verify_func(w->m, f1) || !ir_init_pass(w->m, f1) || !ir_verify_func(w->m, f1)) {
            world_free(w);
            continue;
        }
        stats->total++;
        uint32_t bn = tv_count_insts(f0);
        if (!ir_opt_func(w->m, f1) || !ir_verify_func(w->m, f1)) {
            fprintf(stderr, "FAIL p08_random[%u] (seed=%" PRIu64 "): opt/verify failed\n", i, seed + i);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t an = tv_count_insts(f1);
        stats->insts_before += bn;
        stats->insts_after += an;
        if (an < bn) stats->transformed++;

        TvResult r = tv_validate(w, f0, f1, 8, 8, seed + i);
        stats->sym_proofs += r.sym_proofs;
        stats->bv_checks += r.bv_checks;
        stats->exec_runs += 8;
        if (!r.ok) {
            fprintf(stderr, "FAIL p08_random[%u] (seed=%" PRIu64 "): %s\n", i, seed + i, r.why);
            stats->failed++;
        } else {
            stats->passed++;
        }
        world_free(w);
    }
    return stats->failed == 0;
}

/* ============================================================================
 * -O / -Osize optimization pass suites (IR_OPT_ALL_OPT):
 *   IR_OPT_CONST_FOLD, IR_OPT_CFG_FOLD, IR_OPT_STACK_FWD_DSE,
 *   IR_OPT_COPY_THREAD, IR_OPT_STDLIB_INTRIN
 * ============================================================================ */

typedef struct OptHandCase {
    const char *name;
    uint32_t pass_mask;      /* 0 => ir_opt_func(w->m, f) */
    bool expect_change_o;    /* expect instruction count decrease or IR change at -O */
    bool expect_change_osize;/* expect instruction count decrease or IR change at -Osize */
    bool check_call_removed; /* for cases where lowering replaces 1 apply with inline ops */
    const IrSig *(*sig)(World *w);
    void (*build)(World *w, IrB *b);
} OptHandCase;

static uint32_t count_op(const IrFunc *f, IrOp o) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == o) n++;
        }
    }
    return n;
}

static IrValue *ovf_tuple_op(World *w, IrB *b, const char *bi, const Ty *elem_ty, IrValue *a, IrValue *c) {
    IrValue *rep = irb_int(b, w->Int1, 0);
    const Ty *tup_ty = ty_tuple(w->cx, (TyElem[]){{.type = elem_ty}, {.type = w->Int1}}, 2);
    return irb_builtin(b, bi, NULL, tup_ty, (IrValue *[]){a, c, rep}, 3);
}

static const Ty *meta_thin(World *w, const Ty *ty) {
    return ty_metatype_as(w->cx, ty_metatype(w->cx, ty), TY_META_THIN);
}

static IrValue *make_witness_bin_addr(World *w, IrB *b, const Dcl *decl, const Ty *self_ty) {
    const Ty *mt_si = meta_thin(w, self_ty);
    const IrSig *wsig = ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_WITNESS,
        .witness_proto = w->proto,
        .params = (IrSlotTy[]){slot(self_ty, IR_INDIRECT_INOUT), slot(self_ty, IR_INDIRECT_INOUT), slot(mt_si, IR_IN_TRIVIAL)},
        .param_count = 3,
        .results = (IrSlotTy[]){slot(self_ty, IR_INDIRECT_OUT)},
        .result_count = 1,
    });
    Conf *conf = ONE_NEW(w->cx->arena, Conf);
    *conf = (Conf){.kind = CONF_BUILTIN, .type = self_ty, .proto = w->proto};
    const Conf *confs[1] = {conf};
    return OP0(b, IR_WITNESS_METHOD_OP, AT(.decl = decl, .ty = self_ty, .sig = wsig, .confs = confs, .conf_count = 1));
}

static IrValue *make_swift_int(World *w, IrB *b, const Ty *swift_int, IrValue *lit_i64) {
    const Ty *mt = meta_thin(w, swift_int);
    IrFunc *init = declare(w, "$sSi22_builtinIntegerLiteralSiBI_tcfC", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(mt, IR_IN_TRIVIAL)},
        .results = {slot(swift_int, IR_OUT_TRIVIAL)}
    }), NULL);
    return CALL(b, init, lit_i64, irb_metatype(b, mt));
}

static IrValue *make_swift_bool(World *w, IrB *b, const Ty *swift_bool, IrValue *lit_i1) {
    const Ty *mt = meta_thin(w, swift_bool);
    IrFunc *init = declare(w, "$sSb22_builtinBooleanLiteralSbBi1__tcfC", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(mt, IR_IN_TRIVIAL)},
        .results = {slot(swift_bool, IR_OUT_TRIVIAL)}
    }), NULL);
    return CALL(b, init, lit_i1, irb_metatype(b, mt));
}

/* --- IR_OPT_CONST_FOLD --- */

static void oh_cf_arith_fold(World *w, IrB *b) {
    IrValue *k7 = irb_int(b, w->Int64, 7);
    IrValue *k3 = irb_int(b, w->Int64, 3);
    IrValue *a = bi_bin(b, "add_Int64", w->Int64, k7, k3);
    IrValue *s = bi_bin(b, "sub_Int64", w->Int64, a, irb_int(b, w->Int64, 2));
    IrValue *m = bi_bin(b, "mul_Int64", w->Int64, s, irb_int(b, w->Int64, 5));
    IrValue *an = bi_bin(b, "and_Int64", w->Int64, m, irb_int(b, w->Int64, 0x3f));
    IrValue *o = bi_bin(b, "or_Int64", w->Int64, an, irb_int(b, w->Int64, 4));
    IrValue *x = bi_bin(b, "xor_Int64", w->Int64, o, irb_int(b, w->Int64, 1));
    IrValue *sh = bi_bin(b, "shl_Int64", w->Int64, x, irb_int(b, w->Int64, 2));
    IrValue *ls = bi_bin(b, "lshr_Int64", w->Int64, sh, irb_int(b, w->Int64, 1));
    IrValue *as = bi_bin(b, "ashr_Int64", w->Int64, ls, irb_int(b, w->Int64, 1));
    irb_return(b, as);
}

static void oh_cf_alg_ident(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *z = irb_int(b, w->Int64, 0);
    IrValue *one = irb_int(b, w->Int64, 1);
    IrValue *all1 = irb_int(b, w->Int64, -1);
    IrValue *v = bi_bin(b, "add_Int64", w->Int64, x, z);
    v = bi_bin(b, "sub_Int64", w->Int64, v, z);
    v = bi_bin(b, "mul_Int64", w->Int64, v, one);
    v = bi_bin(b, "and_Int64", w->Int64, v, all1);
    v = bi_bin(b, "or_Int64", w->Int64, v, z);
    v = bi_bin(b, "xor_Int64", w->Int64, v, z);
    v = bi_bin(b, "shl_Int64", w->Int64, v, z);
    v = bi_bin(b, "lshr_Int64", w->Int64, v, z);
    v = bi_bin(b, "ashr_Int64", w->Int64, v, z);
    v = bi_bin(b, "sdiv_Int64", w->Int64, v, one);
    IrValue *r0 = bi_bin(b, "srem_Int64", w->Int64, v, one);
    IrValue *s0 = bi_bin(b, "sub_Int64", w->Int64, v, v);
    IrValue *x0 = bi_bin(b, "xor_Int64", w->Int64, v, v);
    IrValue *m0 = bi_bin(b, "mul_Int64", w->Int64, v, z);
    v = bi_bin(b, "add_Int64", w->Int64, v, r0);
    v = bi_bin(b, "add_Int64", w->Int64, v, s0);
    v = bi_bin(b, "add_Int64", w->Int64, v, x0);
    v = bi_bin(b, "add_Int64", w->Int64, v, m0);
    irb_return(b, v);
}

static void oh_cf_cmp_reflex(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *c1 = bi_bin(b, "cmp_eq_Int64", w->Int1, x, x);
    IrValue *c2 = bi_bin(b, "cmp_ne_Int64", w->Int1, x, x);
    IrValue *c3 = bi_bin(b, "cmp_slt_Int64", w->Int1, x, x);
    IrValue *c4 = bi_bin(b, "cmp_sle_Int64", w->Int1, x, x);
    IrValue *c5 = bi_bin(b, "cmp_sgt_Int64", w->Int1, irb_int(b, w->Int64, 9), irb_int(b, w->Int64, 2));
    IrValue *a = bi_bin(b, "and_Int1", w->Int1, c1, c4);
    a = bi_bin(b, "and_Int1", w->Int1, a, c5);
    a = bi_bin(b, "or_Int1", w->Int1, a, c2);
    a = bi_bin(b, "or_Int1", w->Int1, a, c3);
    irb_return(b, bi_un(b, "zext_Int1_Int64", w->Int64, a));
}

static void oh_cf_conv_bits_narrow(World *w, IrB *b) {
    const Ty *i8 = ty_builtin(w->cx, "Int8");
    const Ty *i32 = ty_builtin(w->cx, "Int32");
    IrValue *k = irb_int(b, i8, 12); /* 0b00001100 */
    IrValue *z0 = irb_int(b, w->Int1, 0);
    IrValue *lz = bi_bin(b, "int_ctlz_Int8", i8, k, z0); /* 4 */
    IrValue *tz = bi_bin(b, "int_cttz_Int8", i8, k, z0); /* 2 */
    IrValue *pc = bi_un(b, "int_ctpop_Int8", i8, k);     /* 2 */
    IrValue *sx = bi_un(b, "sext_Int8_Int32", i32, irb_int(b, i8, -3));
    IrValue *zx = bi_un(b, "zext_Int8_Int32", i32, lz);
    IrValue *tr = bi_un(b, "trunc_Int32_Int8", i8, sx);
    IrValue *sum = bi_bin(b, "add_Int8", i8, tr, tz);
    sum = bi_bin(b, "add_Int8", i8, sum, pc);
    sum = bi_bin(b, "add_Int8", i8, sum, bi_un(b, "trunc_Int32_Int8", i8, zx));
    irb_return(b, bi_un(b, "sext_Int8_Int64", w->Int64, sum));
}

static void oh_cf_ovf_const_ok(World *w, IrB *b) {
    IrValue *t = ovf_tuple_op(w, b, "sadd_with_overflow_Int64", w->Int64,
                              irb_int(b, w->Int64, 40), irb_int(b, w->Int64, 2));
    IrValue *v = irb_elem(b, t, 0);
    IrValue *o = irb_elem(b, t, 1);
    irb_cond_fail(b, o, "overflow");
    irb_return(b, v);
}

static void oh_cf_ovf_const_trap(World *w, IrB *b) {
    IrValue *t = ovf_tuple_op(w, b, "sadd_with_overflow_Int64", w->Int64,
                              irb_int(b, w->Int64, INT64_MAX), irb_int(b, w->Int64, 1));
    IrValue *v = irb_elem(b, t, 0);
    IrValue *o = irb_elem(b, t, 1);
    irb_cond_fail(b, o, "overflow");
    irb_return(b, v);
}

static void oh_cf_ovf_ident(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *t1 = ovf_tuple_op(w, b, "sadd_with_overflow_Int64", w->Int64, x, irb_int(b, w->Int64, 0));
    IrValue *v1 = irb_elem(b, t1, 0);
    irb_cond_fail(b, irb_elem(b, t1, 1), "ovf1");
    IrValue *t2 = ovf_tuple_op(w, b, "smul_with_overflow_Int64", w->Int64, v1, irb_int(b, w->Int64, 1));
    IrValue *v2 = irb_elem(b, t2, 0);
    irb_cond_fail(b, irb_elem(b, t2, 1), "ovf2");
    IrValue *t3 = ovf_tuple_op(w, b, "ssub_with_overflow_Int64", w->Int64, v2, v2);
    IrValue *v3 = irb_elem(b, t3, 0);
    irb_cond_fail(b, irb_elem(b, t3, 1), "ovf3");
    irb_return(b, bi_bin(b, "add_Int64", w->Int64, v2, v3));
}

static void oh_cf_div_trap_kept(World *w, IrB *b) {
    IrValue *s1 = bi_bin(b, "sdiv_Int64", w->Int64, irb_int(b, w->Int64, INT64_MIN), irb_int(b, w->Int64, -1));
    IrValue *s2 = bi_bin(b, "udiv_Int64", w->Int64, irb_int(b, w->Int64, 10), irb_int(b, w->Int64, 0));
    irb_return(b, bi_bin(b, "add_Int64", w->Int64, s1, s2));
}

static void oh_cf_cond_fail_0(World *w, IrB *b) {
    irb_cond_fail(b, irb_int(b, w->Int1, 0), "never");
    irb_return(b, param(b, 0));
}

static void oh_cf_cond_fail_1_kept(World *w, IrB *b) {
    irb_cond_fail(b, irb_int(b, w->Int1, 1), "always");
    irb_return(b, param(b, 0));
}

static void oh_cf_tuple_struct_extract(World *w, IrB *b) {
    const Dcl *fa = NULL, *fb = NULL;
    const Ty *st = tv_trivial_pair_struct(w, "TPair", w->Int64, &fa, &fb);
    IrValue *sv = OP(b, IR_STRUCT_OP, AT(.ty = st), param(b, 0), param(b, 1));
    IrValue *ea = OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = fa), sv);
    IrValue *eb = OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = fb), sv);
    const Ty *tt = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int64}}, 2);
    IrValue *tv = OP(b, IR_TUPLE_OP, AT(.ty = tt), ea, eb);
    IrValue *t0 = irb_elem(b, tv, 0);
    IrValue *t1 = irb_elem(b, tv, 1);
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, t0, t1));
}

static void oh_cf_select_enum(World *w, IrB *b) {
    IrValue *e = irb_enum(b, w->Choice, w->case_none, NULL);
    IrCase cases[3] = {{.decl = w->case_one}, {.decl = w->case_num}, {.is_default = true}};
    IrValue *sel = OP(b, IR_SELECT_ENUM_OP, AT(.cases = cases, .case_count = 3, .ty = w->Int64),
                      e, irb_int(b, w->Int64, 11), irb_int(b, w->Int64, 22), irb_int(b, w->Int64, 33));
    irb_return(b, sel);
}

/* --- IR_OPT_CFG_FOLD --- */

static void oh_cfg_const_cond_br_t(World *w, IrB *b) {
    IrBlock *yes = irb_block(b), *no = irb_block(b);
    irb_cond_br(b, irb_int(b, w->Int1, 1), yes, no);
    irb_at(b, yes);
    irb_return(b, param(b, 0));
    irb_at(b, no);
    CALL(b, fn_obs_i(w, "obs_i"), irb_int(b, w->Int64, 999));
    irb_return(b, irb_int(b, w->Int64, 0));
}

static void oh_cfg_const_cond_br_f(World *w, IrB *b) {
    IrBlock *yes = irb_block(b), *no = irb_block(b);
    irb_cond_br(b, irb_int(b, w->Int1, 0), yes, no);
    irb_at(b, yes);
    CALL(b, fn_obs_i(w, "obs_i"), irb_int(b, w->Int64, 888));
    irb_return(b, irb_int(b, w->Int64, 0));
    irb_at(b, no);
    irb_return(b, param(b, 0));
}

static void oh_cfg_same_target(World *w, IrB *b) {
    IrBlock *join = irb_block(b);
    IrValue *p = irb_param(b, join, w->Int64, false, IR_NONE);
    IrSucc s[2] = {{.block = join, .first = 1, .count = 1}, {.block = join, .first = 2, .count = 1}};
    OP(b, IR_COND_BR_OP, AT(.succs = s, .succ_count = 2), param(b, 0), param(b, 1), param(b, 1));
    irb_at(b, join);
    irb_return(b, p);
}

static void oh_cfg_scope_pinned_kept(World *w, IrB *b) {
    IrBlock *dead = irb_block(b), *live = irb_block(b);
    irb_cond_br(b, irb_int(b, w->Int1, 1), live, dead);
    irb_at(b, live);
    irb_return(b, param(b, 0));
    irb_at(b, dead);
    IrValue *k = irb_int(b, w->Int64, 77);
    IrScope *sc = ONE_NEW(w->cx->arena, IrScope);
    *sc = (IrScope){.var = w->a_let, .value = k, .id = b->f->scopes.count};
    *ONE_PUSH(w->cx->arena, &b->f->scopes) = sc;
    irb_return(b, k);
}

/* --- IR_OPT_STACK_FWD_DSE --- */

static void oh_stack_fwd_load(World *w, IrB *b) {
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, param(b, 0), s, IR_F_TRIVIAL);
    IrValue *v = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}

static void oh_stack_dse_overwrite(World *w, IrB *b) {
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, irb_int(b, w->Int64, 1), s, IR_F_TRIVIAL);
    irb_store(b, param(b, 0), s, IR_F_TRIVIAL);
    IrValue *v = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}

static void oh_stack_barrier_call(World *w, IrB *b) {
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, irb_int(b, w->Int64, 1), s, IR_F_TRIVIAL);
    CALL(b, fn_obs_i(w, "obs_i"), irb_int(b, w->Int64, 0));
    IrValue *v = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}

static void oh_stack_escaping_kept(World *w, IrB *b) {
    IrFunc *takes_addr = declare(w, "takes_addr", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT)}
    }), NULL);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, param(b, 0), s, IR_F_TRIVIAL);
    CALL(b, takes_addr, s);
    IrValue *v = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}

static void oh_stack_dealloc_dse(World *w, IrB *b) {
    (void)w;
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, param(b, 0), s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, param(b, 0));
}

/* --- IR_OPT_COPY_THREAD --- */

static void oh_thread_empty_chain(World *w, IrB *b) {
    (void)w;
    IrBlock *f1 = irb_block(b), *f2 = irb_block(b), *dst = irb_block(b);
    irb_br(b, f1, NULL, 0);
    irb_at(b, f1);
    irb_br(b, f2, NULL, 0);
    irb_at(b, f2);
    irb_br(b, dst, NULL, 0);
    irb_at(b, dst);
    irb_return(b, param(b, 0));
}

static void oh_thread_param_perm(World *w, IrB *b) {
    IrBlock *fwd = irb_block(b), *dst = irb_block(b);
    IrValue *fp0 = irb_param(b, fwd, w->Int64, false, IR_NONE);
    IrValue *fp1 = irb_param(b, fwd, w->Int64, false, IR_NONE);
    IrValue *dp0 = irb_param(b, dst, w->Int64, false, IR_NONE);
    IrValue *dp1 = irb_param(b, dst, w->Int64, false, IR_NONE);
    irb_br(b, fwd, (IrValue *[]){param(b, 0), param(b, 1)}, 2);
    irb_at(b, fwd);
    irb_br(b, dst, (IrValue *[]){fp1, fp0}, 2);
    irb_at(b, dst);
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, dp0, dp1));
}

static void oh_thread_cond_br(World *w, IrB *b) {
    IrBlock *fy = irb_block(b), *fn = irb_block(b), *join = irb_block(b);
    IrValue *py = irb_param(b, fy, w->Int64, false, IR_NONE);
    IrValue *pn = irb_param(b, fn, w->Int64, false, IR_NONE);
    IrValue *jp = irb_param(b, join, w->Int64, false, IR_NONE);
    IrSucc s[2] = {{.block = fy, .first = 1, .count = 1}, {.block = fn, .first = 2, .count = 1}};
    OP(b, IR_COND_BR_OP, AT(.succs = s, .succ_count = 2), param(b, 0), param(b, 1), irb_int(b, w->Int64, 5));
    irb_at(b, fy);
    irb_br(b, join, (IrValue *[]){py}, 1);
    irb_at(b, fn);
    irb_br(b, join, (IrValue *[]){pn}, 1);
    irb_at(b, join);
    irb_return(b, jp);
}

static void oh_thread_non_bijection_kept(World *w, IrB *b) {
    IrBlock *fwd = irb_block(b), *dst = irb_block(b);
    IrValue *fp0 = irb_param(b, fwd, w->Int64, false, IR_NONE);
    (void)irb_param(b, fwd, w->Int64, false, IR_NONE);
    IrValue *dp0 = irb_param(b, dst, w->Int64, false, IR_NONE);
    IrValue *dp1 = irb_param(b, dst, w->Int64, false, IR_NONE);
    irb_br(b, fwd, (IrValue *[]){param(b, 0), param(b, 1)}, 2);
    irb_at(b, fwd);
    irb_br(b, dst, (IrValue *[]){fp0, fp0}, 2); /* duplicate arg: not a bijection */
    irb_at(b, dst);
    irb_return(b, bi_bin(b, "add_Int64", w->Int64, dp0, dp1));
}

/* --- IR_OPT_STDLIB_INTRIN --- */

static const IrSig *sig_v_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
}

static const IrSig *sig_si_si(World *w) {
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, NULL);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_IN_TRIVIAL), slot(si, IR_IN_TRIVIAL)},
        .results = {slot(si, IR_OUT_TRIVIAL)}
    });
}

static const IrSig *sig_sbool_sbool(World *w) {
    const Ty *sb = tv_swift_value_struct(w, "Bool", w->Int1, NULL);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sb, IR_IN_TRIVIAL)},
        .results = {slot(sb, IR_OUT_TRIVIAL)}
    });
}

static void oh_std_lit_int_bool(World *w, IrB *b) {
    const Dcl *si_f = NULL, *sb_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *sb = tv_swift_value_struct(w, "Bool", w->Int1, &sb_f);
    IrValue *iv = make_swift_int(w, b, si, irb_int(b, w->Int64, 42));
    IrValue *bv = make_swift_bool(w, b, sb, irb_int(b, w->Int1, 1));
    IrValue *raw_i = OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), iv);
    IrValue *raw_b = OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = sb_f), bv);
    irb_return(b, bi_bin(b, "add_Int64", w->Int64, raw_i, bi_un(b, "zext_Int1_Int64", w->Int64, raw_b)));
}

static void oh_std_add_const_fold(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    IrFunc *add = declare(w, "$sSi1poiyS2i_SitFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_IN_TRIVIAL), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
        .results = {slot(si, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *a = make_swift_int(w, b, si, irb_int(b, w->Int64, 20));
    IrValue *c = make_swift_int(w, b, si, irb_int(b, w->Int64, 22));
    IrValue *s = CALL(b, add, a, c, irb_metatype(b, mt_si));
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), s));
}

static void oh_std_add_ovf_trap(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    IrFunc *add = declare(w, "$sSi1poiyS2i_SitFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_IN_TRIVIAL), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
        .results = {slot(si, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *a = make_swift_int(w, b, si, irb_int(b, w->Int64, INT64_MAX));
    IrValue *c = make_swift_int(w, b, si, irb_int(b, w->Int64, 1));
    IrValue *s = CALL(b, add, a, c, irb_metatype(b, mt_si));
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), s));
}

static void oh_std_add_nonconst(World *w, IrB *b) {
    const Ty *si = b->f->sig->params[0].ty;
    const Ty *mt_si = meta_thin(w, si);
    IrFunc *add = declare(w, "$sSi1poiyS2i_SitFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_IN_TRIVIAL), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
        .results = {slot(si, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *s = CALL(b, add, param(b, 0), param(b, 1), irb_metatype(b, mt_si));
    irb_return(b, s);
}

static void oh_std_bitwise_cmp_not(World *w, IrB *b) {
    const Dcl *si_f = NULL, *sb_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *sb = tv_swift_value_struct(w, "Bool", w->Int1, &sb_f);
    const Ty *mt_si = meta_thin(w, si);
    const Ty *mt_sb = meta_thin(w, sb);
    IrFunc *f_and = declare(w, "$sSi1aoiyS2i_SitFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_IN_TRIVIAL), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
        .results = {slot(si, IR_OUT_TRIVIAL)}
    }), NULL);
    IrFunc *f_lt = declare(w, "$sSi1loiySbSi_SitFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_IN_TRIVIAL), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
        .results = {slot(sb, IR_OUT_TRIVIAL)}
    }), NULL);
    IrFunc *f_not = declare(w, "$sSb1nopyS2bFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sb, IR_IN_TRIVIAL), slot(mt_sb, IR_IN_TRIVIAL)},
        .results = {slot(sb, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *a = make_swift_int(w, b, si, irb_int(b, w->Int64, 15));
    IrValue *c = make_swift_int(w, b, si, irb_int(b, w->Int64, 6));
    IrValue *an = CALL(b, f_and, a, c, irb_metatype(b, mt_si));
    IrValue *lt = CALL(b, f_lt, an, c, irb_metatype(b, mt_si));
    IrValue *nt = CALL(b, f_not, lt, irb_metatype(b, mt_sb));
    irb_return(b, bi_un(b, "zext_Int1_Int64", w->Int64, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = sb_f), nt)));
}

static void oh_std_bool_not_param(World *w, IrB *b) {
    const Ty *sb = b->f->sig->params[0].ty;
    const Ty *mt_sb = meta_thin(w, sb);
    IrFunc *f_not = declare(w, "$sSb1nopyS2bFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sb, IR_IN_TRIVIAL), slot(mt_sb, IR_IN_TRIVIAL)},
        .results = {slot(sb, IR_OUT_TRIVIAL)}
    }), NULL);
    irb_return(b, CALL(b, f_not, param(b, 0), irb_metatype(b, mt_sb)));
}

static void oh_std_wrap_and_shift(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    IrValue *sa = irb_alloc_stack(b, si, NULL);
    IrValue *sc = irb_alloc_stack(b, si, NULL);
    IrValue *so = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 0)), sa, IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 3)), sc, IR_F_TRIVIAL);

    IrFunc *f_addw = declare(w, "$ss17FixedWidthIntegerPsE2apoiyxx_xtFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_INDIRECT_INOUT), slot(si, IR_INDIRECT_INOUT), slot(mt_si, IR_IN_TRIVIAL)},
        .results = {slot(si, IR_INDIRECT_OUT)}
    }), NULL);
    CALL(b, f_addw, so, sa, sc, irb_metatype(b, mt_si));

    const Dcl *m_shr = tv_swift_method(w, ">>");
    IrValue *wm = make_witness_bin_addr(w, b, m_shr, si);
    IrValue *ops[5] = {wm, sa, so, sc, irb_metatype(b, mt_si)};
    op(b, IR_APPLY_OP, (IrAttrs){0}, 5, ops);

    IrValue *loaded = irb_load(b, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(b, so);
    irb_dealloc_stack(b, sc);
    irb_dealloc_stack(b, sa);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), loaded));
}

static const IrSig *sig_si_inout2_i(World *w) {
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, NULL);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_INDIRECT_INOUT), slot(si, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
}

static void oh_std_shift_alias_store_kept(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    IrValue *rhs_a = param(b, 0);
    IrValue *other_a = param(b, 1);
    IrValue *lhs_a = irb_alloc_stack(b, si, NULL);
    IrValue *so = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 3)), rhs_a, IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 1)), other_a, IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 2)), lhs_a, IR_F_TRIVIAL);
    const Dcl *m_shr = tv_swift_method(w, ">>");
    IrValue *wm = make_witness_bin_addr(w, b, m_shr, si);
    IrValue *ops[5] = {wm, so, lhs_a, rhs_a, irb_metatype(b, mt_si)};
    op(b, IR_APPLY_OP, (IrAttrs){0}, 5, ops);
    IrValue *loaded = irb_load(b, so, IR_F_TRIVIAL);
    irb_dealloc_stack(b, so);
    irb_dealloc_stack(b, lhs_a);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), loaded));
}

static void oh_std_shift_oob_kept(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    IrValue *sa = irb_alloc_stack(b, si, NULL);
    IrValue *sc = irb_alloc_stack(b, si, NULL);
    IrValue *so = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 0)), sa, IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 64)), sc, IR_F_TRIVIAL);
    const Dcl *m_shl = tv_swift_method(w, "<<");
    IrValue *wm = make_witness_bin_addr(w, b, m_shl, si);
    IrValue *ops[5] = {wm, so, sa, sc, irb_metatype(b, mt_si)};
    op(b, IR_APPLY_OP, (IrAttrs){0}, 5, ops);
    IrValue *loaded = irb_load(b, so, IR_F_TRIVIAL);
    irb_dealloc_stack(b, so);
    irb_dealloc_stack(b, sc);
    irb_dealloc_stack(b, sa);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), loaded));
}

static void oh_std_wrap_compound(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    IrValue *sa = irb_alloc_stack(b, si, NULL);
    IrValue *sc = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 0)), sa, IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 1)), sc, IR_F_TRIVIAL);
    const IrSig *csig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_INDIRECT_INOUT), slot(si, IR_INDIRECT_INOUT), slot(mt_si, IR_IN_TRIVIAL)},
    });
    IrFunc *f_add = declare(w, "$ss17FixedWidthIntegerPsE3apeoiyyxz_xtFZ", csig, NULL);
    IrFunc *f_sub = declare(w, "$ss17FixedWidthIntegerPsE3aseoiyyxz_xtFZ", csig, NULL);
    IrFunc *f_mul = declare(w, "$ss17FixedWidthIntegerPsE3ameoiyyxz_xtFZ", csig, NULL);
    CALL(b, f_add, sa, sa, irb_metatype(b, mt_si));
    CALL(b, f_sub, sa, sc, irb_metatype(b, mt_si));
    CALL(b, f_mul, sa, sc, irb_metatype(b, mt_si));
    IrValue *loaded = irb_load(b, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(b, sc);
    irb_dealloc_stack(b, sa);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), loaded));
}

static void oh_std_wrap_shifts(World *w, IrB *b) {
    const Dcl *si_f = NULL, *su_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *su = tv_swift_value_struct(w, "UInt64", w->Int64, &su_f);
    const Ty *mt_si = meta_thin(w, si), *mt_su = meta_thin(w, su);
    IrFunc *f_ishr = declare(w, "$sSi3aggoiyS2i_SitFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_IN_TRIVIAL), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
        .results = {slot(si, IR_OUT_TRIVIAL)}
    }), NULL);
    IrFunc *f_ishl = declare(w, "$sSi3alloiyS2i_SitFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_IN_TRIVIAL), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
        .results = {slot(si, IR_OUT_TRIVIAL)}
    }), NULL);
    IrFunc *f_ushr = declare(w, "$ss6UInt64V3aggoiyA2B_ABtFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(su, IR_IN_TRIVIAL), slot(su, IR_IN_TRIVIAL), slot(mt_su, IR_IN_TRIVIAL)},
        .results = {slot(su, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *x = OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 0));
    IrValue *s = OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 1));
    IrValue *r1 = CALL(b, f_ishr, x, s, irb_metatype(b, mt_si));
    IrValue *r2 = CALL(b, f_ishl, r1, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 65)), irb_metatype(b, mt_si));
    IrValue *ux = OP(b, IR_STRUCT_OP, AT(.ty = su), OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), r2));
    IrValue *us = OP(b, IR_STRUCT_OP, AT(.ty = su), param(b, 1));
    IrValue *r3 = CALL(b, f_ushr, ux, us, irb_metatype(b, mt_su));
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = su_f), r3));
}

static void oh_std_int_compound(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    const IrSig *csig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_INDIRECT_INOUT), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
    });
    IrFunc *f_xor = declare(w, "$sSi2xeoiyySiz_SitFZ", csig, NULL);
    IrFunc *f_and = declare(w, "$sSi2aeoiyySiz_SitFZ", csig, NULL);
    IrFunc *f_or  = declare(w, "$sSi2oeoiyySiz_SitFZ", csig, NULL);
    IrValue *sa = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 0)), sa, IR_F_TRIVIAL);
    IrValue *rhs = OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 1));
    CALL(b, f_xor, sa, rhs, irb_metatype(b, mt_si));
    CALL(b, f_and, sa, rhs, irb_metatype(b, mt_si));
    CALL(b, f_or,  sa, rhs, irb_metatype(b, mt_si));
    IrValue *loaded = irb_load(b, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(b, sa);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), loaded));
}

static void oh_std_int_peoi_trap(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    const IrSig *csig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_INDIRECT_INOUT), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
    });
    IrFunc *f_add = declare(w, "$sSi2peoiyySiz_SitFZ", csig, NULL);
    IrValue *sa = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 0)), sa, IR_F_TRIVIAL);
    CALL(b, f_add, sa, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 1)), irb_metatype(b, mt_si));
    IrValue *loaded = irb_load(b, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(b, sa);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), loaded));
}

static void oh_std_double_ops(World *w, IrB *b) {
    const Ty *fp64 = ty_builtin(w->cx, "FPIEEE64");
    const Dcl *sd_f = NULL;
    const Ty *sd = tv_swift_value_struct(w, "Double", fp64, &sd_f);
    const Ty *mt_sd = meta_thin(w, sd);
    IrFunc *f_add = declare(w, "$sSd1poiyS2d_SdtFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sd, IR_IN_TRIVIAL), slot(sd, IR_IN_TRIVIAL), slot(mt_sd, IR_IN_TRIVIAL)},
        .results = {slot(sd, IR_OUT_TRIVIAL)}
    }), NULL);
    IrFunc *f_mul = declare(w, "$sSd1moiyS2d_SdtFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sd, IR_IN_TRIVIAL), slot(sd, IR_IN_TRIVIAL), slot(mt_sd, IR_IN_TRIVIAL)},
        .results = {slot(sd, IR_OUT_TRIVIAL)}
    }), NULL);
    IrFunc *f_peq = declare(w, "$sSd2peoiyySdz_SdtFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sd, IR_INDIRECT_INOUT), slot(sd, IR_IN_TRIVIAL), slot(mt_sd, IR_IN_TRIVIAL)},
    }), NULL);
    IrValue *a = OP(b, IR_STRUCT_OP, AT(.ty = sd), bi_un(b, "bitcast_Int64_FPIEEE64", fp64, param(b, 0)));
    IrValue *c = OP(b, IR_STRUCT_OP, AT(.ty = sd), bi_un(b, "bitcast_Int64_FPIEEE64", fp64, param(b, 1)));
    IrValue *sa = irb_alloc_stack(b, sd, NULL);
    irb_store(b, CALL(b, f_add, a, c, irb_metatype(b, mt_sd)), sa, IR_F_TRIVIAL);
    CALL(b, f_peq, sa, CALL(b, f_mul, a, c, irb_metatype(b, mt_sd)), irb_metatype(b, mt_sd));
    IrValue *loaded = irb_load(b, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(b, sa);
    irb_return(b, bi_un(b, "bitcast_FPIEEE64_Int64", w->Int64, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = sd_f), loaded)));
}

static void oh_inline_recursive_kept(World *w, IrB *b) {
    IrFunc *hf = ir_find_func(w->m, "helper_rec");
    if (!hf) {
        IrB hb = begin(w, "helper_rec", sig_i_i(w), NULL);
        IrValue *r = CALL(&hb, hb.f, param(&hb, 0));
        irb_return(&hb, r);
        hb.f->stage = IR_CANONICAL;
        hf = hb.f;
    }
    irb_return(b, CALL(b, hf, param(b, 0)));
}

static void oh_inline_alloc_stack_unbalanced_kept(World *w, IrB *b) {
    IrFunc *hf = ir_find_func(w->m, "helper_stk_unbal");
    if (!hf) {
        IrB hb = begin(w, "helper_stk_unbal", sig_i_i(w), NULL);
        IrValue *sa = irb_alloc_stack(&hb, w->Int64, NULL);
        irb_store(&hb, param(&hb, 0), sa, IR_F_TRIVIAL);
        IrValue *lv = irb_load(&hb, sa, IR_F_TRIVIAL);
        /* Intentionally omits dealloc_stack: must NOT be inlined. */
        irb_return(&hb, lv);
        hb.f->stage = IR_CANONICAL;
        hf = hb.f;
    }
    irb_return(b, CALL(b, hf, param(b, 0)));
}

static void oh_hoist_big_const(World *w, IrB *b) {
    IrBlock *hdr = irb_block(b);
    IrBlock *body = irb_block(b);
    IrBlock *exit_b = irb_block(b);
    IrValue *i0 = irb_int(b, w->Int64, 0);
    IrValue *acc0 = irb_int(b, w->Int64, 1);
    IrValue *n = param(b, 0);
    IrValue *hi = irb_param(b, hdr, w->Int64, false, IR_NONE);
    IrValue *ha = irb_param(b, hdr, w->Int64, false, IR_NONE);
    irb_br(b, hdr, (IrValue *[]){i0, acc0}, 2);
    irb_at(b, hdr);
    irb_cond_br(b, bi_bin(b, "cmp_slt_Int64", w->Int1, hi, n), body, exit_b);
    irb_at(b, body);
    IrValue *big = irb_int(b, w->Int64, INT64_C(0x5851f42d4c957f2d));
    IrValue *na = bi_bin(b, "mul_Int64", w->Int64, ha, big);
    IrValue *ni = bi_bin(b, "add_Int64", w->Int64, hi, irb_int(b, w->Int64, 1));
    irb_br(b, hdr, (IrValue *[]){ni, na}, 2);
    irb_at(b, exit_b);
    irb_return(b, ha);
}

static bool verify_sroa_oracle(TvSuiteStats *stats, OneLevel level) {
    stats->total++;
    const char *lname = level == ONE_LEVEL_SIZE ? "-Osize" : "-O";
    World *w = world_new();
    tv_set_opt_level(w, level);
    const Dcl *f0 = NULL, *f1 = NULL;
    const Ty *pt = tv_trivial_pair_struct(w, "Pair2", w->Int64, &f0, &f1);
    IrB oracle = begin(w, "oracle", sig_ii_i(w), NULL);
    IrB opt = begin(w, "opt", sig_ii_i(w), NULL);
    IrValue *sa = irb_alloc_stack(&opt, pt, NULL);
    IrValue *init_v = OP(&opt, IR_STRUCT_OP, AT(.ty = pt), param(&opt, 0), param(&opt, 1));
    irb_store(&opt, init_v, sa, IR_F_TRIVIAL);
    IrValue *p0 = OP(&opt, IR_STRUCT_ELEMENT_ADDR_OP, AT(.decl = f0), sa);
    IrValue *p1 = OP(&opt, IR_STRUCT_ELEMENT_ADDR_OP, AT(.decl = f1), sa);
    IrValue *v0 = irb_load(&opt, p0, IR_F_TRIVIAL);
    IrValue *v1 = irb_load(&opt, p1, IR_F_TRIVIAL);
    IrValue *sum = bi_bin(&opt, "add_Int64", w->Int64, v0, v1);
    irb_store(&opt, sum, p0, IR_F_TRIVIAL);
    IrValue *fin = irb_load(&opt, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(&opt, sa);
    irb_return(&opt, OP(&opt, IR_STRUCT_EXTRACT_OP, AT(.decl = f0), fin));
    irb_return(&oracle, bi_bin(&oracle, "add_Int64", w->Int64, param(&oracle, 0), param(&oracle, 1)));
    oracle.f->stage = IR_CANONICAL;
    opt.f->stage = IR_CANONICAL;
    uint32_t before_n = tv_count_insts(opt.f);
    if (!ir_opt_func_with(w->m, opt.f, IR_OPT_ALL_OPT) || !ir_verify_func(w->m, opt.f)) {
        fprintf(stderr, "FAIL %s opt_sroa_struct: opt/verify failed\n", lname);
        stats->failed++; world_free(w); return false;
    }
    uint32_t after_n = tv_count_insts(opt.f);
    stats->insts_before += before_n;
    stats->insts_after += after_n;
    if (after_n >= before_n) {
        fprintf(stderr, "FAIL %s opt_sroa_struct: expected shrink (%u->%u)\n", lname, before_n, after_n);
        stats->failed++; world_free(w); return false;
    }
    stats->transformed++;
    TvResult r = tv_validate_with(w, oracle.f, opt.f, 32, 16, UINT64_C(0x77cc1234), TV_F_OPT_DEFAULT);
    stats->sym_proofs += r.sym_proofs;
    stats->bv_checks += r.bv_checks;
    stats->exec_runs += 16;
    if (!r.ok) {
        fprintf(stderr, "FAIL %s opt_sroa_struct: %s\n", lname, r.why);
        stats->failed++; world_free(w); return false;
    }
    stats->passed++;
    stats->idempotent_ok++;
    world_free(w);
    return true;
}

static bool verify_conv_oracles(TvSuiteStats *stats, OneLevel level) {
    bool ok = true;
    const char *lname = level == ONE_LEVEL_SIZE ? "-Osize" : "-O";
    for (int kind = 0; kind < 3; kind++) {
        stats->total++;
        World *w = world_new();
        tv_set_opt_level(w, level);
        const Ty *i8 = ty_builtin(w->cx, "Int8");
        const Ty *i32 = ty_builtin(w->cx, "Int32");
        const char *name = kind == 0 ? "opt_std_int_conv_zext"
                         : kind == 1 ? "opt_std_int_conv_neg_trap"
                         :             "opt_std_int_conv_narrow_trap";
        IrB oracle = begin(w, "oracle", sig_i_i(w), NULL);
        IrB opt = begin(w, "opt", sig_i_i(w), NULL);
        if (kind == 0) {
            const Dcl *u8_f = NULL, *u64_f = NULL;
            const Ty *u8 = tv_swift_value_struct(w, "UInt8", i8, &u8_f);
            const Ty *u64 = tv_swift_value_struct(w, "UInt64", w->Int64, &u64_f);
            const Ty *mt_u64 = meta_thin(w, u64);
            IrFunc *f = declare(w, "$sSUss17FixedWidthIntegerRzrlEyxqd__cSzRd__lufC", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(u64, IR_INDIRECT_IN), slot(u8, IR_INDIRECT_IN_GUARANTEED), slot(mt_u64, IR_IN_TRIVIAL)},
            }), NULL);
            IrValue *src_b = bi_un(&opt, "trunc_Int64_Int8", i8, param(&opt, 0));
            IrValue *src_a = irb_alloc_stack(&opt, u8, NULL);
            IrValue *dst_a = irb_alloc_stack(&opt, u64, NULL);
            irb_store(&opt, OP(&opt, IR_STRUCT_OP, AT(.ty = u8), src_b), src_a, IR_F_TRIVIAL);
            CALL(&opt, f, dst_a, src_a, irb_metatype(&opt, mt_u64));
            IrValue *lv = irb_load(&opt, dst_a, IR_F_TRIVIAL);
            irb_dealloc_stack(&opt, dst_a);
            irb_dealloc_stack(&opt, src_a);
            irb_return(&opt, OP(&opt, IR_STRUCT_EXTRACT_OP, AT(.decl = u64_f), lv));
            irb_return(&oracle, bi_un(&oracle, "zext_Int8_Int64", w->Int64,
                                      bi_un(&oracle, "trunc_Int64_Int8", i8, param(&oracle, 0))));
        } else if (kind == 1) {
            const Dcl *si_f = NULL, *u64_f = NULL;
            const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
            const Ty *u64 = tv_swift_value_struct(w, "UInt64", w->Int64, &u64_f);
            const Ty *mt_u64 = meta_thin(w, u64);
            IrFunc *f = declare(w, "$sSUss17FixedWidthIntegerRzrlEyxqd__cSzRd__lufC", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(u64, IR_INDIRECT_IN), slot(si, IR_INDIRECT_IN_GUARANTEED), slot(mt_u64, IR_IN_TRIVIAL)},
            }), NULL);
            IrValue *src_a = irb_alloc_stack(&opt, si, NULL);
            IrValue *dst_a = irb_alloc_stack(&opt, u64, NULL);
            irb_store(&opt, OP(&opt, IR_STRUCT_OP, AT(.ty = si), param(&opt, 0)), src_a, IR_F_TRIVIAL);
            CALL(&opt, f, dst_a, src_a, irb_metatype(&opt, mt_u64));
            IrValue *lv = irb_load(&opt, dst_a, IR_F_TRIVIAL);
            irb_dealloc_stack(&opt, dst_a);
            irb_dealloc_stack(&opt, src_a);
            irb_return(&opt, OP(&opt, IR_STRUCT_EXTRACT_OP, AT(.decl = u64_f), lv));
            IrValue *bad = bi_bin(&oracle, "cmp_slt_Int64", w->Int1, param(&oracle, 0), irb_int(&oracle, w->Int64, 0));
            irb_cond_fail(&oracle, bad, "negative value is not representable");
            irb_return(&oracle, param(&oracle, 0));
        } else {
            const Dcl *u32_f = NULL, *u8_f = NULL;
            const Ty *u32 = tv_swift_value_struct(w, "UInt32", i32, &u32_f);
            const Ty *u8 = tv_swift_value_struct(w, "UInt8", i8, &u8_f);
            const Ty *mt_u8 = meta_thin(w, u8);
            IrFunc *f = declare(w, "$sSUss17FixedWidthIntegerRzrlEyxqd__cSzRd__lufC", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(u8, IR_INDIRECT_IN), slot(u32, IR_INDIRECT_IN_GUARANTEED), slot(mt_u8, IR_IN_TRIVIAL)},
            }), NULL);
            IrValue *src_b = bi_un(&opt, "trunc_Int64_Int32", i32, param(&opt, 0));
            IrValue *src_a = irb_alloc_stack(&opt, u32, NULL);
            IrValue *dst_a = irb_alloc_stack(&opt, u8, NULL);
            irb_store(&opt, OP(&opt, IR_STRUCT_OP, AT(.ty = u32), src_b), src_a, IR_F_TRIVIAL);
            CALL(&opt, f, dst_a, src_a, irb_metatype(&opt, mt_u8));
            IrValue *lv = irb_load(&opt, dst_a, IR_F_TRIVIAL);
            irb_dealloc_stack(&opt, dst_a);
            irb_dealloc_stack(&opt, src_a);
            irb_return(&opt, bi_un(&opt, "zext_Int8_Int64", w->Int64,
                                   OP(&opt, IR_STRUCT_EXTRACT_OP, AT(.decl = u8_f), lv)));
            IrValue *s32 = bi_un(&oracle, "trunc_Int64_Int32", i32, param(&oracle, 0));
            IrValue *bad = bi_bin(&oracle, "cmp_ugt_Int32", w->Int1, s32, irb_int(&oracle, i32, 255));
            irb_cond_fail(&oracle, bad, "not enough bits to represent the passed value");
            irb_return(&oracle, bi_un(&oracle, "zext_Int8_Int64", w->Int64,
                                      bi_un(&oracle, "trunc_Int32_Int8", i8, s32)));
        }
        oracle.f->stage = IR_CANONICAL;
        opt.f->stage = IR_CANONICAL;
        uint32_t before_calls = count_op(opt.f, IR_APPLY_OP);
        uint32_t before_n = tv_count_insts(opt.f);
        if (!ir_opt_func_with(w->m, opt.f, IR_OPT_ALL_OPT) || !ir_verify_func(w->m, opt.f)) {
            fprintf(stderr, "FAIL %s %s: opt/verify failed\n", lname, name);
            stats->failed++; ok = false; world_free(w); continue;
        }
        uint32_t after_calls = count_op(opt.f, IR_APPLY_OP);
        uint32_t after_n = tv_count_insts(opt.f);
        stats->insts_before += before_n;
        stats->insts_after += after_n;
        if (after_calls >= before_calls) {
            fprintf(stderr, "FAIL %s %s: expected conv call elimination (%u->%u)\n",
                    lname, name, before_calls, after_calls);
            stats->failed++; ok = false; world_free(w); continue;
        }
        stats->transformed++;
        TvResult r = tv_validate_with(w, oracle.f, opt.f, 32, 16, UINT64_C(0x99bb1234) + (uint64_t)kind, TV_F_OPT_DEFAULT);
        stats->sym_proofs += r.sym_proofs;
        stats->bv_checks += r.bv_checks;
        stats->exec_runs += 16;
        if (!r.ok) {
            fprintf(stderr, "FAIL %s %s: %s\n", lname, name, r.why);
            stats->failed++; ok = false;
        } else {
            stats->passed++;
            stats->idempotent_ok++;
        }
        world_free(w);
    }
    return ok;
}

static bool verify_inline_oracles(TvSuiteStats *stats, OneLevel level) {
    bool ok = true;
    const char *lname = level == ONE_LEVEL_SIZE ? "-Osize" : "-O";
    for (int kind = 0; kind < 4; kind++) {
        stats->total++;
        World *w = world_new();
        tv_set_opt_level(w, level);
        const char *name = kind == 0 ? "opt_inline_single_block"
                         : kind == 1 ? "opt_inline_multiblock_if"
                         : kind == 2 ? "opt_inline_alloc_bal"
                         :             "opt_inline_rpo_diamond";
        IrB oracle = begin(w, "oracle", sig_ii_i(w), NULL);
        IrB opt = begin(w, "opt", sig_ii_i(w), NULL);
        if (kind == 0) {
            IrB hb = begin(w, "helper_mix", sig_ii_i(w), NULL);
            IrValue *t = bi_bin(&hb, "mul_Int64", w->Int64, param(&hb, 0), irb_int(&hb, w->Int64, 3));
            irb_return(&hb, bi_bin(&hb, "add_Int64", w->Int64, t, param(&hb, 1)));
            hb.f->stage = IR_CANONICAL;
            irb_return(&opt, CALL(&opt, hb.f, param(&opt, 0), param(&opt, 1)));
            IrValue *ot = bi_bin(&oracle, "mul_Int64", w->Int64, param(&oracle, 0), irb_int(&oracle, w->Int64, 3));
            irb_return(&oracle, bi_bin(&oracle, "add_Int64", w->Int64, ot, param(&oracle, 1)));
        } else if (kind == 1) {
            IrB hb = begin(w, "helper_max", sig_ii_i(w), NULL);
            IrBlock *t1 = irb_block(&hb), *e1 = irb_block(&hb), *j1 = irb_block(&hb);
            IrValue *jp1 = irb_param(&hb, j1, w->Int64, false, IR_NONE);
            irb_cond_br(&hb, bi_bin(&hb, "cmp_sgt_Int64", w->Int1, param(&hb, 0), param(&hb, 1)), t1, e1);
            irb_at(&hb, t1); irb_br(&hb, j1, (IrValue *[]){param(&hb, 0)}, 1);
            irb_at(&hb, e1); irb_br(&hb, j1, (IrValue *[]){param(&hb, 1)}, 1);
            irb_at(&hb, j1); irb_return(&hb, jp1);
            hb.f->stage = IR_CANONICAL;
            irb_return(&opt, CALL(&opt, hb.f, param(&opt, 0), param(&opt, 1)));
            IrBlock *t2 = irb_block(&oracle), *e2 = irb_block(&oracle), *j2 = irb_block(&oracle);
            IrValue *jp2 = irb_param(&oracle, j2, w->Int64, false, IR_NONE);
            irb_cond_br(&oracle, bi_bin(&oracle, "cmp_sgt_Int64", w->Int1, param(&oracle, 0), param(&oracle, 1)), t2, e2);
            irb_at(&oracle, t2); irb_br(&oracle, j2, (IrValue *[]){param(&oracle, 0)}, 1);
            irb_at(&oracle, e2); irb_br(&oracle, j2, (IrValue *[]){param(&oracle, 1)}, 1);
            irb_at(&oracle, j2); irb_return(&oracle, jp2);
        } else if (kind == 2) {
            IrB hb = begin(w, "helper_stk_bal", sig_ii_i(w), NULL);
            IrValue *sa = irb_alloc_stack(&hb, w->Int64, NULL);
            IrValue *v = bi_bin(&hb, "add_Int64", w->Int64, param(&hb, 0), param(&hb, 1));
            irb_store(&hb, v, sa, IR_F_TRIVIAL);
            IrValue *lv = irb_load(&hb, sa, IR_F_TRIVIAL);
            irb_dealloc_stack(&hb, sa);
            irb_return(&hb, lv);
            hb.f->stage = IR_CANONICAL;
            irb_return(&opt, CALL(&opt, hb.f, param(&opt, 0), param(&opt, 1)));
            irb_return(&oracle, bi_bin(&oracle, "add_Int64", w->Int64, param(&oracle, 0), param(&oracle, 1)));
        } else {
            IrB hb = begin(w, "helper_rpo_diamond", sig_ii_i(w), NULL);
            /* Physical order [entry, join, then] tests RPO-based acyclic check. */
            IrValue *sa = irb_alloc_stack(&hb, w->Int64, NULL);
            irb_store(&hb, param(&hb, 1), sa, IR_F_TRIVIAL);
            IrValue *c2 = bi_bin(&hb, "cmp_sgt_Int64", w->Int1, param(&hb, 0), param(&hb, 1));
            IrBlock *join2 = irb_block(&hb);
            IrBlock *then2 = irb_block(&hb);
            irb_cond_br(&hb, c2, then2, join2);
            irb_at(&hb, join2);
            IrValue *res = irb_load(&hb, sa, IR_F_TRIVIAL);
            irb_dealloc_stack(&hb, sa);
            irb_return(&hb, res);
            irb_at(&hb, then2);
            irb_store(&hb, param(&hb, 0), sa, IR_F_TRIVIAL);
            irb_br(&hb, join2, NULL, 0);
            hb.f->stage = IR_CANONICAL;
            irb_return(&opt, CALL(&opt, hb.f, param(&opt, 0), param(&opt, 1)));
            IrBlock *t2 = irb_block(&oracle), *e2 = irb_block(&oracle), *j2 = irb_block(&oracle);
            IrValue *jp2 = irb_param(&oracle, j2, w->Int64, false, IR_NONE);
            irb_cond_br(&oracle, bi_bin(&oracle, "cmp_sgt_Int64", w->Int1, param(&oracle, 0), param(&oracle, 1)), t2, e2);
            irb_at(&oracle, t2); irb_br(&oracle, j2, (IrValue *[]){param(&oracle, 0)}, 1);
            irb_at(&oracle, e2); irb_br(&oracle, j2, (IrValue *[]){param(&oracle, 1)}, 1);
            irb_at(&oracle, j2); irb_return(&oracle, jp2);
        }
        oracle.f->stage = IR_CANONICAL;
        opt.f->stage = IR_CANONICAL;
        uint32_t before_calls = count_op(opt.f, IR_APPLY_OP);
        uint32_t before_n = tv_count_insts(opt.f);
        if (!ir_opt_func_with(w->m, opt.f, IR_OPT_ALL_OPT) || !ir_verify_func(w->m, opt.f)) {
            fprintf(stderr, "FAIL %s %s: opt/verify failed\n", lname, name);
            stats->failed++; ok = false; world_free(w); continue;
        }
        uint32_t after_calls = count_op(opt.f, IR_APPLY_OP);
        uint32_t after_n = tv_count_insts(opt.f);
        stats->insts_before += before_n;
        stats->insts_after += after_n;
        bool expect_inline = (level != ONE_LEVEL_SIZE) || (kind == 0 || kind == 2);
        if (expect_inline && after_calls >= before_calls) {
            fprintf(stderr, "FAIL %s %s: expected inline call elimination (%u->%u)\n",
                    lname, name, before_calls, after_calls);
            stats->failed++; ok = false; world_free(w); continue;
        }
        if (!expect_inline && after_calls != before_calls) {
            fprintf(stderr, "FAIL %s %s: unexpected inline at -Osize (%u->%u)\n",
                    lname, name, before_calls, after_calls);
            stats->failed++; ok = false; world_free(w); continue;
        }
        if (expect_inline) stats->transformed++;
        TvResult r = expect_inline
            ? tv_validate_with(w, oracle.f, opt.f, 32, 16, UINT64_C(0x55aa1234) + (uint64_t)kind, TV_F_OPT_DEFAULT)
            : (TvResult){.ok = true};
        stats->sym_proofs += r.sym_proofs;
        stats->bv_checks += r.bv_checks;
        stats->exec_runs += 16;
        if (!r.ok) {
            fprintf(stderr, "FAIL %s %s: %s\n", lname, name, r.why);
            stats->failed++; ok = false;
        } else {
            stats->passed++;
            stats->idempotent_ok++;
        }
        world_free(w);
    }
    return ok;
}

static bool verify_spec_oracles(TvSuiteStats *stats, OneLevel level) {
    bool ok = true;
    const char *lname = level == ONE_LEVEL_SIZE ? "-Osize" : "-O";
    for (int kind = 0; kind < 5; kind++) {
        stats->total++;
        World *w = world_new();
        tv_set_opt_level(w, level);
        const char *name =
            kind == 0 ? "opt_spec_bool_and_inline" :
            kind == 1 ? "opt_spec_bool_or_inline" :
            kind == 2 ? "opt_spec_bool_and_trap_short" :
            kind == 3 ? "opt_spec_bool_or_trap_short" :
                        "opt_spec_bool_and_throwing_kept";
        bool is_and = (kind == 0 || kind == 2 || kind == 4);
        bool is_trap = (kind == 2 || kind == 3);
        bool is_throwing = (kind == 4);

        const Dcl *sb_f = NULL;
        const Ty *sb = tv_swift_value_struct(w, "Bool", w->Int1, &sb_f);
        const Ty *mt_sb = meta_thin(w, sb);
        const IrSig *fn_sig = make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
        });
        const IrSig *rhs_sig = make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(sb, IR_OUT_TRIVIAL)},
            .error = slot(w->Error, IR_OUT_OWNED)
        });
        IrB rb = begin(w, is_trap ? "rhs_trap" : "rhs_pure", rhs_sig, NULL);
        if (is_trap) {
            IrValue *neg = bi_bin(&rb, "cmp_slt_Int64", w->Int1, param(&rb, 0), irb_int(&rb, w->Int64, 0));
            irb_cond_fail(&rb, neg, "rhs trap");
        }
        IrValue *eq = bi_bin(&rb, "cmp_eq_Int64", w->Int1, param(&rb, 0), irb_int(&rb, w->Int64, 42));
        irb_return(&rb, OP(&rb, IR_STRUCT_OP, AT(.ty = sb), eq));
        rb.f->stage = IR_CANONICAL;

        const IrSig *cl_sig = make_sig(w, &(SigText){
            .rep = IR_REP_THICK,
            .noescape = true,
            .results = {slot(sb, IR_OUT_TRIVIAL)},
            .error = slot(w->Error, IR_OUT_OWNED)
        });
        const Ty *cl_ty = ty_lfunc(w->cx, cl_sig);
        const IrSig *op_sig = make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(sb, IR_IN_TRIVIAL), slot(cl_ty, IR_IN_GUARANTEED), slot(mt_sb, IR_IN_TRIVIAL)},
            .results = {slot(sb, IR_OUT_TRIVIAL)},
            .error = slot(w->Error, IR_OUT_OWNED)
        });
        IrFunc *bool_op = declare(w, is_and ? "$sSb2aaoiyS2b_SbyKXKtKFZ" : "$sSb2oooiyS2b_SbyKXKtKFZ", op_sig, NULL);

        IrB opt = begin(w, "opt", fn_sig, NULL);
        IrValue *lhs = OP(&opt, IR_STRUCT_OP, AT(.ty = sb), param(&opt, 0));
        IrValue *fref = irb_func_ref(&opt, rb.f);
        IrValue *cap = param(&opt, 1);
        IrValue *pa = irb_partial_apply(&opt, fref, NULL, NULL, &cap, 1, cl_sig, true);
        IrValue *mt = irb_metatype(&opt, mt_sb);
        IrValue *res_b = NULL;
        if (is_throwing) {
            IrBlock *nrm = irb_block(&opt), *errb = irb_block(&opt);
            IrValue *nv = irb_param(&opt, nrm, sb, false, IR_NONE);
            IrValue *ev = irb_param(&opt, errb, w->Error, false, IR_OWNED);
            IrValue *args[3] = {lhs, pa, mt};
            irb_try_apply(&opt, irb_func_ref(&opt, bool_op), NULL, args, 3, 0, nrm, errb);
            irb_at(&opt, errb);
            irb_destroy(&opt, ev);
            irb_dealloc_stack(&opt, pa);
            irb_return(&opt, irb_int(&opt, w->Int64, -1));
            irb_at(&opt, nrm);
            res_b = nv;
        } else {
            res_b = OP(&opt, IR_APPLY_OP, AT(.flags = IR_F_NOTHROW),
                       irb_func_ref(&opt, bool_op), lhs, pa, mt);
        }
        irb_dealloc_stack(&opt, pa);
        IrValue *bit = OP(&opt, IR_STRUCT_EXTRACT_OP, AT(.decl = sb_f), res_b);
        irb_return(&opt, bi_un(&opt, "zext_Int1_Int64", w->Int64, bit));
        opt.f->stage = IR_CANONICAL;

        IrB oracle = begin(w, "oracle", fn_sig, NULL);
        IrBlock *b_rhs = irb_block(&oracle), *b_short = irb_block(&oracle), *b_join = irb_block(&oracle);
        IrValue *jp = irb_param(&oracle, b_join, w->Int1, false, IR_NONE);
        if (is_and) irb_cond_br(&oracle, param(&oracle, 0), b_rhs, b_short);
        else irb_cond_br(&oracle, param(&oracle, 0), b_short, b_rhs);
        irb_at(&oracle, b_short);
        irb_br(&oracle, b_join, (IrValue *[]){param(&oracle, 0)}, 1);
        irb_at(&oracle, b_rhs);
        if (is_trap) {
            IrValue *neg = bi_bin(&oracle, "cmp_slt_Int64", w->Int1, param(&oracle, 1), irb_int(&oracle, w->Int64, 0));
            irb_cond_fail(&oracle, neg, "rhs trap");
        }
        IrValue *oeq = bi_bin(&oracle, "cmp_eq_Int64", w->Int1, param(&oracle, 1), irb_int(&oracle, w->Int64, 42));
        irb_br(&oracle, b_join, (IrValue *[]){oeq}, 1);
        irb_at(&oracle, b_join);
        irb_return(&oracle, bi_un(&oracle, "zext_Int1_Int64", w->Int64, jp));
        oracle.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, rb.f) || !ir_verify_func(w->m, opt.f) || !ir_verify_func(w->m, oracle.f)) {
            fprintf(stderr, "FAIL %s %s: initial verify failed\n", lname, name);
            print_refusals(w, 0);
            stats->failed++; ok = false; world_free(w); continue;
        }
        uint32_t before_calls = count_op(opt.f, IR_APPLY_OP);
        uint32_t before_n = tv_count_insts(opt.f);
        if (!ir_opt_func_with(w->m, opt.f, IR_OPT_ALL_OPT) || !ir_verify_func(w->m, opt.f)) {
            fprintf(stderr, "FAIL %s %s: opt/verify failed\n", lname, name);
            print_refusals(w, 0);
            stats->failed++; ok = false; world_free(w); continue;
        }
        uint32_t after_calls = count_op(opt.f, IR_APPLY_OP);
        uint32_t after_n = tv_count_insts(opt.f);
        stats->insts_before += before_n;
        stats->insts_after += after_n;

        bool expect_xform = (level == ONE_LEVEL_SPEED) && !is_throwing;
        if (expect_xform && after_calls >= before_calls) {
            fprintf(stderr, "FAIL %s %s: expected Bool op elimination (%u->%u)\n",
                    lname, name, before_calls, after_calls);
            stats->failed++; ok = false; world_free(w); continue;
        }
        if (!expect_xform && after_calls != before_calls) {
            fprintf(stderr, "FAIL %s %s: unexpected rewrite (%u->%u)\n",
                    lname, name, before_calls, after_calls);
            stats->failed++; ok = false; world_free(w); continue;
        }
        if (expect_xform) stats->transformed++;
        TvResult r = expect_xform
            ? tv_validate_with(w, oracle.f, opt.f, 32, 16, UINT64_C(0x14650000) + (uint64_t)kind, TV_F_OPT_DEFAULT)
            : (TvResult){.ok = true};
        stats->sym_proofs += r.sym_proofs;
        stats->bv_checks += r.bv_checks;
        stats->exec_runs += 16;
        if (!r.ok) {
            fprintf(stderr, "FAIL %s %s: %s\n", lname, name, r.why);
            stats->failed++; ok = false;
        } else {
            stats->passed++;
            stats->idempotent_ok++;
        }
        world_free(w);
    }
    return ok;
}

static const OptHandCase opt_hand_cases[] = {
    {"opt_cf_arith_fold",           IR_OPT_ALL_OPT, true,  true,  false, sig_v_i,         oh_cf_arith_fold},
    {"opt_cf_alg_ident",            IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_cf_alg_ident},
    {"opt_cf_cmp_reflex",           IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_cf_cmp_reflex},
    {"opt_cf_conv_bits_narrow",     IR_OPT_ALL_OPT, true,  true,  false, sig_v_i,         oh_cf_conv_bits_narrow},
    {"opt_cf_ovf_const_ok",         IR_OPT_ALL_OPT, true,  true,  false, sig_v_i,         oh_cf_ovf_const_ok},
    {"opt_cf_ovf_const_trap",       IR_OPT_ALL_OPT, true,  true,  false, sig_v_i,         oh_cf_ovf_const_trap},
    {"opt_cf_ovf_ident",            IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_cf_ovf_ident},
    {"opt_cf_div_trap_kept",        IR_OPT_ALL_OPT, false, false, false, sig_v_i,         oh_cf_div_trap_kept},
    {"opt_cf_cond_fail_0",          IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_cf_cond_fail_0},
    {"opt_cf_cond_fail_1_kept",     IR_OPT_ALL_OPT, false, false, false, sig_i_i,         oh_cf_cond_fail_1_kept},
    {"opt_cf_tuple_struct_extract", IR_OPT_ALL_OPT, true,  true,  false, sig_ii_i,        oh_cf_tuple_struct_extract},
    {"opt_cf_select_enum",          IR_OPT_ALL_OPT, true,  true,  false, sig_v_i,         oh_cf_select_enum},
    {"opt_cfg_const_cond_br_t",     IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_cfg_const_cond_br_t},
    {"opt_cfg_const_cond_br_f",     IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_cfg_const_cond_br_f},
    {"opt_cfg_same_target",         IR_OPT_ALL_OPT, true,  true,  false, sig_i1i_i,       oh_cfg_same_target},
    {"opt_cfg_scope_pinned_kept",   IR_OPT_ALL_OPT, false, false, false, sig_i_i,         oh_cfg_scope_pinned_kept},
    {"opt_stack_fwd_load",          IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_stack_fwd_load},
    {"opt_stack_dse_overwrite",     IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_stack_dse_overwrite},
    {"opt_stack_barrier_call",      IR_OPT_ALL_OPT, false, false, false, sig_v_i,         oh_stack_barrier_call},
    {"opt_stack_escaping_kept",     IR_OPT_ALL_OPT, false, false, false, sig_i_i,         oh_stack_escaping_kept},
    {"opt_stack_dealloc_dse",       IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_stack_dealloc_dse},
    {"opt_thread_empty_chain",      IR_OPT_ALL_OPT, true,  true,  false, sig_i_i,         oh_thread_empty_chain},
    {"opt_thread_param_perm",       IR_OPT_ALL_OPT, true,  true,  false, sig_ii_i,        oh_thread_param_perm},
    {"opt_thread_cond_br",          IR_OPT_ALL_OPT, true,  true,  false, sig_i1i_i,       oh_thread_cond_br},
    {"opt_thread_non_bij_kept",     IR_OPT_ALL_OPT, false, false, false, sig_ii_i,        oh_thread_non_bijection_kept},
    {"opt_std_lit_int_bool",        IR_OPT_ALL_OPT, true,  true,  true,  sig_v_i,         oh_std_lit_int_bool},
    {"opt_std_add_const_fold",      IR_OPT_ALL_OPT, true,  true,  true,  sig_v_i,         oh_std_add_const_fold},
    {"opt_std_add_ovf_trap",        IR_OPT_ALL_OPT, true,  true,  true,  sig_v_i,         oh_std_add_ovf_trap},
    {"opt_std_add_nonconst",        IR_OPT_ALL_OPT, true,  true,  true,  sig_si_si,       oh_std_add_nonconst},
    {"opt_std_bitwise_cmp_not",     IR_OPT_ALL_OPT, true,  true,  true,  sig_v_i,         oh_std_bitwise_cmp_not},
    {"opt_std_bool_not_param",      IR_OPT_ALL_OPT, true,  true,  true,  sig_sbool_sbool, oh_std_bool_not_param},
    {"opt_std_wrap_and_shift",      IR_OPT_ALL_OPT, true,  true,  true,  sig_i_i,         oh_std_wrap_and_shift},
    {"opt_std_shift_oob_kept",      IR_OPT_ALL_OPT, false, false, true,  sig_i_i,         oh_std_shift_oob_kept},
    {"opt_std_shift_alias_kept",    IR_OPT_ALL_OPT, false, false, true,  sig_si_inout2_i, oh_std_shift_alias_store_kept},
    {"opt_std_wrap_compound",       IR_OPT_ALL_OPT, true,  true,  true,  sig_ii_i,        oh_std_wrap_compound},
    {"opt_std_wrap_shifts",         IR_OPT_ALL_OPT, true,  true,  true,  sig_ii_i,        oh_std_wrap_shifts},
    {"opt_std_int_compound",        IR_OPT_ALL_OPT, true,  true,  true,  sig_ii_i,        oh_std_int_compound},
    {"opt_std_int_peoi_trap",       IR_OPT_ALL_OPT, true,  true,  true,  sig_ii_i,        oh_std_int_peoi_trap},
    {"opt_std_double_ops",          IR_OPT_ALL_OPT, true,  true,  true,  sig_ii_i,        oh_std_double_ops},
    {"opt_inline_recursive_kept",   IR_OPT_ALL_OPT, false, false, false, sig_i_i,         oh_inline_recursive_kept},
    {"opt_inline_alloc_unbal_kept", IR_OPT_ALL_OPT, false, false, true,  sig_i_i,         oh_inline_alloc_stack_unbalanced_kept},
    {"opt_hoist_big_const",         IR_OPT_ALL_OPT, false, false, false, sig_i_i,         oh_hoist_big_const},
};

bool tv_run_opt_handcrafted(OneLevel level, TvSuiteStats *stats) {
    memset(stats, 0, sizeof *stats);
    const char *lname = level == ONE_LEVEL_SIZE ? "-Osize" : "-O";
    const uint32_t n = (uint32_t)(sizeof opt_hand_cases / sizeof *opt_hand_cases);
    for (uint32_t i = 0; i < n; i++) {
        const OptHandCase *hc = &opt_hand_cases[i];
        stats->total++;
        World *w = world_new();
        tv_set_opt_level(w, level);
        const IrSig *sig = hc->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        hc->build(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        hc->build(w, &b1);
        b1.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, b0.f)) {
            fprintf(stderr, "FAIL %s %s: before failed ir_verify_func\n", lname, hc->name);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t before_n = tv_count_insts(b0.f);
        uint32_t before_calls = count_op(b0.f, IR_APPLY_OP);
        uint32_t before_cbr = count_op(b0.f, IR_COND_BR_OP);
        uint32_t mask = hc->pass_mask ? hc->pass_mask : ir_opt_default_mask(w->m);
        if (!ir_opt_func_with(w->m, b1.f, mask) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL %s %s: after failed ir_opt_func_with/ir_verify_func\n", lname, hc->name);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t after_n = tv_count_insts(b1.f);
        uint32_t after_calls = count_op(b1.f, IR_APPLY_OP);
        uint32_t after_cbr = count_op(b1.f, IR_COND_BR_OP);
        stats->insts_before += before_n;
        stats->insts_after += after_n;
        bool changed = (after_n < before_n) || (after_calls < before_calls) || (after_cbr < before_cbr);
        if (changed) stats->transformed++;

        TvResult r = tv_validate_with(w, b0.f, b1.f, 32, 16, UINT64_C(0x2468ace0) + i, TV_F_OPT_DEFAULT);
        stats->sym_proofs += r.sym_proofs;
        stats->bv_checks += r.bv_checks;
        stats->exec_runs += 16;

        if (!r.ok) {
            fprintf(stderr, "FAIL %s %s: %s\n", lname, hc->name, r.why);
            stats->failed++;
            world_free(w);
            continue;
        }
        bool expect = (level == ONE_LEVEL_SIZE) ? hc->expect_change_osize : hc->expect_change_o;
        if (expect && !changed) {
            fprintf(stderr, "FAIL %s %s: expected transform (insts %u->%u, calls %u->%u)\n",
                    lname, hc->name, before_n, after_n, before_calls, after_calls);
            stats->failed++;
            world_free(w);
            continue;
        }
        if (hc->check_call_removed && !expect && after_calls != before_calls) {
            fprintf(stderr, "FAIL %s %s: expected call preserved (calls %u->%u)\n",
                    lname, hc->name, before_calls, after_calls);
            stats->failed++;
            world_free(w);
            continue;
        }

        /* Idempotence check */
        if (!ir_opt_func_with(w->m, b1.f, mask) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL %s %s: second pass failed verify\n", lname, hc->name);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t after2_n = tv_count_insts(b1.f);
        TvResult r2 = tv_validate_with(w, b0.f, b1.f, 16, 8, UINT64_C(0xeca86420) + i, TV_F_OPT_DEFAULT);
        if (!r2.ok || after2_n != after_n) {
            fprintf(stderr, "FAIL %s %s: not idempotent (%u->%u, %s)\n",
                    lname, hc->name, after_n, after2_n, r2.why);
            stats->failed++;
            world_free(w);
            continue;
        }
        stats->idempotent_ok++;
        stats->passed++;
        world_free(w);
    }
    (void)verify_inline_oracles(stats, level);
    (void)verify_sroa_oracle(stats, level);
    (void)verify_conv_oracles(stats, level);
    (void)verify_spec_oracles(stats, level);
    return stats->failed == 0;
}

/* ---- 10 Planted-bug negative tests targeting -O passes ---- */

static void opb_fold_trap_sdiv_b(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "sdiv_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 0)));
}
static void opb_fold_trap_sdiv_a(World *w, IrB *b) {
    irb_return(b, irb_int(b, w->Int64, 0)); /* unsound: folded trapping sdiv by 0 */
}

static void opb_fold_trap_srem_b(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "srem_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 0)));
}
static void opb_fold_trap_srem_a(World *w, IrB *b) {
    irb_return(b, irb_int(b, w->Int64, 0)); /* unsound: folded trapping srem by 0 */
}

static void opb_drop_cond_fail_1_b(World *w, IrB *b) {
    irb_cond_fail(b, irb_int(b, w->Int1, 1), "always");
    irb_return(b, param(b, 0));
}
static void opb_drop_cond_fail_1_a(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 0)); /* unsound: dropped cond_fail(1) */
}

static void opb_fwd_across_call_b(World *w, IrB *b) {
    IrFunc *mut = declare(w, "mutate_inout", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT)}
    }), NULL);
    irb_store(b, irb_int(b, w->Int64, 1), param(b, 0), IR_F_TRIVIAL);
    CALL(b, mut, param(b, 0));
    irb_return(b, irb_load(b, param(b, 0), IR_F_TRIVIAL));
}
static void opb_fwd_across_call_a(World *w, IrB *b) {
    IrFunc *mut = declare(w, "mutate_inout", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT)}
    }), NULL);
    irb_store(b, irb_int(b, w->Int64, 1), param(b, 0), IR_F_TRIVIAL);
    CALL(b, mut, param(b, 0));
    irb_return(b, irb_int(b, w->Int64, 1)); /* unsound: forwarded 1 across mutating call! */
}

static void opb_thread_drop_arg_b(World *w, IrB *b) {
    IrBlock *fwd = irb_block(b), *dst = irb_block(b);
    IrValue *fp0 = irb_param(b, fwd, w->Int64, false, IR_NONE);
    IrValue *fp1 = irb_param(b, fwd, w->Int64, false, IR_NONE);
    IrValue *dp0 = irb_param(b, dst, w->Int64, false, IR_NONE);
    IrValue *dp1 = irb_param(b, dst, w->Int64, false, IR_NONE);
    irb_br(b, fwd, (IrValue *[]){param(b, 0), param(b, 1)}, 2);
    irb_at(b, fwd);
    irb_br(b, dst, (IrValue *[]){fp1, fp0}, 2);
    irb_at(b, dst);
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, dp0, dp1));
}
static void opb_thread_drop_arg_a(World *w, IrB *b) {
    IrBlock *dst = irb_block(b);
    IrValue *dp0 = irb_param(b, dst, w->Int64, false, IR_NONE);
    IrValue *dp1 = irb_param(b, dst, w->Int64, false, IR_NONE);
    irb_br(b, dst, (IrValue *[]){param(b, 0), param(b, 0)}, 2); /* unsound: dropped param(1)! */
    irb_at(b, dst);
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, dp0, dp1));
}

static void opb_wrong_ovf_tuple_b(World *w, IrB *b) {
    IrValue *t = ovf_tuple_op(w, b, "sadd_with_overflow_Int64", w->Int64,
                              irb_int(b, w->Int64, INT64_MAX), irb_int(b, w->Int64, 1));
    irb_cond_fail(b, irb_elem(b, t, 1), "overflow");
    irb_return(b, irb_elem(b, t, 0));
}
static void opb_wrong_ovf_tuple_a(World *w, IrB *b) {
    const Ty *tt = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int1}}, 2);
    IrValue *t = OP(b, IR_TUPLE_OP, AT(.ty = tt), irb_int(b, w->Int64, INT64_MIN), irb_int(b, w->Int1, 0));
    irb_cond_fail(b, irb_elem(b, t, 1), "overflow"); /* unsound: wrong overflow flag 0 */
    irb_return(b, irb_elem(b, t, 0));
}

static void opb_drop_ovf_cond_fail_b(World *w, IrB *b) {
    IrValue *t = ovf_tuple_op(w, b, "smul_with_overflow_Int64", w->Int64, param(b, 0), param(b, 1));
    irb_cond_fail(b, irb_elem(b, t, 1), "arithmetic overflow");
    irb_return(b, irb_elem(b, t, 0));
}
static void opb_drop_ovf_cond_fail_a(World *w, IrB *b) {
    IrValue *t = ovf_tuple_op(w, b, "smul_with_overflow_Int64", w->Int64, param(b, 0), param(b, 1));
    irb_return(b, irb_elem(b, t, 0)); /* unsound: dropped cond_fail on trapping multiply */
}

static void opb_wrong_cfg_fold_b(World *w, IrB *b) {
    IrBlock *yes = irb_block(b), *no = irb_block(b);
    irb_cond_br(b, irb_int(b, w->Int1, 0), yes, no);
    irb_at(b, yes);
    irb_return(b, irb_int(b, w->Int64, 1));
    irb_at(b, no);
    irb_return(b, irb_int(b, w->Int64, 2));
}
static void opb_wrong_cfg_fold_a(World *w, IrB *b) {
    IrBlock *yes = irb_block(b);
    irb_br(b, yes, NULL, 0);
    irb_at(b, yes);
    irb_return(b, irb_int(b, w->Int64, 1)); /* unsound: folded to wrong arm */
}

static void opb_wrong_select_enum_b(World *w, IrB *b) {
    IrValue *e = irb_enum(b, w->Choice, w->case_none, NULL);
    IrCase cases[3] = {{.decl = w->case_one}, {.decl = w->case_num}, {.is_default = true}};
    irb_return(b, OP(b, IR_SELECT_ENUM_OP, AT(.cases = cases, .case_count = 3, .ty = w->Int64),
                     e, irb_int(b, w->Int64, 11), irb_int(b, w->Int64, 22), irb_int(b, w->Int64, 33)));
}
static void opb_wrong_select_enum_a(World *w, IrB *b) {
    irb_return(b, irb_int(b, w->Int64, 11)); /* unsound: wrong enum arm */
}

static void opb_std_shift_oob_b(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    IrValue *sa = irb_alloc_stack(b, si, NULL);
    IrValue *sc = irb_alloc_stack(b, si, NULL);
    IrValue *so = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 0)), sa, IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), irb_int(b, w->Int64, 64)), sc, IR_F_TRIVIAL);
    const Dcl *m_shl = tv_swift_method(w, "<<");
    IrValue *wm = make_witness_bin_addr(w, b, m_shl, si);
    op(b, IR_APPLY_OP, (IrAttrs){0}, 5, (IrValue *[]){wm, so, sa, sc, irb_metatype(b, mt_si)});
    IrValue *v = irb_load(b, so, IR_F_TRIVIAL);
    irb_dealloc_stack(b, so);
    irb_dealloc_stack(b, sc);
    irb_dealloc_stack(b, sa);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), v));
}
static void opb_std_shift_oob_a(World *w, IrB *b) {
    irb_return(b, irb_int(b, w->Int64, 0)); /* unsound: lowered out-of-range shift */
}

static void opb_drop_trap_before_store_b(World *w, IrB *b) {
    IrValue *neg = bi_bin(b, "cmp_slt_Int64", w->Int1, param(b, 0), irb_int(b, w->Int64, 0));
    irb_cond_fail(b, neg, "bounds");
    CALL(b, fn_obs_i(w, "obs_i"), param(b, 0));
    irb_return(b, param(b, 0));
}
static void opb_drop_trap_before_store_a(World *w, IrB *b) {
    CALL(b, fn_obs_i(w, "obs_i"), param(b, 0));
    irb_return(b, param(b, 0)); /* unsound: observable call now executes when negative */
}

static void opb_wrong_copy_thread_swap_b(World *w, IrB *b) {
    IrBlock *fwd = irb_block(b), *dst = irb_block(b);
    IrValue *fp0 = irb_param(b, fwd, w->Int64, false, IR_NONE);
    IrValue *fp1 = irb_param(b, fwd, w->Int64, false, IR_NONE);
    IrValue *dp0 = irb_param(b, dst, w->Int64, false, IR_NONE);
    IrValue *dp1 = irb_param(b, dst, w->Int64, false, IR_NONE);
    irb_br(b, fwd, (IrValue *[]){param(b, 0), param(b, 1)}, 2);
    irb_at(b, fwd);
    irb_br(b, dst, (IrValue *[]){fp1, fp0}, 2);
    irb_at(b, dst);
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, dp0, dp1));
}
static void opb_wrong_copy_thread_swap_a(World *w, IrB *b) {
    IrBlock *dst = irb_block(b);
    IrValue *dp0 = irb_param(b, dst, w->Int64, false, IR_NONE);
    IrValue *dp1 = irb_param(b, dst, w->Int64, false, IR_NONE);
    irb_br(b, dst, (IrValue *[]){param(b, 0), param(b, 1)}, 2); /* unsound: forgot permutation swap */
    irb_at(b, dst);
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, dp0, dp1));
}

static void opb_unsound_dse_escaping_b(World *w, IrB *b) {
    IrFunc *takes = declare(w, "takes_addr", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT)}
    }), NULL);
    irb_store(b, irb_int(b, w->Int64, 7), param(b, 0), IR_F_TRIVIAL);
    CALL(b, takes, param(b, 0));
    irb_return(b, irb_load(b, param(b, 0), IR_F_TRIVIAL));
}
static void opb_unsound_dse_escaping_a(World *w, IrB *b) {
    IrFunc *takes = declare(w, "takes_addr", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT)}
    }), NULL);
    /* Unsound: eliminated store to escaping param before call */
    CALL(b, takes, param(b, 0));
    irb_return(b, irb_load(b, param(b, 0), IR_F_TRIVIAL));
}

static void opb_wrong_sdiv_ident_b(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "sdiv_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, -1)));
}
static void opb_wrong_sdiv_ident_a(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, irb_int(b, w->Int64, 0), param(b, 0))); /* misses INT64_MIN / -1 trap */
}

static void opb_wrong_shift_width_b(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "ashr_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 1)));
}
static void opb_wrong_shift_width_a(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "lshr_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 1))); /* unsound: logical vs arithmetic */
}


static void opb_std_u64_shr_signed_b(World *w, IrB *b) {
    const Dcl *su_f = NULL;
    const Ty *su = tv_swift_value_struct(w, "UInt64", w->Int64, &su_f);
    const Ty *mt_su = meta_thin(w, su);
    IrFunc *f = declare(w, "$ss6UInt64V3aggoiyA2B_ABtFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(su, IR_IN_TRIVIAL), slot(su, IR_IN_TRIVIAL), slot(mt_su, IR_IN_TRIVIAL)},
        .results = {slot(su, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *r = CALL(b, f, OP(b, IR_STRUCT_OP, AT(.ty = su), param(b, 0)),
                      OP(b, IR_STRUCT_OP, AT(.ty = su), param(b, 1)), irb_metatype(b, mt_su));
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = su_f), r));
}
static void opb_std_u64_shr_signed_a(World *w, IrB *b) {
    IrValue *m = bi_bin(b, "and_Int64", w->Int64, param(b, 1), irb_int(b, w->Int64, 63));
    irb_return(b, bi_bin(b, "ashr_Int64", w->Int64, param(b, 0), m));
}

static void opb_std_wrap_add_traps_b(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    IrFunc *f = declare(w, "$ss17FixedWidthIntegerPsE3apeoiyyxz_xtFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_INDIRECT_INOUT), slot(si, IR_INDIRECT_INOUT), slot(mt_si, IR_IN_TRIVIAL)},
    }), NULL);
    IrValue *sa = irb_alloc_stack(b, si, NULL), *sc = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 0)), sa, IR_F_TRIVIAL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 1)), sc, IR_F_TRIVIAL);
    CALL(b, f, sa, sc, irb_metatype(b, mt_si));
    IrValue *v = irb_load(b, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(b, sc); irb_dealloc_stack(b, sa);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), v));
}
static void opb_std_wrap_add_traps_a(World *w, IrB *b) {
    IrValue *t = ovf_tuple_op(w, b, "sadd_with_overflow_Int64", w->Int64, param(b, 0), param(b, 1));
    irb_cond_fail(b, irb_elem(b, t, 1), "arithmetic overflow");
    irb_return(b, irb_elem(b, t, 0));
}

static void opb_std_double_add_sub_b(World *w, IrB *b) {
    const Ty *fp64 = ty_builtin(w->cx, "FPIEEE64");
    const Dcl *sd_f = NULL;
    const Ty *sd = tv_swift_value_struct(w, "Double", fp64, &sd_f);
    const Ty *mt_sd = meta_thin(w, sd);
    IrFunc *f = declare(w, "$sSd2peoiyySdz_SdtFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sd, IR_INDIRECT_INOUT), slot(sd, IR_IN_TRIVIAL), slot(mt_sd, IR_IN_TRIVIAL)},
    }), NULL);
    IrValue *sa = irb_alloc_stack(b, sd, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = sd), bi_un(b, "bitcast_Int64_FPIEEE64", fp64, param(b, 0))), sa, IR_F_TRIVIAL);
    CALL(b, f, sa, OP(b, IR_STRUCT_OP, AT(.ty = sd), bi_un(b, "bitcast_Int64_FPIEEE64", fp64, param(b, 1))), irb_metatype(b, mt_sd));
    IrValue *v = irb_load(b, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(b, sa);
    irb_return(b, bi_un(b, "bitcast_FPIEEE64_Int64", w->Int64, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = sd_f), v)));
}
static void opb_std_double_add_sub_a(World *w, IrB *b) {
    const Ty *fp64 = ty_builtin(w->cx, "FPIEEE64");
    IrValue *x = bi_un(b, "bitcast_Int64_FPIEEE64", fp64, param(b, 0));
    IrValue *y = bi_un(b, "bitcast_Int64_FPIEEE64", fp64, param(b, 1));
    irb_return(b, bi_un(b, "bitcast_FPIEEE64_Int64", w->Int64, bi_bin(b, "fsub_FPIEEE64", fp64, x, y)));
}

static void opb_std_int_peoi_drop_trap_b(World *w, IrB *b) {
    const Dcl *si_f = NULL;
    const Ty *si = tv_swift_value_struct(w, "Int", w->Int64, &si_f);
    const Ty *mt_si = meta_thin(w, si);
    IrFunc *f = declare(w, "$sSi2peoiyySiz_SitFZ", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(si, IR_INDIRECT_INOUT), slot(si, IR_IN_TRIVIAL), slot(mt_si, IR_IN_TRIVIAL)},
    }), NULL);
    IrValue *sa = irb_alloc_stack(b, si, NULL);
    irb_store(b, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 0)), sa, IR_F_TRIVIAL);
    CALL(b, f, sa, OP(b, IR_STRUCT_OP, AT(.ty = si), param(b, 1)), irb_metatype(b, mt_si));
    IrValue *v = irb_load(b, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(b, sa);
    irb_return(b, OP(b, IR_STRUCT_EXTRACT_OP, AT(.decl = si_f), v));
}
static void opb_std_int_peoi_drop_trap_a(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "add_Int64", w->Int64, param(b, 0), param(b, 1)));
}

static void opb_inline_swap_args_b(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, param(b, 0), param(b, 1)));
}
static void opb_inline_swap_args_a(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "sub_Int64", w->Int64, param(b, 1), param(b, 0)));
}

static void opb_conv_drop_neg_trap_b(World *w, IrB *b) {
    IrValue *bad = bi_bin(b, "cmp_slt_Int64", w->Int1, param(b, 0), irb_int(b, w->Int64, 0));
    irb_cond_fail(b, bad, "negative value is not representable");
    irb_return(b, param(b, 0));
}
static void opb_conv_drop_neg_trap_a(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 0)); /* unsound: dropped negative trap on UInt64(Int) */
}

static void opb_conv_drop_narrow_trap_b(World *w, IrB *b) {
    const Ty *i8 = ty_builtin(w->cx, "Int8");
    IrValue *bad = bi_bin(b, "cmp_ugt_Int64", w->Int1, param(b, 0), irb_int(b, w->Int64, 255));
    irb_cond_fail(b, bad, "not enough bits");
    irb_return(b, bi_un(b, "zext_Int8_Int64", w->Int64, bi_un(b, "trunc_Int64_Int8", i8, param(b, 0))));
}
static void opb_conv_drop_narrow_trap_a(World *w, IrB *b) {
    const Ty *i8 = ty_builtin(w->cx, "Int8");
    irb_return(b, bi_un(b, "zext_Int8_Int64", w->Int64, bi_un(b, "trunc_Int64_Int8", i8, param(b, 0))));
}

static void opb_sroa_swap_fields_b(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 0));
}
static void opb_sroa_swap_fields_a(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 1)); /* unsound: swapped field 0 and field 1 during SROA */
}

static void opb_hoist_wrong_const_b(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "mul_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, INT64_C(0x5851f42d4c957f2d))));
}
static void opb_hoist_wrong_const_a(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "mul_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, INT64_C(0x5851f42d4c957f2c))));
}

static void opb_spec_bool_and_eager_b(World *w, IrB *b) {
    IrBlock *br = irb_block(b), *bs = irb_block(b), *bj = irb_block(b);
    IrValue *jp = irb_param(b, bj, w->Int1, false, IR_NONE);
    irb_cond_br(b, param(b, 0), br, bs);
    irb_at(b, bs);
    irb_br(b, bj, (IrValue *[]){param(b, 0)}, 1);
    irb_at(b, br);
    irb_cond_fail(b, bi_bin(b, "cmp_slt_Int64", w->Int1, param(b, 1), irb_int(b, w->Int64, 0)), "trap");
    irb_br(b, bj, (IrValue *[]){bi_bin(b, "cmp_eq_Int64", w->Int1, param(b, 1), irb_int(b, w->Int64, 42))}, 1);
    irb_at(b, bj);
    irb_return(b, bi_un(b, "zext_Int1_Int64", w->Int64, jp));
}
static void opb_spec_bool_and_eager_a(World *w, IrB *b) {
    /* Unsound: evaluates trapping RHS even when lhs is false. */
    irb_cond_fail(b, bi_bin(b, "cmp_slt_Int64", w->Int1, param(b, 1), irb_int(b, w->Int64, 0)), "trap");
    IrValue *eq = bi_bin(b, "cmp_eq_Int64", w->Int1, param(b, 1), irb_int(b, w->Int64, 42));
    irb_return(b, bi_un(b, "zext_Int1_Int64", w->Int64, bi_bin(b, "and_Int1", w->Int1, param(b, 0), eq)));
}

static void opb_spec_bool_or_eager_b(World *w, IrB *b) {
    IrBlock *br = irb_block(b), *bs = irb_block(b), *bj = irb_block(b);
    IrValue *jp = irb_param(b, bj, w->Int1, false, IR_NONE);
    irb_cond_br(b, param(b, 0), bs, br);
    irb_at(b, bs);
    irb_br(b, bj, (IrValue *[]){param(b, 0)}, 1);
    irb_at(b, br);
    irb_cond_fail(b, bi_bin(b, "cmp_slt_Int64", w->Int1, param(b, 1), irb_int(b, w->Int64, 0)), "trap");
    irb_br(b, bj, (IrValue *[]){bi_bin(b, "cmp_eq_Int64", w->Int1, param(b, 1), irb_int(b, w->Int64, 42))}, 1);
    irb_at(b, bj);
    irb_return(b, bi_un(b, "zext_Int1_Int64", w->Int64, jp));
}
static void opb_spec_bool_or_eager_a(World *w, IrB *b) {
    /* Unsound: evaluates trapping RHS even when lhs is true. */
    irb_cond_fail(b, bi_bin(b, "cmp_slt_Int64", w->Int1, param(b, 1), irb_int(b, w->Int64, 0)), "trap");
    IrValue *eq = bi_bin(b, "cmp_eq_Int64", w->Int1, param(b, 1), irb_int(b, w->Int64, 42));
    irb_return(b, bi_un(b, "zext_Int1_Int64", w->Int64, bi_bin(b, "or_Int1", w->Int1, param(b, 0), eq)));
}

static void opb_spec_hof_wrong_scale_b(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "add_Int64", w->Int64,
                         bi_bin(b, "mul_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 3)),
                         param(b, 1)));
}
static void opb_spec_hof_wrong_scale_a(World *w, IrB *b) {
    irb_return(b, bi_bin(b, "add_Int64", w->Int64,
                         bi_bin(b, "mul_Int64", w->Int64, param(b, 0), irb_int(b, w->Int64, 5)),
                         param(b, 1)));
}


static const PlantedBug opt_planted_bugs[] = {
    {"opt_fold_trapping_sdiv",            sig_i_i,    opb_fold_trap_sdiv_b,          opb_fold_trap_sdiv_a},
    {"opt_fold_trapping_srem",            sig_i_i,    opb_fold_trap_srem_b,          opb_fold_trap_srem_a},
    {"opt_drop_cond_fail_1",              sig_i_i,    opb_drop_cond_fail_1_b,        opb_drop_cond_fail_1_a},
    {"opt_unsound_fwd_across_call",       sig_addr_i, opb_fwd_across_call_b,         opb_fwd_across_call_a},
    {"opt_thread_drop_block_arg",         sig_ii_i,   opb_thread_drop_arg_b,         opb_thread_drop_arg_a},
    {"opt_wrong_ovf_tuple_fold",          sig_v_i,    opb_wrong_ovf_tuple_b,         opb_wrong_ovf_tuple_a},
    {"opt_drop_ovf_cond_fail_mul",        sig_ii_i,   opb_drop_ovf_cond_fail_b,      opb_drop_ovf_cond_fail_a},
    {"opt_wrong_cfg_fold_branch",         sig_v_i,    opb_wrong_cfg_fold_b,          opb_wrong_cfg_fold_a},
    {"opt_wrong_select_enum",             sig_v_i,    opb_wrong_select_enum_b,       opb_wrong_select_enum_a},
    {"opt_std_shift_oob_dropped",         sig_i_i,    opb_std_shift_oob_b,           opb_std_shift_oob_a},
    {"opt_drop_trap_before_obs_call",     sig_i_i,    opb_drop_trap_before_store_b,  opb_drop_trap_before_store_a},
    {"opt_wrong_copy_thread_swap",        sig_ii_i,   opb_wrong_copy_thread_swap_b,  opb_wrong_copy_thread_swap_a},
    {"opt_unsound_dse_escaping_store",    sig_addr_i, opb_unsound_dse_escaping_b,    opb_unsound_dse_escaping_a},
    {"opt_sdiv_neg1_drops_ovf_trap",      sig_i_i,    opb_wrong_sdiv_ident_b,        opb_wrong_sdiv_ident_a},
    {"opt_ashr_replaced_with_lshr",       sig_i_i,    opb_wrong_shift_width_b,       opb_wrong_shift_width_a},
    {"opt_std_u64_shr_signed",            sig_ii_i,   opb_std_u64_shr_signed_b, opb_std_u64_shr_signed_a},
    {"opt_std_wrap_add_traps",            sig_ii_i,   opb_std_wrap_add_traps_b, opb_std_wrap_add_traps_a},
    {"opt_std_double_add_sub",            sig_ii_i,   opb_std_double_add_sub_b, opb_std_double_add_sub_a},
    {"opt_std_int_peoi_drop_trap",        sig_ii_i,   opb_std_int_peoi_drop_trap_b, opb_std_int_peoi_drop_trap_a},
    {"opt_inline_swap_args",              sig_ii_i,   opb_inline_swap_args_b,   opb_inline_swap_args_a},
    {"opt_conv_drop_neg_trap",            sig_i_i,    opb_conv_drop_neg_trap_b, opb_conv_drop_neg_trap_a},
    {"opt_conv_drop_narrow_trap",         sig_i_i,    opb_conv_drop_narrow_trap_b, opb_conv_drop_narrow_trap_a},
    {"opt_sroa_swap_fields",              sig_ii_i,   opb_sroa_swap_fields_b,   opb_sroa_swap_fields_a},
    {"opt_hoist_wrong_const",             sig_i_i,    opb_hoist_wrong_const_b,  opb_hoist_wrong_const_a},
    {"opt_spec_bool_and_eager_rhs",       sig_i1i_i,  opb_spec_bool_and_eager_b, opb_spec_bool_and_eager_a},
    {"opt_spec_bool_or_eager_rhs",        sig_i1i_i,  opb_spec_bool_or_eager_b,  opb_spec_bool_or_eager_a},
    {"opt_spec_hof_wrong_scale",          sig_ii_i,   opb_spec_hof_wrong_scale_b, opb_spec_hof_wrong_scale_a},
};

bool tv_run_opt_planted_bugs(uint32_t *rejected_out, uint32_t *total_out) {
    uint32_t total = (uint32_t)(sizeof opt_planted_bugs / sizeof *opt_planted_bugs);
    uint32_t rejected = 0;
    for (uint32_t i = 0; i < total; i++) {
        const PlantedBug *pb = &opt_planted_bugs[i];
        World *w = world_new();
        const IrSig *sig = pb->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        pb->build_before(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        pb->build_after(w, &b1);
        b1.f->stage = IR_CANONICAL;

        TvResult r = tv_validate_with(w, b0.f, b1.f, 16, 16, UINT64_C(0xc0ffee00) + i, TV_F_OPT_DEFAULT);
        if (!r.ok) {
            rejected++;
            printf("  opt-planted %-30s REJECTED (%s)\n", pb->name, r.why);
        } else {
            fprintf(stderr, "  opt-planted %-30s MISSED!\n", pb->name);
        }
        world_free(w);
    }
    *rejected_out = rejected;
    *total_out = total;
    return rejected == total;
}

/* ---- Randomized -O / -Osize program generator ---- */

static void build_random_opt_prog(World *w, IrB *b, uint64_t seed) {
    uint64_t rng = seed ? seed : 1;
    static const char *const bin_ops[] = {
        "add_Int64", "sub_Int64", "mul_Int64", "and_Int64", "or_Int64", "xor_Int64"
    };
    IrValue *ints[20];
    uint32_t ni = 0;
    ints[ni++] = param(b, 0);
    ints[ni++] = param(b, 1);

    IrValue *s_int = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, ints[0], s_int, IR_F_TRIVIAL);

    uint32_t nsteps = 5 + rpick(&rng, 6);
    for (uint32_t s = 0; s < nsteps && ni < 16; s++) {
        uint32_t kind = rpick(&rng, 9);
        if (kind == 0) {
            IrValue *k1 = irb_int(b, w->Int64, (int64_t)rpick(&rng, 16));
            IrValue *k2 = irb_int(b, w->Int64, (int64_t)rpick(&rng, 16));
            ints[ni++] = bi_bin(b, bin_ops[rpick(&rng, 6)], w->Int64, k1, k2);
        } else if (kind == 1) {
            IrValue *x = ints[rpick(&rng, ni)];
            uint32_t id = rpick(&rng, 5);
            if (id == 0) ints[ni++] = bi_bin(b, "add_Int64", w->Int64, x, irb_int(b, w->Int64, 0));
            else if (id == 1) ints[ni++] = bi_bin(b, "mul_Int64", w->Int64, x, irb_int(b, w->Int64, 1));
            else if (id == 2) ints[ni++] = bi_bin(b, "xor_Int64", w->Int64, x, x);
            else if (id == 3) ints[ni++] = bi_bin(b, "sub_Int64", w->Int64, x, irb_int(b, w->Int64, 0));
            else ints[ni++] = bi_bin(b, "and_Int64", w->Int64, x, irb_int(b, w->Int64, -1));
        } else if (kind == 2) {
            IrValue *a = ints[rpick(&rng, ni)], *c = ints[rpick(&rng, ni)];
            IrValue *t = ovf_tuple_op(w, b, "sadd_with_overflow_Int64", w->Int64, a, c);
            if (rpick(&rng, 2) == 0) {
                irb_cond_fail(b, irb_int(b, w->Int1, 0), "ok");
                ints[ni++] = irb_elem(b, t, 0);
            } else {
                irb_cond_fail(b, irb_elem(b, t, 1), "ovf");
                ints[ni++] = irb_elem(b, t, 0);
            }
        } else if (kind == 3) {
            /* Store-overwrite-load DSE / forwarding */
            IrValue *x = ints[rpick(&rng, ni)];
            irb_store(b, irb_int(b, w->Int64, (int64_t)rpick(&rng, 10)), s_int, IR_F_TRIVIAL);
            irb_store(b, x, s_int, IR_F_TRIVIAL);
            ints[ni++] = irb_load(b, s_int, IR_F_TRIVIAL);
        } else if (kind == 4) {
            /* Tuple extract fold */
            const Ty *tt = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int64}}, 2);
            IrValue *tv = OP(b, IR_TUPLE_OP, AT(.ty = tt), ints[rpick(&rng, ni)], ints[rpick(&rng, ni)]);
            ints[ni++] = irb_elem(b, tv, rpick(&rng, 2));
        } else if (kind == 5) {
            /* select_enum fold */
            IrValue *e2 = irb_enum(b, w->Choice, w->case_none, NULL);
            IrValue *pick_v = ints[rpick(&rng, ni)];
            IrCase cs[2] = {{.decl = w->case_none}, {.is_default = true}};
            ints[ni++] = OP(b, IR_SELECT_ENUM_OP, AT(.cases = cs, .case_count = 2, .ty = w->Int64),
                            e2, pick_v, irb_int(b, w->Int64, 5));
        } else if (kind == 6) {
            /* Safe div/rem by non-zero or preserved div/rem by param */
            IrValue *x = ints[rpick(&rng, ni)];
            IrValue *d = irb_int(b, w->Int64, (int64_t)(1 + rpick(&rng, 7)));
            ints[ni++] = bi_bin(b, rpick(&rng, 2) ? "sdiv_Int64" : "urem_Int64", w->Int64, x, d);
        } else if (kind == 7) {
            /* Reflexive comparison */
            IrValue *x = ints[rpick(&rng, ni)];
            IrValue *cmp = bi_bin(b, rpick(&rng, 2) ? "cmp_eq_Int64" : "cmp_slt_Int64", w->Int1, x, x);
            ints[ni++] = bi_un(b, "zext_Int1_Int64", w->Int64, cmp);
        } else {
            /* Observable call acts as stack barrier */
            CALL(b, fn_obs_i(w, "obs_i"), ints[rpick(&rng, ni)]);
            ints[ni++] = irb_load(b, s_int, IR_F_TRIVIAL);
        }
    }

    IrValue *acc = ints[ni - 1];
    uint32_t cf = rpick(&rng, 4);
    if (cf == 1) {
        /* Constant cond_br + unreachable block */
        IrBlock *yes = irb_block(b), *no = irb_block(b), *join = irb_block(b);
        IrValue *jp = irb_param(b, join, w->Int64, false, IR_NONE);
        irb_cond_br(b, irb_int(b, w->Int1, rpick(&rng, 2)), yes, no);
        irb_at(b, yes);
        irb_br(b, join, (IrValue *[]){bi_bin(b, "add_Int64", w->Int64, acc, irb_int(b, w->Int64, 3))}, 1);
        irb_at(b, no);
        irb_br(b, join, (IrValue *[]){bi_bin(b, "sub_Int64", w->Int64, acc, irb_int(b, w->Int64, 3))}, 1);
        irb_at(b, join);
        acc = jp;
    } else if (cf == 2) {
        /* Empty parameter-forwarding jump-thread chain */
        IrBlock *fwd = irb_block(b), *dst = irb_block(b);
        IrValue *fp0 = irb_param(b, fwd, w->Int64, false, IR_NONE);
        IrValue *fp1 = irb_param(b, fwd, w->Int64, false, IR_NONE);
        IrValue *dp0 = irb_param(b, dst, w->Int64, false, IR_NONE);
        IrValue *dp1 = irb_param(b, dst, w->Int64, false, IR_NONE);
        irb_br(b, fwd, (IrValue *[]){acc, ints[0]}, 2);
        irb_at(b, fwd);
        irb_br(b, dst, (IrValue *[]){fp1, fp0}, 2);
        irb_at(b, dst);
        acc = bi_bin(b, "xor_Int64", w->Int64, dp0, dp1);
    } else if (cf == 3) {
        /* Same-target cond_br */
        IrBlock *join = irb_block(b);
        IrValue *jp = irb_param(b, join, w->Int64, false, IR_NONE);
        IrValue *c = bi_bin(b, "cmp_slt_Int64", w->Int1, ints[0], ints[1]);
        IrSucc s[2] = {{.block = join, .first = 1, .count = 1}, {.block = join, .first = 2, .count = 1}};
        OP(b, IR_COND_BR_OP, AT(.succs = s, .succ_count = 2), c, acc, acc);
        irb_at(b, join);
        acc = jp;
    }

    irb_dealloc_stack(b, s_int);
    irb_return(b, acc);
}

bool tv_run_random_suite_opt(uint32_t count, uint64_t seed, OneLevel level, TvSuiteStats *stats) {
    memset(stats, 0, sizeof *stats);
    const char *lname = level == ONE_LEVEL_SIZE ? "-Osize" : "-O";
    for (uint32_t i = 0; i < count; i++) {
        uint64_t s = seed + i * UINT64_C(0x9e3779b97f4a7c15);
        stats->total++;
        World *w = world_new();
        tv_set_opt_level(w, level);
        const IrSig *sig = sig_ii_i(w);
        IrB b0 = begin(w, "before", sig, NULL);
        build_random_opt_prog(w, &b0, s);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        build_random_opt_prog(w, &b1, s);
        b1.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, b0.f)) {
            fprintf(stderr, "FAIL random_%s[%u] (seed=%" PRIu64 "): before failed verify\n", lname, i, s);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t bn = tv_count_insts(b0.f);
        if (!ir_opt_func_with(w->m, b1.f, IR_OPT_ALL_OPT) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL random_%s[%u] (seed=%" PRIu64 "): opt/verify failed\n", lname, i, s);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t an = tv_count_insts(b1.f);
        stats->insts_before += bn;
        stats->insts_after += an;
        if (an < bn) stats->transformed++;

        TvResult r = tv_validate_with(w, b0.f, b1.f, 16, 12, s ^ UINT64_C(0x55aa55aa), TV_F_OPT_DEFAULT);
        stats->sym_proofs += r.sym_proofs;
        stats->bv_checks += r.bv_checks;
        stats->exec_runs += 12;
        if (!r.ok) {
            fprintf(stderr, "FAIL random_%s[%u] (seed=%" PRIu64 "): %s\n", lname, i, s, r.why);
            stats->failed++;
        } else {
            stats->passed++;
        }
        world_free(w);
    }
    return stats->failed == 0;
}

bool tv_run_p08_random_suite_opt(uint32_t count, uint64_t seed, OneLevel level, TvSuiteStats *stats) {
    memset(stats, 0, sizeof *stats);
    const char *lname = level == ONE_LEVEL_SIZE ? "-Osize" : "-O";
    for (uint32_t i = 0; i < count; i++) {
        World *w = world_new();
        tv_set_opt_level(w, level);
        IrFunc *f0 = random_function(w, seed + i, 0);
        IrFunc *f1 = random_function(w, seed + i, 1);
        if (!ir_verify_func(w->m, f0) || !ir_init_pass(w->m, f0) || !ir_verify_func(w->m, f0) ||
            !ir_verify_func(w->m, f1) || !ir_init_pass(w->m, f1) || !ir_verify_func(w->m, f1)) {
            world_free(w);
            continue;
        }
        stats->total++;
        uint32_t bn = tv_count_insts(f0);
        if (!ir_opt_func_with(w->m, f1, IR_OPT_ALL_OPT) || !ir_verify_func(w->m, f1)) {
            fprintf(stderr, "FAIL p08_random_%s[%u] (seed=%" PRIu64 "): opt/verify failed\n", lname, i, seed + i);
            print_refusals(w, 0);
            stats->failed++;
            world_free(w);
            continue;
        }
        uint32_t an = tv_count_insts(f1);
        stats->insts_before += bn;
        stats->insts_after += an;
        if (an < bn) stats->transformed++;

        TvResult r = tv_validate_with(w, f0, f1, 8, 8, seed + i, TV_F_OPT_DEFAULT);
        stats->sym_proofs += r.sym_proofs;
        stats->bv_checks += r.bv_checks;
        stats->exec_runs += 8;
        if (!r.ok) {
            fprintf(stderr, "FAIL p08_random_%s[%u] (seed=%" PRIu64 "): %s\n", lname, i, seed + i, r.why);
            stats->failed++;
        } else {
            stats->passed++;
        }
        world_free(w);
    }
    return stats->failed == 0;
}
