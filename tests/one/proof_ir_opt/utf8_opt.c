/*
 * utf8_opt.c: hand-crafted valid, fallback, and planted-bug tests for
 * one/ir_opt_utf8.c.
 */
#include "ir_opt_utf8.h"
#include "ir_opt_cfg.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

static uint32_t count_op(const IrFunc *f, IrOp op) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (i->op == op) n++;
    return n;
}

static uint32_t count_builtin(const IrFunc *f, const char *name) {
    uint32_t n = 0;
    size_t len = strlen(name);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && i->at.text.len == len &&
                memcmp(i->at.text.ptr, name, len) == 0)
                n++;
        }
    }
    return n;
}

static bool run_utf8_opt(World *w, IrFunc *f, Arena *a) {
    f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [pre-verify fail in %s: %s]\n",
                f->symbol, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    if (!ir_opt_utf8_pass(w->m, f, a)) {
        fprintf(stderr, "  [opt no-op in %s]\n", f->symbol);
        return false;
    }
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [post-verify fail in %s: %s]\n",
                f->symbol, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    return true;
}

static bool run_utf8_expect_noop(World *w, IrFunc *f, Arena *a) {
    f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [pre-verify fail in %s: %s]\n",
                f->symbol, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    return !ir_opt_utf8_pass(w->m, f, a);
}

static bool check_case(bool ok, const char *name, TvArrayOptStats *stats, bool is_planted) {
    if (is_planted) {
        stats->planted_total++;
        if (ok) {
            stats->planted_rejected++;
            return true;
        }
        fprintf(stderr, "FAIL utf8_opt planted '%s'\n", name);
        return false;
    }
    stats->hand_total++;
    if (ok) {
        stats->hand_passed++;
        return true;
    }
    fprintf(stderr, "FAIL utf8_opt valid '%s'\n", name);
    return false;
}

/* Helper: builds a canonical single-block throwing-sig function returning (x == 44). */
static IrFunc *make_eq44_throwing_callee(World *w, const char *name) {
    const Ty *i8_ty = ty_builtin(w->cx, "Int8");
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .error = slot(w->Error, IR_OUT_OWNED),
        .params = {slot(i8_ty, IR_IN_TRIVIAL)},
        .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
    });
    IrB b = begin(w, name, sig, NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *stk = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0, &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
    irb_store(&b, x, stk, IR_F_TRIVIAL);
    IrValue *lv = irb_load(&b, stk, IR_F_TRIVIAL);
    IrValue *c44 = irb_int(&b, i8_ty, 44);
    IrValue *eq = irb_builtin(&b, "cmp_eq_Int8", NULL, w->Int1, (IrValue *[]){lv, c44}, 2);
    irb_inst(&b, IR_DEALLOC_STACK_OP, &stk, 1, NULL, NULL, 0);
    irb_return(&b, eq);
    b.f->stage = IR_CANONICAL;
    return b.f;
}

/* Helper: builds a loop `init_val <= i < limit` with hoisted array bounds check. */
static IrB make_bce_loop_fn(World *w, const char *name, int64_t init_val, int64_t step_val,
                            bool guard_nonnull, bool escape_inner, IrValue **out_hdr_i) {
    const Ty *raw_ptr_ty = ty_builtin(w->cx, "RawPointer");
    const Ty *i8_ty = ty_builtin(w->cx, "Int8");
    IrFunc *slow_fn = declare(w, "$s_slow_get", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(i8_ty, IR_OUT_TRIVIAL)},
    }), NULL);
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(raw_ptr_ty, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    IrB b = begin(w, name, sig, NULL);
    IrValue *base_rp = b.block->params.items[0];
    IrValue *hb_cnt = b.block->params.items[1];
    IrValue *limit = b.block->params.items[2];

    IrBlock *ph = irb_block(&b);
    IrBlock *hdr = irb_block(&b);
    IrBlock *chk = irb_block(&b);
    IrBlock *fast = irb_block(&b);
    IrBlock *slow = irb_block(&b);
    IrBlock *cont = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);

    irb_br(&b, ph, NULL, 0);
    irb_at(&b, ph);
    irb_br(&b, hdr, (IrValue *[]){irb_int(&b, w->Int64, init_val), irb_int(&b, w->Int64, 0)}, 2);

    irb_at(&b, hdr);
    IrValue *i_p = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    IrValue *acc_p = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    if (out_hdr_i) *out_hdr_i = i_p;
    IrValue *lt = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i_p, limit}, 2);
    if (escape_inner) {
        irb_cond_br(&b, lt, chk, exit_bb);
    } else {
        IrValue *cb_ops[2] = {lt, acc_p};
        IrSucc succs[2] = {
            {.block = chk,     .first = 1, .count = 0},
            {.block = exit_bb, .first = 1, .count = 1},
        };
        (void)irb_inst(&b, IR_COND_BR_OP, cb_ops, 2, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    }

    irb_at(&b, chk);
    IrValue *oob = irb_builtin(&b, "cmp_uge_Int64", NULL, w->Int1, (IrValue *[]){i_p, hb_cnt}, 2);
    irb_cond_br(&b, oob, slow, fast);

    irb_at(&b, fast);
    IrValue *ebase = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, base_rp, i8_ty);
    IrValue *ead = irb_index_addr(&b, ebase, i_p);
    IrValue *lv = irb_load(&b, ead, IR_F_TRIVIAL);
    irb_br(&b, cont, &lv, 1);

    irb_at(&b, slow);
    if (guard_nonnull) {
        IrValue *pi = irb_builtin(&b, "ptrtoint_Int64", NULL, w->Int64, &base_rp, 1);
        IrValue *nz = irb_builtin(&b, "cmp_ne_Int64", NULL, w->Int1, (IrValue *[]){pi, irb_int(&b, w->Int64, 0)}, 2);
        irb_cond_fail(&b, nz, "Index out of range");
    }
    IrValue *sv = irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, slow_fn), i_p}, 2, NULL, NULL, 0)->results[0];
    irb_br(&b, cont, &sv, 1);

    irb_at(&b, cont);
    IrValue *bv = irb_param(&b, cont, i8_ty, false, IR_NONE);
    IrValue *bw = irb_builtin(&b, "zext_Int8_Int64", NULL, w->Int64, &bv, 1);
    IrValue *nacc = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){acc_p, bw}, 2);
    IrValue *ni = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i_p, irb_int(&b, w->Int64, step_val)}, 2);
    irb_br(&b, hdr, (IrValue *[]){ni, nacc}, 2);

    irb_at(&b, exit_bb);
    if (escape_inner) {
        irb_return(&b, i_p);
    } else {
        IrValue *out_acc = irb_param(&b, exit_bb, w->Int64, false, IR_NONE);
        irb_return(&b, out_acc);
    }
    return b;
}

