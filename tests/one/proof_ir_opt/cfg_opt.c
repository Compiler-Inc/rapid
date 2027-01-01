/*
 * cfg_opt.c: soundness, effect-trace, aliasing, and planted-bug tests for
 * one/ir_opt_cfg.c.
 *
 * Covers:
 *   1. Global RLE (diamonds, loops, non-escaping stack across calls, alias safety
 *      under TV_F_ALIAS_FIRST_TWO_ADDRS).
 *   2. Backward-liveness / post-dominator DSE (diamonds, dead-at-exit, preserving
 *      observable param writes TV_EV_WRITE, read-before-overwrite safety).
 *   3. TempRValueElimination (trivial and non-trivial [init]/[take]).
 *   4. SimplifyCFG (trampoline + param perm, linear block merge, diamond->select
 *      for Int1 & Int64, hoist common ops, sink common tail stores).
 *   5. General JumpThreading (correlated cmp, single-use & multi-use safety,
 *      switch_value constant param).
 *   6. Planted wrong-opt negative tests verifying tv_validate_with rejects them.
 */
#include "ir_opt_cfg.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

typedef bool (*CfgPassFn)(IrModule *m, IrFunc *f, Arena *arena);

typedef enum CfgCheckMode {
    CFG_CHECK_FULL = 0,       /* tv_validate_with (sym + exec) */
    CFG_CHECK_EXEC_64,        /* tv_check_exec_with (64 seeds; for branch-count-changing transforms) */
    CFG_CHECK_TEMP_ELIM,      /* ir_verify_func + exact temp/copy_addr elimination & store verification */
} CfgCheckMode;

typedef struct CfgCase {
    const char *name;
    const IrSig *(*sig)(World *w);
    CfgPassFn pass;
    uint32_t tv_flags;
    bool expect_changed;
    bool expect_smaller_or_fewer_blocks;
    CfgCheckMode mode;
    void (*build_before)(World *w, IrB *b);
    void (*build_after)(World *w, IrB *b); /* NULL => run pass on clone */
} CfgCase;

static const Ty *cfg_obj_ty(World *w) {
    return ty_builtin(w->cx, "NativeObject");
}

static IrValue *cfg_i1(IrB *b, World *w, int v) {
    return irb_int(b, w->Int1, v);
}

static IrValue *cfg_i64(IrB *b, World *w, int64_t v) {
    return irb_int(b, w->Int64, v);
}

static IrValue *cfg_bin(IrB *b, const char *name, const Ty *res, IrValue *x, IrValue *y) {
    IrValue *ops[2] = {x, y};
    return irb_builtin(b, name, NULL, res, ops, 2);
}

static IrFunc *cfg_decl_obs(World *w, const char *name) {
    return declare(w, name, make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
}

static void cfg_br_args(IrB *b, IrBlock *to, IrValue *const *args, uint32_t count) {
    irb_br(b, to, args, count);
}

static const IrSig *sig_i_to_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_i1_to_i1(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_i1_i_i_to_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                   slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_p2_i2_to_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT), slot(w->Int64, IR_INDIRECT_INOUT),
                   slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_p_i_i1_to_i(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL),
                   slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
}

static const IrSig *sig_p_i_void(World *w) {
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)},
    });
}

static const IrSig *sig_o_p_void(World *w) {
    const Ty *o = cfg_obj_ty(w);
    return make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(o, IR_IN_OWNED), slot(o, IR_INDIRECT_OUT)},
    });
}

/* ---- 1. Global RLE cases ---- */

static void c_rle_diamond(World *w, IrB *b) {
    (void)w;
    IrValue *p = param(b, 0);
    IrValue *v = param(b, 1);
    IrValue *c = param(b, 2);
    irb_store(b, v, p, IR_F_TRIVIAL);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bj = irb_block(b);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    irb_br(b, bj, NULL, 0);
    irb_at(b, bf);
    irb_br(b, bj, NULL, 0);
    irb_at(b, bj);
    IrValue *ld = irb_load(b, p, IR_F_TRIVIAL);
    irb_return(b, ld);
}

static void c_rle_loop(World *w, IrB *b) {
    IrValue *p = param(b, 0);
    IrValue *v = param(b, 1);
    IrValue *c = param(b, 2);
    (void)c;
    irb_store(b, v, p, IR_F_TRIVIAL);
    IrValue *init_n = cfg_bin(b, "and_Int64", w->Int64, v, cfg_i64(b, w, 7));
    IrValue *init_acc = cfg_i64(b, w, 0);
    IrBlock *hdr = irb_block(b), *body = irb_block(b), *exit = irb_block(b);
    IrValue *hn = irb_param(b, hdr, w->Int64, false, IR_NONE);
    IrValue *hacc = irb_param(b, hdr, w->Int64, false, IR_NONE);
    IrValue *hargs[2] = {init_n, init_acc};
    cfg_br_args(b, hdr, hargs, 2);
    irb_at(b, hdr);
    IrValue *done = cfg_bin(b, "cmp_eq_Int64", w->Int1, hn, cfg_i64(b, w, 0));
    irb_cond_br(b, done, exit, body);
    irb_at(b, body);
    IrValue *ld = irb_load(b, p, IR_F_TRIVIAL);
    IrValue *nacc = cfg_bin(b, "add_Int64", w->Int64, hacc, ld);
    IrValue *nn = cfg_bin(b, "sub_Int64", w->Int64, hn, cfg_i64(b, w, 1));
    IrValue *bargs[2] = {nn, nacc};
    cfg_br_args(b, hdr, bargs, 2);
    irb_at(b, exit);
    irb_return(b, hacc);
}

static void c_rle_alias_barrier(World *w, IrB *b) {
    (void)w;
    IrValue *p0 = param(b, 0);
    IrValue *p1 = param(b, 1);
    IrValue *v0 = param(b, 2);
    IrValue *v1 = param(b, 3);
    irb_store(b, v0, p0, IR_F_TRIVIAL);
    irb_store(b, v1, p1, IR_F_TRIVIAL);
    IrValue *ld = irb_load(b, p0, IR_F_TRIVIAL);
    irb_return(b, ld);
}

static void c_rle_local_across_call(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, s, IR_F_TRIVIAL);
    (void)call(b, cfg_decl_obs(w, "cfg_obs_rle"), 0, 0, NULL);
    IrValue *ld = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, ld);
}

/* ---- 2. Post-dominator / backward-liveness DSE cases ---- */

static void c_dse_diamond_overwrite(World *w, IrB *b) {
    IrValue *c = param(b, 0);
    IrValue *a = param(b, 1);
    IrValue *d = param(b, 2);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, cfg_i64(b, w, 99), s, IR_F_TRIVIAL);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bj = irb_block(b);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    irb_store(b, a, s, IR_F_TRIVIAL);
    irb_br(b, bj, NULL, 0);
    irb_at(b, bf);
    irb_store(b, d, s, IR_F_TRIVIAL);
    irb_br(b, bj, NULL, 0);
    irb_at(b, bj);
    IrValue *ld = irb_load(b, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, ld);
}

static void c_dse_dead_at_exit(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, x);
}

static void c_dse_keeps_param_write(World *w, IrB *b) {
    IrValue *p = param(b, 0);
    IrValue *x = param(b, 1);
    irb_store(b, cfg_i64(b, w, 1), p, IR_F_TRIVIAL);
    irb_store(b, x, p, IR_F_TRIVIAL);
    irb_return(b, NULL);
}

static void c_dse_keeps_read_before_overwrite(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *s = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, cfg_i64(b, w, 7), s, IR_F_TRIVIAL);
    IrValue *v = irb_load(b, s, IR_F_TRIVIAL);
    irb_store(b, x, s, IR_F_TRIVIAL);
    irb_dealloc_stack(b, s);
    irb_return(b, v);
}

/* ---- 3. TempRValueElimination cases ---- */

static void c_temp_rvalue_trivial(World *w, IrB *b) {
    IrValue *p = param(b, 0);
    IrValue *x = param(b, 1);
    IrValue *tmp = irb_alloc_stack(b, w->Int64, NULL);
    irb_store(b, x, tmp, IR_F_TRIVIAL);
    irb_copy_addr(b, tmp, p, IR_F_TAKE | IR_F_INIT);
    irb_dealloc_stack(b, tmp);
    irb_return(b, NULL);
}

static void c_temp_rvalue_owned(World *w, IrB *b) {
    const Ty *o = cfg_obj_ty(w);
    IrValue *x = param(b, 0);
    IrValue *dst = param(b, 1);
    IrValue *tmp = irb_alloc_stack(b, o, NULL);
    irb_store(b, x, tmp, IR_F_INIT);
    irb_copy_addr(b, tmp, dst, IR_F_TAKE | IR_F_INIT);
    irb_dealloc_stack(b, tmp);
    irb_return(b, NULL);
}

/* ---- 4. SimplifyCFG cases ---- */

static void c_cfg_merge_chain(World *w, IrB *b) {
    (void)w;
    IrValue *x = param(b, 0);
    IrBlock *b1 = irb_block(b), *b2 = irb_block(b);
    irb_br(b, b1, NULL, 0);
    irb_at(b, b1);
    IrValue *p1 = irb_param(b, b2, w->Int64, false, IR_NONE);
    IrValue *one = cfg_i64(b, w, 1);
    IrValue *sum = cfg_bin(b, "add_Int64", w->Int64, x, one);
    cfg_br_args(b, b2, &sum, 1);
    irb_at(b, b2);
    irb_return(b, p1);
}

static void c_cfg_trampoline_perm(World *w, IrB *b) {
    (void)w;
    IrValue *c = param(b, 0);
    IrValue *a = param(b, 1);
    IrValue *d = param(b, 2);
    IrBlock *mid = irb_block(b), *end = irb_block(b);
    IrValue *ma = irb_param(b, mid, w->Int64, false, IR_NONE);
    IrValue *mb = irb_param(b, mid, w->Int64, false, IR_NONE);
    IrValue *ea = irb_param(b, end, w->Int64, false, IR_NONE);
    IrValue *eb = irb_param(b, end, w->Int64, false, IR_NONE);
    (void)c;
    IrValue *in[2] = {a, d};
    cfg_br_args(b, mid, in, 2);
    irb_at(b, mid);
    IrValue *sw[2] = {mb, ma};
    cfg_br_args(b, end, sw, 2);
    irb_at(b, end);
    irb_return(b, cfg_bin(b, "sub_Int64", w->Int64, ea, eb));
}

