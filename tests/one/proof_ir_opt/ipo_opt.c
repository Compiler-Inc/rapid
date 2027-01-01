/*
 * ipo_opt.c: soundness, refcount, caller/callee equivalence, and planted-bug
 * tests for one/ir_opt_ipo.c.
 */
#include "ir_opt_ipo.h"
#include "ir_opt.h"
#include "ir_specialize.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

static bool check_ipo(bool cond, const char *name, TvIpoOptStats *st, bool planted) {
    if (planted) {
        st->planted_total++;
        if (cond) st->planted_rejected++;
        else fprintf(stderr, "FAIL ipo_opt planted: %s\n", name);
    } else {
        st->hand_total++;
        if (cond) st->hand_passed++;
        else fprintf(stderr, "FAIL ipo_opt hand: %s\n", name);
    }
    return cond;
}

static uint32_t count_applies(const IrFunc *f) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP) n++;
        }
    }
    return n;
}

static uint32_t count_op(const IrFunc *f, IrOp op) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == op) n++;
        }
    }
    return n;
}

static bool has_builtin_text(const IrFunc *f, const char *name) {
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, name)) return true;
        }
    }
    return false;
}

static bool has_func_sym_prefix(const IrModule *m, const char *substr) {
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        if (m->funcs.items[i]->symbol && strstr(m->funcs.items[i]->symbol, substr)) return true;
    }
    return false;
}

static bool run_ipo(World *w, IrFunc *f, OneLevel level, bool *changed_out) {
    tv_set_opt_level(w, level);
    f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [ipo pre-verify fail in %s: %s]\n",
                f->symbol, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    Arena a;
    arena_init(&a, 32u * 1024u);
    bool ch = ir_opt_ipo_func(w->m, f, &a);
    arena_free(&a);
    if (changed_out) *changed_out = ch;
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [ipo post-verify fail in %s: %s]\n",
                f->symbol, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    return true;
}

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

static IrFunc *build_loop_callee(World *w, const char *name) {
    IrB b = begin(w, name, sig_i_i(w), NULL);
    IrValue *n = irb_builtin(&b, "and_Int64", NULL, w->Int64,
                             (IrValue *[]){b.block->params.items[0], irb_int(&b, w->Int64, 15)}, 2);
    IrBlock *hdr = irb_block(&b);
    IrBlock *body = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);
    IrValue *pi = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    IrValue *pacc = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0), irb_int(&b, w->Int64, 0)}, 2);

    irb_at(&b, hdr);
    IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){pi, n}, 2);
    irb_cond_br(&b, cond, body, exit_bb);

    irb_at(&b, body);
    IrValue *nacc = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){pacc, pi}, 2);
    IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                              (IrValue *[]){pi, irb_int(&b, w->Int64, 1)}, 2);
    irb_br(&b, hdr, (IrValue *[]){ni, nacc}, 2);

    irb_at(&b, exit_bb);
    irb_return(&b, pacc);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static IrFunc *build_loop_caller(World *w, const char *name, IrFunc *callee, bool inline_mode) {
    IrB b = begin(w, name, sig_i_i(w), NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *r = NULL;
    if (!inline_mode) {
        r = irb_apply(&b, irb_func_ref(&b, callee), NULL, &x, 1, 0);
    } else {
        IrValue *n = irb_builtin(&b, "and_Int64", NULL, w->Int64,
                                 (IrValue *[]){x, irb_int(&b, w->Int64, 15)}, 2);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *pi = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        IrValue *pacc = irb_param(&b, hdr, w->Int64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, 0), irb_int(&b, w->Int64, 0)}, 2);
        irb_at(&b, hdr);
        IrValue *cond = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){pi, n}, 2);
        irb_cond_br(&b, cond, body, exit_bb);
        irb_at(&b, body);
        IrValue *nacc = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){pacc, pi}, 2);
        IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                                  (IrValue *[]){pi, irb_int(&b, w->Int64, 1)}, 2);
        irb_br(&b, hdr, (IrValue *[]){ni, nacc}, 2);
        irb_at(&b, exit_bb);
        r = pacc;
    }
    irb_return(&b, r);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static bool test_loop_callee_inline(TvIpoOptStats *st) {
    World *w = world_new();
    IrFunc *callee = build_loop_callee(w, "ipo_loop_callee");
    IrFunc *caller = build_loop_caller(w, "ipo_loop_caller", callee, false);
    IrFunc *oracle = build_loop_caller(w, "ipo_loop_oracle", callee, true);
    bool ch = false;
    bool ok = run_ipo(w, caller, ONE_LEVEL_SPEED, &ch);
    ok = ok && ch && count_applies(caller) == 0;
    if (ok) {
        TvResult r = tv_check_exec_with(w, oracle, caller, 24, UINT64_C(0x110011), TV_F_OPT_DEFAULT);
        if (!r.ok) fprintf(stderr, "  loop inline exec mismatch: %s\n", r.why);
        ok = r.ok;
    }
    world_free(w);
    return check_ipo(ok, "inline_multiblock_loop_callee", st, false);
}

static bool test_loop_callee_kept_osize(TvIpoOptStats *st) {
    World *w = world_new();
    IrFunc *callee = build_loop_callee(w, "ipo_loop_callee_os");
    IrFunc *caller = build_loop_caller(w, "ipo_loop_caller_os", callee, false);
    bool ch = false;
    bool ok = run_ipo(w, caller, ONE_LEVEL_SIZE, &ch);
    ok = ok && !ch && count_applies(caller) == 1;
    world_free(w);
    return check_ipo(ok, "loop_callee_not_inlined_at_osize", st, true);
}

static bool test_owned_refcount_inline(TvIpoOptStats *st) {
    World *w = world_new();
    const Ty *cls_ty = w->Obj;
    const IrSig *csig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(cls_ty, IR_IN_OWNED)},
        .results = {slot(cls_ty, IR_OUT_OWNED)}
    });
    IrB bc = begin(w, "ipo_owned_callee", csig, NULL);
    IrValue *c = irb_copy(&bc, bc.block->params.items[0]);
    irb_destroy(&bc, bc.block->params.items[0]);
    irb_return(&bc, c);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    IrB bf = begin(w, "ipo_owned_caller", csig, NULL);
    IrValue *r = irb_apply(&bf, irb_func_ref(&bf, bc.f), NULL, &bf.block->params.items[0], 1, 0);
    irb_return(&bf, r);
    bf.f->stage = IR_CANONICAL;
    ir_preds(bf.f);

    IrB bo = begin(w, "ipo_owned_oracle", csig, NULL);
    IrValue *oc = irb_copy(&bo, bo.block->params.items[0]);
    irb_destroy(&bo, bo.block->params.items[0]);
    irb_return(&bo, oc);
    bo.f->stage = IR_CANONICAL;
    ir_preds(bo.f);

    bool ch = false;
    bool ok = run_ipo(w, bf.f, ONE_LEVEL_SPEED, &ch);
    ok = ok && ch && count_applies(bf.f) == 0;
    if (ok) {
        TvResult res = tv_check_exec_with(w, bo.f, bf.f, 16, UINT64_C(0xabc123), TV_F_OPT_DEFAULT);
        if (!res.ok) fprintf(stderr, "  owned inline exec mismatch: %s\n", res.why);
        ok = res.ok;
    }
    world_free(w);
    return check_ipo(ok, "inline_owned_refcount_balanced", st, false);
}

static bool test_conditional_callback(TvIpoOptStats *st, bool twice) {
    World *w = world_new();
    SigText closure = {.rep = IR_REP_THICK, .params = {slot(w->Int64, IR_IN_TRIVIAL)},
                       .results = {slot(w->Int64, IR_OUT_TRIVIAL)}};
    const IrSig *fn = make_sig(w, &closure);
    const Ty *fn_ty = ty_lfunc(w->cx, fn);
    IrFunc *adapter = declare(w, "adapt_function", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(fn_ty, IR_IN_GUARANTEED)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrB b = begin(w, "invoke_if_present", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(fn_ty, IR_IN_OWNED)}
    }), NULL);
    IrValue *capture = param(&b, 1);
    IrValue *pa = irb_partial_apply(&b, irb_func_ref(&b, adapter), NULL, NULL, &capture, 1, fn, false);
    closure.noescape = true;
    IrValue *callback = irb_inst(&b, IR_CONVERT_ESCAPE_OP, &pa, 1,
                                &(IrAttrs){.sig = make_sig(w, &closure)}, NULL, 0)->results[0];
    IrBlock *invoke = irb_block(&b);
    IrBlock *finish = irb_block(&b);
    irb_cond_br(&b, param(&b, 0), invoke, finish);
    irb_at(&b, invoke);
    IrValue *arg = irb_int(&b, w->Int64, 7);
    (void)irb_apply(&b, callback, NULL, &arg, 1, 0);
    if (twice) (void)irb_apply(&b, callback, NULL, &arg, 1, 0);
    irb_br(&b, finish, NULL, 0);
    irb_at(&b, finish);
    irb_destroy(&b, pa);
    IrInst *release = b.block->last;
    irb_return(&b, NULL);
    ir_preds(b.f);
    bool ok = run_ipo(w, b.f, ONE_LEVEL_SPEED, NULL) &&
              count_op(b.f, IR_PARTIAL_APPLY_OP) == twice &&
              count_op(b.f, IR_CONVERT_ESCAPE_OP) == twice &&
              count_op(b.f, IR_BEGIN_BORROW_OP) == !twice &&
              count_op(b.f, IR_END_BORROW_OP) == !twice &&
              release->operands[0] == (twice ? pa : capture) &&
              count_op(b.f, IR_DESTROY_VALUE_OP) == 1;
    if (!ok) print_refusals(w, 0);
    world_free(w);
    return check_ipo(ok, twice ? "keep_repeated_callback" : "borrow_conditional_callback", st, twice);
}