bool tv_run_utf8_opt_suite(TvArrayOptStats *stats) {
    bool ok = true;

    /* 1. Valid: inline single-block throwing-sig callee when call has IR_F_NOTHROW. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i8_ty = ty_builtin(w->cx, "Int8");
        IrFunc *cf = make_eq44_throwing_callee(w, "eq44_nothrow");
        IrB b = begin(w, "caller_nothrow", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(i8_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *x = b.block->params.items[0];
        IrValue *rv = irb_inst(&b, IR_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cf), x}, 2,
                               &(IrAttrs){.flags = IR_F_NOTHROW}, NULL, 0)->results[0];
        irb_return(&b, rv);
        bool pass = run_utf8_opt(w, b.f, &a) &&
                    count_op(b.f, IR_APPLY_OP) == 0 &&
                    count_builtin(b.f, "cmp_eq_Int8") == 1;
        ok &= check_case(pass, "inline_nothrow_single_block", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 2. Fallback: DO NOT inline throwing-sig callee invoked via try_apply (without IR_F_NOTHROW). */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i8_ty = ty_builtin(w->cx, "Int8");
        IrFunc *cf = make_eq44_throwing_callee(w, "eq44_maythrow");
        IrB b = begin(w, "caller_maythrow", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(i8_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *x = b.block->params.items[0];
        IrBlock *bnorm = irb_block(&b), *berr = irb_block(&b);
        IrSucc succs[2] = {{.block = bnorm, .first = 2, .count = 0}, {.block = berr, .first = 2, .count = 0}};
        (void)irb_inst(&b, IR_TRY_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cf), x}, 2,
                       &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
        irb_at(&b, bnorm);
        IrValue *rv = irb_param(&b, bnorm, w->Int1, false, IR_NONE);
        irb_return(&b, rv);
        irb_at(&b, berr);
        IrValue *ev = irb_param(&b, berr, w->Error, false, IR_OWNED);
        irb_inst(&b, IR_DESTROY_VALUE_OP, &ev, 1, NULL, NULL, 0);
        irb_return(&b, irb_int(&b, w->Int1, 0));
        bool pass = run_utf8_expect_noop(w, b.f, &a) &&
                    count_op(b.f, IR_TRY_APPLY_OP) == 1;
        ok &= check_case(pass, "skip_inline_without_nothrow", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 3. Valid: dead on-stack partial_apply + wrapper chain removed cleanly. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i8_ty = ty_builtin(w->cx, "Int8");
        IrFunc *cf = declare(w, "dead_pa_fn", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(i8_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
        }), NULL);
        const IrSig *cl_sig = make_sig(w, &(SigText){
            .rep = IR_REP_THICK,
            .noescape = true,
            .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
        });
        IrB b = begin(w, "dead_closure_caller", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(i8_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *x = b.block->params.items[0];
        IrValue *pa = irb_inst(&b, IR_PARTIAL_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cf), x}, 2,
                               &(IrAttrs){.flags = IR_F_ON_STACK, .sig = cl_sig}, NULL, 0)->results[0];
        IrValue *cv = irb_inst(&b, IR_COPY_VALUE_OP, &pa, 1, NULL, NULL, 0)->results[0];
        (void)cv;
        irb_inst(&b, IR_DEALLOC_STACK_OP, &pa, 1, NULL, NULL, 0);
        irb_return(&b, irb_int(&b, w->Int1, 1));
        bool pass = run_utf8_opt(w, b.f, &a) &&
                    count_op(b.f, IR_PARTIAL_APPLY_OP) == 0 &&
                    count_op(b.f, IR_COPY_VALUE_OP) == 0;
        ok &= check_case(pass, "cleanup_dead_stack_closure", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 4. Fallback: live on-stack partial_apply MUST NOT be removed. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i8_ty = ty_builtin(w->cx, "Int8");
        IrFunc *cf = declare(w, "live_pa_fn", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(i8_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
        }), NULL);
        const IrSig *cl_sig = make_sig(w, &(SigText){
            .rep = IR_REP_THICK,
            .noescape = true,
            .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
        });
        IrB b = begin(w, "live_closure_caller", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(i8_ty, IR_IN_TRIVIAL)},
            .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *x = b.block->params.items[0];
        IrValue *pa = irb_inst(&b, IR_PARTIAL_APPLY_OP, (IrValue *[]){irb_func_ref(&b, cf), x}, 2,
                               &(IrAttrs){.flags = IR_F_ON_STACK, .sig = cl_sig}, NULL, 0)->results[0];
        IrValue *rv = irb_inst(&b, IR_APPLY_OP, &pa, 1, NULL, NULL, 0)->results[0];
        irb_inst(&b, IR_DEALLOC_STACK_OP, &pa, 1, NULL, NULL, 0);
        irb_return(&b, rv);
        bool pass = run_utf8_expect_noop(w, b.f, &a) &&
                    count_op(b.f, IR_PARTIAL_APPLY_OP) == 1;
        ok &= check_case(pass, "keep_live_stack_closure", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 5. Valid: inverted cond_br `xor_Int1(x, 1)` swaps edges directly. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrB b = begin(w, "invert_cond_br", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Int1, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *x = b.block->params.items[0];
        IrBlock *bt = irb_block(&b), *bf = irb_block(&b);
        IrValue *inv = irb_builtin(&b, "xor_Int1", NULL, w->Int1, (IrValue *[]){x, irb_int(&b, w->Int1, 1)}, 2);
        irb_cond_br(&b, inv, bt, bf);
        irb_at(&b, bt); irb_return(&b, irb_int(&b, w->Int64, 10));
        irb_at(&b, bf); irb_return(&b, irb_int(&b, w->Int64, 20));
        IrInst *term = b.f->blocks.items[0]->last;
        bool pass = run_utf8_opt(w, b.f, &a) &&
                    term->operands[0] == x &&
                    term->at.succs[0].block == bf &&
                    term->at.succs[1].block == bt;
        ok &= check_case(pass, "simplify_inverted_cond_br", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 6. Valid: thread bool join straight into cond_br predecessors. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 32 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrB b = begin(w, "thread_bool_join", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *lhs = b.block->params.items[0];
        IrValue *rhs = b.block->params.items[1];
        IrBlock *bshort = irb_block(&b), *brhs = irb_block(&b), *bjoin = irb_block(&b);
        IrBlock *bt = irb_block(&b), *bf = irb_block(&b);
        irb_cond_br(&b, lhs, bshort, brhs);
        irb_at(&b, bshort); irb_br(&b, bjoin, &lhs, 1);
        irb_at(&b, brhs); irb_br(&b, bjoin, &rhs, 1);
        irb_at(&b, bjoin);
        IrValue *jp = irb_param(&b, bjoin, w->Int1, false, IR_NONE);
        irb_cond_br(&b, jp, bt, bf);
        irb_at(&b, bt); irb_return(&b, irb_int(&b, w->Int64, 1));
        irb_at(&b, bf); irb_return(&b, irb_int(&b, w->Int64, 2));
        bool pass = run_utf8_opt(w, b.f, &a) &&
                    bshort->last->op == IR_BR_OP && bshort->last->at.succs[0].block == bt &&
                    brhs->last->op == IR_COND_BR_OP && brhs->last->operands[0] == rhs;
        ok &= check_case(pass, "thread_bool_join_cond_br", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* Only the tested bit is known on a conditional edge. */
    for (unsigned edge = 0; edge < 2; ++edge) {
        for (unsigned other = 0; other < 2; ++other) {
            World *w = world_new();
            IrB b = begin(w, "short_circuit", make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)},
                .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
            }), NULL);
            IrBlock *entry = b.block, *join = irb_block(&b);
            IrBlock *yes = irb_block(&b), *no = irb_block(&b);
            IrValue *bit = entry->params.items[0], *arg = entry->params.items[other];
            IrSucc dests[2] = {
                {.block = edge ? yes : join, .first = 1, .count = !edge},
                {.block = edge ? join : no, .first = edge ? 1 : 2, .count = edge},
            };
            irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){bit, arg}, 2,
                     &(IrAttrs){.succs = dests, .succ_count = 2}, NULL, 0);
            irb_at(&b, join);
            irb_cond_br(&b, irb_param(&b, join, w->Int1, false, IR_NONE), yes, no);
            irb_at(&b, yes); irb_return(&b, irb_int(&b, w->Int64, 1));
            irb_at(&b, no); irb_return(&b, irb_int(&b, w->Int64, 0));
            b.f->stage = IR_CANONICAL;
            bool pass = ir_verify_func(w->m, b.f) &&
                        ir_opt_thread_bool_joins(w->m, b.f) == !other &&
                        entry->last->operand_count == 1 + other &&
                        entry->last->at.succs[edge].block == (other ? join : edge ? no : yes);
            if (!other && pass) {
                Arena a; arena_init(&a, 4096);
                pass = ir_opt_cfg_remove_unreachable(b.f, &a);
                arena_free(&a);
            }
            ok &= check_case(pass && ir_verify_func(w->m, b.f), "short_circuit", stats, false);
            world_free(w);
        }
    }

    /* 7. Valid: hoisted BCE clones fast loop without per-iteration cmp_uge_Int64. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrB b = make_bce_loop_fn(w, "bce_valid", 0, 1, true, false, NULL);
        uint32_t blks_before = b.f->blocks.count;
        bool pass = run_utf8_opt(w, b.f, &a) &&
                    b.f->blocks.count > blks_before &&
                    count_builtin(b.f, "cmp_sle_Int64") == 1 &&
                    count_op(b.f, IR_COND_FAIL_OP) == 1;
        ok &= check_case(pass, "bce_clone_loop_valid", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 8. Planted-bug: negative initial index MUST NOT eliminate bounds check. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrB b = make_bce_loop_fn(w, "bce_neg_init", -1, 1, true, false, NULL);
        uint32_t blks_before = b.f->blocks.count;
        bool pass = run_utf8_expect_noop(w, b.f, &a) &&
                    b.f->blocks.count == blks_before;
        ok &= check_case(pass, "bce_reject_negative_init", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 9. Planted-bug: unguarded slow_bb (missing ptrtoint != 0 trap) MUST NOT clone. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrB b = make_bce_loop_fn(w, "bce_no_guard", 0, 1, false, false, NULL);
        uint32_t blks_before = b.f->blocks.count;
        bool pass = run_utf8_expect_noop(w, b.f, &a) &&
                    b.f->blocks.count == blks_before;
        ok &= check_case(pass, "bce_reject_unguarded_slow", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 10. Planted-bug: step != 1 MUST NOT clone. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrB b = make_bce_loop_fn(w, "bce_step2", 0, 2, true, false, NULL);
        uint32_t blks_before = b.f->blocks.count;
        bool pass = run_utf8_expect_noop(w, b.f, &a) &&
                    b.f->blocks.count == blks_before;
        ok &= check_case(pass, "bce_reject_step_two", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 11. Planted-bug: LCSSA violation (loop value used outside loop) MUST NOT clone. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrB b = make_bce_loop_fn(w, "bce_lcssa", 0, 1, true, true, NULL);
        uint32_t blks_before = b.f->blocks.count;
        bool pass = run_utf8_expect_noop(w, b.f, &a) &&
                    b.f->blocks.count == blks_before;
        ok &= check_case(pass, "bce_reject_lcssa_escape", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 12. Valid: simplify_inverted_cond_br keeps successor operand slices contiguous. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        const Ty *i1 = ty_builtin(w->cx, "Int1");
        const Ty *i64 = ty_builtin(w->cx, "Int64");
        IrB b = begin(w, "inv_cbr_args", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(i1, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL)},
            .results = {slot(i64, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *cond = b.block->params.items[0];
        IrValue *val = b.block->params.items[1];
        IrBlock *bb_yes = irb_block(&b);
        IrBlock *bb_no = irb_block(&b);
        IrValue *no_p = irb_param(&b, bb_no, i64, false, IR_NONE);
        IrValue *one = irb_int(&b, i1, 1);
        IrValue *inv = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cond, one}, 2,
                                &(IrAttrs){.text = sv_from_cstr("xor_Int1")}, &i1, 1)->results[0];
        IrSucc sc[2] = {{.block = bb_yes, .first = 1, .count = 0},
                        {.block = bb_no,  .first = 1, .count = 1}};
        (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){inv, val}, 2,
                       &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);
        irb_at(&b, bb_yes);
        irb_return(&b, irb_int(&b, i64, 0));
        irb_at(&b, bb_no);
        irb_return(&b, no_p);
        IrInst *term = b.f->blocks.items[0]->last;
        bool pass = run_utf8_opt(w, b.f, &a) &&
                    term->at.succs[0].block == bb_no &&
                    term->at.succs[0].first == 1 && term->at.succs[0].count == 1 &&
                    term->operands[1] == val &&
                    term->at.succs[1].block == bb_yes &&
                    term->at.succs[1].first == 2 && term->at.succs[1].count == 0;
        ok &= check_case(pass, "invert_cond_br_edge_args", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 13. Valid: late hoist shares invariant struct Array field check across disjoint-mutating callee. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_buf = NULL, *f_sto = NULL, *f_raw = NULL;
        const Ty *arr_ty = tv_swift_array_type(w, w->Int64, &f_buf, &f_sto, &f_raw);
        const Dcl *f_arr = NULL, *f_pos = NULL;
        const Ty *box_ty = tv_trivial_pair_struct(w, "ReaderBox", arr_ty, &f_arr, &f_pos);
        const Ty *i1 = ty_builtin(w->cx, "Int1");
        const Ty *i64 = ty_builtin(w->cx, "Int64");
        const IrSig *msig = make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(box_ty, IR_INDIRECT_INOUT)},
        });
        IrB hb = begin(w, "helper_disjoint", msig, NULL);
        IrValue *h_self = hb.block->params.items[0];
        IrValue *h_acc = irb_inst(&hb, IR_BEGIN_ACCESS_OP, &h_self, 1,
                                  &(IrAttrs){.number = IR_ACCESS_MODIFY}, NULL, 0)->results[0];
        IrValue *h_pos_a = irb_inst(&hb, IR_STRUCT_ELEMENT_ADDR_OP, &h_acc, 1,
                                    &(IrAttrs){.decl = f_pos}, NULL, 0)->results[0];
        IrValue *h_pv = irb_load(&hb, h_pos_a, IR_F_TRIVIAL);
        irb_store(&hb, h_pv, h_pos_a, IR_F_TRIVIAL);
        irb_inst(&hb, IR_END_ACCESS_OP, &h_acc, 1, NULL, NULL, 0);
        irb_return(&hb, NULL);
        hb.f->stage = IR_CANONICAL;

        IrB b = begin(w, "hoist_transitive_field", msig, NULL);
        IrValue *self = b.block->params.items[0];
        IrBlock *bb_mid = irb_block(&b);
        IrBlock *bb_s0 = irb_block(&b);
        IrBlock *bb_f0 = irb_block(&b);
        IrBlock *bb_s1 = irb_block(&b);
        IrBlock *bb_f1 = irb_block(&b);
        IrBlock *bb_end = irb_block(&b);
        IrValue *tag_m = irb_int(&b, i64, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *zero = irb_int(&b, i64, 0);
        /* Site 0 under begin_access [modify]. */
        IrValue *a0 = irb_inst(&b, IR_BEGIN_ACCESS_OP, &self, 1,
                               &(IrAttrs){.number = IR_ACCESS_MODIFY}, NULL, 0)->results[0];
        IrValue *ar0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &a0, 1, &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *bf0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ar0, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf0, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st0, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *rp0 = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw0, 1, NULL, NULL, 0)->results[0];
        IrValue *bp0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp0, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *bt0 = irb_load(&b, bp0, IR_F_TRIVIAL);
        IrValue *m0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, tag_m}, 2,
                               &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *t0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){m0, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1, 1)->results[0];
        IrValue *n0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1, 1)->results[0];
        IrValue *nn0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){t0, n0}, 2,
                                &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1, 1)->results[0];
        irb_inst(&b, IR_END_ACCESS_OP, &a0, 1, NULL, NULL, 0);
        irb_cond_br(&b, nn0, bb_s0, bb_f0);
        irb_at(&b, bb_s0); irb_br(&b, bb_mid, NULL, 0);
        irb_at(&b, bb_f0); irb_br(&b, bb_mid, NULL, 0);
        irb_at(&b, bb_mid);
        irb_apply(&b, irb_func_ref(&b, hb.f), NULL, &self, 1, 0);
        /* Site 1 under another begin_access [modify]. */
        IrValue *a1 = irb_inst(&b, IR_BEGIN_ACCESS_OP, &self, 1,
                               &(IrAttrs){.number = IR_ACCESS_MODIFY}, NULL, 0)->results[0];
        IrValue *ar1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &a1, 1, &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *bf1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ar1, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf1, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st1, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *rp1 = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw1, 1, NULL, NULL, 0)->results[0];
        IrValue *bp1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp1, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *bt1 = irb_load(&b, bp1, IR_F_TRIVIAL);
        IrValue *m1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, tag_m}, 2,
                               &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *t1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){m1, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1, 1)->results[0];
        IrValue *n1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1, 1)->results[0];
        IrValue *nn1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){t1, n1}, 2,
                                &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1, 1)->results[0];
        irb_inst(&b, IR_END_ACCESS_OP, &a1, 1, NULL, NULL, 0);
        irb_cond_br(&b, nn1, bb_s1, bb_f1);
        irb_at(&b, bb_s1); irb_br(&b, bb_end, NULL, 0);
        irb_at(&b, bb_f1); irb_br(&b, bb_end, NULL, 0);
        irb_at(&b, bb_end); irb_return(&b, NULL);
        b.f->stage = IR_CANONICAL;
        bool pass = ir_verify_func(w->m, hb.f) && ir_verify_func(w->m, b.f) &&
                    ir_opt_utf8_late_pass(w->m, b.f, &a) && ir_verify_func(w->m, b.f) &&
                    count_builtin(b.f, "or_Int1") == 1;
        ok &= check_case(pass, "hoist_transitive_disjoint_field", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 14. Planted-bug: late hoist MUST NOT hoist across callee mutating the target Array field. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_buf = NULL, *f_sto = NULL, *f_raw = NULL;
        const Ty *arr_ty = tv_swift_array_type(w, w->Int64, &f_buf, &f_sto, &f_raw);
        const Dcl *f_arr = NULL, *f_pos = NULL;
        const Ty *box_ty = tv_trivial_pair_struct(w, "ReaderBoxMut", arr_ty, &f_arr, &f_pos);
        const Ty *i1 = ty_builtin(w->cx, "Int1");
        const Ty *i64 = ty_builtin(w->cx, "Int64");
        const IrSig *msig = make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(box_ty, IR_INDIRECT_INOUT)},
        });
        IrB hb = begin(w, "helper_mut_arr", msig, NULL);
        IrValue *h_self = hb.block->params.items[0];
        IrValue *h_ar = irb_inst(&hb, IR_STRUCT_ELEMENT_ADDR_OP, &h_self, 1,
                                 &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *h_lv = irb_load(&hb, h_ar, IR_F_TRIVIAL);
        irb_store(&hb, h_lv, h_ar, IR_F_TRIVIAL);
        irb_return(&hb, NULL);
        hb.f->stage = IR_CANONICAL;

        IrB b = begin(w, "no_hoist_mut_callee", msig, NULL);
        IrValue *self = b.block->params.items[0];
        IrBlock *bb_mid = irb_block(&b);
        IrBlock *bb_s0 = irb_block(&b);
        IrBlock *bb_f0 = irb_block(&b);
        IrBlock *bb_s1 = irb_block(&b);
        IrBlock *bb_f1 = irb_block(&b);
        IrBlock *bb_end = irb_block(&b);
        IrValue *tag_m = irb_int(&b, i64, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *zero = irb_int(&b, i64, 0);
        IrValue *ar0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1, &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *bf0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ar0, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf0, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st0, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *rp0 = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw0, 1, NULL, NULL, 0)->results[0];
        IrValue *bp0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp0, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *bt0 = irb_load(&b, bp0, IR_F_TRIVIAL);
        IrValue *m0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, tag_m}, 2,
                               &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *t0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){m0, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1, 1)->results[0];
        IrValue *n0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1, 1)->results[0];
        IrValue *nn0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){t0, n0}, 2,
                                &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1, 1)->results[0];
        irb_cond_br(&b, nn0, bb_s0, bb_f0);
        irb_at(&b, bb_s0); irb_br(&b, bb_mid, NULL, 0);
        irb_at(&b, bb_f0); irb_br(&b, bb_mid, NULL, 0);
        irb_at(&b, bb_mid);
        irb_apply(&b, irb_func_ref(&b, hb.f), NULL, &self, 1, 0);
        IrValue *ar1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1, &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *bf1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ar1, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf1, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st1, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *rp1 = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw1, 1, NULL, NULL, 0)->results[0];
        IrValue *bp1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp1, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *bt1 = irb_load(&b, bp1, IR_F_TRIVIAL);
        IrValue *m1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, tag_m}, 2,
                               &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *t1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){m1, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1, 1)->results[0];
        IrValue *n1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, zero}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1, 1)->results[0];
        IrValue *nn1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){t1, n1}, 2,
                                &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1, 1)->results[0];
        irb_cond_br(&b, nn1, bb_s1, bb_f1);
        irb_at(&b, bb_s1); irb_br(&b, bb_end, NULL, 0);
        irb_at(&b, bb_f1); irb_br(&b, bb_end, NULL, 0);
        irb_at(&b, bb_end); irb_return(&b, NULL);
        b.f->stage = IR_CANONICAL;
        bool pass = ir_verify_func(w->m, hb.f) && ir_verify_func(w->m, b.f) &&
                    !ir_opt_utf8_late_pass(w->m, b.f, &a) &&
                    count_builtin(b.f, "or_Int1") == 2;
        ok &= check_case(pass, "reject_hoist_mutating_callee", stats, true);
        arena_free(&a);
        world_free(w);
    }

    /* 15. Hoisted invariant struct-field array cursor bounds check is eliminated
     * inside a `while self.idx < arr.count` loop with a preheader `(!nonnat && idx < 0)` guard. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_buf = NULL, *f_sto = NULL, *f_raw = NULL;
        const Ty *arr_ty = tv_swift_array_type(w, w->Int64, &f_buf, &f_sto, &f_raw);
        const Dcl *f_arr = NULL, *f_unused = NULL;
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        const Ty *box_ty = tv_trivial_pair_struct(w, "CursorBox", arr_ty, &f_arr, &f_unused);
        const Ty *i1 = ty_builtin(w->cx, "Int1");
        const Ty *i64 = ty_builtin(w->cx, "Int64");
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        const IrSig *msig = make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(box_ty, IR_INDIRECT_INOUT), slot(int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(i64, IR_OUT_TRIVIAL)},
        });
        IrB b = begin(w, "elim_struct_cursor_oob", msig, NULL);
        IrValue *self = b.block->params.items[0];
        IrValue *pos_a = b.block->params.items[1];
        (void)f_unused;
        IrValue *zero = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *tag_m = irb_int(&b, i64, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *ptr_m = irb_int(&b, i64, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        IrValue *off16 = irb_int(&b, i64, 16);
        IrValue *off32 = irb_int(&b, i64, 32);
        IrValue *acc_sl = irb_alloc_stack(&b, i64, NULL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body_chk = irb_block(&b);
        IrBlock *body_fast = irb_block(&b);
        IrBlock *body_slow = irb_block(&b);
        IrBlock *inc = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *ar0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1, &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *bf0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ar0, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf0, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st0, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *rp0 = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw0, 1, NULL, NULL, 0)->results[0];
        IrValue *bp0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp0, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *bt0 = irb_load(&b, bp0, IR_F_TRIVIAL);
        IrValue *m0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, tag_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *t0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){m0, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1, 1)->results[0];
        IrValue *n0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1, 1)->results[0];
        IrValue *nn0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){t0, n0}, 2, &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1, 1)->results[0];
        IrBlock *cnt_fast = irb_block(&b);
        IrBlock *cnt_slow = irb_block(&b);
        IrBlock *cnt_join = irb_block(&b);
        IrValue *cnt_p = irb_param(&b, cnt_join, int_ty, false, IR_NONE);
        irb_cond_br(&b, nn0, cnt_slow, cnt_fast);
        irb_at(&b, cnt_fast);
        IrValue *pi0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, ptr_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *bp_f0 = irb_inst(&b, IR_BUILTIN_OP, &pi0, 1, &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")}, &rp, 1)->results[0];
        IrValue *crp0 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp_f0, off16}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp0, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *cv0 = irb_load(&b, cad0, IR_F_TRIVIAL);
        irb_br(&b, cnt_join, (IrValue *const[]){irb_struct(&b, int_ty, &cv0, 1)}, 1);
        irb_at(&b, cnt_slow);
        irb_br(&b, cnt_join, (IrValue *const[]){irb_struct(&b, int_ty, &zero, 1)}, 1);
        irb_at(&b, cnt_join);
        IrValue *pos_v0 = irb_field(&b, irb_load(&b, pos_a, IR_F_TRIVIAL), f_int_val);
        IrValue *lt_c = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){pos_v0, irb_field(&b, cnt_p, f_int_val)}, 2,
                                 &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1, 1)->results[0];
        irb_cond_br(&b, lt_c, body_chk, exit);

        irb_at(&b, body_chk);
        IrValue *ar1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1, &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *bf1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ar1, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf1, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st1, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *rp1 = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw1, 1, NULL, NULL, 0)->results[0];
        IrValue *bp1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp1, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *bt1 = irb_load(&b, bp1, IR_F_TRIVIAL);
        IrValue *m1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, tag_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *t1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){m1, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1, 1)->results[0];
        IrValue *n1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1, 1)->results[0];
        IrValue *nn1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){t1, n1}, 2, &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1, 1)->results[0];
        irb_cond_br(&b, nn1, body_slow, body_fast);
        irb_at(&b, body_fast);
        IrValue *pi1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, ptr_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *bp_f1 = irb_inst(&b, IR_BUILTIN_OP, &pi1, 1, &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")}, &rp, 1)->results[0];
        IrValue *crp1 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp_f1, off16}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp1, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *cv1 = irb_load(&b, cad1, IR_F_TRIVIAL);
        IrValue *pos_v1 = irb_field(&b, irb_load(&b, pos_a, IR_F_TRIVIAL), f_int_val);
        IrValue *oob = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){pos_v1, cv1}, 2,
                                &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")}, &i1, 1)->results[0];
        irb_inst(&b, IR_COND_FAIL_OP, &oob, 1, &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
        IrValue *drp1 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp_f1, off32}, 2, NULL, NULL, 0)->results[0];
        IrValue *dad1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &drp1, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *ead1 = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *const[]){dad1, pos_v1}, 2, NULL, NULL, 0)->results[0];
        IrValue *ev1 = irb_load(&b, ead1, IR_F_TRIVIAL);
        IrValue *ac = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ac, ev1}, 2, &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64, 1)->results[0],
                  acc_sl, IR_F_TRIVIAL);
        irb_br(&b, inc, NULL, 0);
        irb_at(&b, body_slow);
        irb_br(&b, inc, NULL, 0);
        irb_at(&b, inc);
        IrValue *pos_v2 = irb_field(&b, irb_load(&b, pos_a, IR_F_TRIVIAL), f_int_val);
        IrValue *pn = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){pos_v2, one}, 2, &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64, 1)->results[0];
        irb_store(&b, irb_struct(&b, int_ty, &pn, 1), pos_a, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);
        irb_at(&b, exit);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_return(&b, res);
        b.f->stage = IR_CANONICAL;
        bool pass = ir_verify_func(w->m, b.f) &&
                    ir_opt_utf8_late_pass(w->m, b.f, &a) &&
                    ir_verify_func(w->m, b.f) &&
                    count_builtin(b.f, "cmp_uge_Int64") == 0;
        ok &= check_case(pass, "elim_struct_cursor_oob", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 16. Nested guarded cursor advance: storing `next_pos = add_Int64(pos, 1)` to `pos`
     * and branching on `cmp_slt_Int64(next_pos, count)` eliminates the inner `cmp_uge_Int64`. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_buf = NULL, *f_sto = NULL, *f_raw = NULL;
        const Ty *arr_ty = tv_swift_array_type(w, w->Int64, &f_buf, &f_sto, &f_raw);
        const Dcl *f_arr = NULL, *f_unused = NULL;
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        const Ty *box_ty = tv_trivial_pair_struct(w, "CursorBox2", arr_ty, &f_arr, &f_unused);
        const Ty *i1 = ty_builtin(w->cx, "Int1");
        const Ty *i64 = ty_builtin(w->cx, "Int64");
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        const IrSig *msig = make_sig(w, &(SigText){
            .rep = IR_REP_METHOD,
            .params = {slot(box_ty, IR_INDIRECT_INOUT), slot(int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(i64, IR_OUT_TRIVIAL)},
        });
        IrB b = begin(w, "elim_struct_cursor_nested_guard", msig, NULL);
        IrValue *self = b.block->params.items[0];
        IrValue *pos_a = b.block->params.items[1];
        (void)f_unused;
        IrValue *zero = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *tag_m = irb_int(&b, i64, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *ptr_m = irb_int(&b, i64, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        IrValue *off16 = irb_int(&b, i64, 16);
        IrValue *off32 = irb_int(&b, i64, 32);
        IrValue *acc_sl = irb_alloc_stack(&b, i64, NULL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *cnt_fast = irb_block(&b);
        IrBlock *cnt_slow = irb_block(&b);
        IrBlock *cnt_join = irb_block(&b);
        IrBlock *body_chk = irb_block(&b);
        IrBlock *body_fast = irb_block(&b);
        IrBlock *body_slow = irb_block(&b);
        IrBlock *step1 = irb_block(&b);
        IrBlock *inner_chk = irb_block(&b);
        IrBlock *inner_fast = irb_block(&b);
        IrBlock *inner_slow = irb_block(&b);
        IrBlock *step2 = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *ar0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1, &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *bf0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ar0, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf0, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw0 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st0, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *rp0 = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw0, 1, NULL, NULL, 0)->results[0];
        IrValue *bp0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp0, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *bt0 = irb_load(&b, bp0, IR_F_TRIVIAL);
        IrValue *m0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, tag_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *t0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){m0, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1, 1)->results[0];
        IrValue *n0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1, 1)->results[0];
        IrValue *nn0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){t0, n0}, 2, &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1, 1)->results[0];
        IrValue *cnt_p = irb_param(&b, cnt_join, int_ty, false, IR_NONE);
        irb_cond_br(&b, nn0, cnt_slow, cnt_fast);
        irb_at(&b, cnt_fast);
        IrValue *pi0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt0, ptr_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *bp_f0 = irb_inst(&b, IR_BUILTIN_OP, &pi0, 1, &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")}, &rp, 1)->results[0];
        IrValue *crp0 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp_f0, off16}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp0, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *cv0 = irb_load(&b, cad0, IR_F_TRIVIAL);
        irb_br(&b, cnt_join, (IrValue *const[]){irb_struct(&b, int_ty, &cv0, 1)}, 1);
        irb_at(&b, cnt_slow);
        irb_br(&b, cnt_join, (IrValue *const[]){irb_struct(&b, int_ty, &zero, 1)}, 1);
        irb_at(&b, cnt_join);
        IrValue *pos_v0 = irb_field(&b, irb_load(&b, pos_a, IR_F_TRIVIAL), f_int_val);
        IrValue *lt_c = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){pos_v0, irb_field(&b, cnt_p, f_int_val)}, 2,
                                 &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1, 1)->results[0];
        irb_cond_br(&b, lt_c, body_chk, exit);

        irb_at(&b, body_chk);
        IrValue *ar1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1, &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *bf1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ar1, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf1, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw1 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st1, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *rp1 = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw1, 1, NULL, NULL, 0)->results[0];
        IrValue *bp1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp1, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *bt1 = irb_load(&b, bp1, IR_F_TRIVIAL);
        IrValue *m1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, tag_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *t1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){m1, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1, 1)->results[0];
        IrValue *n1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1, 1)->results[0];
        IrValue *nn1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){t1, n1}, 2, &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1, 1)->results[0];
        irb_cond_br(&b, nn1, body_slow, body_fast);
        irb_at(&b, body_fast);
        IrValue *pi1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt1, ptr_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *bp_f1 = irb_inst(&b, IR_BUILTIN_OP, &pi1, 1, &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")}, &rp, 1)->results[0];
        IrValue *crp1 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp_f1, off16}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp1, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *cv1 = irb_load(&b, cad1, IR_F_TRIVIAL);
        IrValue *pos_v1 = irb_field(&b, irb_load(&b, pos_a, IR_F_TRIVIAL), f_int_val);
        IrValue *oob1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){pos_v1, cv1}, 2,
                                 &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")}, &i1, 1)->results[0];
        irb_inst(&b, IR_COND_FAIL_OP, &oob1, 1, &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
        IrValue *drp1 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp_f1, off32}, 2, NULL, NULL, 0)->results[0];
        IrValue *dad1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &drp1, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *ead1 = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *const[]){dad1, pos_v1}, 2, NULL, NULL, 0)->results[0];
        IrValue *ev1 = irb_load(&b, ead1, IR_F_TRIVIAL);
        IrValue *ac1 = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ac1, ev1}, 2, &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64, 1)->results[0],
                  acc_sl, IR_F_TRIVIAL);
        irb_br(&b, step1, NULL, 0);
        irb_at(&b, body_slow);
        irb_br(&b, step1, NULL, 0);

        irb_at(&b, step1);
        IrValue *pos_s1 = irb_field(&b, irb_load(&b, pos_a, IR_F_TRIVIAL), f_int_val);
        IrValue *next_s1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){pos_s1, one}, 2, &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64, 1)->results[0];
        irb_store(&b, irb_struct(&b, int_ty, &next_s1, 1), pos_a, IR_F_TRIVIAL);
        IrValue *lt2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){next_s1, irb_field(&b, cnt_p, f_int_val)}, 2,
                                &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1, 1)->results[0];
        irb_cond_br(&b, lt2, inner_chk, hdr);

        irb_at(&b, inner_chk);
        IrValue *ar2 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1, &(IrAttrs){.decl = f_arr}, NULL, 0)->results[0];
        IrValue *bf2 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ar2, 1, &(IrAttrs){.decl = f_buf}, NULL, 0)->results[0];
        IrValue *st2 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &bf2, 1, &(IrAttrs){.decl = f_sto}, NULL, 0)->results[0];
        IrValue *rw2 = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &st2, 1, &(IrAttrs){.decl = f_raw}, NULL, 0)->results[0];
        IrValue *rp2 = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &rw2, 1, NULL, NULL, 0)->results[0];
        IrValue *bp2 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp2, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *bt2 = irb_load(&b, bp2, IR_F_TRIVIAL);
        IrValue *m2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt2, tag_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *t2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){m2, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1, 1)->results[0];
        IrValue *n2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt2, zero}, 2, &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1, 1)->results[0];
        IrValue *nn2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){t2, n2}, 2, &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1, 1)->results[0];
        irb_cond_br(&b, nn2, inner_slow, inner_fast);
        irb_at(&b, inner_fast);
        IrValue *pi2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bt2, ptr_m}, 2, &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64, 1)->results[0];
        IrValue *bp_f2 = irb_inst(&b, IR_BUILTIN_OP, &pi2, 1, &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")}, &rp, 1)->results[0];
        IrValue *crp2 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp_f2, off16}, 2, NULL, NULL, 0)->results[0];
        IrValue *cad2 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &crp2, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *cv2 = irb_load(&b, cad2, IR_F_TRIVIAL);
        IrValue *pos_v2 = irb_field(&b, irb_load(&b, pos_a, IR_F_TRIVIAL), f_int_val);
        IrValue *oob2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){pos_v2, cv2}, 2,
                                 &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")}, &i1, 1)->results[0];
        irb_inst(&b, IR_COND_FAIL_OP, &oob2, 1, &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
        IrValue *drp2 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bp_f2, off32}, 2, NULL, NULL, 0)->results[0];
        IrValue *dad2 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &drp2, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *ead2 = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *const[]){dad2, pos_v2}, 2, NULL, NULL, 0)->results[0];
        IrValue *ev2 = irb_load(&b, ead2, IR_F_TRIVIAL);
        IrValue *ac2 = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ac2, ev2}, 2, &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64, 1)->results[0],
                  acc_sl, IR_F_TRIVIAL);
        irb_br(&b, step2, NULL, 0);
        irb_at(&b, inner_slow);
        irb_br(&b, step2, NULL, 0);

        irb_at(&b, step2);
        IrValue *pos_s2 = irb_field(&b, irb_load(&b, pos_a, IR_F_TRIVIAL), f_int_val);
        IrValue *next_s2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){pos_s2, one}, 2, &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64, 1)->results[0];
        irb_store(&b, irb_struct(&b, int_ty, &next_s2, 1), pos_a, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        IrValue *res = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_return(&b, res);
        b.f->stage = IR_CANONICAL;
        bool pass = ir_verify_func(w->m, b.f) &&
                    ir_opt_utf8_late_pass(w->m, b.f, &a) &&
                    ir_verify_func(w->m, b.f) &&
                    count_builtin(b.f, "cmp_uge_Int64") == 0;
        ok &= check_case(pass, "elim_struct_cursor_nested_guard", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 16. Slot-based loop with a read-only helper taking `&idx`, a short-circuit
     * `&& (idx + 1 < limit)` guarded second `idx += 1`, and a bottom-of-loop
     * `idx += 1` clones the fast loop and drops `cmp_uge_Int64`. */
    for (int variant = 0; variant < 3; variant++) {
        /* variant 0: valid (guarded 2nd inc + readonly helper) -> clones
         * variant 1: negative (unguarded 2nd inc) -> must NOT clone
         * variant 2: negative (mutating helper) -> must NOT clone */
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", w->Int64, &f_int_val);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *rp = ty_builtin(w->cx, "RawPointer");

        IrB hb = begin(w, variant == 2 ? "hlp_mut" : "hlp_ro", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(int_ty, IR_INDIRECT_INOUT)},
            .results = {slot(i1, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *hp = hb.block->params.items[0];
        /* Give the helper 2 blocks so `inline_nothrow_small_calls` keeps it
         * as a real call and BCE must prove parameter read-onlyness. */
        IrValue *hv = irb_field(&hb, irb_load(&hb, hp, IR_F_TRIVIAL), f_int_val);
        IrBlock *htrue = irb_block(&hb);
        IrBlock *hfalse = irb_block(&hb);
        IrValue *hcond = irb_builtin(&hb, "cmp_eq_Int64", NULL, i1, (IrValue *[]){hv, irb_int(&hb, i64, 42)}, 2);
        irb_cond_br(&hb, hcond, htrue, hfalse);
        irb_at(&hb, htrue);
        if (variant == 2) {
            IrValue *hn = irb_builtin(&hb, "add_Int64", NULL, i64, (IrValue *[]){hv, irb_int(&hb, i64, 1)}, 2);
            irb_store(&hb, irb_struct(&hb, int_ty, &hn, 1), hp, IR_F_TRIVIAL);
        }
        irb_return(&hb, irb_int(&hb, i1, 1));
        irb_at(&hb, hfalse);
        irb_return(&hb, irb_int(&hb, i1, 0));
        hb.f->stage = IR_CANONICAL;

        const char *name = variant == 0 ? "bce_slot_short_circuit_double_inc"
                         : variant == 1 ? "bce_reject_slot_unguarded_double_inc"
                                        : "bce_reject_slot_mutating_helper";
        IrB b = begin(w, name, make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(rp, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL),
                       slot(i64, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL)},
            .results = {slot(i64, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *base_rp = b.block->params.items[0];
        IrValue *hb_cnt = b.block->params.items[1];
        IrValue *lim = b.block->params.items[2];
        IrValue *flag = b.block->params.items[3];
        IrValue *i_sl = irb_alloc_stack(&b, int_ty, NULL);
        IrValue *acc_sl = irb_alloc_stack(&b, i64, NULL);
        IrValue *zero = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        irb_store(&b, irb_struct(&b, int_ty, &zero, 1), i_sl, IR_F_TRIVIAL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);

        IrBlock *hdr = irb_block(&b);
        IrBlock *chk = irb_block(&b);
        IrBlock *slow = irb_block(&b);
        IrBlock *fast = irb_block(&b);
        IrBlock *sc_t = irb_block(&b);
        IrBlock *sc_f = irb_block(&b);
        IrBlock *sc_j = irb_block(&b);
        IrBlock *hlp_bb = irb_block(&b);
        IrBlock *inc1 = irb_block(&b);
        IrBlock *step = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *ih = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *hc = irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){ih, lim}, 2);
        irb_cond_br(&b, hc, chk, exit);

        irb_at(&b, chk);
        IrValue *ic = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *oob = irb_builtin(&b, "cmp_uge_Int64", NULL, i1, (IrValue *[]){ic, hb_cnt}, 2);
        irb_cond_br(&b, oob, slow, fast);

        irb_at(&b, slow);
        IrValue *bp_i = irb_builtin(&b, "ptrtoint_Int64", NULL, i64, &base_rp, 1);
        IrValue *nn = irb_builtin(&b, "cmp_ne_Int64", NULL, i1, (IrValue *[]){bp_i, zero}, 2);
        irb_inst(&b, IR_COND_FAIL_OP, &nn, 1, &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
        irb_br(&b, fast, NULL, 0);

        irb_at(&b, fast);
        IrValue *el_ad = irb_inst(&b, IR_INDEX_ADDR_OP,
                                  (IrValue *const[]){irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &base_rp, 1,
                                                              &(IrAttrs){.ty = i64}, NULL, 0)->results[0], ic},
                                  2, NULL, NULL, 0)->results[0];
        IrValue *ev = irb_load(&b, el_ad, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, i64,
                                  (IrValue *[]){irb_load(&b, acc_sl, IR_F_TRIVIAL), ev}, 2),
                  acc_sl, IR_F_TRIVIAL);
        IrValue *fcond = irb_builtin(&b, "cmp_eq_Int64", NULL, i1, (IrValue *[]){flag, one}, 2);
        irb_cond_br(&b, fcond, sc_t, sc_f);

        IrValue *sc_p = irb_param(&b, sc_j, i1, false, IR_NONE);
        irb_at(&b, sc_t);
        IrValue *it = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *it1 = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){it, one}, 2);
        IrValue *sc_val = (variant == 1)
            ? irb_int(&b, i1, 1)
            : irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){it1, lim}, 2);
        irb_br(&b, sc_j, &sc_val, 1);

        irb_at(&b, sc_f);
        irb_br(&b, sc_j, &fcond, 1);

        irb_at(&b, sc_j);
        irb_cond_br(&b, sc_p, hlp_bb, step);

        irb_at(&b, hlp_bb);
        IrValue *hr = irb_apply(&b, irb_func_ref(&b, hb.f), NULL, &i_sl, 1, 0);
        irb_cond_br(&b, hr, inc1, step);

        irb_at(&b, inc1);
        IrValue *i1v = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *i1n = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){i1v, one}, 2);
        irb_store(&b, irb_struct(&b, int_ty, &i1n, 1), i_sl, IR_F_TRIVIAL);
        irb_br(&b, step, NULL, 0);

        irb_at(&b, step);
        IrValue *isv = irb_field(&b, irb_load(&b, i_sl, IR_F_TRIVIAL), f_int_val);
        IrValue *isn = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){isv, one}, 2);
        irb_store(&b, irb_struct(&b, int_ty, &isn, 1), i_sl, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        IrValue *ret = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_dealloc_stack(&b, i_sl);
        irb_return(&b, ret);

        b.f->stage = IR_CANONICAL;
        uint32_t blks_before = b.f->blocks.count;
        if (variant == 0) {
            bool pass = ir_verify_func(w->m, b.f) &&
                        run_utf8_opt(w, b.f, &a) &&
                        ir_verify_func(w->m, b.f) &&
                        b.f->blocks.count > blks_before &&
                        count_builtin(b.f, "cmp_sle_Int64") == 1 &&
                        count_op(b.f, IR_COND_FAIL_OP) == 1;
            ok &= check_case(pass, name, stats, false);
        } else {
            /* `thread_cond_br_joins` legitimately simplifies the `&&` join, so
             * assert directly that BCE did not clone the loop or drop the check. */
            bool pass = ir_verify_func(w->m, b.f) &&
                        run_utf8_opt(w, b.f, &a) &&
                        ir_verify_func(w->m, b.f) &&
                        b.f->blocks.count == blks_before &&
                        count_builtin(b.f, "cmp_uge_Int64") == 1 &&
                        count_builtin(b.f, "cmp_sle_Int64") == 0;
            ok &= check_case(pass, name, stats, true);
        }
        arena_free(&a);
        world_free(w);
    }

    /* 17. Loop comparing elements from two distinct arrays `a[i]` and `b[i]`
     * clones once with both preheader guards and eliminates both `cmp_uge_Int64`
     * checks in the fast loop. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *rp = ty_builtin(w->cx, "RawPointer");

        IrB b = begin(w, "bce_multi_check_two_arrays", make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(rp, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL),
                       slot(rp, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL),
                       slot(i64, IR_IN_TRIVIAL)},
            .results = {slot(i64, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue *base_a = b.block->params.items[0];
        IrValue *cnt_a = b.block->params.items[1];
        IrValue *base_b = b.block->params.items[2];
        IrValue *cnt_b = b.block->params.items[3];
        IrValue *lim = b.block->params.items[4];
        IrValue *zero = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *acc_sl = irb_alloc_stack(&b, i64, NULL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);

        IrBlock *hdr = irb_block(&b);
        IrBlock *chk_a = irb_block(&b);
        IrBlock *slow_a = irb_block(&b);
        IrBlock *fast_a = irb_block(&b);
        IrBlock *slow_b = irb_block(&b);
        IrBlock *fast_b = irb_block(&b);
        IrBlock *exit = irb_block(&b);
        IrValue *idx = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){zero}, 1);

        irb_at(&b, hdr);
        IrValue *hc = irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){idx, lim}, 2);
        irb_cond_br(&b, hc, chk_a, exit);

        irb_at(&b, chk_a);
        IrValue *oa = irb_builtin(&b, "cmp_uge_Int64", NULL, i1, (IrValue *[]){idx, cnt_a}, 2);
        irb_cond_br(&b, oa, slow_a, fast_a);

        irb_at(&b, slow_a);
        IrValue *ai = irb_builtin(&b, "ptrtoint_Int64", NULL, i64, &base_a, 1);
        IrValue *an = irb_builtin(&b, "cmp_ne_Int64", NULL, i1, (IrValue *[]){ai, zero}, 2);
        irb_inst(&b, IR_COND_FAIL_OP, &an, 1, &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
        irb_br(&b, fast_a, NULL, 0);

        irb_at(&b, fast_a);
        IrValue *ob = irb_builtin(&b, "cmp_uge_Int64", NULL, i1, (IrValue *[]){idx, cnt_b}, 2);
        irb_cond_br(&b, ob, slow_b, fast_b);

        irb_at(&b, slow_b);
        IrValue *bi = irb_builtin(&b, "ptrtoint_Int64", NULL, i64, &base_b, 1);
        IrValue *bn = irb_builtin(&b, "cmp_ne_Int64", NULL, i1, (IrValue *[]){bi, zero}, 2);
        irb_inst(&b, IR_COND_FAIL_OP, &bn, 1, &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
        irb_br(&b, fast_b, NULL, 0);

        irb_at(&b, fast_b);
        IrValue *ea = irb_load(&b, irb_inst(&b, IR_INDEX_ADDR_OP,
                                            (IrValue *const[]){irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &base_a, 1,
                                                                        &(IrAttrs){.ty = i64}, NULL, 0)->results[0], idx},
                                            2, NULL, NULL, 0)->results[0], IR_F_TRIVIAL);
        IrValue *eb = irb_load(&b, irb_inst(&b, IR_INDEX_ADDR_OP,
                                            (IrValue *const[]){irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &base_b, 1,
                                                                        &(IrAttrs){.ty = i64}, NULL, 0)->results[0], idx},
                                            2, NULL, NULL, 0)->results[0], IR_F_TRIVIAL);
        IrValue *acc_v = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        IrValue *nacc = irb_builtin(&b, "add_Int64", NULL, i64,
                                    (IrValue *[]){acc_v, irb_builtin(&b, "add_Int64", NULL, i64,
                                                                     (IrValue *[]){ea, eb}, 2)}, 2);
        irb_store(&b, nacc, acc_sl, IR_F_TRIVIAL);
        IrValue *nidx = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){idx, one}, 2);
        irb_br(&b, hdr, (IrValue *const[]){nidx}, 1);

        irb_at(&b, exit);
        IrValue *ret = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, acc_sl);
        irb_return(&b, ret);

        b.f->stage = IR_CANONICAL;
        uint32_t blks_before = b.f->blocks.count;
        bool v0 = ir_verify_func(w->m, b.f);
        bool ro = v0 ? run_utf8_opt(w, b.f, &a) : false;
        bool v1 = ro ? ir_verify_func(w->m, b.f) : false;
        uint32_t c_sle = count_builtin(b.f, "cmp_sle_Int64");
        uint32_t c_cf = count_op(b.f, IR_COND_FAIL_OP);
        uint32_t c_uge_br = 0;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            const IrInst *bt = b.f->blocks.items[bi]->last;
            if (bt && bt->op == IR_COND_BR_OP && bt->operands[0] && bt->operands[0]->def &&
                bt->operands[0]->def->op == IR_BUILTIN_OP &&
                sv_eq_cstr(bt->operands[0]->def->at.text, "cmp_uge_Int64"))
                c_uge_br++;
        }
        bool pass = v0 && ro && v1 && b.f->blocks.count > blks_before &&
                    c_sle == 2 && c_uge_br == 2 && c_cf == 2;
        ok &= check_case(pass, "bce_multi_check_two_arrays", stats, false);
        arena_free(&a);
        world_free(w);
    }

    /* 18. Dominated `i + 1 < limit` check inside a preheader-guarded loop
     * folds `cmp_uge_Int64(i + 1, hb_count)` to an unconditional branch;
     * planted negative omits `i + 1 < limit` and must keep the check. */
    for (int neg = 0; neg < 2; neg++) {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *rp = ty_builtin(w->cx, "RawPointer");

        IrB b = begin(w, neg ? "dobce_missing_guard_kept" : "dobce_guarded_plus_one_folded",
            make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(rp, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL)},
                .results = {slot(i64, IR_OUT_TRIVIAL)},
            }), NULL);
        IrValue *base = b.block->params.items[0];
        IrValue *hb_cnt = b.block->params.items[1];
        IrValue *lim = b.block->params.items[2];
        IrValue *zero = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *acc_sl = irb_alloc_stack(&b, i64, NULL);
        IrValue *i_sl = irb_alloc_stack(&b, i64, NULL);
        irb_store(&b, zero, acc_sl, IR_F_TRIVIAL);
        irb_store(&b, zero, i_sl, IR_F_TRIVIAL);

        IrBlock *hdr = irb_block(&b);
        IrBlock *guard = irb_block(&b);
        IrBlock *chk = irb_block(&b);
        IrBlock *slow = irb_block(&b);
        IrBlock *fast = irb_block(&b);
        IrBlock *step = irb_block(&b);
        IrBlock *exit = irb_block(&b);

        IrValue *bi_i = irb_builtin(&b, "ptrtoint_Int64", NULL, i64, &base, 1);
        IrValue *b_nn = irb_builtin(&b, "cmp_ne_Int64", NULL, i1, (IrValue *[]){bi_i, zero}, 2);
        IrValue *l_le = irb_builtin(&b, "cmp_sle_Int64", NULL, i1, (IrValue *[]){lim, hb_cnt}, 2);
        IrValue *ok_ph = irb_builtin(&b, "and_Int1", NULL, i1, (IrValue *[]){b_nn, l_le}, 2);
        irb_cond_br(&b, ok_ph, hdr, exit);

        irb_at(&b, hdr);
        IrValue *iv = irb_load(&b, i_sl, IR_F_TRIVIAL);
        IrValue *hc = irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){iv, lim}, 2);
        irb_cond_br(&b, hc, guard, exit);

        irb_at(&b, guard);
        IrValue *ip1 = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){iv, one}, 2);
        if (!neg) {
            IrValue *gc = irb_builtin(&b, "cmp_slt_Int64", NULL, i1, (IrValue *[]){ip1, lim}, 2);
            irb_cond_br(&b, gc, chk, step);
        } else {
            irb_br(&b, chk, NULL, 0);
        }

        irb_at(&b, chk);
        IrValue *oob = irb_builtin(&b, "cmp_uge_Int64", NULL, i1, (IrValue *[]){ip1, hb_cnt}, 2);
        irb_cond_br(&b, oob, slow, fast);

        irb_at(&b, slow);
        IrValue *sn = irb_builtin(&b, "cmp_ne_Int64", NULL, i1, (IrValue *[]){bi_i, zero}, 2);
        irb_inst(&b, IR_COND_FAIL_OP, &sn, 1, &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
        irb_br(&b, fast, NULL, 0);

        irb_at(&b, fast);
        IrValue *ea = irb_inst(&b, IR_INDEX_ADDR_OP,
                               (IrValue *const[]){irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &base, 1,
                                                           &(IrAttrs){.ty = i64}, NULL, 0)->results[0], ip1},
                               2, NULL, NULL, 0)->results[0];
        IrValue *ev = irb_load(&b, ea, IR_F_TRIVIAL);
        irb_store(&b, irb_builtin(&b, "add_Int64", NULL, i64,
                                  (IrValue *[]){irb_load(&b, acc_sl, IR_F_TRIVIAL), ev}, 2),
                  acc_sl, IR_F_TRIVIAL);
        irb_br(&b, step, NULL, 0);

        irb_at(&b, step);
        irb_store(&b, ip1, i_sl, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit);
        IrValue *ret = irb_load(&b, acc_sl, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, i_sl);
        irb_dealloc_stack(&b, acc_sl);
        irb_return(&b, ret);

        b.f->stage = IR_CANONICAL;
        bool v0 = ir_verify_func(w->m, b.f);
        bool did = v0 ? ir_opt_utf8_late_pass(w->m, b.f, &a) : false;
        bool v1 = v0 ? ir_verify_func(w->m, b.f) : false;
        bool chk_is_br = (chk->last && chk->last->op == IR_BR_OP);
        bool pass = neg
            ? (v0 && !did && v1 && !chk_is_br)
            : (v0 && did && v1 && chk_is_br && chk->last->at.succs[0].block == fast);
        ok &= check_case(pass, neg ? "dobce_missing_guard_kept" : "dobce_guarded_plus_one_folded",
                         stats, neg != 0);
        arena_free(&a);
        world_free(w);
    }

    /* 19. Regression: DefaultStringInterpolation lowering MUST split at final_ap->next
     * (not final_dealloc->next) so instructions between final_ap and final_dealloc that
     * consume the resulting String (e.g. storing into print's Array<Any> buffer) land
     * in cont_bb where cont_p dominates them. */
    {
        World *w = world_new();
        Arena a; arena_init(&a, 64 * 1024);
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i1 = w->Int1;
        const Ty *i64 = w->Int64;
        const Ty *rp = ty_builtin(w->cx, "RawPointer");
        const Dcl *f_int_val = NULL;
        const Ty *int_ty = tv_swift_value_struct(w, "Int", i64, &f_int_val);
        const Ty *str_ty = tv_swift_value_struct(w, "String", w->Box, NULL);
        const Ty *interp_ty = tv_swift_value_struct(w, "DefaultStringInterpolation", w->Box, NULL);
        const Ty *str_meta = ty_metatype_as(w->cx, ty_metatype(w->cx, str_ty), TY_META_THIN);
        const Ty *interp_meta = ty_metatype_as(w->cx, ty_metatype(w->cx, interp_ty), TY_META_THIN);

        IrFunc *fn_init = declare(w,
            "$ss26DefaultStringInterpolationV15literalCapacity18interpolationCountABSi_SitcfC",
            make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(int_ty, IR_IN_TRIVIAL), slot(int_ty, IR_IN_TRIVIAL), slot(interp_meta, IR_IN_TRIVIAL)},
                .results = {slot(interp_ty, IR_OUT_OWNED)},
            }), NULL);
        IrFunc *fn_lit = declare(w,
            "$sSS21_builtinStringLiteral17utf8CodeUnitCount7isASCIISSBp_BwBi1_tcfC",
            make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(rp, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL), slot(i1, IR_IN_TRIVIAL), slot(str_meta, IR_IN_TRIVIAL)},
                .results = {slot(str_ty, IR_OUT_OWNED)},
            }), NULL);
        IrFunc *fn_app_lit = declare(w,
            "$ss26DefaultStringInterpolationV13appendLiteralyySSF",
            make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(str_ty, IR_IN_GUARANTEED), slot(interp_ty, IR_INDIRECT_INOUT)},
            }), NULL);
        IrFunc *fn_app_int = declare(w,
            "$ss26DefaultStringInterpolationV06appendC0yyxs06CustomB11ConvertibleRzlF",
            make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(int_ty, IR_INDIRECT_IN), slot(interp_ty, IR_INDIRECT_INOUT)},
            }), NULL);
        IrFunc *fn_fin = declare(w,
            "$sSS19stringInterpolationSSs013DefaultStringB0V_tcfC",
            make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(interp_ty, IR_IN_OWNED), slot(str_meta, IR_IN_TRIVIAL)},
                .results = {slot(str_ty, IR_OUT_OWNED)},
            }), NULL);

        IrB b = begin(w, "interp_use_before_dealloc",
            make_sig(w, &(SigText){
                .rep = IR_REP_THIN,
                .params = {slot(int_ty, IR_IN_TRIVIAL), slot(str_ty, IR_INDIRECT_OUT)},
            }), NULL);
        IrValue *x_val = b.block->params.items[0];
        IrValue *out_slot = b.block->params.items[1];
        IrBlock *entry = b.block;

        IrValue *slot_i = irb_alloc_stack(&b, interp_ty, NULL);
        IrValue *c_lit_cap = irb_inst(&b, IR_STRUCT_OP, (IrValue *const[]){irb_int(&b, i64, 4)}, 1,
                                      &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
        IrValue *c_interp_cnt = irb_inst(&b, IR_STRUCT_OP, (IrValue *const[]){irb_int(&b, i64, 1)}, 1,
                                         &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
        IrValue *mt_interp = irb_inst(&b, IR_METATYPE_OP, NULL, 0,
                                      &(IrAttrs){.ty = interp_meta, .number = TY_META_THIN}, NULL, 0)->results[0];
        IrValue *mt_str = irb_inst(&b, IR_METATYPE_OP, NULL, 0,
                                   &(IrAttrs){.ty = str_meta, .number = TY_META_THIN}, NULL, 0)->results[0];
        IrValue *init_v = irb_inst(&b, IR_APPLY_OP,
                                   (IrValue *const[]){irb_func_ref(&b, fn_init), c_lit_cap, c_interp_cnt, mt_interp},
                                   4, NULL, NULL, 0)->results[0];
        irb_store(&b, init_v, slot_i, IR_F_INIT);

        IrValue *acc0 = irb_inst(&b, IR_BEGIN_ACCESS_OP, &slot_i, 1,
                                 &(IrAttrs){.number = IR_ACCESS_MODIFY}, NULL, 0)->results[0];
        IrValue *lit_ptr = irb_inst(&b, IR_STRING_LITERAL_OP, NULL, 0,
                                    &(IrAttrs){.text = sv_from_cstr("CHK=")}, NULL, 0)->results[0];
        IrValue *ls = irb_inst(&b, IR_APPLY_OP,
                               (IrValue *const[]){irb_func_ref(&b, fn_lit), lit_ptr, irb_int(&b, i64, 4), irb_int(&b, i1, 1), mt_str},
                               5, NULL, NULL, 0)->results[0];
        (void)irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){irb_func_ref(&b, fn_app_lit), ls, acc0}, 3, NULL, NULL, 0);
        irb_inst(&b, IR_END_ACCESS_OP, &acc0, 1, NULL, NULL, 0);
        irb_inst(&b, IR_DESTROY_VALUE_OP, &ls, 1, NULL, NULL, 0);

        IrValue *acc1 = irb_inst(&b, IR_BEGIN_ACCESS_OP, &slot_i, 1,
                                 &(IrAttrs){.number = IR_ACCESS_MODIFY}, NULL, 0)->results[0];
        IrValue *x_tmp = irb_alloc_stack(&b, int_ty, NULL);
        irb_store(&b, x_val, x_tmp, IR_F_TRIVIAL);
        (void)irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){irb_func_ref(&b, fn_app_int), x_tmp, acc1}, 3, NULL, NULL, 0);
        irb_dealloc_stack(&b, x_tmp);
        irb_inst(&b, IR_END_ACCESS_OP, &acc1, 1, NULL, NULL, 0);

        IrValue *racc = irb_inst(&b, IR_BEGIN_ACCESS_OP, &slot_i, 1,
                                 &(IrAttrs){.number = IR_ACCESS_READ}, NULL, 0)->results[0];
        IrValue *rv = irb_load(&b, racc, IR_F_COPY);
        irb_inst(&b, IR_END_ACCESS_OP, &racc, 1, NULL, NULL, 0);
        IrValue *orig_res = irb_inst(&b, IR_APPLY_OP,
                                     (IrValue *const[]){irb_func_ref(&b, fn_fin), rv, mt_str},
                                     3, NULL, NULL, 0)->results[0];

        /* Interleaved consumer BETWEEN final_ap and final_dealloc (mirrors print's Array<Any> store). */
        IrInst *out_st = irb_inst(&b, IR_STORE_OP, (IrValue *const[]){orig_res, out_slot}, 2,
                                  &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);

        irb_inst(&b, IR_DESTROY_ADDR_OP, &slot_i, 1, NULL, NULL, 0);
        irb_dealloc_stack(&b, slot_i);
        irb_return(&b, NULL);

        b.f->stage = IR_CANONICAL;
        bool v0 = ir_verify_func(w->m, b.f);
        if (!v0) fprintf(stderr, "  [pre-verify: %s]\n", w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        bool did = v0 ? ir_opt_utf8_late_pass(w->m, b.f, &a) : false;
        bool v1 = did ? ir_verify_func(w->m, b.f) : false;
        if (did && !v1) fprintf(stderr, "  [post-verify: %s]\n", w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        bool has_repair = false;
        for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
            for (const IrInst *it = b.f->blocks.items[bi]->first; it; it = it->next) {
                if (it->op == IR_FUNCTION_REF_OP && it->at.func && it->at.func->symbol &&
                    strcmp(it->at.func->symbol,
                           "$sSS18_fromUTF8RepairingySS6result_Sb11repairsMadetSRys5UInt8VGFZ") == 0)
                    has_repair = true;
            }
        }
        bool st_dom_ok = (out_st->block != entry && out_st->operands[0] != orig_res &&
                          out_st->operands[0]->def == NULL &&
                          out_st->block->params.count == 1 &&
                          out_st->operands[0] == out_st->block->params.items[0]);
        if (!v0 || !did || !v1 || !has_repair || !st_dom_ok)
            fprintf(stderr, "  [flags: v0=%d did=%d v1=%d repair=%d st_dom_ok=%d]\n", v0, did, v1, has_repair, st_dom_ok);
        bool pass = v0 && did && v1 && has_repair && st_dom_ok;
        ok &= check_case(pass, "interp_use_between_final_and_dealloc", stats, false);
        arena_free(&a);
        world_free(w);
    }

    return ok;
}