static void c_cfg_diamond_i1(World *w, IrB *b) {
    IrValue *c = param(b, 0);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bj = irb_block(b);
    IrValue *jp = irb_param(b, bj, w->Int1, false, IR_NONE);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    IrValue *t = cfg_i1(b, w, 0);
    cfg_br_args(b, bj, &t, 1);
    irb_at(b, bf);
    IrValue *fv = cfg_i1(b, w, 1);
    cfg_br_args(b, bj, &fv, 1);
    irb_at(b, bj);
    irb_return(b, jp);
}

static void c_cfg_mask_store(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1);
    IrValue *one = irb_int(b, w->Int64, 1), *zero = irb_int(b, w->Int64, 0);
    IrValue *addr = irb_alloc_stack(b, w->Int64, NULL);
    IrBlock *t = irb_block(b), *e = irb_block(b), *j = irb_block(b);
    IrValue *v = irb_param(b, j, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, t, e);
    irb_at(b, t);
    irb_store(b, one, addr, IR_F_TRIVIAL);
    cfg_br_args(b, j, &x, 1);
    irb_at(b, e);
    irb_store(b, zero, addr, IR_F_TRIVIAL);
    cfg_br_args(b, j, &x, 1);
    irb_at(b, j);
    IrValue *bit = irb_load(b, addr, IR_F_TRIVIAL);
    irb_dealloc_stack(b, addr);
    irb_return(b, cfg_bin(b, "add_Int64", w->Int64, v, bit));
}

static void c_cfg_mask_and_state(World *w, IrB *b) {
    IrValue *c = param(b, 0), *x = param(b, 1);
    IrValue *all = irb_int(b, w->Int64, -1), *zero = irb_int(b, w->Int64, 0);
    IrBlock *t = irb_block(b), *e = irb_block(b), *j = irb_block(b);
    IrValue *v = irb_param(b, j, w->Int64, false, IR_NONE);
    IrValue *mask = irb_param(b, j, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, t, e);
    irb_at(b, t);
    cfg_br_args(b, j, (IrValue *[]){x, zero}, 2);
    irb_at(b, e);
    cfg_br_args(b, j, (IrValue *[]){x, all}, 2);
    irb_at(b, j);
    irb_return(b, cfg_bin(b, "and_Int64", w->Int64, v, mask));
}

static void c_cfg_diamond_i64(World *w, IrB *b) {
    IrValue *c = param(b, 0);
    IrValue *a = param(b, 1);
    IrValue *d = param(b, 2);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bj = irb_block(b);
    IrValue *jp = irb_param(b, bj, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    cfg_br_args(b, bj, &a, 1);
    irb_at(b, bf);
    cfg_br_args(b, bj, &d, 1);
    irb_at(b, bj);
    irb_return(b, jp);
}

static void c_cfg_hoist_common(World *w, IrB *b) {
    IrValue *c = param(b, 0);
    IrValue *a = param(b, 1);
    IrValue *d = param(b, 2);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bj = irb_block(b);
    IrValue *jp = irb_param(b, bj, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    IrValue *s1 = cfg_bin(b, "add_Int64", w->Int64, a, d);
    cfg_br_args(b, bj, &s1, 1);
    irb_at(b, bf);
    IrValue *s2 = cfg_bin(b, "add_Int64", w->Int64, a, d);
    IrValue *r2 = cfg_bin(b, "xor_Int64", w->Int64, s2, a);
    cfg_br_args(b, bj, &r2, 1);
    irb_at(b, bj);
    irb_return(b, jp);
}

static void c_cfg_sink_common_store(World *w, IrB *b) {
    (void)w;
    IrValue *p = param(b, 0);
    IrValue *v = param(b, 1);
    IrValue *c = param(b, 2);
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bj = irb_block(b);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    irb_store(b, v, p, IR_F_TRIVIAL);
    irb_br(b, bj, NULL, 0);
    irb_at(b, bf);
    irb_store(b, v, p, IR_F_TRIVIAL);
    irb_br(b, bj, NULL, 0);
    irb_at(b, bj);
    irb_return(b, v);
}

/* ---- 5. General JumpThreading cases ---- */

static void c_jt_correlated_cmp(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *c5 = cfg_i64(b, w, 5);
    IrValue *eq5 = cfg_bin(b, "cmp_eq_Int64", w->Int1, x, c5);
    IrBlock *yes = irb_block(b), *no = irb_block(b), *gt = irb_block(b), *le = irb_block(b);
    irb_cond_br(b, eq5, yes, no);
    irb_at(b, yes);
    IrValue *c3 = cfg_i64(b, w, 3);
    IrValue *gt3 = cfg_bin(b, "cmp_sgt_Int64", w->Int1, x, c3);
    irb_cond_br(b, gt3, gt, le);
    irb_at(b, gt);
    irb_return(b, cfg_i64(b, w, 42));
    irb_at(b, le);
    irb_return(b, cfg_i64(b, w, 0));
    irb_at(b, no);
    irb_return(b, x);
}

static void c_jt_single_use_join(World *w, IrB *b) {
    IrValue *c = param(b, 0);
    IrValue *a = param(b, 1);
    IrValue *d = param(b, 2);
    IrBlock *yes = irb_block(b), *no = irb_block(b), *jb = irb_block(b);
    IrBlock *t = irb_block(b), *f = irb_block(b);
    IrValue *jp = irb_param(b, jb, w->Int1, false, IR_NONE);
    irb_cond_br(b, c, yes, no);
    irb_at(b, yes);
    IrValue *k1 = cfg_i1(b, w, 1);
    cfg_br_args(b, jb, &k1, 1);
    irb_at(b, no);
    IrValue *k0 = cfg_i1(b, w, 0);
    cfg_br_args(b, jb, &k0, 1);
    irb_at(b, jb);
    irb_cond_br(b, jp, t, f);
    irb_at(b, t);
    irb_return(b, a);
    irb_at(b, f);
    irb_return(b, d);
}

static void c_cfg_dead_scope_edges(World *w, IrB *b) {
    IrBlock *live = irb_block(b), *dead = irb_block(b);
    IrBlock *left = irb_block(b), *right = irb_block(b);
    irb_cond_br(b, cfg_i1(b, w, 1), live, dead);
    irb_at(b, live);
    irb_return(b, param(b, 1));
    irb_at(b, dead);
    IrValue *v = cfg_i64(b, w, 17);
    IrScope *scope = ONE_NEW(w->cx->arena, IrScope);
    *scope = (IrScope){.var = w->a_let, .value = v, .id = b->f->scopes.count};
    *ONE_PUSH(w->cx->arena, &b->f->scopes) = scope;
    irb_cond_br(b, param(b, 0), left, right);
    irb_at(b, left);
    irb_return(b, v);
    irb_at(b, right);
    irb_return(b, param(b, 2));
}

/* Knowing the tag on both incoming edges does not entitle the threader
 * to skip the stack cleanup between the two switches. */
static void c_jt_cleanup(World *w, IrB *b) {
    const Dcl *some, *none;
    const Ty *opt = tv_trivial_opt_enum(w, "Tag", w->Int64, &some, &none);
    IrCase cases[] = {{.decl = some}, {.decl = none}};
    IrBlock *a = irb_block(b), *c = irb_block(b), *test = irb_block(b);
    IrBlock *yes = irb_block(b), *no = irb_block(b), *join = irb_block(b);
    IrBlock *left = irb_block(b), *right = irb_block(b);
    IrValue *tag = irb_param(b, test, opt, false, IR_NONE);
    (void)irb_param(b, yes, w->Int64, false, IR_NONE);
    IrValue *x = irb_param(b, left, w->Int64, false, IR_NONE);
    irb_cond_br(b, param(b, 0), a, c);
    irb_at(b, a);
    IrValue *v = irb_enum(b, opt, some, param(b, 1));
    irb_br(b, test, &v, 1);
    irb_at(b, c);
    v = irb_enum(b, opt, none, NULL);
    irb_br(b, test, &v, 1);
    irb_at(b, test);
    IrValue *slot = irb_alloc_stack(b, w->Int64, NULL);
    irb_switch_enum(b, tag, cases, (IrBlock *[]){yes, no}, 2);
    irb_at(b, yes);
    irb_br(b, join, NULL, 0);
    irb_at(b, no);
    irb_br(b, join, NULL, 0);
    irb_at(b, join);
    irb_dealloc_stack(b, slot);
    irb_switch_enum(b, tag, cases, (IrBlock *[]){left, right}, 2);
    irb_at(b, left);
    irb_return(b, x);
    irb_at(b, right);
    irb_return(b, param(b, 2));
}

static void c_jt_switch_const(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrBlock *sw = irb_block(b), *c0 = irb_block(b), *c2 = irb_block(b), *def = irb_block(b);
    IrValue *sp = irb_param(b, sw, w->Int64, false, IR_NONE);
    IrValue *two = cfg_i64(b, w, 2);
    cfg_br_args(b, sw, &two, 1);
    irb_at(b, sw);
    IrCase cases[3] = {
        {.number = 0, .is_default = false},
        {.number = 2, .is_default = false},
        {.is_default = true},
    };
    IrSucc succs[3] = {
        {.block = c0, .first = 1, .count = 0},
        {.block = c2, .first = 1, .count = 0},
        {.block = def, .first = 1, .count = 0},
    };
    irb_inst(b, IR_SWITCH_VALUE_OP, &sp, 1,
             &(IrAttrs){.cases = cases, .case_count = 3, .succs = succs, .succ_count = 3},
             NULL, 0);
    irb_at(b, c0);
    irb_return(b, cfg_i64(b, w, 10));
    irb_at(b, c2);
    irb_return(b, cfg_bin(b, "add_Int64", w->Int64, x, cfg_i64(b, w, 20)));
    irb_at(b, def);
    irb_return(b, cfg_i64(b, w, 30));
}

/* ---- 5b. Switch equality-chain folding cases ---- */

static void c_sw_fold_eq_chain(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrBlock *next[6], *arm[6];
    for (int k = 0; k < 6; k++) {
        arm[k] = irb_block(b);
        next[k] = irb_block(b);
    }
    for (int k = 0; k < 6; k++) {
        if (k > 0) irb_at(b, next[k - 1]);
        IrValue *c = cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, k));
        irb_cond_br(b, c, arm[k], next[k]);
        irb_at(b, arm[k]);
        irb_return(b, cfg_bin(b, "add_Int64", w->Int64, x, cfg_i64(b, w, 100 + k * 7)));
    }
    irb_at(b, next[5]);
    irb_return(b, cfg_i64(b, w, -1));
}