static bool test_closure_devirt_and_const_capture(TvIpoOptStats *st) {
    World *w = world_new();
    const IrSig *fn_sig = sig_ii_i(w);
    const IrSig *hof_sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(ty_lfunc(w->cx, fn_sig), IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
    const IrSig *cl_sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .noescape = true,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
    /* Closure: (x, k) -> x + k */
    IrB bcl = begin(w, "ipo_cl_add", fn_sig, NULL);
    IrValue *sum = irb_builtin(&bcl, "add_Int64", NULL, w->Int64,
                               (IrValue *[]){bcl.block->params.items[0], bcl.block->params.items[1]}, 2);
    irb_return(&bcl, sum);
    bcl.f->stage = IR_CANONICAL;
    ir_preds(bcl.f);

    /* HOF: (x, f) -> f(x) */
    IrB bh = begin(w, "ipo_apply_one", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(ty_lfunc(w->cx, cl_sig), IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *hr = irb_apply(&bh, bh.block->params.items[1], NULL, &bh.block->params.items[0], 1, 0);
    irb_return(&bh, hr);
    bh.f->stage = IR_CANONICAL;
    ir_preds(bh.f);
    (void)hof_sig;

    /* Caller: let pa = partial_apply [on_stack] ipo_cl_add(42); return apply(x, pa) */
    IrB bc = begin(w, "ipo_cl_caller", sig_i_i(w), NULL);
    IrValue *k42 = irb_int(&bc, w->Int64, 42);
    IrValue *pa = irb_partial_apply(&bc, irb_func_ref(&bc, bcl.f), NULL, NULL, &k42, 1, cl_sig, true);
    IrValue *res = irb_apply(&bc, irb_func_ref(&bc, bh.f), NULL,
                             (IrValue *[]){bc.block->params.items[0], pa}, 2, 0);
    irb_dealloc_stack(&bc, pa);
    irb_return(&bc, res);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    IrB bo = begin(w, "ipo_cl_oracle", sig_i_i(w), NULL);
    IrValue *os = irb_builtin(&bo, "add_Int64", NULL, w->Int64,
                              (IrValue *[]){bo.block->params.items[0], irb_int(&bo, w->Int64, 42)}, 2);
    irb_return(&bo, os);
    bo.f->stage = IR_CANONICAL;
    ir_preds(bo.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch);
    ok = ok && ch && count_applies(bc.f) == 0 && has_func_sym_prefix(w->m, "__ipo_cl_");
    if (ok) {
        TvResult r = tv_check_exec_with(w, bo.f, bc.f, 24, UINT64_C(0xc0ffee), TV_F_OPT_DEFAULT);
        if (!r.ok) fprintf(stderr, "  closure spec exec mismatch: %s\n", r.why);
        ok = r.ok;
    }
    world_free(w);
    return check_ipo(ok, "closure_spec_const_capture_and_inline", st, false);
}

static bool test_fso_dead_arg_and_ing_scalar(TvIpoOptStats *st) {
    World *w = world_new();
    const IrSig *hsig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_IN_GUARANTEED), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    });
    /* Private helper with unused arg + @in_guaranteed Int64 param.
     * Add a side-effecting external call so inliner keeps it or verify FSO runs! */
    IrFunc *ext = declare(w, "ipo_fso_ext_barrier", sig_i_i(w), NULL);
    IrFunc *h = ir_func(w->m, "ipo_fso_helper", IR_PRIVATE, hsig, NULL);
    IrB bh = ir_builder(h);
    IrValue *lv = irb_load(&bh, bh.block->params.items[0], IR_F_TRIVIAL);
    IrValue *ev = irb_apply(&bh, irb_func_ref(&bh, ext), NULL, &lv, 1, 0);
    irb_return(&bh, ev);
    h->stage = IR_CANONICAL;
    ir_preds(h);

    IrB bc = begin(w, "ipo_fso_caller", sig_i_i(w), NULL);
    IrValue *sl = irb_alloc_stack(&bc, w->Int64, NULL);
    irb_store(&bc, bc.block->params.items[0], sl, IR_F_TRIVIAL);
    IrValue *dead = irb_int(&bc, w->Int64, 999);
    IrValue *r = irb_apply(&bc, irb_func_ref(&bc, h), NULL, (IrValue *[]){sl, dead}, 2, 0);
    irb_dealloc_stack(&bc, sl);
    irb_return(&bc, r);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch);
    /* Verify either cleanly inlined or FSO-specialized, and result matches oracle. */
    IrB bo = begin(w, "ipo_fso_oracle", sig_i_i(w), NULL);
    IrValue *orv = irb_apply(&bo, irb_func_ref(&bo, ext), NULL, &bo.block->params.items[0], 1, 0);
    irb_return(&bo, orv);
    bo.f->stage = IR_CANONICAL;
    ir_preds(bo.f);
    if (ok) {
        TvResult res = tv_check_exec_with(w, bo.f, bc.f, 16, UINT64_C(0xf50f50), TV_F_OPT_DEFAULT);
        if (!res.ok) fprintf(stderr, "  fso exec mismatch: %s\n", res.why);
        ok = res.ok && ch;
    }
    world_free(w);
    return check_ipo(ok, "fso_dead_arg_and_ing_scalar_equiv", st, false);
}

static bool test_readonly_static_global(TvIpoOptStats *st) {
    World *w = world_new();
    static const uint8_t bytes[8] = {0x39, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}; /* 1337 */
    IrGlobal *g = ir_global(w->m, "ipo_ro_const", IR_PRIVATE, w->Int64, NULL);
    g->is_let = true;
    g->is_static = true;
    g->bytes = bytes;
    g->byte_count = sizeof bytes;

    IrB bc = begin(w, "ipo_ro_caller", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *addr = irb_global_addr(&bc, g, false);
    IrValue *v = irb_load(&bc, addr, IR_F_TRIVIAL);
    irb_return(&bc, v);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    IrB bo = begin(w, "ipo_ro_oracle", bc.f->sig, NULL);
    irb_return(&bo, irb_int(&bo, w->Int64, 1337));
    bo.f->stage = IR_CANONICAL;
    ir_preds(bo.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch);
    if (ok) {
        TvResult r = tv_check_sym_with(w, bo.f, bc.f, 8, 2, TV_F_OPT_DEFAULT);
        if (!r.ok) fprintf(stderr, "  ro global sym mismatch: %s\n", r.why);
        ok = r.ok && ch;
    }
    world_free(w);
    return check_ipo(ok, "readonly_static_global_fold", st, false);
}

static bool test_planted_unbalanced_stack_refused(TvIpoOptStats *st) {
    World *w = world_new();
    IrB bc = begin(w, "ipo_unbal_callee", sig_i_i(w), NULL);
    (void)irb_alloc_stack(&bc, w->Int64, NULL); /* intentionally leaked */
    irb_return(&bc, bc.block->params.items[0]);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    IrB bf = begin(w, "ipo_unbal_caller", sig_i_i(w), NULL);
    IrValue *r = irb_apply(&bf, irb_func_ref(&bf, bc.f), NULL, &bf.block->params.items[0], 1, 0);
    irb_return(&bf, r);
    bf.f->stage = IR_CANONICAL;
    ir_preds(bf.f);

    bool ch = false;
    bool ok = run_ipo(w, bf.f, ONE_LEVEL_SPEED, &ch);
    ok = ok && !ch && count_applies(bf.f) == 1;
    world_free(w);
    return check_ipo(ok, "unbalanced_alloc_stack_not_inlined", st, true);
}

static bool test_planted_self_recursive_refused(TvIpoOptStats *st) {
    World *w = world_new();
    IrB bf = begin(w, "ipo_rec_fn", sig_i_i(w), NULL);
    IrValue *r = irb_apply(&bf, irb_func_ref(&bf, bf.f), NULL, &bf.block->params.items[0], 1, 0);
    irb_return(&bf, r);
    bf.f->stage = IR_CANONICAL;
    ir_preds(bf.f);

    bool ch = false;
    bool ok = run_ipo(w, bf.f, ONE_LEVEL_SPEED, &ch);
    ok = ok && !ch && count_applies(bf.f) == 1;
    world_free(w);
    return check_ipo(ok, "self_recursive_not_inlined", st, true);
}

static bool test_try_apply_throwing_callee_inline(TvIpoOptStats *st) {
    World *w = world_new();
    const Ty *err_ty = w->Error;
    const IrSig *tsig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                   slot(err_ty, IR_IN_OWNED)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        .error = slot(err_ty, IR_OUT_OWNED)
    });
    /* Callee: if c { throw err } else { destroy err; return x + 1 } */
    IrB bt = begin(w, "ipo_try_callee", tsig, NULL);
    IrValue *cc = bt.block->params.items[0];
    IrValue *cx = bt.block->params.items[1];
    IrValue *ce = bt.block->params.items[2];
    IrBlock *bthrow = irb_block(&bt), *bok = irb_block(&bt);
    irb_cond_br(&bt, cc, bthrow, bok);
    irb_at(&bt, bthrow);
    irb_throw(&bt, ce);
    irb_at(&bt, bok);
    irb_destroy(&bt, ce);
    IrValue *inc = irb_builtin(&bt, "add_Int64", NULL, w->Int64,
                               (IrValue *[]){cx, irb_int(&bt, w->Int64, 1)}, 2);
    irb_return(&bt, inc);
    bt.f->stage = IR_CANONICAL;
    ir_preds(bt.f);

    IrB bf = begin(w, "ipo_try_caller", tsig, NULL);
    IrBlock *norm = irb_block(&bf), *errb = irb_block(&bf);
    IrValue *nv = irb_param(&bf, norm, w->Int64, false, IR_NONE);
    IrValue *ev = irb_param(&bf, errb, err_ty, false, IR_OWNED);
    irb_try_apply(&bf, irb_func_ref(&bf, bt.f), NULL,
                  (IrValue *[]){bf.block->params.items[0], bf.block->params.items[1],
                                bf.block->params.items[2]},
                  3, 0, norm, errb);
    irb_at(&bf, norm);
    irb_return(&bf, nv);
    irb_at(&bf, errb);
    irb_throw(&bf, ev);
    bf.f->stage = IR_CANONICAL;
    ir_preds(bf.f);

    IrB bo = begin(w, "ipo_try_oracle", tsig, NULL);
    IrBlock *oentry = bo.block;
    IrBlock *othrow = irb_block(&bo), *ook = irb_block(&bo);
    irb_cond_br(&bo, oentry->params.items[0], othrow, ook);
    irb_at(&bo, othrow);
    irb_throw(&bo, oentry->params.items[2]);
    irb_at(&bo, ook);
    irb_destroy(&bo, oentry->params.items[2]);
    IrValue *oinc = irb_builtin(&bo, "add_Int64", NULL, w->Int64,
                                (IrValue *[]){oentry->params.items[1], irb_int(&bo, w->Int64, 1)}, 2);
    irb_return(&bo, oinc);
    bo.f->stage = IR_CANONICAL;
    ir_preds(bo.f);

    bool ch = false;
    bool ok = run_ipo(w, bf.f, ONE_LEVEL_SPEED, &ch);
    ok = ok && ch && count_op(bf.f, IR_TRY_APPLY_OP) == 0;
    if (ok) {
        TvResult r = tv_check_exec_with(w, bo.f, bf.f, 24, UINT64_C(0x7e57a1), TV_F_OPT_DEFAULT);
        if (!r.ok) fprintf(stderr, "  try_apply inline exec mismatch: %s\n", r.why);
        ok = r.ok;
    }
    world_free(w);
    return check_ipo(ok, "inline_try_apply_throwing_callee", st, false);
}

