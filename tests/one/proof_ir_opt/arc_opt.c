/*
 * arc_opt.c: soundness and planted-bug tests for one/ir_opt_arc.c.
 *
 * Validates reference-count balance, deinit order, and absence of leaks,
 * double-frees, use-after-free, and uninitialized reads through both the
 * symbolic and concrete layers of proof_ir_opt (tv_validate_with).
 */
#include "ir_opt_arc.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

typedef struct ArcCase {
    const char *name;
    const IrSig *(*sig)(World *w);
    void (*build_before)(World *w, IrB *b);
    void (*build_after)(World *w, IrB *b); /* NULL for valid opt cases */
    bool expect_smaller;
} ArcCase;

static const Ty *obj_ty(World *w) {
    return ty_builtin(w->cx, "NativeObject");
}

static const IrSig *sig_owned1_to_owned(World *w) {
    const Ty *o = obj_ty(w);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED)},
        .results = {slot(o, IR_OUT_OWNED)},
    });
}

static const IrSig *sig_owned2_to_owned(World *w) {
    const Ty *o = obj_ty(w);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED), slot(o, IR_IN_OWNED)},
        .results = {slot(o, IR_OUT_OWNED)},
    });
}

static const IrSig *sig_owned1_void(World *w) {
    const Ty *o = obj_ty(w);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED)},
    });
}

static const IrSig *sig_owned1_i(World *w) {
    const Ty *o = obj_ty(w);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_owned_inout(World *w) {
    const Ty *o = obj_ty(w);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED), slot(o, IR_INDIRECT_INOUT)},
    });
}

static IrFunc *decl_obs_void(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
}

/* ---- Valid ARC optimization cases ---- */

static void ac_copy_destroy_ret(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrValue *c = irb_copy(b, x);
    irb_destroy(b, x);
    irb_return(b, c);
}

static void ac_copy_br_destroy_ret(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrValue *c = irb_copy(b, x);
    IrBlock *bb1 = irb_block(b);
    irb_br(b, bb1, NULL, 0);
    irb_at(b, bb1);
    irb_destroy(b, x);
    irb_return(b, c);
}

static void ac_copy_destroy_store_br(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrValue *addr = param(b, 1);
    IrValue *c = irb_copy(b, x);
    irb_store(b, c, addr, IR_F_ASSIGN);
    IrBlock *bb1 = irb_block(b);
    irb_br(b, bb1, NULL, 0);
    irb_at(b, bb1);
    irb_destroy(b, x);
    irb_return(b, NULL);
}

static void ac_copy_destroy_with_obs(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *c = irb_copy(b, x);
    (void)call(b, decl_obs_void(w, "obs_arc"), 0, 0, NULL);
    irb_destroy(b, x);
    irb_return(b, c);
}

static void ac_inline_owned_helper(World *w, IrB *b) {
    const IrSig *hsig = sig_owned1_to_owned(w);
    IrFunc *hf = ir_find_func(w->m, "arc_id_callee");
    if (!hf) {
        IrB hb = begin(w, "arc_id_callee", hsig, NULL);
        IrValue *hx = param(&hb, 0);
        IrValue *hc = irb_copy(&hb, hx);
        irb_destroy(&hb, hx);
        irb_return(&hb, hc);
        hb.f->stage = IR_CANONICAL;
        (void)ir_verify_func(w->m, hb.f);
        hf = hb.f;
    }

    IrValue *x = param(b, 0);
    IrValue *res = CALL(b, hf, x);
    irb_return(b, res);
}

static void ac_two_obj_order_preserved(World *w, IrB *b) {
    (void)w;
    IrValue *a = param(b, 0);
    IrValue *c = param(b, 1);
    IrValue *ac = irb_copy(b, a);
    irb_destroy(b, c);
    irb_destroy(b, a);
    irb_return(b, ac);
}

static void ac_slot_take_last_pure_ops(World *w, IrB *b) {
    const Ty *o = obj_ty(w);
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, o, NULL);
    irb_store(b, x, s, IR_F_INIT);
    IrValue *v = irb_load(b, s, IR_F_COPY);
    IrValue *k1 = irb_int(b, w->Int64, 1);
    IrValue *k2 = irb_int(b, w->Int64, 2);
    TyElem parts[2] = {{.type = w->Int64}, {.type = w->Int64}};
    IrValue *tup_vals[2] = {k1, k2};
    IrValue *tup = irb_inst(b, IR_TUPLE_OP, tup_vals, 2,
                            &(IrAttrs){.ty = ty_tuple(w->cx, parts, 2)}, NULL, 0)->results[0];
    (void)irb_inst(b, IR_TUPLE_EXTRACT_OP, &tup, 1,
                   &(IrAttrs){.index = 0}, NULL, 0);
    irb_destroy_addr(b, s);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}

static void ac_slot_take_last(World *w, IrB *b) {
    const Ty *o = obj_ty(w);
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, o, NULL);
    irb_store(b, x, s, IR_F_INIT);
    IrValue *v = irb_load(b, s, IR_F_COPY);
    IrBlock *bb1 = irb_block(b);
    irb_br(b, bb1, NULL, 0);
    irb_at(b, bb1);
    irb_destroy_addr(b, s);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}

static void ac_take_assign_same_block(World *w, IrB *b) {
    const Ty *o = obj_ty(w);
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, o, NULL);
    irb_store(b, x, s, IR_F_INIT);
    IrValue *v = irb_load(b, s, IR_F_COPY);
    irb_store(b, v, s, IR_F_ASSIGN);
    IrValue *r = irb_load(b, s, IR_F_TAKE);
    irb_dealloc_stack(b, s);
    irb_return(b, r);
}

static void ac_inline_owned_expected(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 0));
}

static void ac_copy_to_borrow_fix(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrValue *c = irb_copy(b, x);
    irb_inst(b, IR_FIX_LIFETIME_OP, &c, 1, NULL, NULL, 0);
    irb_destroy(b, c);
    irb_return(b, x);
}

static void ac_retain_sink_both(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrValue *cond = param(b, 1);
    IrValue *c = irb_copy(b, x);
    IrBlock *bb1 = irb_block(b);
    IrBlock *bb2 = irb_block(b);
    irb_cond_br(b, cond, bb1, bb2);
    irb_at(b, bb1);
    irb_destroy(b, c);
    irb_return(b, x);
    irb_at(b, bb2);
    irb_destroy(b, c);
    irb_return(b, x);
}

static void ac_retain_sink_one(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrValue *cond = param(b, 1);
    IrValue *c = irb_copy(b, x);
    IrBlock *bb1 = irb_block(b);
    IrBlock *bb2 = irb_block(b);
    irb_cond_br(b, cond, bb1, bb2);
    irb_at(b, bb1);
    irb_destroy(b, c);
    irb_return(b, x);
    irb_at(b, bb2);
    irb_destroy(b, x);
    irb_return(b, c);
}

static void ac_release_hoist_pure(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *a = irb_int(b, w->Int64, 1);
    IrValue *z = irb_int(b, w->Int64, 2);
    irb_destroy(b, x);
    irb_return(b, irb_builtin(b, "add_Int64", NULL, w->Int64, (IrValue *[]){a, z}, 2));
}

static void ac_access_dom_nested_read(World *w, IrB *b) {
    (void)w;
    IrValue *addr = param(b, 0);
    IrValue *a1 = irb_begin_access(b, addr, IR_ACCESS_READ, true);
    IrValue *a2 = irb_begin_access(b, a1, IR_ACCESS_READ, true);
    IrValue *v = irb_load(b, a2, IR_F_TRIVIAL);
    irb_end_access(b, a2);
    irb_end_access(b, a1);
    irb_return(b, v);
}

static void ac_box_capture_promo(World *w, IrB *b) {
    IrValue *v = param(b, 0);
    IrValue *box = irb_alloc_box(b, w->Int64, NULL);
    IrValue *proj = irb_project_box(b, box, w->Int64);
    irb_store(b, v, proj, IR_F_INIT);
    IrValue *ld = irb_load(b, proj, IR_F_TRIVIAL);
    irb_destroy(b, box);
    irb_return(b, ld);
}

static void ac_box_capture_promo_expected(World *w, IrB *b) {
    (void)w;
    irb_return(b, param(b, 0));
}

static const IrSig *sig_owned_i1_to_owned(World *w) {
    const Ty *o = obj_ty(w);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED), slot(ty_builtin(w->cx, "Int1"), IR_IN_TRIVIAL)},
        .results = {slot(o, IR_OUT_OWNED)},
    });
}