static void c_sw_fold_dup_and_ne(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrBlock *b1 = irb_block(b), *b2 = irb_block(b), *b3 = irb_block(b);
    IrBlock *a0 = irb_block(b), *a1 = irb_block(b), *a2 = irb_block(b), *a3 = irb_block(b), *def = irb_block(b);
    IrValue *c0 = cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 10));
    irb_cond_br(b, c0, a0, b1);
    irb_at(b, b1);
    /* cmp_ne flips match/miss edges. */
    IrValue *c1 = cfg_bin(b, "cmp_ne_Int64", w->Int1, x, cfg_i64(b, w, 11));
    irb_cond_br(b, c1, b2, a1);
    irb_at(b, b2);
    /* Duplicate constant 10: first match (a0) must win! */
    IrValue *c2 = cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 10));
    irb_cond_br(b, c2, a2, b3);
    irb_at(b, b3);
    IrValue *c3 = cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 12));
    irb_cond_br(b, c3, a3, def);
    /* Distinct 4th case to reach >= 4 unique cases. */
    (void)a2;
    irb_at(b, a0); irb_return(b, cfg_i64(b, w, 1));
    irb_at(b, a1); irb_return(b, cfg_i64(b, w, 2));
    irb_at(b, a2); irb_return(b, cfg_i64(b, w, 999));
    irb_at(b, a3); irb_return(b, cfg_i64(b, w, 3));
    irb_at(b, def); irb_return(b, cfg_i64(b, w, 4));
}

static void c_sw_fold_dup_4_unique(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrBlock *b1 = irb_block(b), *b2 = irb_block(b), *b3 = irb_block(b), *b4 = irb_block(b);
    IrBlock *a0 = irb_block(b), *a1 = irb_block(b), *a2 = irb_block(b), *a3 = irb_block(b), *a4 = irb_block(b), *def = irb_block(b);
    irb_cond_br(b, cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 10)), a0, b1);
    irb_at(b, b1);
    irb_cond_br(b, cfg_bin(b, "cmp_ne_Int64", w->Int1, x, cfg_i64(b, w, 11)), b2, a1);
    irb_at(b, b2);
    irb_cond_br(b, cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 10)), a2, b3);
    irb_at(b, b3);
    irb_cond_br(b, cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 12)), a3, b4);
    irb_at(b, b4);
    irb_cond_br(b, cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 13)), a4, def);
    irb_at(b, a0); irb_return(b, cfg_i64(b, w, 1));
    irb_at(b, a1); irb_return(b, cfg_i64(b, w, 2));
    irb_at(b, a2); irb_return(b, cfg_i64(b, w, 999));
    irb_at(b, a3); irb_return(b, cfg_i64(b, w, 3));
    irb_at(b, a4); irb_return(b, cfg_i64(b, w, 5));
    irb_at(b, def); irb_return(b, cfg_i64(b, w, 4));
}

static void c_sw_fold_short_kept(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrBlock *b1 = irb_block(b), *b2 = irb_block(b);
    IrBlock *a0 = irb_block(b), *a1 = irb_block(b), *a2 = irb_block(b), *def = irb_block(b);
    irb_cond_br(b, cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 0)), a0, b1);
    irb_at(b, b1);
    irb_cond_br(b, cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 1)), a1, b2);
    irb_at(b, b2);
    irb_cond_br(b, cfg_bin(b, "cmp_eq_Int64", w->Int1, x, cfg_i64(b, w, 2)), a2, def);
    irb_at(b, a0); irb_return(b, cfg_i64(b, w, 10));
    irb_at(b, a1); irb_return(b, cfg_i64(b, w, 20));
    irb_at(b, a2); irb_return(b, cfg_i64(b, w, 30));
    irb_at(b, def); irb_return(b, cfg_i64(b, w, 40));
}

/* ---- 6. Planted wrong-opt negative tests ---- */

static void pb_alias_rle_after(World *w, IrB *b) {
    (void)w;
    IrValue *p0 = param(b, 0);
    IrValue *p1 = param(b, 1);
    IrValue *v0 = param(b, 2);
    IrValue *v1 = param(b, 3);
    irb_store(b, v0, p0, IR_F_TRIVIAL);
    irb_store(b, v1, p1, IR_F_TRIVIAL);
    irb_return(b, v0); /* BUG: unsound when p0 == p1 */
}

static void pb_dse_param_write_after(World *w, IrB *b) {
    (void)w;
    IrValue *p = param(b, 0);
    IrValue *x = param(b, 1);
    irb_store(b, x, p, IR_F_TRIVIAL); /* BUG: dropped observable TV_EV_WRITE */
    irb_return(b, NULL);
}

static void pb_diamond_swapped_after(World *w, IrB *b) {
    IrValue *c = param(b, 0);
    IrValue *a = param(b, 1);
    IrValue *d = param(b, 2);
    (void)w;
    IrBlock *bt = irb_block(b), *bf = irb_block(b), *bj = irb_block(b);
    IrValue *jp = irb_param(b, bj, w->Int64, false, IR_NONE);
    irb_cond_br(b, c, bt, bf);
    irb_at(b, bt);
    cfg_br_args(b, bj, &d, 1); /* BUG: swapped */
    irb_at(b, bf);
    cfg_br_args(b, bj, &a, 1);
    irb_at(b, bj);
    irb_return(b, jp);
}

static void pb_jt_wrong_dir_after(World *w, IrB *b) {
    IrValue *x = param(b, 0);
    IrValue *c5 = cfg_i64(b, w, 5);
    IrValue *eq5 = cfg_bin(b, "cmp_eq_Int64", w->Int1, x, c5);
    IrBlock *yes = irb_block(b), *no = irb_block(b);
    irb_cond_br(b, eq5, yes, no);
    irb_at(b, yes);
    irb_return(b, cfg_i64(b, w, 0)); /* BUG: took le arm instead of gt arm */
    irb_at(b, no);
    irb_return(b, x);
}

static void pb_temp_rvalue_leak_after(World *w, IrB *b) {
    const Ty *o = cfg_obj_ty(w);
    IrValue *x = param(b, 0);
    IrValue *dst = param(b, 1);
    IrValue *tmp = irb_alloc_stack(b, o, NULL);
    irb_store(b, x, tmp, IR_F_INIT);
    IrValue *c = irb_copy(b, x); /* BUG: leaks x in tmp */
    irb_store(b, c, dst, IR_F_INIT);
    irb_dealloc_stack(b, tmp);
    irb_return(b, NULL);
}

static void c_jt_multi_use_join_kept(World *w, IrB *b) {
    IrValue *c = param(b, 0);
    IrValue *a = param(b, 1);
    IrValue *d = param(b, 2);
    IrBlock *yes = irb_block(b), *no = irb_block(b), *jb = irb_block(b);
    IrBlock *t = irb_block(b), *f = irb_block(b);
    IrValue *jp = irb_param(b, jb, w->Int1, false, IR_NONE);
    irb_cond_br(b, c, yes, no);
    irb_at(b, yes);
    IrValue *k1 = cfg_i1(b, w, 1);
    cfg_br_args(b, jb, &k1, 1);
    irb_at(b, no);
    IrValue *k0 = cfg_i1(b, w, 0);
    cfg_br_args(b, jb, &k0, 1);
    irb_at(b, jb);
    irb_cond_br(b, jp, t, f);
    irb_at(b, t);
    /* jp is used directly in t (multi-use outside jb): must NOT be threaded away! */
    IrValue *z = irb_builtin(b, "zext_Int1_Int64", NULL, w->Int64, &jp, 1);
    irb_return(b, cfg_bin(b, "add_Int64", w->Int64, a, z));
    irb_at(b, f);
    irb_return(b, d);
}

static const CfgCase cfg_cases[] = {
    {"rle_diamond",             sig_p_i_i1_to_i, ir_opt_cfg_rle,               TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_rle_diamond,             NULL},
    {"rle_loop",                sig_p_i_i1_to_i, ir_opt_cfg_rle,               TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_rle_loop,                NULL},
    {"rle_alias_barrier",       sig_p2_i2_to_i,  ir_opt_cfg_rle,               TV_F_OPT_DEFAULT | TV_F_ALIAS_FIRST_TWO_ADDRS, false, false, CFG_CHECK_FULL,  c_rle_alias_barrier,       NULL},
    {"rle_local_across_call",   sig_i_to_i,      ir_opt_cfg_rle,               TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_rle_local_across_call,   NULL},
    {"dse_diamond_overwrite",   sig_i1_i_i_to_i, ir_opt_cfg_dse,               TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_dse_diamond_overwrite,   NULL},
    {"dse_dead_at_exit",        sig_i_to_i,      ir_opt_cfg_dse,               TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_dse_dead_at_exit,        NULL},
    {"dse_keeps_param_write",   sig_p_i_void,    ir_opt_cfg_dse,               TV_F_OPT_DEFAULT,                          false, false, CFG_CHECK_FULL,      c_dse_keeps_param_write,   NULL},
    {"dse_keeps_read_before",   sig_i_to_i,      ir_opt_cfg_dse,               TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_dse_keeps_read_before_overwrite, NULL},
    {"temp_rvalue_trivial",     sig_p_i_void,    ir_opt_cfg_temp_rvalue_elim,  TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_TEMP_ELIM, c_temp_rvalue_trivial,     NULL},
    {"temp_rvalue_owned",       sig_o_p_void,    ir_opt_cfg_temp_rvalue_elim,  TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_TEMP_ELIM, c_temp_rvalue_owned,       NULL},
    {"cfg_merge_chain",         sig_i_to_i,      ir_opt_cfg_simplify,          TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_cfg_merge_chain,         NULL},
    {"cfg_trampoline_perm",     sig_i1_i_i_to_i, ir_opt_cfg_simplify,          TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_cfg_trampoline_perm,     NULL},
    {"cfg_diamond_i1",          sig_i1_to_i1,    ir_opt_cfg_simplify,          TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_EXEC_64,   c_cfg_diamond_i1,          NULL},
    {"cfg_mask_store",          sig_i1_i_i_to_i, ir_opt_cfg_simplify,          TV_F_OPT_DEFAULT,                          true,  false, CFG_CHECK_EXEC_64,   c_cfg_mask_store,          NULL},
    {"cfg_mask_and_state",      sig_i1_i_i_to_i, ir_opt_cfg_simplify,          TV_F_OPT_DEFAULT,                          true,  false, CFG_CHECK_EXEC_64,   c_cfg_mask_and_state,      NULL},
    {"cfg_diamond_i64",         sig_i1_i_i_to_i, ir_opt_cfg_simplify,          TV_F_OPT_DEFAULT,                          true,  false, CFG_CHECK_FULL,      c_cfg_diamond_i64,         NULL},
    {"cfg_hoist_common",        sig_i1_i_i_to_i, ir_opt_cfg_simplify,          TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_cfg_hoist_common,        NULL},
    {"cfg_sink_common_store",   sig_p_i_i1_to_i, ir_opt_cfg_simplify,          TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_cfg_sink_common_store,   NULL},
    {"jt_correlated_cmp",       sig_i_to_i,      ir_opt_cfg_jump_thread,       TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_EXEC_64,   c_jt_correlated_cmp,       NULL},
    {"jt_single_use_join",      sig_i1_i_i_to_i, ir_opt_cfg_jump_thread,       TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_jt_single_use_join,      NULL},
    {"jt_multi_use_join_kept",  sig_i1_i_i_to_i, ir_opt_cfg_jump_thread,       TV_F_OPT_DEFAULT,                          false, false, CFG_CHECK_FULL,      c_jt_multi_use_join_kept,  NULL},
    {"jt_switch_const",         sig_i_to_i,      ir_opt_cfg_jump_thread,       TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_FULL,      c_jt_switch_const,         NULL},
    {"cfg_dead_scope_edges",    sig_i1_i_i_to_i, ir_opt_cfg_simplify,          TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_EXEC_64,   c_cfg_dead_scope_edges,    NULL},
    {"jt_cleanup",              sig_i1_i_i_to_i, ir_opt_cfg_jump_thread,       TV_F_OPT_DEFAULT,                          false, false, CFG_CHECK_EXEC_64,   c_jt_cleanup,              NULL},
    {"sw_fold_eq_chain",        sig_i_to_i,      ir_opt_cfg_fold_switches,     TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_EXEC_64,   c_sw_fold_eq_chain,        NULL},
    {"sw_fold_dup_3_kept",      sig_i_to_i,      ir_opt_cfg_fold_switches,     TV_F_OPT_DEFAULT,                          false, false, CFG_CHECK_FULL,      c_sw_fold_dup_and_ne,      NULL},
    {"sw_fold_dup_4_unique",    sig_i_to_i,      ir_opt_cfg_fold_switches,     TV_F_OPT_DEFAULT,                          true,  true,  CFG_CHECK_EXEC_64,   c_sw_fold_dup_4_unique,    NULL},
    {"sw_fold_short_kept",      sig_i_to_i,      ir_opt_cfg_fold_switches,     TV_F_OPT_DEFAULT,                          false, false, CFG_CHECK_FULL,      c_sw_fold_short_kept,      NULL},
};