static bool test_planted_throw_without_nothrow_refused(TvIpoOptStats *st) {
    World *w = world_new();
    const Ty *err_ty = w->Error;
    const IrSig *tsig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        .error = slot(err_ty, IR_OUT_OWNED)
    });
    IrB bt = begin(w, "ipo_throwing_callee", tsig, NULL);
    irb_return(&bt, bt.block->params.items[0]);
    bt.f->stage = IR_CANONICAL;
    ir_preds(bt.f);

    /* Build a valid nothrow apply, then clear IR_F_NOTHROW to verify IPO refuses it. */
    IrB bf = begin(w, "ipo_throwing_caller", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *r = irb_apply(&bf, irb_func_ref(&bf, bt.f), NULL, &bf.block->params.items[0], 1,
                           IR_F_NOTHROW);
    irb_return(&bf, r);
    bf.f->stage = IR_CANONICAL;
    ir_preds(bf.f);
    for (IrInst *i = bf.f->blocks.items[0]->first; i; i = i->next) {
        if (i->op == IR_APPLY_OP) i->at.flags &= ~IR_F_NOTHROW;
    }

    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    Arena a;
    arena_init(&a, 32u * 1024u);
    bool ch = ir_opt_ipo_func(w->m, bf.f, &a);
    arena_free(&a);
    bool ok = !ch && count_applies(bf.f) == 1;
    world_free(w);
    return check_ipo(ok, "apply_throwing_without_nothrow_not_inlined", st, true);
}

static bool test_devirt_stdlib_comparable_and_numeric(TvIpoOptStats *st) {
    World *w = world_new();
    const Dcl *int_f = NULL, *bool_f = NULL;
    const Ty *sw_int = tv_swift_value_struct(w, "Int", w->Int64, &int_f);
    const Ty *sw_bool = tv_swift_value_struct(w, "Bool", w->Int1, &bool_f);
    const Dcl *req_lt = tv_swift_proto_method(w, "Comparable", "<");
    const Dcl *req_add = tv_swift_proto_method(w, "AdditiveArithmetic", "+");
    const Ty *mt_int = ty_metatype_as(w->cx, ty_metatype(w->cx, sw_int), TY_META_THICK);
    Conf conf_int_s = {.kind = CONF_CONCRETE, .type = sw_int};
    const Conf *conf_int = &conf_int_s;
    const IrSig *cmp_sig = make_sig(w, &(SigText){
        .rep = IR_REP_WITNESS,
        .params = {slot(sw_int, IR_INDIRECT_IN_GUARANTEED),
                   slot(sw_int, IR_INDIRECT_IN_GUARANTEED),
                   slot(mt_int, IR_IN_TRIVIAL)},
        .results = {slot(sw_bool, IR_OUT_TRIVIAL)},
    });
    const IrSig *add_sig = make_sig(w, &(SigText){
        .rep = IR_REP_WITNESS,
        .params = {slot(sw_int, IR_INDIRECT_IN_GUARANTEED),
                   slot(sw_int, IR_INDIRECT_IN_GUARANTEED),
                   slot(mt_int, IR_IN_TRIVIAL)},
        .results = {slot(sw_int, IR_OUT_TRIVIAL)},
    });

    IrB bc = begin(w, "ipo_wm_cmp_add", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sw_int, IR_IN_TRIVIAL), slot(sw_int, IR_IN_TRIVIAL)},
        .results = {slot(sw_int, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = bc.block->params.items[0];
    IrValue *y = bc.block->params.items[1];
    IrValue *sx = irb_alloc_stack(&bc, sw_int, NULL);
    IrValue *sy = irb_alloc_stack(&bc, sw_int, NULL);
    irb_store(&bc, x, sx, IR_F_TRIVIAL);
    irb_store(&bc, y, sy, IR_F_TRIVIAL);
    IrValue *mt = irb_metatype(&bc, mt_int);
    IrValue *wm_lt = irb_inst(&bc, IR_WITNESS_METHOD_OP, NULL, 0,
                              &(IrAttrs){.ty = sw_int, .decl = req_lt,
                                         .confs = &conf_int, .conf_count = 1, .sig = cmp_sig},
                              NULL, 0)->results[0];
    IrValue *is_lt = irb_apply(&bc, wm_lt, NULL, (IrValue *[]){sx, sy, mt}, 3, 0);
    IrValue *cond = irb_field(&bc, is_lt, bool_f);
    IrBlock *bt = irb_block(&bc), *bf = irb_block(&bc), *bm = irb_block(&bc);
    IrValue *res_p = irb_param(&bc, bm, sw_int, false, IR_NONE);
    irb_cond_br(&bc, cond, bt, bf);
    irb_at(&bc, bt);
    IrValue *wm_add = irb_inst(&bc, IR_WITNESS_METHOD_OP, NULL, 0,
                               &(IrAttrs){.ty = sw_int, .decl = req_add,
                                          .confs = &conf_int, .conf_count = 1, .sig = add_sig},
                               NULL, 0)->results[0];
    IrValue *sum = irb_apply(&bc, wm_add, NULL, (IrValue *[]){sx, sy, mt}, 3, 0);
    irb_br(&bc, bm, &sum, 1);
    irb_at(&bc, bf);
    irb_br(&bc, bm, &y, 1);
    irb_at(&bc, bm);
    irb_dealloc_stack(&bc, sy);
    irb_dealloc_stack(&bc, sx);
    irb_return(&bc, res_p);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch);
    ok = ok && ch &&
         count_op(bc.f, IR_WITNESS_METHOD_OP) == 0 &&
         count_applies(bc.f) == 0 &&
         has_builtin_text(bc.f, "cmp_slt_Int64") &&
         has_builtin_text(bc.f, "sadd_with_overflow_Int64") &&
         count_op(bc.f, IR_COND_FAIL_OP) == 1;
    world_free(w);
    return check_ipo(ok, "devirt_stdlib_comparable_and_numeric", st, false);
}

static bool test_devirt_stdlib_fp_equatable_une(TvIpoOptStats *st) {
    World *w = world_new();
    const Dcl *dbl_f = NULL, *bool_f = NULL;
    const Ty *f64 = ty_builtin(w->cx, "FPIEEE64");
    const Ty *sw_dbl = tv_swift_value_struct(w, "Double", f64, &dbl_f);
    const Ty *sw_bool = tv_swift_value_struct(w, "Bool", w->Int1, &bool_f);
    const Dcl *req_ne = tv_swift_proto_method(w, "Equatable", "!=");
    const Ty *mt_dbl = ty_metatype_as(w->cx, ty_metatype(w->cx, sw_dbl), TY_META_THICK);
    Conf conf_dbl_s = {.kind = CONF_CONCRETE, .type = sw_dbl};
    const Conf *conf_dbl = &conf_dbl_s;
    const IrSig *ne_sig = make_sig(w, &(SigText){
        .rep = IR_REP_WITNESS,
        .params = {slot(sw_dbl, IR_IN_TRIVIAL), slot(sw_dbl, IR_IN_TRIVIAL),
                   slot(mt_dbl, IR_IN_TRIVIAL)},
        .results = {slot(sw_bool, IR_OUT_TRIVIAL)},
    });
    IrB bc = begin(w, "ipo_wm_dbl_ne", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sw_dbl, IR_IN_TRIVIAL), slot(sw_dbl, IR_IN_TRIVIAL)},
        .results = {slot(sw_bool, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *mt = irb_metatype(&bc, mt_dbl);
    IrValue *wm = irb_inst(&bc, IR_WITNESS_METHOD_OP, NULL, 0,
                           &(IrAttrs){.ty = sw_dbl, .decl = req_ne,
                                      .confs = &conf_dbl, .conf_count = 1, .sig = ne_sig},
                           NULL, 0)->results[0];
    IrValue *res = irb_apply(&bc, wm, NULL,
                             (IrValue *[]){bc.block->params.items[0],
                                           bc.block->params.items[1], mt},
                             3, 0);
    irb_return(&bc, res);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch);
    /* Must emit fcmp_une (NOT fcmp_one!) for IEEE 754 NaN != NaN == true. */
    ok = ok && ch &&
         count_op(bc.f, IR_WITNESS_METHOD_OP) == 0 &&
         count_applies(bc.f) == 0 &&
         has_builtin_text(bc.f, "fcmp_une_FPIEEE64");
    world_free(w);
    return check_ipo(ok, "devirt_stdlib_fp_equatable_une", st, false);
}