static const IrSig *sig_in_guaranteed_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_IN_GUARANTEED)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_i_to_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const ArcCase arc_valid_cases[] = {
    {"arc_copy_destroy_ret",       sig_owned1_to_owned,   ac_copy_destroy_ret,       NULL,                          true},
    {"arc_copy_br_destroy_ret",    sig_owned1_to_owned,   ac_copy_br_destroy_ret,    NULL,                          true},
    {"arc_copy_destroy_store_br",  sig_owned_inout,       ac_copy_destroy_store_br,  NULL,                          true},
    {"arc_copy_destroy_with_obs",  sig_owned1_to_owned,   ac_copy_destroy_with_obs,  NULL,                          false},
    {"arc_inline_owned_helper",    sig_owned1_to_owned,   ac_inline_owned_helper,    ac_inline_owned_expected,      true},
    {"arc_two_obj_order_preserved",sig_owned2_to_owned,   ac_two_obj_order_preserved,NULL,                          true},
    {"arc_slot_take_last",         sig_owned1_to_owned,   ac_slot_take_last,         NULL,                          false},
    {"arc_slot_take_last_pure_ops",sig_owned1_to_owned,   ac_slot_take_last_pure_ops,NULL,                          true},
    {"arc_take_assign_same_block", sig_owned1_to_owned,   ac_take_assign_same_block, NULL,                          false},
    {"arc_copy_to_borrow_fix",     sig_owned1_to_owned,   ac_copy_to_borrow_fix,     NULL,                          false},
    {"arc_retain_sink_both",       sig_owned_i1_to_owned, ac_retain_sink_both,       NULL,                          true},
    {"arc_retain_sink_one",        sig_owned_i1_to_owned, ac_retain_sink_one,        NULL,                          false},
    {"arc_release_hoist_pure",     sig_owned1_i,          ac_release_hoist_pure,     NULL,                          false},
    {"arc_access_dom_nested_read", sig_in_guaranteed_i,   ac_access_dom_nested_read, NULL,                          false},
    {"arc_box_capture_promo",      sig_i_to_i,            ac_box_capture_promo,      ac_box_capture_promo_expected, true},
};

/* ---- Planted-bug ARC cases (every one MUST be rejected) ---- */

static void ap_leak_before(World *w, IrB *b) {
    (void)w;
    irb_destroy(b, param(b, 0));
    irb_return(b, NULL);
}
static void ap_leak_after(World *w, IrB *b) {
    (void)w;
    (void)param(b, 0);
    irb_return(b, NULL);
}

static void ap_dbl_free_before(World *w, IrB *b) {
    (void)w;
    irb_destroy(b, param(b, 0));
    irb_return(b, NULL);
}
static void ap_dbl_free_after(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    irb_destroy(b, x);
    irb_destroy(b, x);
    irb_return(b, NULL);
}

static void ap_uaf_before(World *w, IrB *b) {
    const Ty *o = obj_ty(w);
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, o, NULL);
    irb_store(b, x, s, IR_F_INIT);
    IrValue *v = irb_load(b, s, IR_F_COPY);
    irb_destroy_addr(b, s);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}
static void ap_uaf_after(World *w, IrB *b) {
    const Ty *o = obj_ty(w);
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, o, NULL);
    irb_store(b, x, s, IR_F_INIT);
    irb_destroy_addr(b, s);
    IrValue *v = irb_load(b, s, IR_F_TAKE);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}

static void ap_reorder_deinit_before(World *w, IrB *b) {
    (void)w;
    IrValue *a = param(b, 0);
    IrValue *c = param(b, 1);
    irb_destroy(b, a);
    irb_destroy(b, c);
    irb_return(b, NULL);
}
static void ap_reorder_deinit_after(World *w, IrB *b) {
    (void)w;
    IrValue *a = param(b, 0);
    IrValue *c = param(b, 1);
    irb_destroy(b, c);
    irb_destroy(b, a);
    irb_return(b, NULL);
}

static const IrSig *sig_owned2_void(World *w) {
    const Ty *o = obj_ty(w);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED), slot(o, IR_IN_OWNED)},
    });
}

static void ap_uninit_take_before(World *w, IrB *b) {
    (void)w;
    irb_destroy(b, param(b, 0));
    irb_return(b, irb_int(b, w->Int64, 0));
}
static void ap_uninit_take_after(World *w, IrB *b) {
    const Ty *o = obj_ty(w);
    IrValue *s = irb_alloc_stack(b, o, NULL);
    IrValue *v = irb_load(b, s, IR_F_TAKE);
    irb_destroy(b, v);
    irb_destroy(b, param(b, 0));
    irb_dealloc_stack(b, s);
    irb_return(b, irb_int(b, w->Int64, 0));
}

static void ap_box_leak_before(World *w, IrB *b) {
    IrValue *box = irb_alloc_box(b, w->Int64, NULL);
    (void)irb_inst(b, IR_DEALLOC_BOX_OP, &box, 1, &(IrAttrs){.ty = w->Int64}, NULL, 0);
    irb_return(b, irb_int(b, w->Int64, 0));
}
static void ap_box_leak_after(World *w, IrB *b) {
    (void)irb_alloc_box(b, w->Int64, NULL);
    irb_return(b, irb_int(b, w->Int64, 0));
}

static void ap_box_dbl_free_before(World *w, IrB *b) {
    IrValue *box = irb_alloc_box(b, w->Int64, NULL);
    (void)irb_inst(b, IR_DEALLOC_BOX_OP, &box, 1, &(IrAttrs){.ty = w->Int64}, NULL, 0);
    irb_return(b, irb_int(b, w->Int64, 0));
}
static void ap_box_dbl_free_after(World *w, IrB *b) {
    IrValue *box = irb_alloc_box(b, w->Int64, NULL);
    (void)irb_inst(b, IR_DEALLOC_BOX_OP, &box, 1, &(IrAttrs){.ty = w->Int64}, NULL, 0);
    (void)irb_inst(b, IR_DEALLOC_BOX_OP, &box, 1, &(IrAttrs){.ty = w->Int64}, NULL, 0);
    irb_return(b, irb_int(b, w->Int64, 0));
}

static void ap_box_uaf_before(World *w, IrB *b) {
    IrValue *v = param(b, 0);
    IrValue *box = irb_alloc_box(b, w->Int64, NULL);
    IrValue *proj = irb_project_box(b, box, w->Int64);
    irb_store(b, v, proj, IR_F_INIT);
    IrValue *r = irb_load(b, proj, IR_F_TRIVIAL);
    irb_destroy(b, box);
    irb_return(b, r);
}
static void ap_box_uaf_after(World *w, IrB *b) {
    IrValue *v = param(b, 0);
    IrValue *box = irb_alloc_box(b, w->Int64, NULL);
    IrValue *proj = irb_project_box(b, box, w->Int64);
    irb_store(b, v, proj, IR_F_INIT);
    irb_destroy(b, box);
    IrValue *r = irb_load(b, proj, IR_F_TRIVIAL);
    irb_return(b, r);
}

static void ap_borrow_after_free_before(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrValue *br = irb_borrow(b, x);
    irb_end_borrow(b, br);
    irb_destroy(b, x);
    irb_return(b, NULL);
}
static void ap_borrow_after_free_after(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    irb_destroy(b, x);
    IrValue *br = irb_borrow(b, x);
    irb_end_borrow(b, br);
    irb_return(b, NULL);
}

static void ap_sink_missing_rel_before(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrValue *cond = param(b, 1);
    IrValue *c = irb_copy(b, x);
    IrBlock *bb1 = irb_block(b);
    IrBlock *bb2 = irb_block(b);
    irb_cond_br(b, cond, bb1, bb2);
    irb_at(b, bb1);
    irb_destroy(b, c);
    irb_return(b, x);
    irb_at(b, bb2);
    irb_destroy(b, x);
    irb_return(b, c);
}
static void ap_sink_missing_rel_after(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrValue *cond = param(b, 1);
    IrValue *c = irb_copy(b, x);
    IrBlock *bb1 = irb_block(b);
    IrBlock *bb2 = irb_block(b);
    irb_cond_br(b, cond, bb1, bb2);
    irb_at(b, bb1);
    /* Missing destroy of c -> leak! */
    irb_return(b, x);
    irb_at(b, bb2);
    irb_destroy(b, x);
    irb_return(b, c);
}

static void ap_hoist_past_call_before(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    (void)call(b, decl_obs_void(w, "obs_hoist"), 0, 0, NULL);
    irb_destroy(b, x);
    irb_return(b, NULL);
}
static void ap_hoist_past_call_after(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    irb_destroy(b, x);
    (void)call(b, decl_obs_void(w, "obs_hoist"), 0, 0, NULL);
    irb_return(b, NULL);
}