static const CfgCase cfg_planted[] = {
    {"pb_alias_rle",            sig_p2_i2_to_i,  NULL, TV_F_OPT_DEFAULT | TV_F_ALIAS_FIRST_TWO_ADDRS, false, false, CFG_CHECK_FULL, c_rle_alias_barrier,     pb_alias_rle_after},
    {"pb_dse_param_write",      sig_p_i_void,    NULL, TV_F_OPT_DEFAULT,                              false, false, CFG_CHECK_FULL, c_dse_keeps_param_write, pb_dse_param_write_after},
    {"pb_diamond_swapped",      sig_i1_i_i_to_i, NULL, TV_F_OPT_DEFAULT,                              false, false, CFG_CHECK_FULL, c_cfg_diamond_i64,       pb_diamond_swapped_after},
    {"pb_jt_wrong_dir",         sig_i_to_i,      NULL, TV_F_OPT_DEFAULT,                              false, false, CFG_CHECK_FULL, c_jt_correlated_cmp,     pb_jt_wrong_dir_after},
    {"pb_temp_rvalue_leak",     sig_o_p_void,    NULL, TV_F_OPT_DEFAULT,                              false, false, CFG_CHECK_FULL, c_temp_rvalue_owned,     pb_temp_rvalue_leak_after},
};

static bool check_scoped_store(World *w, unsigned mode) {
    enum { DEAD, OVERWRITE, CONDITIONAL, READ, ESCAPE, DEBUG };
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    OneOptions options = *w->cx->options;
    options.debug_variables = mode == DEBUG;
    const OneOptions *saved = w->cx->options;
    w->cx->options = &options;
    IrB b = begin(w, "scoped_store", sig_i1_i_i_to_i(w), NULL);
    IrValue *slot = irb_alloc_stack(&b, w->Int64, NULL);
    IrScope *scope = ONE_NEW(w->cx->arena, IrScope);
    *scope = (IrScope){.var = w->a_let, .value = slot, .id = b.f->scopes.count};
    *ONE_PUSH(w->cx->arena, &b.f->scopes) = scope;
    irb_store(&b, param(&b, 1), slot, IR_F_TRIVIAL);
    IrInst *initial = b.block->last;
    IrInst *overwrite = NULL;
    if (mode == CONDITIONAL || mode == OVERWRITE) {
        IrBlock *update = irb_block(&b), *join = irb_block(&b);
        if (mode == CONDITIONAL) irb_cond_br(&b, param(&b, 0), update, join);
        else irb_br(&b, update, NULL, 0);
        irb_at(&b, update);
        irb_store(&b, param(&b, 2), slot, IR_F_TRIVIAL);
        overwrite = b.block->last;
        irb_br(&b, join, NULL, 0);
        irb_at(&b, join);
    }
    if (mode == ESCAPE) irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &slot, 1, NULL, NULL, 0);
    IrValue *out = mode >= OVERWRITE && mode <= READ ? irb_load(&b, slot, IR_F_TRIVIAL) : param(&b, 1);
    irb_dealloc_stack(&b, slot);
    irb_return(&b, out);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    Arena a;
    arena_init(&a, 8192);
    bool ok = ir_verify_func(w->m, b.f);
    bool changed = ok && ir_opt_cfg_dse(w->m, b.f, &a);
    bool remove = mode == DEAD || mode == OVERWRITE;
    ok = ok && ir_verify_func(w->m, b.f) && !b.f->refused && changed == remove &&
         scope->value == slot && slot->def->block && (!initial->block) == remove &&
         (!overwrite || overwrite->block) && !ir_opt_cfg_dse(w->m, b.f, &a);
    arena_free(&a);
    w->cx->options = saved;
    return ok;
}

static bool check_index_span(World *w, unsigned mode) {
    enum { AFTER, BEFORE, CAST, REVERSED, EDGE, ROUNDTRIP, DIRECT_EQ, DIRECT_NE, ZERO_NE,
           EQUAL, INSIDE, VARIABLE, DIFFERENT, OTHER_END, OTHER_VALUE, OVERFLOW,
           WRAP_TO_ZERO, SIDE_EFFECT, NARROW, RELATION, TWO_TARGETS, RIGHT_SUB,
           DIFFERENT_STRIDE, WRONG_ROUNDTRIP };
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = w->Int64, *word = ty_builtin(w->cx, "Word");
    IrB b = begin(w, "element_span", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(i64, IR_INDIRECT_INOUT), slot(i64, IR_INDIRECT_INOUT),
            slot(i64, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL)}, .results = {slot(i64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *entry = b.block, *yes = irb_block(&b), *no = irb_block(&b);
    IrValue *base = param(&b, 0), *other = param(&b, 1), *x = param(&b, 2), *n = param(&b, 3);
    int64_t offset = mode == EQUAL || mode == ZERO_NE ? 0 : mode == EDGE ? 3 :
                     mode == WRAP_TO_ZERO ? (INT64_C(1) << 61) : 1;
    IrValue *by = mode == VARIABLE ? n : irb_int(&b, i64, offset);
    bool swap = mode == REVERSED || mode == RIGHT_SUB;
    const char *op = mode == BEFORE || mode == RIGHT_SUB ? "sub_Int64" : "add_Int64";
    IrValue *p = irb_builtin(&b, op, NULL, i64, (IrValue *[]){swap ? by : x, swap ? x : by}, 2);
    IrValue *q = x;
    if (mode == CAST) {
        p = irb_builtin(&b, "truncOrBitCast_Int64_Word", NULL, word, &x, 1);
        IrValue *a = irb_builtin(&b, "sub_Int64", NULL, i64, (IrValue *[]){x, by}, 2);
        q = irb_builtin(&b, "truncOrBitCast_Int64_Word", NULL, word, &a, 1);
    }
    if (mode == NARROW) {
        const Ty *i32 = ty_builtin(w->cx, "Int32");
        p = irb_builtin(&b, "trunc_Int64_Int32", NULL, i32, &p, 1);
        p = irb_builtin(&b, "zext_Int32_Int64", NULL, i64, &p, 1);
    }
    if (mode >= DIRECT_EQ && mode <= ZERO_NE) {
        const char *cmp = mode == DIRECT_EQ ? "cmp_eq_Int64" : "cmp_ne_Int64";
        IrValue *eq = irb_builtin(&b, cmp, NULL, w->Int1, (IrValue *[]){x, p}, 2);
        irb_cond_br(&b, eq, yes, no);
    } else {
        IrBlock *high = irb_block(&b);
        IrValue *a = irb_index_addr(&b, mode == DIFFERENT ? other : base, p);
        IrValue *d = irb_index_addr(&b, base, q);
        IrValue *pa = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &a, 1, NULL, NULL, 0)->results[0];
        IrValue *pd = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &d, 1, NULL, NULL, 0)->results[0];
        IrValue *lt = irb_builtin(&b, "cmp_ult_RawPointer", NULL, w->Int1, (IrValue *[]){pa, pd}, 2);
        irb_cond_br(&b, lt, yes, high);
        irb_at(&b, high);
        if (mode == SIDE_EFFECT) irb_store(&b, n, other, IR_F_TRIVIAL);
        int64_t length = mode == EDGE ? 3 : mode == INSIDE ? 2 : mode == OVERFLOW ? INT64_MAX : 1;
        IrValue *start = mode == OTHER_END ? a : d;
        if (mode == ROUNDTRIP || mode == DIFFERENT_STRIDE || mode == WRONG_ROUNDTRIP) {
            IrValue *raw = mode == WRONG_ROUNDTRIP ? pa : pd;
            const Ty *ty = mode == DIFFERENT_STRIDE ? ty_builtin(w->cx, "Int32") : i64;
            start = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw, 1, &(IrAttrs){.ty = ty}, NULL, 0)->results[0];
        }
        IrValue *end = irb_index_addr(&b, start, irb_int(&b, word, length));
        IrValue *pe = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &end, 1, NULL, NULL, 0)->results[0];
        const char *test = mode == RELATION ? "cmp_ugt_RawPointer" : "cmp_uge_RawPointer";
        IrValue *ge = irb_builtin(&b, test, NULL, w->Int1, (IrValue *[]){mode == OTHER_VALUE ? pd : pa, pe}, 2);
        if (mode == TWO_TARGETS) irb_cond_br(&b, ge, no, yes);
        else irb_cond_br(&b, ge, yes, no);
    }
    irb_at(&b, yes);
    irb_return(&b, x);
    irb_at(&b, no);
    irb_return(&b, n);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    Arena a;
    arena_init(&a, 8192);
    bool ok = ir_verify_func(w->m, b.f);
    if (ok) ir_opt_cfg_simplify(w->m, b.f, &a);
    ok = ok && ir_verify_func(w->m, b.f) && !b.f->refused;
    if (mode <= ZERO_NE) {
        IrValue *want = mode == DIRECT_EQ || mode == ZERO_NE ? n : x;
        ok = ok && entry->last->op == IR_RETURN_OP && entry->last->operands[0] == want;
    } else ok = ok && entry->last->op == IR_COND_BR_OP;
    arena_free(&a);
    return ok;
}