static bool test_planted_bool_comparable_refused(TvIpoOptStats *st) {
    World *w = world_new();
    const Dcl *bool_f = NULL;
    const Ty *sw_bool = tv_swift_value_struct(w, "Bool", w->Int1, &bool_f);
    const Dcl *req_lt = tv_swift_proto_method(w, "Comparable", "<");
    const Ty *mt_b = ty_metatype_as(w->cx, ty_metatype(w->cx, sw_bool), TY_META_THICK);
    Conf conf_b_s = {.kind = CONF_CONCRETE, .type = sw_bool};
    const Conf *conf_b = &conf_b_s;
    const IrSig *cmp_sig = make_sig(w, &(SigText){
        .rep = IR_REP_WITNESS,
        .params = {slot(sw_bool, IR_IN_TRIVIAL), slot(sw_bool, IR_IN_TRIVIAL),
                   slot(mt_b, IR_IN_TRIVIAL)},
        .results = {slot(sw_bool, IR_OUT_TRIVIAL)},
    });
    IrB bc = begin(w, "ipo_wm_bool_lt", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(sw_bool, IR_IN_TRIVIAL), slot(sw_bool, IR_IN_TRIVIAL)},
        .results = {slot(sw_bool, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *mt = irb_metatype(&bc, mt_b);
    IrValue *wm = irb_inst(&bc, IR_WITNESS_METHOD_OP, NULL, 0,
                           &(IrAttrs){.ty = sw_bool, .decl = req_lt,
                                      .confs = &conf_b, .conf_count = 1, .sig = cmp_sig},
                           NULL, 0)->results[0];
    IrValue *res = irb_apply(&bc, wm, NULL,
                             (IrValue *[]){bc.block->params.items[0],
                                           bc.block->params.items[1], mt},
                             3, 0);
    irb_return(&bc, res);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch);
    ok = ok && !ch && count_op(bc.f, IR_WITNESS_METHOD_OP) == 1;
    world_free(w);
    return check_ipo(ok, "bool_comparable_not_lowered", st, true);
}

static bool test_planted_onone_noop(TvIpoOptStats *st) {
    World *w = world_new();
    IrFunc *callee = build_loop_callee(w, "ipo_onone_callee");
    IrFunc *caller = build_loop_caller(w, "ipo_onone_caller", callee, false);
    bool ch = false;
    bool ok = run_ipo(w, caller, ONE_LEVEL_NONE, &ch);
    ok = ok && !ch && count_applies(caller) == 1;
    world_free(w);
    return check_ipo(ok, "onone_is_strict_noop", st, true);
}

static bool test_rpo_generic_spec_out_of_order_blocks(TvIpoOptStats *st) {
    World *w = world_new();
    const Ty *tparam = ty_param(w->cx, 0, 0, false);
    uint32_t dcnt = 1;
    GenParam gp = {0};
    const GenSig *gs = ty_sig(w->cx, &dcnt, 1, &gp, NULL, 0);
    const IrSig *gen_sig = ir_sig(w->cx, &(IrSig){
        .generics = gs,
        .rep = IR_REP_THIN,
        .params = (IrSlotTy[]){slot(w->Int64, IR_IN_TRIVIAL), slot(tparam, IR_IN_TRIVIAL)},
        .param_count = 2,
        .results = (IrSlotTy[]){slot(w->Int64, IR_OUT_TRIVIAL)},
        .result_count = 1,
    });
    /* Build blocks in non-RPO physical order:
     *   0: entry -> 4: setup (alloc+store d_slot) -> 2: mid -> 1: join (load+dealloc d_slot)
     * Physical index of `join` (1) is LESS than `setup` (3), so any pass iterating
     * orig->blocks.items[] instead of ir_order() misses d_slot in vmap! */
    IrFunc *gf = ir_func(w->m, "ipo_rpo_gen_fn", IR_PRIVATE, gen_sig, NULL);
    gf->generics = gs;
    IrB bg = ir_builder(gf);
    IrBlock *entry = bg.block;
    IrBlock *join = irb_block(&bg);
    IrBlock *mid = irb_block(&bg);
    IrBlock *setup = irb_block(&bg);
    IrValue *x = entry->params.items[0];
    irb_br(&bg, setup, NULL, 0);

    irb_at(&bg, setup);
    IrValue *d_slot = irb_alloc_stack(&bg, w->Int64, NULL);
    irb_store(&bg, x, d_slot, IR_F_TRIVIAL);
    irb_br(&bg, mid, NULL, 0);

    irb_at(&bg, mid);
    irb_br(&bg, join, NULL, 0);

    irb_at(&bg, join);
    IrValue *loaded = irb_load(&bg, d_slot, IR_F_TRIVIAL);
    irb_dealloc_stack(&bg, d_slot);
    irb_return(&bg, loaded);

    gf->file = 0;
    gf->stage = IR_CANONICAL;
    ir_preds(gf);

    /* Caller applies ipo_rpo_gen_fn<Int64>(x, x). */
    const Substs *subs = ty_substs_with(w->cx, gs, &w->Int64, NULL);
    IrB bc = begin(w, "ipo_rpo_gen_caller", sig_i_i(w), NULL);
    IrValue *cx = bc.block->params.items[0];
    IrValue *res = irb_apply(&bc, irb_func_ref(&bc, gf), subs, (IrValue *[]){cx, cx}, 2, 0);
    irb_return(&bc, res);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    IrB bo = begin(w, "ipo_rpo_gen_oracle", sig_i_i(w), NULL);
    irb_return(&bo, bo.block->params.items[0]);
    bo.f->stage = IR_CANONICAL;
    ir_preds(bo.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch);
    if (!ok || !ch || !has_func_sym_prefix(w->m, "ipo_rpo_gen_fn__ipo_g_")) {
        fprintf(stderr, "  rpo generic spec debug: ok=%d ch=%d has_sym=%d refusal=%s\n",
                (int)ok, (int)ch, (int)has_func_sym_prefix(w->m, "ipo_rpo_gen_fn__ipo_g_"),
                w->cx->refusals.count ? w->cx->refusals.items[w->cx->refusals.count - 1].text : "-");
        ok = false;
    }
    if (ok) {
        TvResult r = tv_check_exec_with(w, bo.f, bc.f, 16, UINT64_C(0x55aa55), TV_F_OPT_DEFAULT);
        if (!r.ok) fprintf(stderr, "  rpo generic spec exec mismatch: %s\n", r.why);
        ok = r.ok;
    }
    world_free(w);
    return check_ipo(ok, "rpo_order_generic_spec_out_of_order_blocks", st, false);
}

static bool test_generic_partial_apply_closure_spec(TvIpoOptStats *st) {
    World *w = world_new();
    uint32_t dcnt = 1;
    GenParam gp = {0};
    const GenSig *gs = ty_sig(w->cx, &dcnt, 1, &gp, NULL, 0);
    const IrSig *gen_cl_sig = ir_sig(w->cx, &(IrSig){
        .generics = gs,
        .rep = IR_REP_THIN,
        .params = (IrSlotTy[]){slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .param_count = 2,
        .results = (IrSlotTy[]){slot(w->Int64, IR_OUT_TRIVIAL)},
        .result_count = 1,
    });
    const IrSig *pa_sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .noescape = true,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    IrFunc *gcl = ir_func(w->m, "ipo_gen_cl_add", IR_PRIVATE, gen_cl_sig, NULL);
    gcl->generics = gs;
    IrB bcl = ir_builder(gcl);
    IrValue *sum = irb_builtin(&bcl, "add_Int64", NULL, w->Int64,
                               (IrValue *[]){bcl.block->params.items[0], bcl.block->params.items[1]}, 2);
    irb_return(&bcl, sum);
    gcl->stage = IR_CANONICAL;
    ir_preds(gcl);

    IrB bh = begin(w, "ipo_gen_cl_hof", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(ty_lfunc(w->cx, pa_sig), IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *hr = irb_apply(&bh, bh.block->params.items[1], NULL, &bh.block->params.items[0], 1, 0);
    irb_return(&bh, hr);
    bh.f->stage = IR_CANONICAL;
    ir_preds(bh.f);

    const Substs *subs = ty_substs_with(w->cx, gs, &w->Int64, NULL);
    IrB bc = begin(w, "ipo_gen_cl_caller", sig_i_i(w), NULL);
    IrValue *k42 = irb_int(&bc, w->Int64, 42);
    IrValue *pa = irb_partial_apply(&bc, irb_func_ref(&bc, gcl), subs, NULL, &k42, 1, pa_sig, true);
    IrValue *res = irb_apply(&bc, irb_func_ref(&bc, bh.f), NULL,
                             (IrValue *[]){bc.block->params.items[0], pa}, 2, 0);
    irb_dealloc_stack(&bc, pa);
    irb_return(&bc, res);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    IrB bo = begin(w, "ipo_gen_cl_oracle", sig_i_i(w), NULL);
    IrValue *os = irb_builtin(&bo, "add_Int64", NULL, w->Int64,
                              (IrValue *[]){bo.block->params.items[0], irb_int(&bo, w->Int64, 42)}, 2);
    irb_return(&bo, os);
    bo.f->stage = IR_CANONICAL;
    ir_preds(bo.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch);
    ok = ok && ch && count_applies(bc.f) == 0 && has_func_sym_prefix(w->m, "ipo_gen_cl_add__ipo_g_");
    if (ok) {
        TvResult r = tv_check_exec_with(w, bo.f, bc.f, 16, UINT64_C(0x123456), TV_F_OPT_DEFAULT);
        if (!r.ok) fprintf(stderr, "  generic partial_apply spec exec mismatch: %s\n", r.why);
        ok = r.ok;
    }
    world_free(w);
    return check_ipo(ok, "generic_partial_apply_closure_spec", st, false);
}

static bool test_generic_spec_trivial_copy_addr(TvIpoOptStats *st) {
    World *w = world_new();
    uint32_t dcnt = 1;
    GenParam gp = {0};
    const GenSig *gs = ty_sig(w->cx, &dcnt, 1, &gp, NULL, 0);
    const Ty *t0 = ty_param(w->cx, 0, 0, false);
    const IrSig *gsig = ir_sig(w->cx, &(IrSig){
        .generics = gs,
        .rep = IR_REP_THIN,
        .params = (IrSlotTy[]){slot(t0, IR_INDIRECT_OUT), slot(t0, IR_INDIRECT_IN_GUARANTEED)},
        .param_count = 2,
    });
    IrFunc *gf = ir_func(w->m, "ipo_gen_copy_trivial", IR_PRIVATE, gsig, NULL);
    gf->generics = gs;
    gf->file = 0;
    IrB bg = ir_builder(gf);
    (void)irb_inst(&bg, IR_COPY_ADDR_OP,
                   (IrValue *[]){bg.block->params.items[1], bg.block->params.items[0]},
                   2, &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
    irb_return_all(&bg, NULL, 0);
    gf->stage = IR_CANONICAL;
    ir_preds(gf);

    const Substs *subs = ty_substs_with(w->cx, gs, &w->Int64, NULL);
    IrB bc = begin(w, "ipo_gen_copy_caller", sig_i_i(w), NULL);
    IrValue *src = irb_alloc_stack(&bc, w->Int64, NULL);
    IrValue *dst = irb_alloc_stack(&bc, w->Int64, NULL);
    irb_store(&bc, bc.block->params.items[0], src, IR_F_TRIVIAL);
    (void)irb_apply(&bc, irb_func_ref(&bc, gf), subs, (IrValue *[]){dst, src}, 2, 0);
    IrValue *rv = irb_load(&bc, dst, IR_F_TRIVIAL);
    irb_dealloc_stack(&bc, dst);
    irb_dealloc_stack(&bc, src);
    irb_return(&bc, rv);
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch) && ch;
    IrFunc *spec = NULL;
    for (uint32_t i = 0; i < w->m->funcs.count; i++) {
        if (w->m->funcs.items[i]->symbol &&
            strstr(w->m->funcs.items[i]->symbol, "ipo_gen_copy_trivial__ipo_g_")) {
            spec = w->m->funcs.items[i];
            break;
        }
    }
    uint32_t copy_addrs = 0;
    if (spec) {
        for (uint32_t bi = 0; bi < spec->blocks.count; bi++) {
            for (const IrInst *in = spec->blocks.items[bi]->first; in; in = in->next) {
                if (in->op == IR_COPY_ADDR_OP) copy_addrs++;
            }
        }
    }
    ok = ok && spec != NULL && copy_addrs == 0;
    world_free(w);
    return check_ipo(ok, "generic_spec_trivial_copy_addr", st, false);
}

static bool test_const_arg_bool_branch_spec(TvIpoOptStats *st) {
    World *w = world_new();
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Dcl *b_fld = NULL;
    const Ty *bool_ty = tv_swift_value_struct(w, "Bool", i1, &b_fld);
    const IrSig *callee_sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(bool_ty, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    IrB bk = begin(w, "ipo_ca_flag_fn", callee_sig, NULL);
    IrValue *kx = bk.block->params.items[0];
    IrValue *kf = bk.block->params.items[1];
    IrValue *raw_f = irb_inst(&bk, IR_STRUCT_EXTRACT_OP, &kf, 1,
                              &(IrAttrs){.decl = b_fld},
                              NULL, 0)->results[0];
    IrBlock *bb_t = irb_block(&bk);
    IrBlock *bb_f = irb_block(&bk);
    irb_cond_br(&bk, raw_f, bb_t, bb_f);
    irb_at(&bk, bb_t);
    irb_return(&bk, irb_builtin(&bk, "add_Int64", NULL, w->Int64,
                                (IrValue *[]){kx, irb_int(&bk, w->Int64, 7)}, 2));
    irb_at(&bk, bb_f);
    irb_return(&bk, irb_builtin(&bk, "sub_Int64", NULL, w->Int64,
                                (IrValue *[]){kx, irb_int(&bk, w->Int64, 3)}, 2));
    bk.f->file = 0;
    bk.f->stage = IR_CANONICAL;
    ir_preds(bk.f);

    const IrSig *caller_sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    IrB bc = begin(w, "ipo_ca_flag_caller", caller_sig, NULL);
    IrValue *cx = bc.block->params.items[0];
    IrValue *t_lit = irb_int(&bc, i1, 1);
    IrValue *f_lit = irb_int(&bc, i1, 0);
    IrValue *bt = irb_inst(&bc, IR_STRUCT_OP, &t_lit, 1, &(IrAttrs){.ty = bool_ty}, NULL, 0)->results[0];
    IrValue *bf = irb_inst(&bc, IR_STRUCT_OP, &f_lit, 1, &(IrAttrs){.ty = bool_ty}, NULL, 0)->results[0];
    IrValue *r1 = irb_apply(&bc, irb_func_ref(&bc, bk.f), NULL, (IrValue *[]){cx, bt}, 2, 0);
    IrValue *r2 = irb_apply(&bc, irb_func_ref(&bc, bk.f), NULL, (IrValue *[]){cx, bf}, 2, 0);
    irb_return(&bc, irb_builtin(&bc, "add_Int64", NULL, w->Int64, (IrValue *[]){r1, r2}, 2));
    bc.f->stage = IR_CANONICAL;
    ir_preds(bc.f);

    IrB bo = begin(w, "ipo_ca_flag_oracle", caller_sig, NULL);
    IrValue *ox = bo.block->params.items[0];
    IrValue *or1 = irb_builtin(&bo, "add_Int64", NULL, w->Int64,
                               (IrValue *[]){ox, irb_int(&bo, w->Int64, 7)}, 2);
    IrValue *or2 = irb_builtin(&bo, "sub_Int64", NULL, w->Int64,
                               (IrValue *[]){ox, irb_int(&bo, w->Int64, 3)}, 2);
    irb_return(&bo, irb_builtin(&bo, "add_Int64", NULL, w->Int64, (IrValue *[]){or1, or2}, 2));
    bo.f->stage = IR_CANONICAL;
    ir_preds(bo.f);

    bool ch = false;
    bool ok = run_ipo(w, bc.f, ONE_LEVEL_SPEED, &ch) && ch &&
              has_func_sym_prefix(w->m, "ipo_ca_flag_fn__ipo_ca_");
    if (ok) {
        TvResult r = tv_check_exec_with(w, bo.f, bc.f, 16, UINT64_C(0xabc123), TV_F_OPT_DEFAULT);
        if (!r.ok) fprintf(stderr, "  const-arg bool spec exec mismatch: %s\n", r.why);
        ok = r.ok;
    }
    world_free(w);
    return check_ipo(ok, "const_arg_bool_branch_spec", st, false);
}

/* The proof world supplies declarations without loading a provider. */
static const DclConf *test_conformance;
static const Dcl *test_requirement;
static DclWitness test_implementation;

bool dcl_witness(OneCx *cx, const DclConf *conf, const Dcl *requirement, DclWitness *out) {
    (void)cx;
    if (!test_conformance || conf != test_conformance || requirement != test_requirement) return false;
    *out = test_implementation;
    return true;
}

static bool test_witness_applications(TvIpoOptStats *st) {
    World *w = world_new();
    OneCx *cx = w->cx;
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const uint32_t counts[] = {1, 1};
    const GenParam params[2] = {0};
    const GenSig *outer = ty_sig(cx, counts, 1, params, NULL, 0);
    const GenSig *both = ty_sig(cx, counts, 2, params, NULL, 0);
    const Ty *t = ty_param(cx, 0, 0, false), *u = ty_param(cx, 1, 0, false);
    const Ty *box = ty_nominal(cx, w->optional, &t, 1);
    DclConf stated = {.type = w->optional, .proto = w->proto, .sig = outer};
    const Conf *self = &(Conf){.type = w->OptObj, .proto = w->proto, .kind = CONF_CONCRETE,
        .stated = &stated, .subs = ty_substs_with(cx, outer, &w->Obj, NULL)};
    test_conformance = &stated;
    test_requirement = w->a_let;
    test_implementation = (DclWitness){.decl = w->a_var, .sig = both,
                                        .subs = ty_substs_identity(cx, both)};
    const IrSlotTy output = slot(u, IR_OUT_TRIVIAL);
    IrSig method = {.rep = IR_REP_METHOD, .generics = both, .result_count = 1, .results = &output,
        .param_count = 2, .params = (IrSlotTy[]){slot(u, IR_IN_TRIVIAL),
                                                slot(box, IR_INDIRECT_IN_GUARANTEED)}};
    IrB impl = begin(w, "witness_impl", ir_sig(cx, &method), w->a_var);
    irb_return(&impl, param(&impl, 0));
    impl.f->file = 0;
    impl.f->stage = IR_CANONICAL;
    ir_preds(impl.f);
    IrB b = begin(w, "witness_uses", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(w->OptObj, IR_INDIRECT_IN_GUARANTEED)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    method.rep = IR_REP_WITNESS;
    method.witness_proto = w->proto;
    method.params = (IrSlotTy[]){slot(u, IR_IN_TRIVIAL), slot(t, IR_INDIRECT_IN_GUARANTEED)};
    IrInst *wm = irb_inst(&b, IR_WITNESS_METHOD_OP, NULL, 0,
        &(IrAttrs){.ty = w->OptObj, .decl = test_requirement, .confs = &self,
                   .conf_count = 1, .sig = ir_sig(cx, &method)}, NULL, 0);
    const Ty *types[] = {w->Int64, w->Int1, w->Int64};
    IrValue *values[3];
    for (uint32_t i = 0; i < 3; i++) {
        const Substs *args = ty_substs_with(cx, both, (const Ty *[]){w->OptObj, types[i]}, NULL);
        values[i] = irb_apply(&b, wm->results[0], args,
            (IrValue *[]){irb_int(&b, types[i], 1), param(&b, 0)}, 2, 0);
    }
    irb_return(&b, values[0]);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, b.f);
    stated.iso.kind = DCL_ISO_GLOBAL_ACTOR;
    ok = ok && ir_opt_discover(w->m, b.f) && wm->results[0]->uses == 3;
    stated.iso.kind = DCL_ISO_NONE;
    wm->at.conf_count = 0;
    (void)ir_opt_ipo_discover(w->m, b.f, cx->arena);
    ok = ok && wm->results[0]->uses == 3;
    wm->at.conf_count = 1;
    ok = ok && ir_opt_discover(w->m, b.f) && ir_verify_func(w->m, b.f) &&
         !count_op(b.f, IR_WITNESS_METHOD_OP);
    IrFunc *seen[3] = {0};
    uint32_t n = 0;
    for (const IrInst *i = b.f->blocks.items[0]->first; i; i = i->next) {
        if (i->op != IR_APPLY_OP || n == 3) continue;
        const IrInst *ref = i->operands[0]->def;
        seen[n] = ref ? ref->at.func : NULL;
        ok = ok && seen[n] && seen[n]->spec_origin == impl.f && !i->at.subs &&
             seen[n]->sig->params[0].ty == types[n] && seen[n]->sig->params[1].ty == w->OptObj;
        n++;
    }
    ok = ok && n == 3 && seen[0] != seen[1] && seen[0] == seen[2];
    test_conformance = NULL;
    test_requirement = NULL;
    test_implementation = (DclWitness){0};
    world_free(w);
    return check_ipo(ok, "witness_uses_have_independent_substitutions", st, false);
}

static bool test_indirect_input(TvIpoOptStats *st, bool reference, bool reverse) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *elem = reference ? w->Obj : w->Int64;
    const Ty *array = tv_swift_array_type(w, elem, NULL, NULL, NULL);
    const Dcl *req = tv_swift_proto_method(w, "Collection", "consume");
    DclConf stated = {.type = ty_decl(array), .proto = req->parent};
    const Conf *self = &(Conf){.type = array, .proto = req->parent,
                               .kind = CONF_CONCRETE, .stated = &stated};
    test_conformance = &stated;
    test_requirement = req;
    test_implementation = (DclWitness){.decl = tv_swift_method(w, "receive")};
    SigText sig = {.rep = IR_REP_METHOD,
                   .params = {slot(elem, reverse ? IR_INDIRECT_IN : IR_INDIRECT_IN_GUARANTEED),
                              slot(array, IR_INDIRECT_INOUT)}};
    IrB impl = begin(w, "receiver", make_sig(w, &sig), test_implementation.decl);
    irb_return(&impl, NULL);
    impl.f->stage = IR_CANONICAL;
    ir_preds(impl.f);
    sig.params[0] = slot(elem, reverse ? IR_INDIRECT_IN_GUARANTEED : IR_INDIRECT_IN);
    sig.rep = IR_REP_THIN;
    IrB b = begin(w, "forward_input", make_sig(w, &sig), NULL);
    sig.rep = IR_REP_WITNESS;
    IrInst *wm = irb_inst(&b, IR_WITNESS_METHOD_OP, NULL, 0,
        &(IrAttrs){.ty = array, .decl = req, .confs = &self, .conf_count = 1,
                   .sig = make_sig(w, &sig)}, NULL, 0);
    (void)irb_apply(&b, wm->results[0], NULL, (IrValue *[]){param(&b, 0), param(&b, 1)}, 2, 0);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool reject = reference || reverse;
    bool ok = ir_verify_func(w->m, impl.f) && ir_verify_func(w->m, b.f) &&
              ir_opt_discover(w->m, b.f) && ir_verify_func(w->m, b.f) &&
              count_op(b.f, IR_WITNESS_METHOD_OP) == (uint32_t)reject && count_applies(b.f) == 1;
    if (ok && !reject) {
        const IrInst *ref = b.f->blocks.items[0]->first;
        ok = ref->op == IR_FUNCTION_REF_OP && ref->at.func == impl.f && ref->next &&
             ref->next->op == IR_APPLY_OP && ref->next->operands[1] == param(&b, 0);
    }
    if (!ok) print_refusals(w, 0);
    test_conformance = NULL;
    test_requirement = NULL;
    test_implementation = (DclWitness){0};
    world_free(w);
    return check_ipo(ok, reference ? "keep_consumed_reference" :
                      reverse ? "keep_borrowed_input" : "borrow_trivial_input", st, reject);
}

/* Discovery builds the concrete fallback, but only direct iteration can
 * defer its call until native element lowering gets the first look. */
static bool test_iterator_rediscovery(TvIpoOptStats *st, bool nested) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    uint32_t count = 1;
    GenParam gp = {0};
    const GenSig *gs = ty_sig(w->cx, &count, 1, &gp, NULL, 0);
    const Ty *arr = tv_swift_array_type(w, w->Int64, NULL, NULL, NULL);
    const Ty *it = tv_swift_indexing_iter_type(w, arr);
    const Ty *generic = tv_swift_indexing_iter_type(w, ty_param(w->cx, 0, 0, false));
    const IrSig *sig = ir_sig(w->cx, &(IrSig){
        .generics = gs, .rep = IR_REP_METHOD,
        .params = (IrSlotTy[]){slot(generic, IR_INDIRECT_INOUT)}, .param_count = 1,
        .results = (IrSlotTy[]){slot(w->Int64, IR_INDIRECT_OUT)}, .result_count = 1,
    });
    Dcl method = *tv_swift_method(w, "next");
    method.image = 1;
    IrFunc *next = ir_func(w->m, "iterator_next", IR_PRIVATE, sig, &method);
    next->generics = gs;
    next->inlinable_ext = 1;
    IrB g = ir_builder(next);
    irb_store(&g, irb_int(&g, w->Int64, 7), param(&g, 0), IR_F_TRIVIAL);
    irb_return(&g, NULL);
    next->stage = IR_CANONICAL;
    ir_preds(next);

    const Dcl *field = NULL;
    const Ty *base = nested ? tv_swift_value_struct(w, "Wrapper", it, &field) : it;
    const Substs *subs = ty_substs_with(w->cx, gs, &arr, NULL);
    IrB b = begin(w, "advance", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(base, IR_INDIRECT_INOUT)},
        .results = {slot(w->Int64, IR_INDIRECT_OUT)}}), NULL);
    IrValue *access = irb_begin_access(&b, param(&b, 1), IR_ACCESS_MODIFY, true);
    IrValue *addr = nested ? irb_field(&b, access, field) : access;
    (void)irb_apply(&b, irb_func_ref(&b, next), subs, (IrValue *[]){param(&b, 0), addr}, 2, 0);
    irb_end_access(&b, access);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    w->m->opt_high_level = false;
    bool ok = ir_verify_func(w->m, next) && ir_verify_func(w->m, b.f) &&
              ir_opt_discover(w->m, b.f) && ir_verify_func(w->m, b.f);
    IrFunc *spec = ir_spec_lookup(w->m, &(IrSpecKey){
        .kind = IR_SPEC_GENERIC, .origin = next, .subs = subs});
    ok = ok && spec && count_applies(b.f) == 1;
    for (const IrInst *i = b.f->blocks.items[0]->first; i; i = i->next)
        if (i->op == IR_APPLY_OP)
            ok = ok && i->operands[0]->def->at.func == (nested ? spec : next) &&
                 i->at.subs == (nested ? NULL : subs);
    if (!nested && ok) {
        bool changed = false;
        ok = run_ipo(w, b.f, ONE_LEVEL_SPEED, &changed) && changed;
    }
    if (!ok) print_refusals(w, 0);
    world_free(w);
    return check_ipo(ok, nested ? "nested_iterator_call" : "direct_iterator_call", st, nested);
}