static void ap_take_past_obs_before(World *w, IrB *b) {
    const Ty *o = obj_ty(w);
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, o, NULL);
    irb_store(b, x, s, IR_F_INIT);
    IrValue *v = irb_load(b, s, IR_F_COPY);
    IrValue *v2 = irb_load(b, s, IR_F_COPY);
    (void)call(b, decl_obs_void(w, "obs_take_call"), 0, 0, NULL);
    irb_destroy(b, v2);
    irb_destroy_addr(b, s);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}
static void ap_take_past_obs_after(World *w, IrB *b) {
    const Ty *o = obj_ty(w);
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, o, NULL);
    irb_store(b, x, s, IR_F_INIT);
    IrValue *v = irb_load(b, s, IR_F_TAKE);
    IrValue *v2 = irb_load(b, s, IR_F_COPY);
    (void)call(b, decl_obs_void(w, "obs_take_call"), 0, 0, NULL);
    irb_destroy(b, v2);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}

static const ArcCase arc_planted_bugs[] = {
    {"arc_planted_leak",             sig_owned1_void,       ap_leak_before,             ap_leak_after,             false},
    {"arc_planted_double_free",      sig_owned1_void,       ap_dbl_free_before,         ap_dbl_free_after,         false},
    {"arc_planted_use_after_free",   sig_owned1_to_owned,   ap_uaf_before,              ap_uaf_after,              false},
    {"arc_planted_reorder_deinit",   sig_owned2_void,       ap_reorder_deinit_before,   ap_reorder_deinit_after,   false},
    {"arc_planted_uninit_take",      sig_owned1_i,          ap_uninit_take_before,      ap_uninit_take_after,      false},
    {"arc_planted_box_leak",         sig_i_to_i,            ap_box_leak_before,         ap_box_leak_after,         false},
    {"arc_planted_box_double_free",  sig_i_to_i,            ap_box_dbl_free_before,     ap_box_dbl_free_after,     false},
    {"arc_planted_box_uaf",          sig_i_to_i,            ap_box_uaf_before,          ap_box_uaf_after,          false},
    {"arc_planted_borrow_after_free",sig_owned1_void,       ap_borrow_after_free_before,ap_borrow_after_free_after,false},
    {"arc_planted_sink_missing_rel", sig_owned_i1_to_owned, ap_sink_missing_rel_before, ap_sink_missing_rel_after, false},
    {"arc_planted_hoist_past_call",  sig_owned1_void,       ap_hoist_past_call_before,  ap_hoist_past_call_after,  false},
    {"arc_planted_take_past_obs",    sig_owned1_to_owned,   ap_take_past_obs_before,    ap_take_past_obs_after,    false},
};

static bool test_arc_single_owner_box_case(bool neg_two_pa, bool neg_caller_acc,
                                           bool neg_pub, bool expect_stripped) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *nat = ty_builtin(w->cx, "NativeObject");
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const IrSig *c_sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(nat, IR_IN_GUARANTEED)},
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    });
    IrB cb = begin(w, neg_pub ? "so_box_pub_fn" : "so_box_priv_fn", c_sig, NULL);
    IrFunc *closure = cb.f;
    closure->linkage = neg_pub ? IR_PUBLIC : IR_PRIVATE;
    closure->stage = IR_CANONICAL;
    {
        IrValue *bp = param(&cb, 0);
        IrValue *proj = irb_project_box(&cb, bp, i64);
        IrValue *acc = irb_inst(&cb, IR_BEGIN_ACCESS_OP, &proj, 1,
                                &(IrAttrs){.number = IR_ACCESS_MODIFY, .flags = IR_F_DYNAMIC},
                                NULL, 0)->results[0];
        IrValue *lv = irb_load(&cb, acc, IR_F_TRIVIAL);
        IrValue *one = irb_int(&cb, i64, 1);
        IrValue *nv = irb_inst(&cb, IR_BUILTIN_OP, (IrValue *const[]){lv, one}, 2,
                               &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64, 1)->results[0];
        irb_store(&cb, nv, acc, IR_F_TRIVIAL);
        (void)irb_inst(&cb, IR_END_ACCESS_OP, &acc, 1, NULL, NULL, 0);
        irb_return(&cb, nv);
    }

    const IrSig *m_sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    });
    IrB mb = begin(w, "so_box_caller", m_sig, NULL);
    IrFunc *caller = mb.f;
    caller->linkage = IR_PUBLIC;
    caller->stage = IR_CANONICAL;
    {
        IrValue *box = irb_alloc_box(&mb, i64, NULL);
        IrValue *proj = irb_project_box(&mb, box, i64);
        irb_store(&mb, irb_int(&mb, i64, 7), proj, IR_F_INIT);
        IrValue *fr = irb_inst(&mb, IR_FUNCTION_REF_OP, NULL, 0,
                               &(IrAttrs){.func = closure}, NULL, 0)->results[0];
        IrValue *cp = irb_copy(&mb, box);
        const IrSig *pa_sig = make_sig(w, &(SigText){
            .rep = IR_REP_THICK,
            .results = {slot(i64, IR_OUT_TRIVIAL)},
        });
        IrValue *pa = irb_inst(&mb, IR_PARTIAL_APPLY_OP, (IrValue *const[]){fr, cp}, 2,
                               &(IrAttrs){.sig = pa_sig}, NULL, 0)->results[0];
        if (neg_two_pa) {
            IrValue *cp2 = irb_copy(&mb, box);
            IrValue *pa2 = irb_inst(&mb, IR_PARTIAL_APPLY_OP, (IrValue *const[]){fr, cp2}, 2,
                                    &(IrAttrs){.sig = pa_sig}, NULL, 0)->results[0];
            irb_destroy(&mb, pa2);
        }
        if (neg_caller_acc) {
            IrValue *lv = irb_load(&mb, proj, IR_F_TRIVIAL);
            irb_destroy(&mb, pa);
            irb_destroy(&mb, box);
            irb_return(&mb, lv);
        } else {
            irb_destroy(&mb, pa);
            irb_destroy(&mb, box);
            irb_return(&mb, irb_int(&mb, i64, 0));
        }
    }

    if (!ir_verify_func(w->m, closure) || !ir_verify_func(w->m, caller)) {
        fprintf(stderr, "  so_box verify fail: %s\n",
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "(no msg)");
        world_free(w);
        return false;
    }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, closure, &a);
    arena_free(&a);

    bool still_dyn = false;
    for (uint32_t bi = 0; bi < closure->blocks.count; bi++) {
        for (const IrInst *it = closure->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_BEGIN_ACCESS_OP && (it->at.flags & IR_F_DYNAMIC))
                still_dyn = true;
        }
    }
    bool ok = ir_verify_func(w->m, closure) && (still_dyn == !expect_stripped);
    world_free(w);
    return ok;
}

static bool test_arc_take_store_into_new_box(bool neg_use_after_store, bool expect_shrunk) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *o = obj_ty(w);
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED)},
        .results = {slot(o, IR_OUT_OWNED)},
    });
    IrB b = begin(w, "take_store_box_fn", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    {
        IrValue *x = param(&b, 0);
        IrValue *box = irb_alloc_box(&b, o, NULL);
        IrValue *proj = irb_project_box(&b, box, o);
        IrValue *cx = irb_copy(&b, x);
        irb_store(&b, cx, proj, IR_F_INIT);
        if (neg_use_after_store) {
            IrFunc *obs = ir_func(w->m, "obs_use_box", IR_PUBLIC, make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(o, IR_IN_GUARANTEED)},
            }), NULL);
            obs->is_declaration = true;
            IrValue *bbx = irb_borrow(&b, box);
            IrValue *args[1] = {bbx};
            (void)call(&b, obs, 0, 1, args);
            irb_end_borrow(&b, bbx);
            irb_destroy(&b, box);
            irb_return(&b, x);
        } else {
            irb_destroy(&b, x);
            irb_return(&b, box);
        }
    }
    if (!ir_verify_func(w->m, f)) { world_free(w); return false; }
    uint32_t copies_before = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_COPY_VALUE_OP) copies_before++;
        }
    }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    uint32_t copies_after = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_COPY_VALUE_OP) copies_after++;
        }
    }
    bool ok = ir_verify_func(w->m, f) &&
              (expect_shrunk ? (copies_after < copies_before) : (copies_after == copies_before));
    world_free(w);
    return ok;
}