static bool check_indexed_pair(World *w, unsigned mode) {
    enum { ORDER, REVERSE, PARTIAL, REPEAT, THIRD, WHOLE, BETWEEN, LOCAL, SIZE };
    tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    const Ty *narrow = mode == PARTIAL ? w->Int1 : w->Int64;
    TyElem fields[] = {{.type = w->Int64}, {.type = narrow}, {.type = w->Int64}};
    const Ty *ty = ty_tuple(w->cx, fields, mode == THIRD ? 3 : 2);
    IrB b = begin(w, "split_fields", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(ty, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *root = param(&b, 0);
    IrValue *p = mode == LOCAL ? root : irb_index_addr(&b, root, param(&b, 1));
    IrValue *v = irb_load(&b, p, IR_F_TRIVIAL);
    IrValue *a = irb_elem(&b, v, mode == REVERSE);
    if (mode == BETWEEN) irb_store(&b, param(&b, 1), irb_elem(&b, p, 1), IR_F_TRIVIAL);
    IrValue *c = irb_elem(&b, v, mode != REVERSE && mode != REPEAT);
    if (mode == WHOLE) irb_store(&b, v, p, IR_F_TRIVIAL);
    if (mode == PARTIAL) c = irb_builtin(&b, "zext_Int1_Int64", NULL, w->Int64, &c, 1);
    IrValue *ret = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){a, c}, 2);
    irb_return(&b, ret);
    b.f->stage = IR_CANONICAL;
    Arena arena;
    arena_init(&arena, 8192);
    bool ok = ir_verify_func(w->m, b.f);
    if (ok) ir_opt_cfg_simplify(w->m, b.f, &arena);
    ok = ok && ir_verify_func(w->m, b.f) && !b.f->refused;
    if (mode <= PARTIAL) {
        IrValue *two = mode == PARTIAL ? c->def->operands[0] : c;
        IrInst *x = a->def->operands[0]->def, *y = two->def->operands[0]->def;
        ok = ok && !v->def->block && a->def->op == IR_LOAD_OP && two->def->op == IR_LOAD_OP &&
             x && y && x->op == IR_TUPLE_ELEMENT_ADDR_OP && y->op == IR_TUPLE_ELEMENT_ADDR_OP &&
             x->operands[0] == p && y->operands[0] == p && x->at.index == (mode == REVERSE) &&
             y->at.index == (mode != REVERSE);
    } else ok = ok && v->def->block && a->def->op == IR_TUPLE_EXTRACT_OP;
    arena_free(&arena);
    return ok;
}

static bool check_tuple_reference(World *w, unsigned mode) {
    enum { FIRST, SECOND, BORROW, INOUT, CONSUME, RETAIN, REUSE, BOTH, TAKE };
    IrConv conv = mode == INOUT ? IR_INDIRECT_INOUT :
                  mode == TAKE ? IR_INDIRECT_IN : IR_INDIRECT_IN_GUARANTEED;
    IrFunc *observer = declare(w, "observe_argument", make_sig(w, &(SigText){.rep = IR_REP_THIN,
        .params = {slot(w->Obj, mode == CONSUME ? IR_IN_OWNED : IR_IN_GUARANTEED)}}), NULL);
    IrB b = begin(w, "project_argument", make_sig(w, &(SigText){.rep = IR_REP_THIN,
        .params = {slot(w->Tuple, conv)}}), NULL);
    IrValue *src = param(&b, 0);
    IrValue *pair = irb_load(&b, src, mode == TAKE ? IR_F_TAKE : IR_F_COPY);
    uint32_t count = 0;
    IrValue *const *items = irb_destructure(&b, pair, &count);
    unsigned index = mode == SECOND;
    if (count != 2) return false;
    IrValue *obj = items[index], *unused = items[1 - index];
    if (mode == BOTH) call(&b, observer, 0, 1, &unused);
    irb_destroy(&b, unused);
    IrValue *arg = mode == BORROW ? irb_borrow(&b, obj) : obj;
    if (mode == RETAIN) irb_destroy(&b, irb_copy(&b, arg));
    call(&b, observer, 0, 1, &arg);
    if (mode == REUSE) call(&b, observer, 0, 1, &arg);
    if (mode == BORROW) irb_end_borrow(&b, arg);
    if (mode != CONSUME) irb_destroy(&b, obj);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, b.f)) return false;
    Arena arena;
    arena_init(&arena, 65536);
    (void)ir_opt_cfg_temp_rvalue_elim(w->m, b.f, &arena);
    arena_free(&arena);
    unsigned splits = 0, ends = 0, borrows = 0;
    bool fold = mode <= BORROW;
    for (IrInst *i = b.f->blocks.items[0]->first; i; i = i->next) {
        if (i->op == IR_DESTRUCTURE_TUPLE_OP) ++splits;
        if (i->op == IR_END_BORROW_OP) ++ends;
        if (i->op == IR_LOAD_BORROW_OP) {
            IrInst *p = i->operands[0]->def;
            if (!p || p->op != IR_TUPLE_ELEMENT_ADDR_OP || p->operands[0] != src ||
                p->at.index != index || i->results[0]->uses != 2) return false;
            ++borrows;
        }
        if (fold && (i->op == IR_DESTROY_VALUE_OP || i->op == IR_LOAD_OP)) return false;
    }
    return ir_verify_func(w->m, b.f) && !b.f->refused && splits == !fold &&
           ends == fold && borrows == fold;
}

static bool check_forwarded_condition(World *w, unsigned mode) {
    enum { DIRECT_AND, DIRECT_OR, WRAP_AND, WRAP_OR, PROJECT, UNRELATED, EFFECT, TRAP,
           READ, RANGE, RANGE_FIELDS, SIZE, DEBUG, PARAMETER };
    tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    const OneOptions *saved = w->cx->options;
    OneOptions options = *saved;
    options.debug_variables = mode == DEBUG;
    w->cx->options = &options;
    bool wrap = mode >= WRAP_AND, either = mode == DIRECT_OR || mode == WRAP_OR;
    const Dcl *field = NULL, *word = NULL;
    const Ty *box = wrap ? tv_ref_record(w, "Bit", w->Int1, &field) : w->Int1;
    const Ty *input = mode == RANGE_FIELDS ? tv_ref_record(w, "Count", w->Int64, &word) : w->Int64;
    const IrSig *sig = make_sig(w, &(SigText){.rep = IR_REP_THIN,
        .params = {slot(input, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int1, IR_OUT_TRIVIAL)}});
    IrFunc *fn[2];
    for (unsigned n = 0; n < 2; ++n) {
        IrB b = begin(w, n ? "folded" : "original", sig, NULL);
        IrValue *x = param(&b, 0), *y = param(&b, 1), *flag = param(&b, 2);
        IrBlock *rhs = irb_block(&b), *join = irb_block(&b);
        IrValue *joined = irb_param(&b, join, box, false, IR_NONE);
        IrValue *tmp = mode == READ ? irb_alloc_stack(&b, w->Int64, NULL) : NULL;
        if (tmp) irb_store(&b, y, tmp, IR_F_TRIVIAL);
        IrValue *zero = irb_int(&b, w->Int64, 0);
        IrValue *lhs = cfg_bin(&b, "cmp_sge_Int64", w->Int1, word ? irb_field(&b, x, word) : x, zero);
        if (mode == PARAMETER) lhs = flag;
        IrValue *a = mode == UNRELATED ? flag : lhs;
        if (wrap) a = irb_struct(&b, box, &a, 1);
        if (mode == PROJECT) lhs = irb_field(&b, a, field);
        IrSucc edges[] = {{rhs, 1, 0}, {join, 1, 1}};
        if (either) {
            edges[0] = (IrSucc){join, 1, 1};
            edges[1] = (IrSucc){rhs, 2, 0};
        }
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){lhs, a}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, rhs);
        if (mode == EFFECT) call(&b, cfg_decl_obs(w, "observe"), 0, 0, NULL);
        if (mode == TRAP) irb_cond_fail(&b, flag, "guard");
        if (tmp) y = irb_load(&b, tmp, IR_F_TRIVIAL);
        IrValue *arg = word ? irb_field(&b, x, word) : mode == RANGE ? x : y;
        IrValue *c = cfg_bin(&b, "cmp_slt_Int64", w->Int1, arg, irb_int(&b, w->Int64, 42));
        if (wrap) c = irb_struct(&b, box, &c, 1);
        irb_br(&b, join, &c, 1);
        irb_at(&b, join);
        if (tmp) irb_dealloc_stack(&b, tmp);
        irb_return(&b, wrap ? irb_field(&b, joined, field) : joined);
        b.f->stage = IR_CANONICAL;
        fn[n] = b.f;
    }
    Arena arena;
    arena_init(&arena, 32768);
    bool ok = ir_verify_func(w->m, fn[0]) && ir_verify_func(w->m, fn[1]);
    if (ok) ir_opt_cfg_simplify(w->m, fn[1], &arena);
    ok = ok && ir_verify_func(w->m, fn[1]) && !fn[1]->refused &&
         fn[1]->blocks.count == (mode < UNRELATED ? 1u : 3u);
    if (ok && mode < UNRELATED) {
        TvResult result = tv_check_exec_with(w, fn[0], fn[1], 128, UINT64_C(0x1f9ac7), TV_F_OPT_DEFAULT);
        ok = result.ok;
        if (!ok) fprintf(stderr, "FAIL forwarded condition trace %s\n", result.why);
    }
    w->cx->options = saved;
    arena_free(&arena);
    return ok;
}