/* The first visit needs an intact factory witness for the storage pass.
 * On a later visit the fallback must no longer block the concrete clone. */
static bool test_iterator_factory(TvIpoOptStats *st) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *array = tv_swift_array_type(w, w->Int64, NULL, NULL, NULL);
    const Ty *iter = tv_swift_indexing_iter_type(w, array);
    const Dcl *req = tv_swift_proto_method(w, "Sequence", "makeIterator");
    DclConf stated = {.type = ty_decl(array), .proto = req->parent};
    const Conf *self = &(Conf){.type = array, .proto = req->parent,
                               .kind = CONF_CONCRETE, .stated = &stated};
    test_conformance = &stated;
    test_requirement = req;
    test_implementation = (DclWitness){.decl = tv_swift_method(w, "iteratorFactory")};
    SigText sig = {.rep = IR_REP_METHOD, .params = {slot(array, IR_INDIRECT_IN)},
                   .results = {slot(iter, IR_INDIRECT_OUT)}};
    IrB impl = begin(w, "iterator_factory", make_sig(w, &sig), test_implementation.decl);
    IrValue *a = irb_load(&impl, param(&impl, 1), IR_F_TAKE);
    irb_store(&impl, irb_struct(&impl, iter, &a, 1), param(&impl, 0), IR_F_INIT);
    irb_return(&impl, NULL);
    impl.f->stage = IR_CANONICAL;
    ir_preds(impl.f);
    sig.rep = IR_REP_THIN;
    IrB b = begin(w, "iterator_fallback", make_sig(w, &sig), NULL);
    sig.rep = IR_REP_WITNESS;
    IrInst *wm = irb_inst(&b, IR_WITNESS_METHOD_OP, NULL, 0,
        &(IrAttrs){.ty = array, .decl = req, .confs = &self, .conf_count = 1,
                   .sig = make_sig(w, &sig)}, NULL, 0);
    (void)irb_apply(&b, wm->results[0], NULL, (IrValue *[]){param(&b, 0), param(&b, 1)}, 2, 0);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    IrFunc *origin = declare(w, "sequence_template", b.f->sig, NULL);
    origin->inlinable_ext = 1;
    b.f->spec_origin = origin;
    w->m->opt_high_level = true;
    bool ok = ir_verify_func(w->m, impl.f) && ir_verify_func(w->m, b.f) &&
              ir_opt_discover(w->m, b.f) && count_op(b.f, IR_WITNESS_METHOD_OP) == 1;
    w->m->opt_high_level = false;
    b.f->spec_origin = NULL;
    ok = ok && ir_opt_discover(w->m, b.f) && count_op(b.f, IR_WITNESS_METHOD_OP) == 1;
    b.f->spec_origin = origin;
    ok = ok && ir_opt_discover(w->m, b.f) && ir_verify_func(w->m, b.f) &&
         !count_op(b.f, IR_WITNESS_METHOD_OP) && count_applies(b.f) == 1 &&
         b.f->blocks.items[0]->first->at.func == impl.f;
    if (!ok) print_refusals(w, 0);
    test_conformance = NULL;
    test_requirement = NULL;
    test_implementation = (DclWitness){0};
    world_free(w);
    return check_ipo(ok, "late_iterator_factory", st, false);
}