static bool test_arc_access_dom_cross_block(bool with_call, bool expect_second_stripped) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(i64, IR_INDIRECT_INOUT)},
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    });
    IrB b = begin(w, "access_dom_xblk", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *addr = param(&b, 0);
    IrValue *a1 = irb_begin_access(&b, addr, IR_ACCESS_READ, true);
    IrValue *v1 = irb_load(&b, a1, IR_F_TRIVIAL);
    irb_end_access(&b, a1);
    if (with_call) (void)call(&b, decl_obs_void(w, "obs_access_dom"), 0, 0, NULL);
    IrBlock *bb1 = irb_block(&b);
    irb_br(&b, bb1, NULL, 0);
    irb_at(&b, bb1);
    IrValue *a2 = irb_begin_access(&b, addr, IR_ACCESS_READ, true);
    IrValue *v2 = irb_load(&b, a2, IR_F_TRIVIAL);
    irb_end_access(&b, a2);
    IrValue *sum = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){v1, v2}, 2,
                            &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64, 1)->results[0];
    irb_return(&b, sum);
    if (!ir_verify_func(w->m, f)) { world_free(w); return false; }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    uint32_t dyn_count = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_BEGIN_ACCESS_OP && (it->at.flags & IR_F_DYNAMIC))
                dyn_count++;
        }
    }
    uint32_t want = expect_second_stripped ? 1u : 2u;
    bool ok = ir_verify_func(w->m, f) && dyn_count == want;
    world_free(w);
    return ok;
}

static bool test_arc_fresh_alloc_access(bool neg_call_before, bool expect_stripped) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *rty = w->Root;
    const Ty *i64 = w->Int64;
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(i64, IR_IN_TRIVIAL)},
        .results = {slot(rty, IR_OUT_OWNED)},
    });
    IrB b = begin(w, "fresh_alloc_access", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *val = param(&b, 0);
    IrValue *obj = irb_inst(&b, IR_ALLOC_REF_OP, NULL, 0, &(IrAttrs){.ty = rty}, NULL, 0)->results[0];
    if (neg_call_before) {
        IrValue *bw = irb_borrow(&b, obj);
        IrFunc *esc = declare(w, "esc_fresh_obj", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(rty, IR_IN_GUARANTEED)},
        }), NULL);
        IrValue *args[1] = {bw};
        (void)call(&b, esc, 0, 1, args);
        irb_end_borrow(&b, bw);
    }
    IrValue *fld = irb_inst(&b, IR_REF_ELEMENT_ADDR_OP, &obj, 1,
                            &(IrAttrs){.decl = w->root_fields[2]}, NULL, 0)->results[0];
    IrValue *ba = irb_begin_access(&b, fld, IR_ACCESS_MODIFY, true);
    irb_store(&b, val, ba, IR_F_TRIVIAL);
    irb_end_access(&b, ba);
    irb_return(&b, obj);
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  fresh_alloc verify fail: %s\n",
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "(no msg)");
        world_free(w); return false;
    }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    bool still_dyn = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_BEGIN_ACCESS_OP && (it->at.flags & IR_F_DYNAMIC))
                still_dyn = true;
        }
    }
    bool ok = ir_verify_func(w->m, f) && (still_dyn == !expect_stripped);
    world_free(w);
    return ok;
}

static bool test_arc_slot_take_last_across_call(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *o = obj_ty(w);
    const IrSig *sink_sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED)},
    });
    IrFunc *sink = ir_func(w->m, "weak_store_sink", IR_EXTERNAL, sink_sig, NULL);
    sink->is_declaration = true;
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED), slot(o, IR_IN_OWNED)},
    });
    IrB b = begin(w, "slot_take_last_across_call", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *s = irb_alloc_stack(&b, o, NULL);
    irb_store(&b, param(&b, 0), s, IR_F_INIT);
    IrValue *ld = irb_load(&b, s, IR_F_COPY);
    IrValue *sr = irb_func_ref(&b, sink);
    (void)irb_apply(&b, sr, NULL, &ld, 1, 0);
    irb_store(&b, param(&b, 1), s, IR_F_ASSIGN);
    irb_destroy_addr(&b, s);
    irb_dealloc_stack(&b, s);
    irb_return(&b, NULL);

    if (!ir_verify_func(w->m, f)) { world_free(w); return false; }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    bool stayed_copy = (ld->def && ld->def->op == IR_LOAD_OP && (ld->def->at.flags & IR_F_COPY));
    bool ok = ir_verify_func(w->m, f) && stayed_copy;
    world_free(w);
    return ok;
}

static bool test_arc_partial_apply_devirt_freed_addr_capture(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *o = obj_ty(w);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const IrSig *csig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_INDIRECT_IN_GUARANTEED)},
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    });
    IrFunc *cf = ir_func(w->m, "pa_addr_cap_callee", IR_EXTERNAL, csig, NULL);
    cf->is_declaration = true;
    const IrSig *psig = make_sig(w, &(SigText){
        .rep = IR_REP_THICK,
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    });
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED)},
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    });
    IrB b = begin(w, "pa_devirt_freed_addr_cap", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *s = irb_alloc_stack(&b, o, NULL);
    irb_store(&b, param(&b, 0), s, IR_F_INIT);
    IrValue *fr = irb_func_ref(&b, cf);
    IrValue *pa = irb_partial_apply(&b, fr, NULL, NULL, &s, 1, psig, false);
    irb_destroy_addr(&b, s);
    irb_dealloc_stack(&b, s);
    IrValue *res = irb_apply(&b, pa, NULL, NULL, 0, 0);
    irb_destroy(&b, pa);
    irb_return(&b, res);

    if (!ir_verify_func(w->m, f)) { world_free(w); return false; }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    bool not_devirt = (res->def && res->def->op == IR_APPLY_OP && res->def->operands[0] == pa);
    bool ok = ir_verify_func(w->m, f) && not_devirt;
    world_free(w);
    return ok;
}

static bool test_arc_slot_take_overwrite_conservative(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *o = obj_ty(w);
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED), slot(o, IR_IN_OWNED), slot(ty_builtin(w->cx, "Int1"), IR_IN_TRIVIAL)},
        .results = {slot(o, IR_OUT_OWNED)},
    });
    IrB b = begin(w, "slot_take_overwrite_cons", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *x = param(&b, 0);
    IrValue *y = param(&b, 1);
    IrValue *cond = param(&b, 2);
    IrValue *s = irb_alloc_stack(&b, o, NULL);
    irb_store(&b, x, s, IR_F_INIT);
    IrValue *ld = irb_load(&b, s, IR_F_COPY);
    IrBlock *bb_ov = irb_block(&b);
    IrBlock *bb_ex = irb_block(&b);
    irb_cond_br(&b, cond, bb_ov, bb_ex);

    irb_at(&b, bb_ov);
    IrValue *ba = irb_begin_access(&b, s, IR_ACCESS_MODIFY, false);
    irb_store(&b, y, ba, IR_F_ASSIGN);
    irb_end_access(&b, ba);
    irb_destroy_addr(&b, s);
    irb_dealloc_stack(&b, s);
    irb_return(&b, ld);

    irb_at(&b, bb_ex);
    irb_destroy(&b, y);
    irb_destroy_addr(&b, s);
    irb_dealloc_stack(&b, s);
    irb_return(&b, ld);

    if (!ir_verify_func(w->m, f)) { world_free(w); return false; }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    bool stayed_copy = (ld->def && ld->def->op == IR_LOAD_OP && (ld->def->at.flags & IR_F_COPY));
    bool ok = ir_verify_func(w->m, f) && stayed_copy;
    world_free(w);
    return ok;
}

/* A successful uniqueness test survives ordinary control flow. Retaining
 * the object, assigning the slot or calling out invalidates the result. */