static bool check_private_tag(World *w, unsigned mode) {
    enum { DIRECT, COPY, GUARANTEED, OBSERVED, INOUT, ESCAPE, REASSIGN, PAYLOAD, UNKNOWN };
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Dcl *full, *empty;
    const Ty *ty = tv_trivial_opt_enum(w, "Flag", w->Int64, &full, &empty);
    IrFunc *inspect = declare(w, "inspect", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {
            slot(ty, mode == INOUT ? IR_INDIRECT_INOUT : IR_INDIRECT_IN_GUARANTEED)}
    }), NULL);
    IrB b = begin(w, "tag", sig_i_to_i(w), NULL);
    IrBlock *start = b.block, *test = irb_block(&b), *a = irb_block(&b), *c = irb_block(&b);
    IrValue *src = irb_alloc_stack(&b, ty, NULL);
    if (mode != PAYLOAD) {
        irb_inst(&b, IR_INJECT_ENUM_ADDR_OP, &src, 1, &(IrAttrs){.decl = empty}, NULL, 0);
        if (mode == REASSIGN) irb_destroy_addr(&b, src);
    }
    if (mode == REASSIGN || mode == PAYLOAD) {
        IrValue *field = irb_inst(&b, IR_INIT_ENUM_DATA_ADDR_OP, &src, 1,
                                  &(IrAttrs){.decl = full}, NULL, 0)->results[0];
        irb_store(&b, start->params.items[0], field, IR_F_TRIVIAL);
        irb_inst(&b, IR_INJECT_ENUM_ADDR_OP, &src, 1, &(IrAttrs){.decl = full}, NULL, 0);
    }
    if (mode == GUARANTEED || mode == INOUT) irb_apply(&b, irb_func_ref(&b, inspect), NULL, &src, 1, 0);
    if (mode == ESCAPE) irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &src, 1, NULL, NULL, 0);
    irb_br(&b, test, NULL, 0);
    irb_at(&b, test);
    IrValue *dst = src;
    if (mode != DIRECT) {
        dst = irb_alloc_stack(&b, ty, NULL);
        irb_copy_addr(&b, src, dst, IR_F_INIT);
    }
    IrCase cases[] = {{.decl = full}, {.decl = empty}};
    if (mode == UNKNOWN) cases[1] = (IrCase){.is_default = true};
    irb_switch_enum(&b, dst, cases, (IrBlock *[]){a, c}, 2);
    for (unsigned k = 0; k < 2; ++k) {
        irb_at(&b, k ? c : a);
        if (mode == OBSERVED) irb_apply(&b, irb_func_ref(&b, inspect), NULL, &dst, 1, 0);
        if (dst != src) {
            irb_destroy_addr(&b, dst);
            irb_dealloc_stack(&b, dst);
        }
        irb_destroy_addr(&b, src);
        irb_dealloc_stack(&b, src);
        irb_return(&b, irb_int(&b, w->Int64, k));
    }
    b.f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, b.f)) return false;
    Arena arena;
    arena_init(&arena, 65536);
    ir_opt_cfg_jump_thread(w->m, b.f, &arena);
    bool ok = ir_verify_func(w->m, b.f);
    if (mode <= OBSERVED) {
        ok = ok && test->last->op == IR_BR_OP && test->last->at.succs[0].block == c;
        for (unsigned k = 0; k < 2 && ok; ++k) ir_opt_cfg_temp_rvalue_elim(w->m, b.f, &arena);
        ok = ok && ir_verify_func(w->m, b.f) && (dst->def->block != NULL) == (mode == OBSERVED);
        if (mode == GUARANTEED) ok = ok && src->def->block;
    } else ok = ok && test->last->op == IR_SWITCH_ENUM_ADDR_OP;
    if (!ok && w->cx->refusals.count) fprintf(stderr, "%s\n", w->cx->refusals.items[0].text);
    arena_free(&arena);
    return ok && !b.f->refused;
}

static bool check_join_slots(World *w, unsigned mode) {
    enum { BOTH, CARRIED, OBSERVE, OVERWRITE, AFTER, SIZE };
    tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
    IrB b = begin(w, "joined_values", sig_i1_i_i_to_i(w), NULL);
    IrBlock *entry = b.block;
    IrValue *flag = irb_alloc_stack(&b, w->Int1, NULL);
    IrValue *data = irb_alloc_stack(&b, w->Int64, NULL);
    IrBlock *pred[] = {irb_block(&b), irb_block(&b)};
    IrBlock *join = irb_block(&b), *yes = irb_block(&b), *no = irb_block(&b);
    IrValue *extra = mode == CARRIED ? irb_param(&b, join, w->Int64, false, IR_NONE) : NULL;
    irb_cond_br(&b, entry->params.items[0], pred[0], pred[1]);
    IrValue *tags[2];
    for (unsigned p = 0; p < 2; ++p) {
        irb_at(&b, pred[p]);
        tags[p] = irb_int(&b, w->Int1, p);
        IrValue *v = entry->params.items[p+1];
        if (p == 0) irb_store(&b, tags[p], flag, IR_F_TRIVIAL);
        if (p && mode == OVERWRITE) irb_store(&b, entry->params.items[1], data, IR_F_TRIVIAL);
        irb_store(&b, v, data, IR_F_TRIVIAL);
        if (p == 1) irb_store(&b, tags[p], flag, IR_F_TRIVIAL);
        if (p == 0 && mode == OBSERVE) (void)irb_load(&b, data, IR_F_TRIVIAL);
        irb_br(&b, join, &v, extra != NULL);
    }
    irb_at(&b, join);
    IrValue *test = irb_load(&b, flag, IR_F_TRIVIAL);
    IrValue *value = irb_load(&b, data, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, data);
    irb_dealloc_stack(&b, flag);
    if (mode == AFTER) call(&b, cfg_decl_obs(w, "observe"), 0, 0, NULL);
    irb_cond_br(&b, test, yes, no);
    irb_at(&b, yes);
    irb_return(&b, value);
    irb_at(&b, no);
    irb_return(&b, extra ? extra : entry->params.items[1]);
    b.f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, b.f)) return false;
    Arena arena;
    arena_init(&arena, 65536);
    bool change = ir_opt_cfg_temp_rvalue_elim(w->m, b.f, &arena);
    bool repeat = ir_opt_cfg_temp_rvalue_elim(w->m, b.f, &arena);
    arena_free(&arena);
    if (!ir_verify_func(w->m, b.f) || repeat || b.f->refused) return false;
    if (mode > CARRIED) return !change && !join->params.count && join->first->op == IR_LOAD_OP;
    unsigned n = extra != NULL;
    if (!change || join->params.count != n+2 || join->first != join->last ||
        entry->first != entry->last || join->last->operands[0] != join->params.items[n] ||
        yes->last->operands[0] != join->params.items[n+1]) return false;
    for (unsigned p = 0; p < 2; ++p) {
        IrInst *br = pred[p]->last;
        if (br->operands[n] != tags[p] || br->operands[n+1] != entry->params.items[p+1] ||
            (extra && br->operands[0] != entry->params.items[p+1])) return false;
    }
    return true;
}

static bool check_result_copy(World *w, unsigned mode) {
    enum { DIRECT, ACCESS, ASSIGN, RETAIN, BARRIER, OBSERVED };
    const Ty *obj = cfg_obj_ty(w);
    IrSlotTy input = slot(obj, IR_INDIRECT_IN_GUARANTEED);
    const IrSig *sig = mode == ASSIGN
        ? make_sig(w, &(SigText){.rep = IR_REP_THIN, .params = {slot(obj, IR_INDIRECT_INOUT), input}})
        : make_sig(w, &(SigText){.rep = IR_REP_THIN, .params = {input}, .results = {slot(obj, IR_INDIRECT_OUT)}});
    IrB b = begin(w, "return_copy", sig, NULL);
    IrValue *dst = param(&b, 0), *src = param(&b, 1);
    IrValue *tmp = irb_alloc_stack(&b, obj, NULL);
    IrValue *read = mode == DIRECT ? src : irb_begin_access(&b, src, IR_ACCESS_READ, true);
    irb_copy_addr(&b, read, tmp, IR_F_INIT);
    if (read != src) irb_end_access(&b, read);
    if (mode == BARRIER) call(&b, cfg_decl_obs(w, "observe"), 0, 0, NULL);
    if (mode == OBSERVED) irb_destroy(&b, irb_load(&b, tmp, IR_F_COPY));
    irb_copy_addr(&b, tmp, dst, (mode == RETAIN ? 0 : IR_F_TAKE) | (mode == ASSIGN ? 0 : IR_F_INIT));
    if (mode == RETAIN) irb_destroy_addr(&b, tmp);
    irb_dealloc_stack(&b, tmp);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, b.f)) return false;
    Arena arena;
    arena_init(&arena, 65536);
    (void)ir_opt_cfg_temp_rvalue_elim(w->m, b.f, &arena);
    arena_free(&arena);
    unsigned slots = 0, copies = 0, ends = 0;
    bool fold = mode == DIRECT || mode == ACCESS;
    for (IrInst *i = b.f->blocks.items[0]->first; i; i = i->next) {
        if (i->op == IR_ALLOC_STACK_OP) ++slots;
        if (i->op == IR_END_ACCESS_OP) ++ends;
        if (i->op != IR_COPY_ADDR_OP) continue;
        ++copies;
        if (fold && (ends || i->at.flags != IR_F_INIT || i->operands[0] != read || i->operands[1] != dst))
            return false;
    }
    return ir_verify_func(w->m, b.f) && !b.f->refused && slots == !fold &&
           copies == (fold ? 1u : 2u) && ends == (mode != DIRECT);
}