typedef enum ModifyCase { PLAIN_FIELD, OBSERVED_FIELD, CUSTOM_MODIFY, ABORT_MODIFY } ModifyCase;

static bool test_stored_modify(TvIpoOptStats *st, ModifyCase kind) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Dcl *field = NULL;
    const Ty *record = tv_swift_value_struct(w, "Record", w->Int64, &field);
    tv_set_storage(field, (DclStorage){.direct_here = true, .stored = true, .settable = true,
                                      .observed = kind == OBSERVED_FIELD});
    const Dcl *proto = tv_swift_proto_method(w, "Mutable", "method")->parent;
    Dcl property = {.kind = DCL_VAR, .parent = proto};
    Dcl req = {.kind = DCL_ACCESSOR, .parent = &property, .acc = DCL_MODIFY};
    Dcl modify = {.kind = DCL_ACCESSOR, .parent = field, .acc = DCL_MODIFY,
                  .flags = kind == CUSTOM_MODIFY ? 0 : DCL_F_IMPLICIT};
    DclConf stated = {.type = ty_decl(record), .proto = proto};
    const Conf *self = &(Conf){.type = record, .proto = proto,
                               .kind = CONF_CONCRETE, .stated = &stated};
    test_conformance = &stated;
    test_requirement = &req;
    test_implementation = (DclWitness){.decl = &modify};
    SigText sig = {.rep = IR_REP_THIN, .params = {slot(record, IR_INDIRECT_INOUT)}};
    IrB b = begin(w, "update_field", make_sig(w, &sig), NULL);
    IrFunc *origin = declare(w, "update_template", b.f->sig, NULL);
    origin->inlinable_ext = 1;
    b.f->spec_origin = origin;
    sig.rep = IR_REP_WITNESS;
    sig.coro = IR_CORO_YIELD_ONCE;
    sig.yields[0] = slot(w->Int64, IR_INDIRECT_INOUT);
    IrValue *access = irb_begin_access(&b, param(&b, 0), IR_ACCESS_MODIFY, true);
    IrInst *wm = irb_inst(&b, IR_WITNESS_METHOD_OP, NULL, 0,
        &(IrAttrs){.ty = record, .decl = &req, .confs = &self, .conf_count = 1,
                   .sig = make_sig(w, &sig)}, NULL, 0);
    IrValue *args[] = {wm->results[0], access};
    IrInst *yield = irb_inst(&b, IR_BEGIN_APPLY_OP, args, 2, NULL, NULL, 0);
    irb_store(&b, irb_int(&b, w->Int64, 37), yield->results[0], IR_F_TRIVIAL);
    IrInst *store = b.block->last;
    IrOp end = kind == ABORT_MODIFY ? IR_ABORT_APPLY_OP : IR_END_APPLY_OP;
    irb_inst(&b, end, &yield->results[1], 1, NULL, NULL, 0);
    irb_end_access(&b, access);
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool keep = kind != PLAIN_FIELD;
    bool ok = ir_verify_func(w->m, b.f) && ir_opt_discover(w->m, b.f) && ir_verify_func(w->m, b.f) &&
              count_op(b.f, IR_BEGIN_APPLY_OP) == keep && count_op(b.f, end) == keep &&
              count_op(b.f, IR_BEGIN_ACCESS_OP) == 1 && count_op(b.f, IR_END_ACCESS_OP) == 1;
    if (ok && !keep) {
        const IrInst *addr = store->operands[1]->def;
        ok = addr && addr->op == IR_STRUCT_ELEMENT_ADDR_OP && addr->at.decl == field &&
             addr->operands[0] == access;
    }
    if (!ok) print_refusals(w, 0);
    test_conformance = NULL;
    test_requirement = NULL;
    test_implementation = (DclWitness){0};
    world_free(w);
    const char *names[] = {"project_stored_field", "keep_observed_field", "keep_custom_modify",
                           "keep_abort_modify"};
    return check_ipo(ok, names[kind], st, keep);
}