static bool test_unique_path(unsigned mode) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *obj = obj_ty(w);
    IrB b = begin(w, "unique_path", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(obj, IR_IN_OWNED), slot(obj, IR_IN_OWNED), slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
    }), NULL);
    b.f->stage = IR_CANONICAL;
    IrValue *p = irb_alloc_stack(&b, obj, NULL);
    IrValue *q = irb_alloc_stack(&b, obj, NULL);
    irb_store(&b, param(&b, 0), p, IR_F_INIT);
    irb_store(&b, param(&b, 1), q, IR_F_INIT);
    IrValue *first = irb_inst(&b, IR_IS_UNIQUE_OP, &p, 1, NULL, NULL, 0)->results[0];
    IrValue *copy = NULL;
    IrInst *callback = NULL;
    if (mode == 1) copy = irb_load(&b, p, IR_F_COPY);
    if (mode == 2) irb_store(&b, irb_load(&b, q, IR_F_COPY), p, IR_F_ASSIGN);
    if (mode == 3 || mode == 5) {
        IrBlock *join = irb_block(&b);
        if (mode == 5) {
            IrBlock *other = irb_block(&b);
            irb_cond_br(&b, param(&b, 2), join, other);
            irb_at(&b, other);
        }
        (void)call(&b, decl_obs_void(w, "observe"), 0, 0, NULL);
        callback = b.block->last;
        irb_br(&b, join, NULL, 0);
        irb_at(&b, join);
    }
    IrBlock *before = b.block;
    IrInst *check = irb_inst(&b, IR_IS_UNIQUE_OP, mode == 4 ? &q : &p, 1, NULL, NULL, 0);
    IrValue *answer = irb_builtin(&b, "xor_Int1", NULL, w->Int1,
                                  (IrValue *[]){first, check->results[0]}, 2);
    if (copy) irb_destroy(&b, copy);
    irb_destroy_addr(&b, q);
    irb_dealloc_stack(&b, q);
    irb_destroy_addr(&b, p);
    irb_dealloc_stack(&b, p);
    irb_return(&b, answer);
    bool expect = mode == 0 || mode == 5;
    Arena a; arena_init(&a, 16384);
    bool ok = ir_verify_func(w->m, b.f) && ir_opt_reuse_unique(w->m, b.f, &a) == expect &&
              ir_verify_func(w->m, b.f) && (check->block != before) == expect;
    if (ok && expect) {
        const IrInst *br = before->last;
        ok = br->op == IR_COND_BR_OP && br->at.succs[1].block == check->block &&
             br->operands[0]->def->op == IR_LOAD_OP;
        if (ok && callback) {
            const IrInst *reset = callback->prev;
            ok = reset && reset->op == IR_STORE_OP &&
                 reset->operands[1] == br->operands[0]->def->operands[0] &&
                 reset->operands[0]->def->op == IR_INTEGER_LITERAL_OP &&
                 sv_eq_cstr(reset->operands[0]->def->at.text, "0");
        }
    }
    arena_free(&a);
    world_free(w);
    return ok;
}

/* The second loan reads through a projection of an indirect parameter.
 * Replacing that storage or calling out must preserve the snapshot. */
static bool test_indirect_snapshot(unsigned barrier) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    IrB b = begin(w, "indirect_snapshot", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Root, IR_INDIRECT_INOUT), slot(w->Root, IR_IN_OWNED)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    b.f->stage = IR_CANONICAL;
    IrValue *src = param(&b, 0), *replacement = param(&b, 1);
    IrValue *tmp = irb_alloc_stack(&b, w->Root, NULL);
    IrValue *read = irb_begin_access(&b, src, IR_ACCESS_READ, barrier == 3);
    irb_copy_addr(&b, read, tmp, IR_F_INIT);
    irb_end_access(&b, read);
    irb_end_borrow(&b, irb_load_borrow(&b, tmp));
    IrValue *loan = irb_load_borrow(&b, tmp);
    IrValue *nested = irb_borrow(&b, loan);
    if (barrier == 1) irb_store(&b, replacement, src, IR_F_ASSIGN);
    if (barrier == 2) (void)call(&b, decl_obs_void(w, "snapshot_callback"), 0, 0, NULL);
    IrValue *fld = irb_inst(&b, IR_REF_ELEMENT_ADDR_OP, &nested, 1,
                            &(IrAttrs){.decl = w->root_fields[2]}, NULL, 0)->results[0];
    IrValue *access = irb_begin_access(&b, fld, IR_ACCESS_READ, true);
    IrValue *result = irb_load(&b, access, IR_F_TRIVIAL);
    irb_end_access(&b, access);
    irb_end_borrow(&b, nested);
    irb_end_borrow(&b, loan);
    irb_destroy_addr(&b, tmp);
    irb_dealloc_stack(&b, tmp);
    if (barrier != 1) irb_destroy(&b, replacement);
    irb_return(&b, result);
    bool ok = ir_verify_func(w->m, b.f);
    Arena a;
    arena_init(&a, 64u * 1024u);
    if (ok) (void)ir_opt_arc_pass(w->m, b.f, &a);
    arena_free(&a);
    unsigned copies = 0, loans = 0;
    for (const IrInst *i = b.f->blocks.items[0]->first; i; i = i->next) {
        copies += i->op == IR_COPY_ADDR_OP;
        loans += i->op == IR_LOAD_BORROW_OP;
    }
    ok = ok && ir_verify_func(w->m, b.f) && loans == 1 && copies == (barrier != 0) &&
         (access->def->at.flags & IR_F_DYNAMIC);
    ok = ok && ir_opt_finish_projections(w->m, b.f) && ir_verify_func(w->m, b.f);
    unsigned starts = 0, ends = 0;
    for (const IrInst *i = b.f->blocks.items[0]->first; i; i = i->next) {
        if (i->op == IR_BEGIN_ACCESS_OP) {
            ++starts;
            ok = ok && (i->at.flags & IR_F_DYNAMIC);
        }
        ends += i->op == IR_END_ACCESS_OP;
    }
    ok = ok && starts == 1u + (barrier == 3) && starts == ends && access->def->block;
    if (!ok) fprintf(stderr, "snapshot %u copies=%u loans=%u %s\n", barrier, copies, loans,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
    return ok;
}

static bool test_last_borrow(unsigned mode) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const bool local = mode != 2, live = mode == 1;
    IrB b = begin(w, "last_borrow", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Root, local ? IR_IN_OWNED : IR_INDIRECT_IN_GUARANTEED)},
    }), NULL);
    b.f->stage = IR_CANONICAL;
    IrValue *addr = param(&b, 0);
    if (local) {
        addr = irb_alloc_stack(&b, w->Root, NULL);
        irb_store(&b, param(&b, 0), addr, IR_F_INIT);
    }
    IrValue *loan = irb_load_borrow(&b, addr);
    IrValue *nested = irb_borrow(&b, loan);
    IrValue *field = irb_inst(&b, IR_REF_ELEMENT_ADDR_OP, &nested, 1,
                              &(IrAttrs){.decl = w->root_fields[2]}, NULL, 0)->results[0];
    if (live) irb_inst(&b, IR_FIX_LIFETIME_OP, &field, 1, NULL, NULL, 0);
    irb_end_borrow(&b, nested);
    irb_end_borrow(&b, loan);
    if (local) {
        irb_destroy_addr(&b, addr);
        irb_dealloc_stack(&b, addr);
    }
    irb_return(&b, NULL);
    bool ok = ir_verify_func(w->m, b.f) && ir_opt_finish_projections(w->m, b.f) && ir_verify_func(w->m, b.f);
    ok = ok && (field->def->block != NULL) == live && (nested->def->block != NULL) == live &&
         (loan->def->block != NULL) == (live || !local);
    if (!ok) fprintf(stderr, "last borrow %u %s\n", mode,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
    return ok;
}

static IrFunc *transfer_chain(World *w, const char *name, unsigned mode) {
    const Ty *t = w->Root;
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(t, IR_IN_OWNED)},
        .results = {slot(t, IR_OUT_OWNED)},
    }), NULL);
    b.f->stage = IR_CANONICAL;
    IrValue *whole = NULL;
    IrValue *src = irb_alloc_stack(&b, t, NULL);
    if (mode >= 3) {
        const Dcl *some;
        const Ty *opt = tv_trivial_opt_enum(w, "Ticket", t, &some, NULL);
        whole = irb_alloc_stack(&b, opt, NULL);
        irb_store(&b, irb_enum(&b, opt, some, param(&b, 0)), whole, IR_F_INIT);
        IrValue *payload = irb_inst(&b, IR_ENUM_DATA_ADDR_OP, &whole, 1,
                                     &(IrAttrs){.decl = some}, NULL, 0)->results[0];
        irb_copy_addr(&b, payload, src, IR_F_INIT);
    } else irb_store(&b, param(&b, 0), src, IR_F_INIT);
    IrValue *v = irb_load(&b, src, IR_F_COPY);
    IrValue *dst = irb_alloc_stack(&b, t, NULL);
    irb_store(&b, irb_copy(&b, v), dst, IR_F_INIT);
    if (mode == 1) (void)call(&b, decl_obs_void(w, "observe"), 0, 0, NULL);
    if (mode == 2) (void)irb_inst(&b, IR_IS_UNIQUE_OP, &dst, 1, NULL, NULL, 0);
    IrValue *result = irb_load(&b, dst, IR_F_TAKE);
    irb_dealloc_stack(&b, dst);
    irb_destroy(&b, v);
    irb_destroy_addr(&b, src);
    if (whole) {
        if (mode == 4) (void)call(&b, decl_obs_void(w, "observe"), 0, 0, NULL);
        irb_destroy_addr(&b, whole);
        irb_dealloc_stack(&b, whole);
    }
    irb_dealloc_stack(&b, src);
    irb_return(&b, result);
    return b.f;
}