static bool check_index_value(World *w, unsigned mode) {
    enum { DIRECT, REVERSED, USE_KEY, REPLACEABLE, OTHER_STORAGE, OBSERVE, DYNAMIC, KEEP_INDEX, COLLISION,
           STATIC_READ, DYNAMIC_READ, KEY_EFFECT };
    const Dcl *find, *get;
    const Dcl *dict = tv_dictionary(w, &find, &get);
    const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, NULL);
    const Ty *concrete[] = {int_ty, int_ty};
    const Ty *types[] = {ty_param(w->cx, 0, 0, false), ty_param(w->cx, 0, 1, false)};
    const Ty *abstract = ty_nominal(w->cx, dict, types, 2);
    const Ty *table = ty_nominal(w->cx, dict, concrete, 2);
    const GenSig *gs = ty_sig(w->cx, (uint32_t[]){2}, 1, (GenParam[2]){0}, NULL, 0);
    const Substs *subs = ty_substs(w->cx, gs, concrete, NULL);
    IrFunc *lookup = declare(w, "lookup", ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_METHOD, .generics = gs, .param_count = 2, .result_count = 1,
        .params = (IrSlotTy[]){slot(types[0], IR_INDIRECT_IN_GUARANTEED), slot(abstract, IR_IN_GUARANTEED)},
        .results = (IrSlotTy[]){slot(w->OptObj, IR_OUT_OWNED)}}), find);
    IrFunc *read = declare(w, "read_index", ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_METHOD, .generics = gs, .param_count = 2, .result_count = 2,
        .params = (IrSlotTy[]){slot(w->Obj, IR_IN_GUARANTEED), slot(abstract, IR_IN_GUARANTEED)},
        .results = (IrSlotTy[]){slot(types[0], IR_INDIRECT_OUT), slot(types[1], IR_INDIRECT_OUT)}}), get);
    lookup->is_dynamic_replaceable = mode == REPLACEABLE;
    if (mode == COLLISION) cfg_decl_obs(w, "value_for_key");
    IrB b = begin(w, "find_then_read", make_sig(w, &(SigText){.rep = IR_REP_THIN,
        .params = {slot(table, IR_IN_OWNED), slot(int_ty, IR_IN_TRIVIAL), slot(table, IR_IN_OWNED)},
        .results = {slot(int_ty, IR_OUT_TRIVIAL)}}), NULL);
    IrValue *key = param(&b, 1), *d = irb_alloc_stack(&b, table, NULL);
    IrValue *other = irb_alloc_stack(&b, table, NULL);
    irb_store(&b, param(&b, 0), d, IR_F_INIT);
    irb_store(&b, param(&b, 2), other, IR_F_INIT);
    IrBlock *hit = irb_block(&b), *miss = irb_block(&b), *join = irb_block(&b);
    IrValue *idx = irb_param(&b, hit, w->Obj, false, IR_OWNED);
    IrValue *res = irb_param(&b, join, int_ty, false, IR_NONE);
    IrValue *source = mode == STATIC_READ || mode == DYNAMIC_READ
        ? irb_begin_access(&b, d, IR_ACCESS_READ, mode == DYNAMIC_READ) : d;
    IrValue *self = irb_load(&b, source, IR_F_COPY);
    if (source != d) irb_end_access(&b, source);
    IrValue *arg = irb_alloc_stack(&b, int_ty, NULL);
    if (mode == KEY_EFFECT) call(&b, cfg_decl_obs(w, "before_key"), 0, 0, NULL);
    irb_store(&b, key, arg, IR_F_TRIVIAL);
    IrValue *opt = irb_apply(&b, irb_func_ref(&b, lookup), subs, (IrValue *[]){arg, self}, 2, 0);
    irb_destroy(&b, self);
    irb_dealloc_stack(&b, arg);
    unsigned h = mode == REVERSED;
    IrCase cases[2] = {0};
    IrBlock *edges[2];
    cases[h].decl = w->some;
    cases[!h].decl = w->nothing;
    edges[h] = hit;
    edges[!h] = miss;
    irb_switch_enum(&b, irb_copy(&b, opt), cases, edges, 2);
    irb_at(&b, hit);
    if (mode == OBSERVE) call(&b, cfg_decl_obs(w, "observe"), 0, 0, NULL);
    IrValue *acc = irb_begin_access(&b, mode == OTHER_STORAGE ? other : d, IR_ACCESS_READ, mode == DYNAMIC);
    IrValue *again = irb_load(&b, acc, IR_F_COPY);
    irb_end_access(&b, acc);
    IrValue *ref = irb_func_ref(&b, read);
    IrValue *a = irb_alloc_stack(&b, int_ty, NULL);
    IrValue *c = irb_alloc_stack(&b, int_ty, NULL);
    irb_apply(&b, ref, subs, (IrValue *[]){a, c, idx, again}, 4, 0);
    IrValue *k = irb_load(&b, a, IR_F_TRIVIAL);
    IrValue *v = irb_load(&b, c, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, c);
    irb_dealloc_stack(&b, a);
    irb_destroy(&b, idx);
    irb_destroy(&b, again);
    irb_br(&b, join, mode == USE_KEY ? &k : &v, 1);
    irb_at(&b, miss);
    irb_br(&b, join, &key, 1);
    irb_at(&b, join);
    if (mode == KEEP_INDEX) irb_destroy(&b, irb_copy(&b, opt));
    irb_destroy(&b, opt);
    irb_destroy_addr(&b, other);
    irb_dealloc_stack(&b, other);
    irb_destroy_addr(&b, d);
    irb_dealloc_stack(&b, d);
    irb_return(&b, res);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    if (!ir_verify_func(w->m, b.f)) return false;
    Arena arena;
    arena_init(&arena, 65536);
    ir_opt_cfg_pass(w->m, b.f, &arena);
    arena_free(&arena);
    unsigned old_calls = 0, new_calls = 0, borrowed = 0, copies = 0;
    for (uint32_t j = 0; j < b.f->blocks.count; ++j) {
        for (IrInst *i = b.f->blocks.items[j]->first; i; i = i->next) {
            if (i->op == IR_LOAD_OP && i->operands[0] == source && (i->at.flags & IR_F_COPY)) ++copies;
            if (i->op != IR_APPLY_OP || !i->operands[0]->def) continue;
            const IrFunc *fn = i->operands[0]->def->at.func;
            if (fn == lookup || fn == read) ++old_calls;
            if (fn && !strcmp(fn->symbol, "value_for_key")) {
                ++new_calls;
                IrInst *loan = i->operands[3]->def;
                if (loan && loan->op == IR_LOAD_BORROW_OP && loan->operands[0] == source &&
                    i->next->op == IR_END_BORROW_OP && i->next->operands[0] == loan->results[0] &&
                    (mode != STATIC_READ || (i->next->next->op == IR_END_ACCESS_OP &&
                                             i->next->next->operands[0] == source))) ++borrowed;
            }
        }
    }
    bool fold = mode == DIRECT || mode == REVERSED || mode == STATIC_READ;
    bool ok = ir_verify_func(w->m, b.f) && !b.f->refused &&
              old_calls == 2u * !fold && new_calls == fold && borrowed == fold && !(fold && copies);
    if (!ok) {
        fprintf(stderr, "index calls %u, value calls %u\n", old_calls, new_calls);
        print_refusals(w, 0);
    }
    return ok;
}

static bool check_optional_test(World *w, unsigned mode) {
    enum { DIRECT, REVERSED, DIFFERENT, NAMED, EFFECT, DYNAMIC, TWO_VALUES, ESCAPE, DEAD_XOR, USED_XOR };
    const Dcl *field;
    const Ty *opt = w->OptObj;
    const Ty *res = tv_ref_record(w, "Flag", w->Int1, &field);
    const Ty *mt = ty_metatype_as(w->cx, ty_metatype(w->cx, opt), TY_META_THIN);
    IrSlotTy addr = slot(opt, IR_INDIRECT_IN_GUARANTEED);
    const IrSig *eq_sig = make_sig(w, &(SigText){.rep = IR_REP_THIN,
        .params = {addr, addr, slot(mt, IR_IN_TRIVIAL)}, .results = {slot(res, IR_OUT_TRIVIAL)}});
    IrFunc *eq = declare(w, "optional_equal", eq_sig, tv_option_method(w, mode == NAMED ? "check" : "=="));
    eq->is_dynamic_replaceable = mode == DYNAMIC;
    const IrSig *sig = make_sig(w, &(SigText){.rep = IR_REP_THIN,
        .params = {slot(opt, IR_IN_OWNED), slot(opt, IR_IN_OWNED)}, .results = {slot(w->Int64, IR_OUT_TRIVIAL)}});
    IrB b = begin(w, "nil_test", sig, NULL);
    IrValue *x = param(&b, 0), *y = param(&b, 1);
    IrBlock *empty = irb_block(&b), *check = irb_block(&b), *have = irb_block(&b), *error = irb_block(&b);
    IrValue *payload = irb_param(&b, have, w->Obj, false, IR_OWNED);
    IrValue *nil = mode == TWO_VALUES ? irb_copy(&b, y) : irb_enum(&b, opt, w->nothing, NULL);
    IrValue *a = irb_alloc_stack(&b, opt, NULL);
    irb_store(&b, irb_copy(&b, x), a, IR_F_INIT);
    IrValue *c = irb_alloc_stack(&b, opt, NULL);
    irb_store(&b, nil, c, IR_F_INIT);
    IrValue *type = irb_metatype(&b, mt);
    if (mode == ESCAPE) {
        IrValue *extra = irb_load(&b, c, IR_F_COPY);
        irb_destroy(&b, extra);
    }
    IrValue *result = call(&b, eq, 0, 3, (IrValue *[]){mode == REVERSED ? c : a, mode == REVERSED ? a : c, type});
    IrValue *test = irb_field(&b, result, field);
    if (mode == DEAD_XOR || mode == USED_XOR) {
        IrValue *inv = cfg_bin(&b, "xor_Int1", w->Int1, test, cfg_i1(&b, w, 1));
        if (mode == USED_XOR) {
            IrFunc *sink = declare(w, "observe_bit", make_sig(w, &(SigText){
                .rep = IR_REP_THIN, .params = {slot(w->Int1, IR_IN_TRIVIAL)}}), NULL);
            call(&b, sink, 0, 1, &inv);
        }
    }
    irb_destroy_addr(&b, c);
    irb_dealloc_stack(&b, c);
    irb_destroy_addr(&b, a);
    irb_dealloc_stack(&b, a);
    irb_cond_br(&b, test, empty, check);
    irb_at(&b, check);
    if (mode == EFFECT) call(&b, cfg_decl_obs(w, "observe"), 0, 0, NULL);
    IrValue *again = irb_copy(&b, mode == DIFFERENT ? y : x);
    irb_switch_enum(&b, again, (IrCase[]){{.decl = w->nothing}, {.decl = w->some}},
                    (IrBlock *[]){error, have}, 2);
    IrBlock *ends[] = {empty, have, error};
    for (unsigned k = 0; k < 3; ++k) {
        irb_at(&b, ends[k]);
        if (k == 1) irb_destroy(&b, payload);
        irb_destroy(&b, y);
        irb_destroy(&b, x);
        irb_return(&b, cfg_i64(&b, w, k));
    }
    b.f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, b.f)) return false;
    Arena arena;
    arena_init(&arena, 65536);
    (void)ir_opt_cfg_pass(w->m, b.f, &arena);
    arena_free(&arena);
    unsigned uses = 0, slots = 0, switches = 0;
    for (uint32_t k = 0; k < b.f->blocks.count; ++k) {
        for (IrInst *i = b.f->blocks.items[k]->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP && i->operands[0]->def && i->operands[0]->def->at.func == eq) ++uses;
            if (i->op == IR_ALLOC_STACK_OP) ++slots;
            if (i->op == IR_SWITCH_ENUM_OP) ++switches;
        }
    }
    bool fold = mode == DIRECT || mode == REVERSED || mode == DEAD_XOR;
    return ir_verify_func(w->m, b.f) && !b.f->refused && switches == 1 && uses == !fold &&
           (!fold || !slots);
}