static bool test_owned_read(TvIpoOptStats *st, bool twice) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *array = tv_swift_array_type(w, w->Obj, NULL, NULL, NULL);
    const Dcl *proto = tv_swift_proto_method(w, "Collection", "method")->parent;
    Dcl sub = {.kind = DCL_SUBSCRIPT, .parent = proto};
    Dcl req = {.kind = DCL_ACCESSOR, .parent = &sub, .acc = DCL_READ};
    Dcl get = {.kind = DCL_ACCESSOR, .parent = &sub, .acc = DCL_GET};
    DclConf stated = {.type = ty_decl(array), .proto = proto};
    const Conf *self = &(Conf){.type = array, .proto = proto,
                               .kind = CONF_CONCRETE, .stated = &stated};
    test_conformance = &stated;
    test_requirement = &req;
    test_implementation = (DclWitness){.decl = &get};
    SigText sig = {.rep = IR_REP_METHOD, .params = {slot(w->Obj, IR_INDIRECT_IN_GUARANTEED),
                    slot(array, IR_INDIRECT_IN_GUARANTEED)}, .results = {slot(w->Obj, IR_INDIRECT_OUT)}};
    IrB impl = begin(w, "element_getter", make_sig(w, &sig), &get);
    irb_copy_addr(&impl, param(&impl, 1), param(&impl, 0), IR_F_INIT);
    irb_return(&impl, NULL);
    impl.f->stage = IR_CANONICAL;
    ir_preds(impl.f);
    sig.rep = IR_REP_THIN;
    IrB b = begin(w, "borrowed_element", make_sig(w, &sig), NULL);
    IrFunc *origin = declare(w, "element_template", b.f->sig, NULL);
    origin->inlinable_ext = 1;
    b.f->spec_origin = origin;
    sig.rep = IR_REP_WITNESS;
    sig.coro = IR_CORO_YIELD_ONCE;
    sig.results[0] = (IrSlotTy){0};
    sig.yields[0] = slot(w->Obj, IR_INDIRECT_IN_GUARANTEED);
    IrValue *extra = twice ? irb_alloc_stack(&b, w->Obj, NULL) : NULL;
    IrInst *wm = irb_inst(&b, IR_WITNESS_METHOD_OP, NULL, 0,
        &(IrAttrs){.ty = array, .decl = &req, .confs = &self, .conf_count = 1,
                   .sig = make_sig(w, &sig)}, NULL, 0);
    IrValue *args[] = {wm->results[0], param(&b, 1), param(&b, 2)};
    IrInst *read = irb_inst(&b, IR_BEGIN_APPLY_OP, args, 3, NULL, NULL, 0);
    irb_copy_addr(&b, read->results[0], param(&b, 0), IR_F_INIT);
    IrInst *copy = b.block->last;
    if (extra) irb_copy_addr(&b, read->results[0], extra, IR_F_INIT);
    irb_inst(&b, IR_END_APPLY_OP, &read->results[1], 1, NULL, NULL, 0);
    if (extra) {
        irb_destroy_addr(&b, extra);
        irb_dealloc_stack(&b, extra);
    }
    irb_return(&b, NULL);
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    bool ok = ir_verify_func(w->m, impl.f) && ir_verify_func(w->m, b.f) &&
              ir_opt_discover(w->m, b.f) && ir_verify_func(w->m, b.f) &&
              count_op(b.f, IR_BEGIN_APPLY_OP) == twice && count_op(b.f, IR_END_APPLY_OP) == twice &&
              count_applies(b.f) == !twice && !!(copy->at.flags & IR_F_TAKE) == !twice;
    if (!ok) print_refusals(w, 0);
    test_conformance = NULL;
    test_requirement = NULL;
    test_implementation = (DclWitness){0};
    world_free(w);
    return check_ipo(ok, twice ? "preserve_repeated_read" : "transfer_single_read", st, twice);
}