static bool test_transfer_chain(unsigned mode) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    IrFunc *f = transfer_chain(w, "transfer", mode);
    bool move = mode == 0 || mode >= 3;
    bool ok = ir_verify_func(w->m, f) && ir_opt_arc_transfer(f) == move && ir_verify_func(w->m, f);
    unsigned copies = 0, takes = 0, destroys = 0;
    for (const IrInst *i = f->blocks.items[0]->first; i; i = i->next) {
        copies += i->op == IR_COPY_VALUE_OP || (i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY));
        takes += i->op == IR_TAKE_ENUM_DATA_ADDR_OP || (i->op == IR_COPY_ADDR_OP && (i->at.flags & IR_F_TAKE));
        destroys += i->op == IR_DESTROY_VALUE_OP || i->op == IR_DESTROY_ADDR_OP;
    }
    ok = ok && copies == (move ? 0u : 2u) && takes == (mode == 3 ? 2u : 0u) &&
         destroys == copies + (mode == 4);
    if (ok && mode == 0) {
        IrFunc *original = transfer_chain(w, "original", mode);
        TvResult r = tv_validate_with(w, original, f, 16, 12, UINT64_C(0x845a00), TV_F_OPT_DEFAULT);
        ok = r.ok;
        if (!ok) fprintf(stderr, "transfer chain %s\n", r.why);
    }
    if (!ok) fprintf(stderr, "transfer %u copies=%u takes=%u destroys=%u %s\n", mode, copies, takes, destroys,
                     w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    world_free(w);
    return ok;
}

static bool test_arc_slot_load_borrow_soundness(bool neg_store_before_destroy, bool explicit_borrow) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *rty = w->Root;
    const Ty *i64 = w->Int64;
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(rty, IR_IN_OWNED), slot(rty, IR_IN_OWNED)},
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    });
    IrB b = begin(w, "slot_load_borrow_snd", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *x = param(&b, 0);
    IrValue *y = param(&b, 1);
    IrValue *s = irb_alloc_stack(&b, rty, NULL);
    irb_store(&b, x, s, IR_F_INIT);
    (void)call(&b, decl_obs_void(w, "obs_slb"), 0, 0, NULL);
    IrValue *ba = irb_begin_access(&b, s, IR_ACCESS_READ, false);
    IrValue *ld = irb_load(&b, ba, IR_F_COPY);
    irb_end_access(&b, ba);
    IrValue *owner = explicit_borrow ? irb_borrow(&b, ld) : ld;
    if (neg_store_before_destroy) {
        irb_store(&b, y, s, IR_F_ASSIGN);
    }
    IrValue *fld = irb_inst(&b, IR_REF_ELEMENT_ADDR_OP, &owner, 1,
                            &(IrAttrs){.decl = w->root_fields[2]}, NULL, 0)->results[0];
    IrValue *fa = explicit_borrow ? fld : irb_begin_access(&b, fld, IR_ACCESS_READ, true);
    IrValue *fv = irb_load(&b, fa, IR_F_TRIVIAL);
    if (explicit_borrow) {
        IrValue *slot = irb_alloc_stack(&b, rty, NULL);
        IrValue *addr = irb_inst(&b, IR_STORE_BORROW_OP, (IrValue *[]){owner, slot},
                                 2, NULL, NULL, 0)->results[0];
        irb_inst(&b, IR_FIX_LIFETIME_OP, &addr, 1, NULL, NULL, 0);
        irb_end_borrow(&b, addr);
        irb_dealloc_stack(&b, slot);
        irb_end_borrow(&b, owner);
    } else {
        irb_end_access(&b, fa);
    }
    irb_destroy(&b, ld);
    if (!neg_store_before_destroy) {
        irb_destroy(&b, y);
    }
    irb_destroy_addr(&b, s);
    irb_dealloc_stack(&b, s);
    irb_return(&b, fv);
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  slot_load_borrow verify fail: %s\n",
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "(no msg)");
        world_free(w); return false;
    }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    bool has_lb = false, has_slot = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_LOAD_BORROW_OP) has_lb = true;
            if (it->op == IR_STORE_BORROW_OP) has_slot = true;
        }
    }
    bool ok = ir_verify_func(w->m, f) && !has_slot && (has_lb == !neg_store_before_destroy);
    world_free(w);
    return ok;
}

static bool test_arc_local_slot_dyn_access(bool neg_nested_modify, bool expect_stripped) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = w->Int64;
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(i64, IR_IN_TRIVIAL)},
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    });
    IrB b = begin(w, "local_slot_dyn_access", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *val = param(&b, 0);
    IrValue *s = irb_alloc_stack(&b, i64, NULL);
    irb_store(&b, val, s, IR_F_INIT);
    IrValue *ba1 = irb_begin_access(&b, s, IR_ACCESS_MODIFY, true);
    if (neg_nested_modify) {
        IrValue *ba2 = irb_begin_access(&b, s, IR_ACCESS_MODIFY, true);
        irb_store(&b, val, ba2, IR_F_TRIVIAL);
        irb_end_access(&b, ba2);
    }
    IrValue *v = irb_load(&b, ba1, IR_F_TRIVIAL);
    irb_end_access(&b, ba1);
    irb_dealloc_stack(&b, s);
    irb_return(&b, v);
    if (!ir_verify_func(w->m, f)) { world_free(w); return false; }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    bool any_dyn = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_BEGIN_ACCESS_OP && (it->at.flags & IR_F_DYNAMIC))
                any_dyn = true;
        }
    }
    bool ok = ir_verify_func(w->m, f) && (any_dyn == !expect_stripped);
    world_free(w);
    return ok;
}

static bool test_arc_loop_hoist_case(int mode, bool expect_hoisted) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *o = obj_ty(w);
    const Ty *i1 = ty_builtin(w->cx, "Int1");

    IrFunc *helper_guar = NULL;
    {
        const IrSig *hsig = make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(o, IR_IN_GUARANTEED), slot(i1, IR_IN_TRIVIAL)},
        });
        IrB hb = begin(w, "lh_helper_guar", hsig, NULL);
        IrValue *hp = param(&hb, 0);
        IrValue *hc = param(&hb, 1);
        /* Give helper_guar a tiny loop so arc_inline_owned leaves the call intact. */
        IrBlock *h_hdr = irb_block(&hb);
        IrBlock *h_body = irb_block(&hb);
        IrBlock *h_exit = irb_block(&hb);
        irb_br(&hb, h_hdr, NULL, 0);
        irb_at(&hb, h_hdr);
        irb_cond_br(&hb, hc, h_body, h_exit);
        irb_at(&hb, h_body);
        if (mode == 1) {
            IrValue *hs = irb_alloc_stack(&hb, o, NULL);
            IrValue *hcp = irb_copy(&hb, hp);
            irb_store(&hb, hcp, hs, IR_F_INIT);
            (void)irb_inst(&hb, IR_IS_UNIQUE_OP, &hs, 1, NULL, NULL, 0);
            irb_destroy_addr(&hb, hs);
            irb_dealloc_stack(&hb, hs);
        }
        irb_br(&hb, h_hdr, NULL, 0);
        irb_at(&hb, h_exit);
        irb_return(&hb, NULL);
        hb.f->stage = IR_CANONICAL;
        if (!ir_verify_func(w->m, hb.f)) {
            fprintf(stderr, "  loop_hoist helper mode=%d verify fail: %s\n", mode,
                    w->cx->refusals.count ? w->cx->refusals.items[0].text : "(no msg)");
            world_free(w);
            return false;
        }
        helper_guar = hb.f;
    }
    IrFunc *helper_own = NULL;
    {
        const IrSig *hsig = make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(o, IR_IN_OWNED)},
        });
        IrB hb = begin(w, "lh_helper_own", hsig, NULL);
        irb_destroy(&hb, param(&hb, 0));
        irb_return(&hb, NULL);
        hb.f->stage = IR_CANONICAL;
        if (!ir_verify_func(w->m, hb.f)) { world_free(w); return false; }
        helper_own = hb.f;
    }

    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, mode == 0 ? IR_IN_OWNED : IR_IN_GUARANTEED), slot(i1, IR_IN_TRIVIAL)},
    });
    IrB b = begin(w, "loop_hoist_fn", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *x = param(&b, 0);
    IrValue *cond = param(&b, 1);
    IrBlock *bb_hdr = irb_block(&b);
    IrBlock *bb_body = irb_block(&b);
    IrBlock *bb_exit = irb_block(&b);

    if (mode == 2) {
        /* Loop-varying owned param %cur carried across back-edge must NOT be hoisted. */
        IrValue *init_cur = irb_copy(&b, x);
        IrValue *cur = irb_param(&b, bb_hdr, o, false, IR_OWNED);
        irb_br(&b, bb_hdr, &init_cur, 1);

        irb_at(&b, bb_hdr);
        irb_cond_br(&b, cond, bb_body, bb_exit);

        irb_at(&b, bb_body);
        IrValue *c = irb_copy(&b, cur);
        (void)CALL(&b, helper_guar, c, cond);
        irb_destroy(&b, c);
        irb_br(&b, bb_hdr, &cur, 1);

        irb_at(&b, bb_exit);
        irb_destroy(&b, cur);
        irb_return(&b, NULL);
    } else {
        irb_br(&b, bb_hdr, NULL, 0);

        irb_at(&b, bb_hdr);
        irb_cond_br(&b, cond, bb_body, bb_exit);

        irb_at(&b, bb_body);
        IrValue *c = irb_copy(&b, x);
        if (mode == 3) {
            (void)CALL(&b, helper_own, c);
        } else {
            (void)CALL(&b, helper_guar, c, cond);
            irb_destroy(&b, c);
        }
        irb_br(&b, bb_hdr, NULL, 0);

        irb_at(&b, bb_exit);
        if (mode == 0) irb_destroy(&b, x);
        irb_return(&b, NULL);
    }

    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  loop_hoist mode=%d verify fail: %s\n", mode,
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "(no msg)");
        world_free(w);
        return false;
    }
    IrBlock *entry = f->blocks.items[0];
    uint32_t pre_copies_before = 0;
    for (const IrInst *it = entry->first; it; it = it->next) {
        if (it->op == IR_COPY_VALUE_OP) pre_copies_before++;
    }
    uint32_t exit_destroys_before = 0;
    for (const IrInst *it = bb_exit->first; it; it = it->next) {
        if (it->op == IR_DESTROY_VALUE_OP) exit_destroys_before++;
    }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    uint32_t pre_copies_after = 0;
    uint32_t exit_destroys_after = 0;
    uint32_t body_copies_after = 0;
    for (const IrInst *it = entry->first; it; it = it->next) {
        if (it->op == IR_COPY_VALUE_OP) pre_copies_after++;
    }
    for (const IrInst *it = bb_exit->first; it; it = it->next) {
        if (it->op == IR_DESTROY_VALUE_OP) exit_destroys_after++;
    }
    for (const IrInst *it = bb_body->first; it; it = it->next) {
        if (it->op == IR_COPY_VALUE_OP) body_copies_after++;
    }
    bool hoisted = (body_copies_after == 0) &&
                   ((pre_copies_after > pre_copies_before && exit_destroys_after > exit_destroys_before) ||
                    (mode == 0 && exit_destroys_after == 1 && pre_copies_after == 0));
    bool ok = ir_verify_func(w->m, f) && (hoisted == expect_hoisted);
    world_free(w);
    return ok;
}