bool tv_run_cfg_opt_suite(TvCfgOptStats *stats) {
    memset(stats, 0, sizeof(*stats));
    bool ok = true;

    for (unsigned mode = 0; mode < 9; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_private_tag(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL private tag mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (unsigned mode = 0; mode < 6; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_scoped_store(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL scoped write mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (unsigned mode = 0; mode < 24; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_index_span(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL indexed span mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (unsigned mode = 0; mode < 9; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_indexed_pair(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL indexed pair mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (unsigned mode = 0; mode < 9; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_tuple_reference(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL tuple argument mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (unsigned mode = 0; mode < 6; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_join_slots(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL join slots mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (unsigned mode = 0; mode < 6; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_result_copy(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL indirect result copy mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (unsigned mode = 0; mode < 12; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_index_value(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL index value mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (unsigned mode = 0; mode < 10; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_optional_test(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL optional comparison mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (unsigned mode = 0; mode < 14; ++mode) {
        World *w = world_new();
        ++stats->hand_total;
        if (check_forwarded_condition(w, mode)) ++stats->hand_passed;
        else {
            fprintf(stderr, "FAIL forwarded condition mode %u\n", mode);
            ok = false;
        }
        world_free(w);
    }

    for (size_t i = 0; i < sizeof cfg_cases / sizeof *cfg_cases; i++) {
        const CfgCase *cc = &cfg_cases[i];
        stats->hand_total++;
        World *w = world_new();
        const IrSig *sig = cc->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        cc->build_before(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        cc->build_before(w, &b1);
        b1.f->stage = IR_CANONICAL;

        if (!ir_verify_func(w->m, b0.f) || !ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL cfg case %s: initial IR invalid\n", cc->name);
            ok = false;
            world_free(w);
            continue;
        }
        uint32_t inst0 = tv_count_insts(b1.f);
        uint32_t blk0 = b1.f->blocks.count;
        Arena arena;
        arena_init(&arena, 64u * 1024u);
        bool chg = cc->pass(w->m, b1.f, &arena);
        arena_free(&arena);

        if (!ir_verify_func(w->m, b1.f)) {
            fprintf(stderr, "FAIL cfg case %s: post-opt IR invalid\n", cc->name);
            ok = false;
            world_free(w);
            continue;
        }
        if (chg != cc->expect_changed) {
            fprintf(stderr, "FAIL cfg case %s: changed=%d expected=%d\n",
                    cc->name, (int)chg, (int)cc->expect_changed);
            ok = false;
            world_free(w);
            continue;
        }
        uint32_t inst1 = tv_count_insts(b1.f);
        uint32_t blk1 = b1.f->blocks.count;
        if (cc->expect_smaller_or_fewer_blocks && !(inst1 < inst0 || blk1 < blk0)) {
            fprintf(stderr, "FAIL cfg case %s: expected shrink (insts %u->%u, blks %u->%u)\n",
                    cc->name, inst0, inst1, blk0, blk1);
            ok = false;
            world_free(w);
            continue;
        }
        TvResult r = {.ok = true};
        if (cc->mode == CFG_CHECK_FULL) {
            r = tv_validate_with(w, b0.f, b1.f, 16, 12, UINT64_C(0x74740000) + i, cc->tv_flags);
        } else if (cc->mode == CFG_CHECK_EXEC_64) {
            r = tv_check_exec_with(w, b0.f, b1.f, 64, UINT64_C(0x74740000) + i, cc->tv_flags);
        } else if (cc->mode == CFG_CHECK_TEMP_ELIM) {
            uint32_t allocs = 0, deallocs = 0, copies = 0, stores = 0;
            for (uint32_t bi = 0; bi < b1.f->blocks.count; bi++) {
                for (const IrInst *ins = b1.f->blocks.items[bi]->first; ins; ins = ins->next) {
                    if (ins->op == IR_ALLOC_STACK_OP) allocs++;
                    else if (ins->op == IR_DEALLOC_STACK_OP) deallocs++;
                    else if (ins->op == IR_COPY_ADDR_OP) copies++;
                    else if (ins->op == IR_STORE_OP) stores++;
                }
            }
            if (allocs || deallocs || copies || stores != 1) {
                r.ok = false;
                snprintf(r.why, sizeof r.why, "expected direct store (alloc=%u dealloc=%u copy=%u store=%u)",
                         allocs, deallocs, copies, stores);
            }
        }
        if (!r.ok) {
            fprintf(stderr, "FAIL cfg case %s: %s\n", cc->name, r.why);
            ok = false;
        } else {
            stats->hand_passed++;
        }
        world_free(w);
    }

    for (size_t i = 0; i < sizeof cfg_planted / sizeof *cfg_planted; i++) {
        const CfgCase *pb = &cfg_planted[i];
        stats->planted_total++;
        World *w = world_new();
        const IrSig *sig = pb->sig(w);
        IrB b0 = begin(w, "before", sig, NULL);
        pb->build_before(w, &b0);
        b0.f->stage = IR_CANONICAL;
        IrB b1 = begin(w, "after", sig, NULL);
        pb->build_after(w, &b1);
        b1.f->stage = IR_CANONICAL;

        TvResult r = tv_validate_with(w, b0.f, b1.f, 16, 12, UINT64_C(0x75750000) + i,
                                      pb->tv_flags);
        if (!r.ok) {
            stats->planted_rejected++;
            printf("  cfg-planted %-28s REJECTED (%s)\n", pb->name, r.why);
        } else {
            fprintf(stderr, "  cfg-planted %-28s MISSED!\n", pb->name);
            ok = false;
        }
        world_free(w);
    }

    /* Regression: RLE must not forward a non-local store across a memory-writing builtin. */
    {
        stats->hand_total++;
        World *w = world_new();
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        const IrSig *sig = make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Int64, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL),
                       slot(rp, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        });
        IrB b = begin(w, "rle_no_fwd_matvec", sig, NULL);
        IrValue *p = b.block->params.items[0];
        IrValue *v = b.block->params.items[1];
        IrValue *raw = b.block->params.items[2];
        irb_store(&b, v, p, IR_F_TRIVIAL);
        IrValue *zero = cfg_i64(&b, w, 0);
        (void)irb_inst(&b, IR_BUILTIN_OP,
                       (IrValue *[]){raw, raw, raw, zero, zero}, 5,
                       &(IrAttrs){.text = sv_from_cstr("rapid_fp_matvec_FPIEEE64")}, NULL, 0);
        irb_return(&b, irb_load(&b, p, IR_F_TRIVIAL));
        b.f->stage = IR_CANONICAL;
        Arena a; arena_init(&a, 64u * 1024u);
        bool chg = ir_opt_cfg_rle(w->m, b.f, &a);
        arena_free(&a);
        uint32_t loads = 0;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            for (const IrInst *ins = b.f->blocks.items[bi]->first; ins; ins = ins->next) {
                if (ins->op == IR_LOAD_OP) loads++;
            }
        }
        if (ir_verify_func(w->m, b.f) && !chg && loads == 1) {
            stats->hand_passed++;
        } else {
            fprintf(stderr, "FAIL cfg case rle_no_fwd_matvec: chg=%d loads=%u\n", (int)chg, loads);
            ok = false;
        }
        world_free(w);
    }

    /* Regression: Case B3p threads a trivial 2-pred correlated join with a
     * pass-through block parameter directly to its sole-pred successors. */
    {
        stats->hand_total++;
        World *w = world_new();
        const IrSig *sig = make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                       slot(w->Int64, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        });
        IrB b = begin(w, "jt_correlated_param_join", sig, NULL);
        IrValue *c = b.block->params.items[0];
        IrValue *vt = b.block->params.items[1];
        IrValue *vf = b.block->params.items[2];
        IrBlock *pt = irb_block(&b), *pf = irb_block(&b);
        IrBlock *jb = irb_block(&b);
        IrValue *jn = irb_param(&b, jb, w->Int64, false, IR_NONE);
        IrBlock *dt = irb_block(&b), *df = irb_block(&b);
        irb_cond_br(&b, c, pt, pf);
        irb_at(&b, pt); irb_br(&b, jb, &vt, 1);
        irb_at(&b, pf); irb_br(&b, jb, &vf, 1);
        irb_at(&b, jb); irb_cond_br(&b, c, dt, df);
        irb_at(&b, dt);
        irb_return(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                   (IrValue *[]){jn, cfg_i64(&b, w, 1)}, 2));
        irb_at(&b, df);
        irb_return(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                   (IrValue *[]){jn, cfg_i64(&b, w, 2)}, 2));
        b.f->stage = IR_CANONICAL;
        Arena a; arena_init(&a, 64u * 1024u);
        bool chg = ir_opt_cfg_jump_thread(w->m, b.f, &a);
        arena_free(&a);
        bool jb_gone = true;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            if (b.f->blocks.items[bi] == jb) jb_gone = false;
        }
        if (ir_verify_func(w->m, b.f) && chg && jb_gone) {
            stats->hand_passed++;
        } else {
            fprintf(stderr, "FAIL cfg case jt_correlated_param_join: chg=%d jb_gone=%d\n",
                    (int)chg, (int)jb_gone);
            ok = false;
        }
        world_free(w);
    }

    return ok && stats->hand_passed == stats->hand_total &&
           stats->planted_rejected == stats->planted_total;
}