static bool test_cache_identity(TvIpoOptStats *st) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const IrSig *sig = sig_i_i(w);
    IrB b = begin(w, "cache_origin", sig, NULL);
    IrValue *negative = irb_int(&b, w->Int64, -500);
    IrValue *folded = irb_inst(&b, IR_INTEGER_LITERAL_OP, NULL, 0,
        &(IrAttrs){.ty = w->Int64, .text = sv_from_cstr("18446744073709551116")}, NULL, 0)->results[0];
    irb_return(&b, param(&b, 0));
    const GenReq req = {.kind = GEN_CONFORMS, .subject = ty_param(w->cx, 0, 0, false), .proto = w->proto};
    const GenSig *gs = ty_sig(w->cx, (uint32_t[]){1}, 1, &(GenParam){0}, &req, 1);
    const Conf *first = &(Conf){.kind = CONF_CONCRETE, .type = w->Obj, .proto = w->proto};
    const Conf *second = &(Conf){.kind = CONF_CONCRETE, .type = w->Obj, .proto = w->proto};
    IrSpecKey k = {.origin = b.f, .kind = IR_SPEC_GENERIC,
                   .subs = ty_substs_with(w->cx, gs, &w->Obj, &first)};
    IrFunc *a = ir_spec_create(w->m, &k, sig, 1);
    k.subs = ty_substs_with(w->cx, gs, &w->Obj, &first);
    bool ok = a && ir_spec_lookup(w->m, &k) == a;
    k.subs = ty_substs_with(w->cx, gs, &w->Obj, &second);
    ok = ok && !ir_spec_lookup(w->m, &k);
    k = (IrSpecKey){.origin = b.f, .kind = IR_SPEC_CLOSURE, .closure = b.f, .capture_count = 1,
                    .captures = {{.ty = w->Int64, .conv = IR_IN_TRIVIAL, .literal = true,
                                  .op = IR_INTEGER_LITERAL_OP, .number = 7}}};
    IrFunc *c = ir_spec_create(w->m, &k, sig, 2);
    ok = ok && c && ir_spec_lookup(w->m, &k) == c;
    k.captures[0].number += UINT64_C(1) << 32;
    ok = ok && !ir_spec_lookup(w->m, &k);
    k.captures[0].number = 7;
    k.captures[0].conv = IR_IN_OWNED;
    ok = ok && !ir_spec_lookup(w->m, &k);
    k.captures[0].conv = IR_IN_TRIVIAL;
    k.nothrow = true;
    ok = ok && !ir_spec_lookup(w->m, &k);
    k.nothrow = false;
    k.kind = IR_SPEC_CONSTANT;
    ok = ok && ir_opt_integer_literal(negative, &k.captures[0].number, NULL);
    IrFunc *constant = ir_spec_create(w->m, &k, sig, 2);
    ok = ok && constant && ir_opt_integer_literal(folded, &k.captures[0].number, NULL) &&
         k.captures[0].number == UINT64_MAX - 499 && ir_spec_lookup(w->m, &k) == constant;
    k.captures[0].number = INT64_MAX;
    ok = ok && !ir_spec_lookup(w->m, &k);
    world_free(w);
    return check_ipo(ok, "cache_conformances_conventions_and_captures", st, false);
}

static bool test_component_order(TvIpoOptStats *st) {
    World *w = world_new();
    const IrSig *sig = sig_i_i(w);
    IrB a = begin(w, "component_a", sig, NULL), b = begin(w, "component_b", sig, NULL);
    IrB leaf = begin(w, "component_leaf", sig, NULL);
    irb_return(&leaf, param(&leaf, 0));
    IrValue *x = irb_apply(&a, irb_func_ref(&a, leaf.f), NULL, (IrValue *[]){param(&a, 0)}, 1, 0);
    irb_return(&a, irb_apply(&a, irb_func_ref(&a, b.f), NULL, &x, 1, 0));
    irb_return(&b, irb_apply(&b, irb_func_ref(&b, a.f), NULL, (IrValue *[]){param(&b, 0)}, 1, 0));
    IrFunc **order = ir_opt_order(w->cx->arena, (IrFunc *[]){b.f, a.f, leaf.f}, 3);
    bool ok = order && order[0] == leaf.f && !leaf.f->opt_cycle &&
              a.f->opt_cycle && b.f->opt_cycle == a.f->opt_cycle;
    world_free(w);
    return check_ipo(ok, "recursive_component_after_leaf", st, false);
}

/* A failed attempt to splice a nonreturning function must not leave a
 * second copy of the observable prefix in the caller. */
static bool test_trapping_prefix(TvIpoOptStats *st) {
    World *w = world_new();
    const IrSig *sig = sig_i_i(w);
    IrFunc *ext = declare(w, "observe_before_trap", sig, NULL);
    IrB trap = begin(w, "trap_after_call", sig, NULL);
    (void)irb_apply(&trap, irb_func_ref(&trap, ext), NULL, (IrValue *[]){param(&trap, 0)}, 1, 0);
    irb_unreachable(&trap);
    trap.f->stage = IR_CANONICAL;
    IrB caller = begin(w, "run_trap", sig, NULL);
    IrValue *arg = param(&caller, 0);
    (void)irb_apply(&caller, irb_func_ref(&caller, trap.f), NULL, &arg, 1, 0);
    irb_unreachable(&caller);
    bool ok = ir_verify_func(w->m, trap.f) && run_ipo(w, caller.f, ONE_LEVEL_SPEED, NULL) &&
              count_applies(caller.f) == 1 && count_op(caller.f, IR_UNREACHABLE_OP) == 1;
    world_free(w);
    return check_ipo(ok, "trapping_prefix_occurs_once", st, true);
}

static bool test_checked_literal(TvIpoOptStats *st, bool sign, int64_t input,
                                 const char *bits, bool overflow) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i8 = ty_builtin(w->cx, "Int8");
    TyElem elems[] = {{.type = i8}, {.type = w->Int1}};
    const Ty *pair = ty_tuple(w->cx, elems, 2);
    IrB b = begin(w, "checked_constant", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .results = {slot(pair, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *v = irb_int(&b, ty_builtin(w->cx, "IntLiteral"), input);
    const char *op = sign ? "s_to_s_checked_trunc_IntLiteral_Int8"
                          : "s_to_u_checked_trunc_IntLiteral_Int8";
    irb_return(&b, irb_builtin(&b, op, NULL, pair, &v, 1));
    b.f->stage = IR_CANONICAL;
    bool ok = ir_verify_func(w->m, b.f) && ir_opt_func(w->m, b.f) && ir_verify_func(w->m, b.f);
    const IrInst *t = ok ? b.f->blocks.items[0]->last->operands[0]->def : NULL;
    ok = t && t->op == IR_TUPLE_OP && t->operands[0]->def && t->operands[1]->def &&
         sv_eq_cstr(t->operands[0]->def->at.text, bits) &&
         sv_eq_cstr(t->operands[1]->def->at.text, overflow ? "1" : "0");
    if (!ok) fprintf(stderr, "checked constant %lld %s failed at %s\n", (long long)input,
                     op, w->cx->refusals.count ? w->cx->refusals.items[0].text : "fold");
    world_free(w);
    return check_ipo(ok, "checked_literal_conversion", st, overflow);
}

bool tv_run_ipo_opt_suite(TvIpoOptStats *stats) {
    bool ok = true;
    ok &= test_trapping_prefix(stats);
    ok &= test_checked_literal(stats, true, -128, "128", false);
    ok &= test_checked_literal(stats, true, 127, "127", false);
    ok &= test_checked_literal(stats, true, 128, "0", true);
    ok &= test_checked_literal(stats, true, -129, "0", true);
    ok &= test_checked_literal(stats, false, 0, "0", false);
    ok &= test_checked_literal(stats, false, 255, "255", false);
    ok &= test_checked_literal(stats, false, 256, "0", true);
    ok &= test_checked_literal(stats, false, -1, "0", true);
    ok &= test_witness_applications(stats);
    ok &= test_iterator_factory(stats);
    ok &= test_iterator_rediscovery(stats, false);
    ok &= test_iterator_rediscovery(stats, true);
    ok &= test_indirect_input(stats, false, false);
    ok &= test_indirect_input(stats, false, true);
    ok &= test_indirect_input(stats, true, false);
    ok &= test_owned_read(stats, false);
    ok &= test_owned_read(stats, true);
    ok &= test_stored_modify(stats, PLAIN_FIELD);
    ok &= test_stored_modify(stats, OBSERVED_FIELD);
    ok &= test_stored_modify(stats, CUSTOM_MODIFY);
    ok &= test_stored_modify(stats, ABORT_MODIFY);
    ok &= test_cache_identity(stats);
    ok &= test_component_order(stats);
    ok &= test_loop_callee_inline(stats);
    ok &= test_owned_refcount_inline(stats);
    ok &= test_closure_devirt_and_const_capture(stats);
    ok &= test_conditional_callback(stats, false);
    ok &= test_conditional_callback(stats, true);
    ok &= test_fso_dead_arg_and_ing_scalar(stats);
    ok &= test_readonly_static_global(stats);
    ok &= test_loop_callee_kept_osize(stats);
    ok &= test_rpo_generic_spec_out_of_order_blocks(stats);
    ok &= test_generic_partial_apply_closure_spec(stats);
    ok &= test_generic_spec_trivial_copy_addr(stats);
    ok &= test_const_arg_bool_branch_spec(stats);
    ok &= test_try_apply_throwing_callee_inline(stats);
    ok &= test_devirt_stdlib_comparable_and_numeric(stats);
    ok &= test_devirt_stdlib_fp_equatable_une(stats);
    ok &= test_planted_unbalanced_stack_refused(stats);
    ok &= test_planted_self_recursive_refused(stats);
    ok &= test_planted_throw_without_nothrow_refused(stats);
    ok &= test_planted_bool_comparable_refused(stats);
    ok &= test_planted_onone_noop(stats);
    return ok;
}