static bool test_arc_sese_borrow_case(int mode, bool expect_borrow) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *o = obj_ty(w);
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrFunc *obs = decl_obs_void(w, "sese_obs");
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_INDIRECT_IN_GUARANTEED), slot(i1, IR_IN_TRIVIAL),
                   slot(i1, IR_IN_TRIVIAL)},
    });
    if (mode == 1) {
        sig = make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(o, IR_INDIRECT_INOUT), slot(i1, IR_IN_TRIVIAL),
                       slot(i1, IR_IN_TRIVIAL)},
        });
    }
    IrB b = begin(w, "sese_borrow_fn", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *root = param(&b, 0);
    IrValue *c0 = param(&b, 1);
    IrValue *c1 = param(&b, 2);
    IrBlock *bb_s0 = irb_block(&b);
    IrBlock *bb_s1 = irb_block(&b);
    IrBlock *bb_s1a = irb_block(&b);
    IrBlock *bb_s1b = irb_block(&b);
    IrBlock *bb_jn = irb_block(&b);
    IrBlock *bb_hdr = (mode == 3) ? irb_block(&b) : NULL;

    if (mode == 3) {
        irb_br(&b, bb_hdr, NULL, 0);
        irb_at(&b, bb_hdr);
    }
    IrValue *tmp = irb_alloc_stack(&b, o, NULL);
    IrValue *acc = irb_begin_access(&b, root, IR_ACCESS_READ, false);
    IrValue *v = irb_load(&b, acc, IR_F_COPY);
    irb_end_access(&b, acc);
    irb_store(&b, v, tmp, IR_F_INIT);
    irb_cond_br(&b, c0, bb_s0, bb_s1);

    irb_at(&b, bb_s0);
    irb_br(&b, bb_jn, NULL, 0);

    irb_at(&b, bb_s1);
    irb_cond_br(&b, c1, bb_s1a, bb_s1b);

    irb_at(&b, bb_s1a);
    if (mode == 1) {
        IrValue *macc = irb_begin_access(&b, root, IR_ACCESS_MODIFY, false);
        irb_end_access(&b, macc);
    }
    if (mode == 3) {
        irb_destroy_addr(&b, tmp);
        irb_dealloc_stack(&b, tmp);
        irb_br(&b, bb_hdr, NULL, 0);
    } else {
        irb_br(&b, bb_jn, NULL, 0);
    }

    irb_at(&b, bb_s1b);
    if (mode == 2) (void)call(&b, obs, 0, 0, NULL);
    irb_br(&b, bb_jn, NULL, 0);

    irb_at(&b, bb_jn);
    irb_destroy_addr(&b, tmp);
    irb_dealloc_stack(&b, tmp);
    irb_return(&b, NULL);

    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  sese_borrow mode=%d verify fail before\n", mode);
        world_free(w);
        return false;
    }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    bool has_lb = false, has_sb = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_LOAD_BORROW_OP) has_lb = true;
            if (it->op == IR_STORE_BORROW_OP) has_sb = true;
        }
    }
    bool borrowed = has_lb && has_sb;
    bool ok = ir_verify_func(w->m, f) && (borrowed == expect_borrow);
    world_free(w);
    return ok;
}

static bool test_arc_sese_borrow_ro_sub(bool mod_neg) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *o = obj_ty(w);
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_INDIRECT_INOUT), slot(i1, IR_IN_TRIVIAL)},
    });
    IrB b = begin(w, "sese_borrow_ro_sub_fn", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *root = param(&b, 0);
    IrValue *c0 = param(&b, 1);
    IrBlock *bb_t = irb_block(&b);
    IrBlock *bb_f = irb_block(&b);
    IrBlock *bb_jn = irb_block(&b);

    IrValue *acc = irb_begin_access(&b, root, IR_ACCESS_READ, false);
    IrValue *v = irb_load(&b, acc, IR_F_COPY);
    irb_end_access(&b, acc);
    IrValue *acc2 = irb_begin_access(&b, root, mod_neg ? IR_ACCESS_MODIFY : IR_ACCESS_READ, false);
    irb_end_access(&b, acc2);
    IrValue *bv = irb_inst(&b, IR_BEGIN_BORROW_OP, &v, 1, NULL, NULL, 0)->results[0];
    irb_cond_br(&b, c0, bb_t, bb_f);

    irb_at(&b, bb_t);
    irb_br(&b, bb_jn, NULL, 0);

    irb_at(&b, bb_f);
    irb_br(&b, bb_jn, NULL, 0);

    irb_at(&b, bb_jn);
    irb_end_borrow(&b, bv);
    irb_destroy(&b, v);
    irb_return(&b, NULL);

    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  sese_borrow_ro_sub mod=%d verify fail before\n", mod_neg);
        world_free(w);
        return false;
    }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    bool has_lb = false, has_lc = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_LOAD_BORROW_OP) has_lb = true;
            if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_COPY)) has_lc = true;
        }
    }
    bool ok = ir_verify_func(w->m, f) && (mod_neg ? (!has_lb && has_lc) : (has_lb && !has_lc));
    world_free(w);
    return ok;
}

static bool test_arc_sese_elim_copy_case(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *o = obj_ty(w);
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED), slot(i1, IR_IN_TRIVIAL),
                   slot(i1, IR_IN_TRIVIAL)},
    });
    IrB b = begin(w, "sese_elim_copy_fn", sig, NULL);
    IrFunc *f = b.f;
    f->stage = IR_CANONICAL;
    IrValue *x = param(&b, 0);
    IrValue *c0 = param(&b, 1);
    IrValue *c1 = param(&b, 2);
    IrBlock *bb_s0 = irb_block(&b);
    IrBlock *bb_s1 = irb_block(&b);
    IrBlock *bb_s1a = irb_block(&b);
    IrBlock *bb_s1b = irb_block(&b);
    IrBlock *bb_jn = irb_block(&b);

    IrValue *s = irb_alloc_stack(&b, o, NULL);
    IrValue *cp = irb_copy(&b, x);
    irb_store(&b, cp, s, IR_F_INIT);
    irb_cond_br(&b, c0, bb_s0, bb_s1);

    irb_at(&b, bb_s0);
    irb_br(&b, bb_jn, NULL, 0);

    irb_at(&b, bb_s1);
    irb_cond_br(&b, c1, bb_s1a, bb_s1b);

    irb_at(&b, bb_s1a);
    irb_br(&b, bb_jn, NULL, 0);

    irb_at(&b, bb_s1b);
    irb_br(&b, bb_jn, NULL, 0);

    irb_at(&b, bb_jn);
    irb_destroy_addr(&b, s);
    irb_dealloc_stack(&b, s);
    irb_destroy(&b, x);
    irb_return(&b, NULL);

    if (!ir_verify_func(w->m, f)) { world_free(w); return false; }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_arc_pass(w->m, f, &a);
    arena_free(&a);
    uint32_t copies = 0, destroys = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_COPY_VALUE_OP) copies++;
            if (it->op == IR_DESTROY_VALUE_OP) destroys++;
        }
    }
    bool ok = ir_verify_func(w->m, f) && copies == 0 && destroys == 0;
    world_free(w);
    return ok;
}

bool tv_run_arc_opt_suite(TvArcOptStats *stats) {
    memset(stats, 0, sizeof *stats);
    bool ok = true;

    for (size_t i = 0; i < sizeof arc_valid_cases / sizeof *arc_valid_cases; i++) {
        const ArcCase *ac = &arc_valid_cases[i];
        stats->hand_total++;
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const IrSig *sig = ac->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        if (ac->build_after) ac->build_after(w, &b0);
        else ac->build_before(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        ac->build_before(w, &b1);
        b1.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, b0.f)) {
            fprintf(stderr, "FAIL arc case %s: before invalid\n", ac->name);
            ok = false;
            world_free(w);
            continue;
        }
        uint32_t n0 = tv_count_insts(b1.f);
        if (!ir_opt_func_with(w->m, b1.f, IR_OPT_ALL_OPT) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL arc case %s: opt/verify failed\n", ac->name);
            ok = false;
            world_free(w);
            continue;
        }
        uint32_t n1 = tv_count_insts(b1.f);
        if (ac->expect_smaller && n1 >= n0) {
            fprintf(stderr, "FAIL arc case %s: expected shrink (%u -> %u)\n", ac->name, n0, n1);
            ok = false;
            world_free(w);
            continue;
        }
        TvResult r = tv_validate_with(w, b0.f, b1.f, 16, 12, UINT64_C(0x44440000) + i,
                                      TV_F_OPT_DEFAULT);
        if (!r.ok) {
            fprintf(stderr, "FAIL arc case %s: %s\n", ac->name, r.why);
            ok = false;
        } else {
            stats->hand_passed++;
        }
        world_free(w);
    }

    /* Extra structural + negative tests for single-owner box exclusivity and take-store. */
    for (unsigned mode = 0; mode < 6; ++mode) {
        ++stats->hand_total;
        if (test_unique_path(mode)) ++stats->hand_passed;
        else { fprintf(stderr, "FAIL unique path %u\n", mode); ok = false; }
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        ++stats->hand_total;
        if (test_last_borrow(mode)) ++stats->hand_passed;
        else ok = false;
    }
    for (unsigned mode = 0; mode < 5; ++mode) {
        ++stats->hand_total;
        if (test_transfer_chain(mode)) ++stats->hand_passed;
        else ok = false;
    }
    stats->hand_total += 12;
    if (test_indirect_snapshot(0)) stats->hand_passed++;
    else ok = false;
    if (test_arc_single_owner_box_case(false, false, false, true)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: single_owner_box_pos\n"); ok = false; }
    if (test_arc_take_store_into_new_box(false, true)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: take_store_into_new_box_pos\n"); ok = false; }
    if (test_arc_access_dom_cross_block(false, true)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: access_dom_cross_block_pos\n"); ok = false; }
    if (test_arc_fresh_alloc_access(false, true)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: fresh_alloc_access_pos\n"); ok = false; }
    if (test_arc_slot_load_borrow_soundness(false, false)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: slot_load_borrow_pos\n"); ok = false; }
    if (test_arc_slot_load_borrow_soundness(false, true)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: borrow_projection\n"); ok = false; }
    if (test_arc_local_slot_dyn_access(false, true)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: local_slot_dyn_access_pos\n"); ok = false; }
    if (test_arc_loop_hoist_case(0, true)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: loop_hoist_pos\n"); ok = false; }
    if (test_arc_sese_borrow_case(0, true)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: sese_borrow_pos\n"); ok = false; }
    if (test_arc_sese_elim_copy_case()) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: sese_elim_copy_pos\n"); ok = false; }
    if (test_arc_sese_borrow_ro_sub(false)) stats->hand_passed++;
    else { fprintf(stderr, "FAIL arc extra: sese_borrow_ro_sub_pos\n"); ok = false; }

    stats->planted_total += 22;
    for (unsigned barrier = 1; barrier <= 3; ++barrier) {
        if (test_indirect_snapshot(barrier)) stats->planted_rejected++;
        else ok = false;
    }
    if (test_arc_slot_take_last_across_call()) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: slot_take_last_across_call\n"); ok = false; }
    if (test_arc_partial_apply_devirt_freed_addr_capture()) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: partial_apply_devirt_freed_addr_capture\n"); ok = false; }
    if (test_arc_single_owner_box_case(true, false, false, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: single_owner_box_two_pa\n"); ok = false; }
    if (test_arc_single_owner_box_case(false, true, false, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: single_owner_box_caller_acc\n"); ok = false; }
    if (test_arc_single_owner_box_case(false, false, true, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: single_owner_box_pub\n"); ok = false; }
    if (test_arc_take_store_into_new_box(true, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: take_store_use_after\n"); ok = false; }
    if (test_arc_access_dom_cross_block(true, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: access_dom_call_invalidates\n"); ok = false; }
    if (test_arc_fresh_alloc_access(true, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: fresh_alloc_access_after_call\n"); ok = false; }
    if (test_arc_slot_take_overwrite_conservative()) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: slot_take_overwrite_conservative\n"); ok = false; }
    if (test_arc_slot_load_borrow_soundness(true, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: slot_load_borrow_store_before_destroy\n"); ok = false; }
    if (test_arc_slot_load_borrow_soundness(true, true)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: borrow_projection_assignment\n"); ok = false; }
    if (test_arc_local_slot_dyn_access(true, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: local_slot_dyn_access_nested_modify\n"); ok = false; }
    if (test_arc_loop_hoist_case(1, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: loop_hoist_is_unique\n"); ok = false; }
    if (test_arc_loop_hoist_case(2, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: loop_hoist_x_destroyed\n"); ok = false; }
    if (test_arc_loop_hoist_case(3, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: loop_hoist_consumed_copy\n"); ok = false; }
    if (test_arc_sese_borrow_case(1, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: sese_borrow_mutates_root\n"); ok = false; }
    if (test_arc_sese_borrow_case(2, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: sese_borrow_unknown_call\n"); ok = false; }
    if (test_arc_sese_borrow_case(3, false)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: sese_borrow_cycle\n"); ok = false; }
    if (test_arc_sese_borrow_ro_sub(true)) stats->planted_rejected++;
    else { fprintf(stderr, "FAIL arc neg: sese_borrow_ro_sub_mod\n"); ok = false; }

    for (size_t i = 0; i < sizeof arc_planted_bugs / sizeof *arc_planted_bugs; i++) {
        const ArcCase *ab = &arc_planted_bugs[i];
        stats->planted_total++;
        World *w = world_new();
        const IrSig *sig = ab->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        ab->build_before(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        ab->build_after(w, &b1);
        b1.f->stage = IR_CANONICAL;

        TvResult r = tv_validate_with(w, b0.f, b1.f, 16, 12, UINT64_C(0x55550000) + i,
                                      TV_F_OPT_DEFAULT);
        if (!r.ok) {
            stats->planted_rejected++;
            printf("  arc-planted %-28s REJECTED (%s)\n", ab->name, r.why);
        } else {
            fprintf(stderr, "  arc-planted %-28s MISSED!\n", ab->name);
            ok = false;
        }
        world_free(w);
    }

    return ok && stats->hand_passed == stats->hand_total &&
           stats->planted_rejected == stats->planted_total;
}
