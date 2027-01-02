/*
 * scalar_opt.c: soundness, corner-case, and planted-bug tests for one/ir_opt_scalar.c.
 *
 * Covers every sub-pass individually and combined:
 *   1. SCCP: constant propagation across CFG diamonds, block params, cond_br,
 *      switch_value, switch_enum, and trapping op preservation (INT_MIN/-1, div0,
 *      shift >= width).
 *   2. InstCombine: bit/mask/shift idioms, trunc/zext/sext folding, cmp inversion,
 *      extract-of-construct, struct/tuple-of-extracts, select_enum, overflow tuples.
 *   3. Reassociate: wrapping add/sub/mul/and/or/xor tree flattening & cancellation.
 *   4. GVN: dominator-tree cross-block CSE (commutative + pure loads + trapping
 *      div/rem guarded by dominating identical div/rem) with clobber safety.
 *   5. CVP: dominating cond_br/cond_fail/range/transitive relational elimination
 *      and range-proven overflow check removal.
 *   6. BDCE & ADCE: demanded-bits redundant mask removal & dead pure op sweeping
 *      while keeping trapping ops and debug-pinned values intact.
 *   7. Planted-bug negative tests confirming tv_validate_with rejects unsound
 *      scalar transforms (dropping INT_MIN/-1 div, dropping cond_fail, bad shift
 *      fold, bad mask simplification, wrong predicate inversion).
 */
#include "ir_opt_scalar.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

static const Ty *sc_int8(World *w) {
    return ty_builtin(w->cx, "Int8");
}

static uint32_t sc_test_count_op(const IrFunc *f, IrOp op) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == op) n++;
        }
    }
    return n;
}

static uint32_t sc_test_count_bi(const IrFunc *f, IrBuiltin id) {
    uint32_t n = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && ir_find_builtin(i->at.text) == id) n++;
        }
    }
    return n;
}

static bool sc_test_run_pass(World *w, IrFunc *f, OneLevel lvl, uint32_t mask,
                             Arena *a, bool *changed_out) {
    tv_set_opt_level(w, lvl);
    f->stage = IR_CANONICAL;
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [pre-verify fail in %s: %s]\n",
                f->symbol, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    bool ch = ir_opt_scalar_pass_with(w->m, f, a, mask);
    if (changed_out) *changed_out = ch;
    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  [post-verify fail in %s: %s]\n",
                f->symbol, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        return false;
    }
    return true;
}

static bool sc_record(bool ok, const char *name, TvScalarOptStats *st, bool planted) {
    if (planted) {
        st->planted_total++;
        if (ok) st->planted_rejected++;
        else fprintf(stderr, "FAIL scalar_opt planted: %s\n", name);
    } else {
        st->hand_total++;
        if (ok) st->hand_passed++;
        else fprintf(stderr, "FAIL scalar_opt hand: %s\n", name);
    }
    return ok;
}

/* ---- Handcrafted helper: build two identical copies and validate before vs after ---- */

typedef IrFunc *(*ScBuilder)(World *w, const char *name);

static bool sc_validate_case(const char *name, ScBuilder build, uint32_t mask,
                             bool (*post_check)(const IrFunc *after, bool changed),
                             uint64_t seed, TvScalarOptStats *st) {
    World *w = world_new();
    Arena a;
    arena_init(&a, 32u * 1024u);
    IrFunc *before = build(w, "before");
    IrFunc *after  = build(w, "after");
    before->stage = IR_CANONICAL;
    bool ch = false;
    bool ok = ir_verify_func(w->m, before);
    if (!ok) {
        fprintf(stderr, "  [before pre-verify fail in %s: %s]\n",
                name, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    } else {
        ok = sc_test_run_pass(w, after, ONE_LEVEL_SPEED, mask, &a, &ch);
    }
    if (ok && post_check && !post_check(after, ch)) {
        fprintf(stderr, "  [post-check fail in %s: changed=%d before_insts=%u after_insts=%u]\n",
                name, ch, tv_count_insts(before), tv_count_insts(after));
        ok = false;
    }
    if (ok) {
        TvResult res = tv_validate_with(w, before, after, 32, 32, seed, TV_F_OPT_DEFAULT);
        if (!res.ok) {
            fprintf(stderr, "  [tv fail in %s: %s]\n", name, res.why);
            ok = false;
        }
    }
    arena_free(&a);
    world_free(w);
    return sc_record(ok, name, st, false);
}

static bool sc_validate_exec_case(const char *name, ScBuilder build, uint32_t mask,
                                  bool (*post_check)(const IrFunc *after, bool changed),
                                  uint64_t seed, TvScalarOptStats *st) {
    World *w = world_new();
    Arena a;
    arena_init(&a, 32u * 1024u);
    IrFunc *before = build(w, "before");
    IrFunc *after  = build(w, "after");
    before->stage = IR_CANONICAL;
    bool ch = false;
    bool ok = ir_verify_func(w->m, before);
    if (!ok) {
        fprintf(stderr, "  [before pre-verify fail in %s: %s]\n",
                name, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    } else {
        ok = sc_test_run_pass(w, after, ONE_LEVEL_SPEED, mask, &a, &ch);
    }
    if (ok && post_check && !post_check(after, ch)) {
        fprintf(stderr, "  [post-check fail in %s: changed=%d before_insts=%u after_insts=%u]\n",
                name, ch, tv_count_insts(before), tv_count_insts(after));
        ok = false;
    }
    if (ok) {
        TvResult res = tv_check_exec_with(w, before, after, 64, seed, TV_F_OPT_DEFAULT);
        if (!res.ok) {
            fprintf(stderr, "  [exec fail in %s: %s]\n", name, res.why);
            ok = false;
        }
    }
    arena_free(&a);
    world_free(w);
    return sc_record(ok, name, st, false);
}

/* 1. SCCP: CFG diamond where both edges pass the same constant into a block param. */
static IrFunc *build_sccp_diamond(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *cond = b.block->params.items[0];
    IrBlock *t = irb_block(&b), *f = irb_block(&b), *join = irb_block(&b);
    IrValue *jp = irb_param(&b, join, w->Int64, false, IR_NONE);
    irb_cond_br(&b, cond, t, f);

    irb_at(&b, t);
    IrValue *c1 = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                              (IrValue *[]){irb_int(&b, w->Int64, 20), irb_int(&b, w->Int64, 22)}, 2);
    irb_br(&b, join, &c1, 1);

    irb_at(&b, f);
    IrValue *c2 = irb_builtin(&b, "mul_Int64", NULL, w->Int64,
                              (IrValue *[]){irb_int(&b, w->Int64, 6), irb_int(&b, w->Int64, 7)}, 2);
    irb_br(&b, join, &c2, 1);

    irb_at(&b, join);
    IrValue *dead_cmp = irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1,
                                    (IrValue *[]){jp, irb_int(&b, w->Int64, 99)}, 2);
    irb_cond_fail(&b, dead_cmp, "never");
    IrValue *r = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                             (IrValue *[]){jp, irb_int(&b, w->Int64, 1)}, 2);
    irb_return(&b, r);
    return b.f;
}
static bool check_sccp_diamond(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_COND_FAIL_OP) == 0 && sc_test_count_bi(a, IR_BI_ADD) == 0;
}

static IrFunc *build_correlated_tail(World *w, const char *name, int64_t limit) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *cond = b.block->params.items[0];
    IrBlock *yes = irb_block(&b), *no = irb_block(&b), *join = irb_block(&b);
    IrBlock *negate = irb_block(&b), *done = irb_block(&b);
    IrValue *value = irb_param(&b, join, w->Int64, false, IR_NONE);
    irb_cond_br(&b, cond, yes, no);
    irb_at(&b, yes);
    IrValue *x = irb_int(&b, w->Int64, limit);
    irb_br(&b, join, &x, 1);
    irb_at(&b, no);
    IrValue *y = irb_int(&b, w->Int64, 19);
    irb_br(&b, join, &y, 1);
    irb_at(&b, join);
    const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int1}}, 2);
    IrValue *sum = irb_builtin(&b, "sadd_with_overflow_Int64", NULL, pair,
        (IrValue *[]){value, irb_int(&b, w->Int64, 5), irb_int(&b, w->Int1, 0)}, 3);
    irb_cond_fail(&b, irb_elem(&b, sum, 1), "overflow");
    IrValue *n = irb_elem(&b, sum, 0);
    irb_cond_br(&b, cond, negate, done);
    irb_at(&b, negate);
    irb_return(&b, irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){irb_int(&b, w->Int64, 0), n}, 2));
    irb_at(&b, done);
    irb_return(&b, n);
    return b.f;
}
static IrFunc *build_constant_tail(World *w, const char *name) {
    return build_correlated_tail(w, name, 101);
}
static IrFunc *build_trapping_tail(World *w, const char *name) {
    return build_correlated_tail(w, name, INT64_MAX);
}
static bool check_constant_tail(const IrFunc *f, bool changed) {
    return changed && f->blocks.count == 1 && !sc_test_count_op(f, IR_COND_FAIL_OP);
}
static bool check_trapping_tail(const IrFunc *f, bool changed) {
    (void)changed;
    return sc_test_count_op(f, IR_COND_FAIL_OP) == 1;
}

/* 1b. SCCP: rotated loop whose backedge value flows through struct + struct_extract.
 * Ensures SCCP never freezes the loop block param at the entry constant (0). */
static IrFunc *build_sccp_rotated_struct_iv(World *w, const char *name) {
    const Dcl *f0 = NULL, *f1 = NULL;
    const Ty *st_ty = tv_trivial_pair_struct(w, "ScWrap", w->Int64, &f0, &f1);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *n = b.block->params.items[0];
    IrBlock *hdr = irb_block(&b), *exit_b = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);

    IrValue *z = irb_int(&b, w->Int64, 0);
    IrValue *c0 = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){z, n}, 2);
    IrSucc es[2] = {
        {.block = hdr, .first = 1, .count = 1},
        {.block = exit_b, .first = 2, .count = 0},
    };
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){c0, z}, 2,
             &(IrAttrs){.succs = es, .succ_count = 2}, NULL, 0);

    irb_at(&b, hdr);
    IrValue *one = irb_int(&b, w->Int64, 1);
    IrValue *next = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){iv, one}, 2);
    IrValue *wrap = irb_struct(&b, st_ty, (IrValue *[]){next, z}, 2);
    IrValue *ext = irb_field(&b, wrap, f0);
    IrValue *c1 = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){ext, n}, 2);
    IrSucc ls[2] = {
        {.block = hdr, .first = 1, .count = 1},
        {.block = exit_b, .first = 2, .count = 0},
    };
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){c1, ext}, 2,
             &(IrAttrs){.succs = ls, .succ_count = 2}, NULL, 0);

    irb_at(&b, exit_b);
    irb_return(&b, n);
    return b.f;
}
static bool check_sccp_rotated_struct_iv(const IrFunc *a, bool ch) {
    (void)ch;
    /* Backedge add_Int64 must survive; loop IV must not be folded to constant 0. */
    return sc_test_count_bi(a, IR_BI_ADD) == 1 && sc_test_count_op(a, IR_COND_BR_OP) == 2;
}

/* 2. SCCP: constant cond_br folds away dead branch (with a trapping div inside dead arm). */
static IrFunc *build_sccp_dead_branch(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *c = irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1, (IrValue *[]){x, x}, 2);
    IrBlock *t = irb_block(&b), *f = irb_block(&b);
    irb_cond_br(&b, c, t, f);
    irb_at(&b, t);
    irb_return(&b, x);
    irb_at(&b, f);
    IrValue *bad = irb_builtin(&b, "sdiv_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, 0)}, 2);
    irb_return(&b, bad);
    return b.f;
}
static bool check_sccp_dead_branch(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_COND_BR_OP) == 0 && sc_test_count_bi(a, IR_BI_SDIV) == 0;
}

/* 3. SCCP trap preservation: INT_MIN / -1 MUST remain in reachable code. */
static IrFunc *build_trap_int_min(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *lo = irb_int(&b, w->Int64, INT64_MIN);
    IrValue *m1 = irb_int(&b, w->Int64, -1);
    IrValue *d = irb_builtin(&b, "sdiv_Int64", NULL, w->Int64, (IrValue *[]){lo, m1}, 2);
    irb_return(&b, d);
    return b.f;
}
static bool check_trap_int_min(const IrFunc *a, bool ch) {
    (void)ch;
    return sc_test_count_bi(a, IR_BI_SDIV) == 1;
}

/* 4. Trap preservation: shift >= width MUST NOT fold away. */
static IrFunc *build_trap_shift_oob(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *s = irb_builtin(&b, "shl_Int64", NULL, w->Int64,
                             (IrValue *[]){irb_int(&b, w->Int64, 1), irb_int(&b, w->Int64, 64)}, 2);
    irb_return(&b, s);
    return b.f;
}
static bool check_trap_shift_oob(const IrFunc *a, bool ch) {
    (void)ch;
    return sc_test_count_bi(a, IR_BI_SHL) == 1;
}

/* 5. Trap preservation: div by zero MUST remain in reachable code. */
static IrFunc *build_trap_div0(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *r = irb_builtin(&b, "urem_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, 0)}, 2);
    (void)r;
    irb_return(&b, x);
    return b.f;
}
static bool check_trap_div0(const IrFunc *a, bool ch) {
    (void)ch;
    return sc_test_count_bi(a, IR_BI_UREM) == 1;
}

static IrFunc *build_ic_divisible(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int1, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0], *zero = irb_int(&b, w->Int64, 0);
    IrValue *r = irb_builtin(&b, "srem_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, -16)}, 2);
    IrValue *s = irb_builtin(&b, "srem_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, 5)}, 2);
    IrValue *a = irb_builtin(&b, "cmp_ne_Int64", NULL, w->Int1, (IrValue *[]){r, zero}, 2);
    IrValue *c = irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1, (IrValue *[]){s, zero}, 2);
    irb_return(&b, irb_builtin(&b, "xor_Int1", NULL, w->Int1, (IrValue *[]){a, c}, 2));
    return b.f;
}
static bool check_ic_divisible(const IrFunc *f, bool changed) {
    return changed && sc_test_count_bi(f, IR_BI_SREM) == 1 && sc_test_count_bi(f, IR_BI_AND) == 1;
}

/* 6. InstCombine: bit/mask/shift/cmp/cast idioms. */
static IrFunc *build_ic_bit_idioms(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0];
    /* ((x + 5) - 3) + 10 -> x + 12 */
    IrValue *t1 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, 5)}, 2);
    IrValue *t2 = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){t1, irb_int(&b, w->Int64, 3)}, 2);
    IrValue *t3 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){t2, irb_int(&b, w->Int64, 10)}, 2);
    /* (t3 ^ -1) ^ -1 -> t3 */
    IrValue *n1 = irb_builtin(&b, "xor_Int64", NULL, w->Int64, (IrValue *[]){t3, irb_int(&b, w->Int64, -1)}, 2);
    IrValue *n2 = irb_builtin(&b, "xor_Int64", NULL, w->Int64, (IrValue *[]){n1, irb_int(&b, w->Int64, -1)}, 2);
    /* (n2 << 8) >>u 8 -> n2 & 0x00ffffffffffffff */
    IrValue *s1 = irb_builtin(&b, "shl_Int64", NULL, w->Int64, (IrValue *[]){n2, irb_int(&b, w->Int64, 8)}, 2);
    IrValue *s2 = irb_builtin(&b, "lshr_Int64", NULL, w->Int64, (IrValue *[]){s1, irb_int(&b, w->Int64, 8)}, 2);
    irb_return(&b, s2);
    return b.f;
}
static bool check_ic_bit_idioms(const IrFunc *a, bool ch) {
    return ch && sc_test_count_bi(a, IR_BI_XOR) == 0 && sc_test_count_bi(a, IR_BI_SHL) == 0 &&
           sc_test_count_bi(a, IR_BI_LSHR) == 0 && sc_test_count_bi(a, IR_BI_AND) == 1 &&
           sc_test_count_bi(a, IR_BI_ADD) == 1;
}

/* 7. InstCombine: trunc(zext(x)) + cmp inversion + impossible mask cmp. */
static IrFunc *build_ic_cast_cmp(World *w, const char *name) {
    const Ty *i8 = sc_int8(w);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(i8, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(i8, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *b8 = b.block->params.items[0];
    IrValue *x  = b.block->params.items[1];
    IrValue *z  = irb_builtin(&b, "zext_Int8_Int64", NULL, w->Int64, &b8, 1);
    IrValue *tr = irb_builtin(&b, "trunc_Int64_Int8", NULL, i8, &z, 1);
    IrValue *m  = irb_builtin(&b, "and_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, 0x0f)}, 2);
    IrValue *im = irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1, (IrValue *[]){m, irb_int(&b, w->Int64, 0x10)}, 2);
    irb_cond_fail(&b, im, "impossible");
    irb_return(&b, tr);
    return b.f;
}
static bool check_ic_cast_cmp(const IrFunc *a, bool ch) {
    return ch && sc_test_count_bi(a, IR_BI_ZEXT) == 0 && sc_test_count_bi(a, IR_BI_TRUNC) == 0 &&
           sc_test_count_op(a, IR_COND_FAIL_OP) == 0;
}

/* 8. InstCombine: tuple-of-extracts identity reconstruction. */
static IrFunc *build_ic_tuple_reconstruct(World *w, const char *name) {
    const Ty *tup_ty = ty_tuple(w->cx, (TyElem[]){
        {.type = w->Int64}, {.type = w->Int64},
    }, 2);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(tup_ty, IR_IN_TRIVIAL)},
        .results = {slot(tup_ty, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *t = b.block->params.items[0];
    IrValue *e0 = irb_elem(&b, t, 0);
    IrValue *e1 = irb_elem(&b, t, 1);
    IrValue *r  = irb_tuple(&b, tup_ty, (IrValue *[]){e0, e1}, 2);
    irb_return(&b, r);
    return b.f;
}
static bool check_ic_tuple_reconstruct(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_TUPLE_OP) == 0 && sc_test_count_op(a, IR_TUPLE_EXTRACT_OP) == 0;
}

static bool sc_validate_verify_only(const char *name, ScBuilder build, uint32_t mask,
                                    bool (*post_check)(const IrFunc *after, bool changed),
                                    TvScalarOptStats *st) {
    World *w = world_new();
    Arena a;
    arena_init(&a, 32u * 1024u);
    IrFunc *before = build(w, "before");
    IrFunc *after  = build(w, "after");
    before->stage = IR_CANONICAL;
    bool ch = false;
    bool ok = ir_verify_func(w->m, before);
    if (!ok) {
        fprintf(stderr, "  [before pre-verify fail in %s: %s]\n",
                name, w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    } else {
        ok = sc_test_run_pass(w, after, ONE_LEVEL_SPEED, mask, &a, &ch);
    }
    if (ok && post_check && !post_check(after, ch)) {
        fprintf(stderr, "  [post-check fail in %s: changed=%d before_insts=%u after_insts=%u]\n",
                name, ch, tv_count_insts(before), tv_count_insts(after));
        ok = false;
    }
    arena_free(&a);
    world_free(w);
    return sc_record(ok, name, st, false);
}

/* 9. SCCP: switch_enum on known enum tag folds to unconditional branch. */
static IrFunc *build_sccp_switch_enum(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *ev = irb_enum(&b, w->Choice, w->case_none, NULL);
    IrBlock *b1 = irb_block(&b), *b2 = irb_block(&b), *b3 = irb_block(&b);
    IrValue *po = irb_param(&b, b1, w->Obj, false, IR_NONE);
    (void)po;
    (void)irb_param(&b, b2, w->Int64, false, IR_NONE);
    IrCase cs[3] = {{.decl = w->case_one}, {.decl = w->case_num}, {.decl = w->case_none}};
    IrBlock *blks[3] = {b1, b2, b3};
    irb_switch_enum(&b, ev, cs, blks, 3);
    irb_at(&b, b1);
    irb_return(&b, irb_int(&b, w->Int64, 11));
    irb_at(&b, b2);
    irb_return(&b, irb_int(&b, w->Int64, 22));
    irb_at(&b, b3);
    irb_return(&b, irb_int(&b, w->Int64, 99));
    return b.f;
}
static bool check_sccp_switch_enum(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_SWITCH_ENUM_OP) == 0;
}

/* 9b. CVP: switch_enum edge tag folds dominated select_enum. */
static IrFunc *build_cvp_enum_tag(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Choice, IR_IN_GUARANTEED)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *ev = b.block->params.items[0];
    IrBlock *b1 = irb_block(&b), *b2 = irb_block(&b), *b3 = irb_block(&b);
    (void)irb_param(&b, b1, w->Obj, false, IR_GUARANTEED);
    (void)irb_param(&b, b2, w->Int64, false, IR_NONE);
    IrCase cs[3] = {{.decl = w->case_one}, {.decl = w->case_num}, {.decl = w->case_none}};
    IrBlock *blks[3] = {b1, b2, b3};
    irb_switch_enum(&b, ev, cs, blks, 3);
    irb_at(&b, b1);
    IrCase scs[3] = {{.decl = w->case_one}, {.decl = w->case_num}, {.is_default = true}};
    IrValue *s1 = irb_inst(&b, IR_SELECT_ENUM_OP,
                           (IrValue *[]){ev, irb_int(&b, w->Int64, 11), irb_int(&b, w->Int64, 22), irb_int(&b, w->Int64, 33)}, 4,
                           &(IrAttrs){.ty = w->Int64, .cases = scs, .case_count = 3}, NULL, 0)->results[0];
    irb_return(&b, s1);
    irb_at(&b, b2);
    irb_return(&b, irb_int(&b, w->Int64, 22));
    irb_at(&b, b3);
    irb_return(&b, irb_int(&b, w->Int64, 33));
    return b.f;
}
static bool check_cvp_enum_tag(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_SELECT_ENUM_OP) == 0;
}

/* 9c. InstCombine: struct-of-extracts identity reconstruction. */
static IrFunc *build_ic_struct_reconstruct(World *w, const char *name) {
    const Dcl *f0 = NULL, *f1 = NULL;
    const Ty *st_ty = tv_trivial_pair_struct(w, "ScPair", w->Int64, &f0, &f1);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(st_ty, IR_IN_TRIVIAL)},
        .results = {slot(st_ty, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *s = b.block->params.items[0];
    IrValue *v0 = irb_field(&b, s, f0);
    IrValue *v1 = irb_field(&b, s, f1);
    IrValue *r = irb_struct(&b, st_ty, (IrValue *[]){v0, v1}, 2);
    irb_return(&b, r);
    return b.f;
}
static bool check_ic_struct_reconstruct(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_STRUCT_OP) == 0 && sc_test_count_op(a, IR_STRUCT_EXTRACT_OP) == 0;
}

/* 9d. GVN: pure load CSE across dominating single-pred block after initializing store. */
static IrFunc *build_gvn_load_cse(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *v = b.block->params.items[0];
    IrValue *cond = b.block->params.items[1];
    IrValue *addr = irb_alloc_stack(&b, w->Int64, NULL);
    irb_store(&b, v, addr, IR_F_TRIVIAL);
    IrValue *l1 = irb_load(&b, addr, IR_F_TRIVIAL);
    IrBlock *t = irb_block(&b), *f = irb_block(&b);
    irb_cond_br(&b, cond, t, f);
    irb_at(&b, t);
    IrValue *l2 = irb_load(&b, addr, IR_F_TRIVIAL);
    IrValue *sum = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){l1, l2}, 2);
    irb_dealloc_stack(&b, addr);
    irb_return(&b, sum);
    irb_at(&b, f);
    irb_dealloc_stack(&b, addr);
    irb_return(&b, l1);
    return b.f;
}
static bool check_gvn_load_cse(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_LOAD_OP) == 1;
}

static IrValue *reload_element(IrB *b, World *w, IrValue *base, IrValue *idx, int shift) {
    if (shift < 0) return irb_index_addr(b, base, idx);
    IrValue *offset = irb_builtin(b, "shl_Int64", NULL, w->Int64,
                                   (IrValue *[]){idx, irb_int(b, w->Int64, shift)}, 2);
    IrInst *ptr = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){base, offset}, 2, NULL, NULL, 0);
    return irb_cast(b, IR_POINTER_TO_ADDRESS_OP, ptr->results[0], w->Int64);
}

static bool test_indexed_reload(TvScalarOptStats *stats) {
    enum { EXCHANGE, REVERSE, SCALED, EQUAL, PARTIAL, OTHER_BASE, CLOBBER, DIFFERENT, BARRIER, REWRITTEN };
    bool all = true;
    for (unsigned mode = EXCHANGE; mode <= REWRITTEN; ++mode) {
        World *w = world_new();
        const Ty *raw = ty_builtin(w->cx, "RawPointer");
        const char *name = one_printf(w->cx->arena, "indexed_reload_%u", mode);
        IrB b = begin(w, name, make_sig(w, &(SigText){
            .rep = IR_REP_THIN,
            .params = {slot(w->Int64, IR_INDIRECT_INOUT), slot(w->Int64, IR_INDIRECT_INOUT),
                       slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                       slot(raw, IR_IN_TRIVIAL)},
            .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
        }), NULL);
        IrValue **p = b.block->params.items;
        int shift = mode == SCALED || mode == PARTIAL ? 3 : -1;
        int other = mode == PARTIAL ? 2 : shift;
        IrValue *base = shift >= 0 ? p[4] : p[0];
        IrValue *second = mode == OTHER_BASE ? p[1] : base;
        IrValue *j = mode == EQUAL ? p[2] : p[3];
        IrValue *a = reload_element(&b, w, base, p[2], shift);
        IrValue *z = reload_element(&b, w, second, j, other);
        IrValue *x = irb_load(&b, a, IR_F_TRIVIAL);
        if (mode == CLOBBER) irb_store(&b, p[3], p[0], IR_F_TRIVIAL);
        IrValue *y = irb_load(&b, z, IR_F_TRIVIAL);
        irb_store(&b, y, a, IR_F_TRIVIAL);
        irb_store(&b, mode == DIFFERENT ? p[2] : x, z, IR_F_TRIVIAL);
        if (mode == BARRIER)
            irb_inst(&b, IR_BUILTIN_OP, (IrValue *[]){p[4], p[4], p[4], p[2], p[3]}, 5,
                     &(IrAttrs){.text = sv_from_cstr("rapid_fp_matvec_FPIEEE64")}, NULL, 0);
        if (mode == REWRITTEN) irb_store(&b, p[3], p[0], IR_F_TRIVIAL);
        IrValue *left_addr = reload_element(&b, w, base, p[2], shift);
        IrValue *right_addr = reload_element(&b, w, second, j, other);
        IrValue *u = irb_load(&b, mode == REVERSE ? right_addr : left_addr, IR_F_TRIVIAL);
        IrValue *v = irb_load(&b, mode == REVERSE ? left_addr : right_addr, IR_F_TRIVIAL);
        IrValue *diff = irb_builtin(&b, "sub_Int64", NULL, w->Int64,
                                    (IrValue *[]){u, v}, 2);
        irb_return(&b, diff);
        Arena arena;
        arena_init(&arena, 32768);
        bool ch = false;
        bool ok = sc_test_run_pass(w, b.f, ONE_LEVEL_SPEED, IR_SCALAR_GVN, &arena, &ch);
        IrValue *left = mode == EQUAL ? x : mode <= SCALED ? y : u;
        IrValue *right = mode >= BARRIER ? v : mode == DIFFERENT ? p[2] : x;
        if (ok) ok = ch && diff->def->operands[0] == (mode == REVERSE ? right : left) &&
                     diff->def->operands[1] == (mode == REVERSE ? left : right) &&
                     sc_test_count_op(b.f, IR_STORE_OP) == 2u + (mode == CLOBBER || mode == REWRITTEN);
        all &= sc_record(ok, name, stats, false);
        arena_free(&arena);
        world_free(w);
    }
    return all;
}

/* 9e. GVN: memory-writing builtin (fp_matvec) must block load CSE across it. */
static IrFunc *build_gvn_no_cse_across_matvec(World *w, const char *name) {
    const Ty *rp = ty_builtin(w->cx, "RawPointer");
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_INDIRECT_INOUT), slot(rp, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *p = b.block->params.items[0];
    IrValue *raw = b.block->params.items[1];
    IrValue *l1 = irb_load(&b, p, IR_F_TRIVIAL);
    IrValue *zero = irb_int(&b, w->Int64, 0);
    (void)irb_inst(&b, IR_BUILTIN_OP,
                   (IrValue *[]){raw, raw, raw, zero, zero}, 5,
                   &(IrAttrs){.text = sv_from_cstr("rapid_fp_matvec_FPIEEE64")}, NULL, 0);
    IrValue *l2 = irb_load(&b, p, IR_F_TRIVIAL);
    IrValue *sum = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){l1, l2}, 2);
    irb_return(&b, sum);
    return b.f;
}
static bool check_gvn_no_cse_across_matvec(const IrFunc *a, bool ch) {
    return !ch && sc_test_count_op(a, IR_LOAD_OP) == 2;
}

/* 10. Reassociate: (a + 1) + (b + 2) + (c - a) -> b + c + 3. */
static IrFunc *build_reassoc_add(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *pa = b.block->params.items[0];
    IrValue *pb = b.block->params.items[1];
    IrValue *pc = b.block->params.items[2];
    IrValue *t1 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){pa, irb_int(&b, w->Int64, 1)}, 2);
    IrValue *t2 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){pb, irb_int(&b, w->Int64, 2)}, 2);
    IrValue *t3 = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){pc, pa}, 2);
    IrValue *s1 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){t1, t2}, 2);
    IrValue *s2 = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){s1, t3}, 2);
    irb_return(&b, s2);
    return b.f;
}
static bool check_reassoc_add(const IrFunc *a, bool ch) {
    return ch && (sc_test_count_bi(a, IR_BI_ADD) + sc_test_count_bi(a, IR_BI_SUB)) <= 2;
}

static IrFunc *build_reassoc_sub(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *v = irb_builtin(&b, "sub_Int64", NULL, w->Int64, (IrValue *[]){irb_int(&b, w->Int64, 8), x}, 2);
    irb_return(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){v, irb_int(&b, w->Int64, 5)}, 2));
    return b.f;
}
static bool check_reassoc_sub(const IrFunc *a, bool ch) {
    return ch && sc_test_count_bi(a, IR_BI_ADD) == 0 && sc_test_count_bi(a, IR_BI_SUB) == 1;
}

/* 11. GVN: dominator-tree cross-block CSE (commutative add + dominating sdiv). */
static IrFunc *build_gvn_dom(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *pa = b.block->params.items[0];
    IrValue *pb = b.block->params.items[1];
    IrValue *pc = b.block->params.items[2];
    IrValue *ab = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){pa, pb}, 2);
    IrValue *dv = irb_builtin(&b, "sdiv_Int64", NULL, w->Int64, (IrValue *[]){pa, pb}, 2);
    IrBlock *bb1 = irb_block(&b), *bb2 = irb_block(&b);
    irb_cond_br(&b, pc, bb1, bb2);

    irb_at(&b, bb1);
    IrValue *ba  = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){pb, pa}, 2);
    IrValue *dv2 = irb_builtin(&b, "sdiv_Int64", NULL, w->Int64, (IrValue *[]){pa, pb}, 2);
    IrValue *r1  = irb_builtin(&b, "xor_Int64", NULL, w->Int64, (IrValue *[]){ba, dv2}, 2);
    irb_return(&b, r1);

    irb_at(&b, bb2);
    IrValue *r2  = irb_builtin(&b, "xor_Int64", NULL, w->Int64, (IrValue *[]){ab, dv}, 2);
    irb_return(&b, r2);
    return b.f;
}
static bool check_gvn_dom(const IrFunc *a, bool ch) {
    return ch && sc_test_count_bi(a, IR_BI_ADD) == 1 && sc_test_count_bi(a, IR_BI_SDIV) == 1;
}

/* 12. CVP: dominating bounds check kills redundant check + range proves add safe. */
static IrFunc *build_cvp_bounds(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *i = b.block->params.items[0];
    IrValue *n = b.block->params.items[1];
    /* Guard 0 <= i < 100 via cond_fail. */
    IrValue *neg = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, irb_int(&b, w->Int64, 0)}, 2);
    irb_cond_fail(&b, neg, "neg");
    IrValue *hi  = irb_builtin(&b, "cmp_sge_Int64", NULL, w->Int1, (IrValue *[]){i, irb_int(&b, w->Int64, 100)}, 2);
    irb_cond_fail(&b, hi, "oob");
    /* Redundant check i < 0 should be eliminated. */
    IrValue *neg2 = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){i, irb_int(&b, w->Int64, 0)}, 2);
    irb_cond_fail(&b, neg2, "neg2");
    /* Checked i + 1 cannot overflow when 0 <= i < 100! */
    const Ty *ov_ty = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int1}}, 2);
    IrValue *ov = irb_inst(&b, IR_BUILTIN_OP,
                           (IrValue *[]){i, irb_int(&b, w->Int64, 1), irb_int(&b, w->Int1, 1)}, 3,
                           &(IrAttrs){.text = sv_make("sadd_with_overflow_Int64", 24)}, &ov_ty, 1)->results[0];
    IrValue *sum = irb_elem(&b, ov, 0);
    IrValue *flg = irb_elem(&b, ov, 1);
    irb_cond_fail(&b, flg, "overflow");
    /* Transitive check: if i < n and n < 50 then i < 50. */
    IrValue *r = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){sum, n}, 2);
    irb_return(&b, r);
    return b.f;
}
static bool check_cvp_bounds(const IrFunc *a, bool ch) {
    /* Only the initial 2 guards should remain (neg2 and overflow eliminated). */
    return ch && sc_test_count_op(a, IR_COND_FAIL_OP) == 2;
}

/* 13. CVP: dominating cmp_ult(i, n) branch kills redundant cmp_uge(i, n) cond_fail. */
static IrFunc *build_cvp_difference(World *w, const char *name, int sign) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *i = b.block->params.items[0];
    IrValue *n = b.block->params.items[1];
    if (sign) {
        IrValue *mask = irb_int(&b, w->Int64, sign > 0 ? 63 : INT64_MIN);
        i = irb_builtin(&b, sign > 0 ? "and_Int64" : "or_Int64", NULL, w->Int64, (IrValue *[]){i, mask}, 2);
    }
    const char *cmp = !sign ? "cmp_ult_Int64" : sign > 0 ? "cmp_slt_Int64" : "cmp_sgt_Int64";
    IrValue *lt = irb_builtin(&b, cmp, NULL, w->Int1, (IrValue *[]){i, n}, 2);
    IrBlock *ok_bb = irb_block(&b), *el_bb = irb_block(&b);
    irb_cond_br(&b, lt, ok_bb, el_bb);
    irb_at(&b, ok_bb);
    if (!sign) {
        IrValue *oob = irb_builtin(&b, "cmp_uge_Int64", NULL, w->Int1, (IrValue *[]){i, n}, 2);
        irb_cond_fail(&b, oob, "oob");
    }
    const Ty *ov_ty = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int1}}, 2);
    const IrAttrs op = {.text = sv_from_cstr(sign ? "ssub_with_overflow_Int64" : "usub_with_overflow_Int64")};
    IrValue *diff = irb_inst(&b, IR_BUILTIN_OP, (IrValue *[]){n, i, irb_int(&b, w->Int1, 1)}, 3,
                             &op, &ov_ty, 1)->results[0];
    irb_cond_fail(&b, irb_elem(&b, diff, 1), "bounded");
    irb_return(&b, irb_elem(&b, diff, 0));
    irb_at(&b, el_bb);
    diff = irb_inst(&b, IR_BUILTIN_OP, (IrValue *[]){n, i, irb_int(&b, w->Int1, 1)}, 3,
                    &op, &ov_ty, 1)->results[0];
    irb_cond_fail(&b, irb_elem(&b, diff, 1), "underflow");
    irb_return(&b, irb_elem(&b, diff, 0));
    return b.f;
}
static IrFunc *build_cvp_branch_bounds(World *w, const char *name) { return build_cvp_difference(w, name, 0); }
static IrFunc *build_cvp_positive_rhs(World *w, const char *name) { return build_cvp_difference(w, name, 1); }
static IrFunc *build_cvp_negative_rhs(World *w, const char *name) { return build_cvp_difference(w, name, -1); }
static bool check_cvp_branch_bounds(const IrFunc *a, bool ch) {
    if (!ch || sc_test_count_op(a, IR_COND_FAIL_OP) != 1) return false;
    for (const IrInst *i = a->blocks.items[2]->first; i; i = i->next)
        if (i->op == IR_COND_FAIL_OP) return i->operands[0]->def->op == IR_TUPLE_EXTRACT_OP;
    return false;
}

/* A move can go forwards, backwards or be a no-op. Neither the ordering
 * nor equality follows from the input values having the same type. */
static IrFunc *build_cvp_remainder(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0], *d = b.block->params.items[1];
    IrValue *zero = irb_int(&b, w->Int64, 0);
    IrValue *neg = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){d, zero}, 2);
    irb_cond_fail(&b, neg, "negative divisor");
    IrValue *r = irb_builtin(&b, "urem_Int64", NULL, w->Int64, (IrValue *[]){x, d}, 2);
    irb_cond_fail(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){r, zero}, 2), "negative");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sle_Int64", NULL, w->Int1, (IrValue *[]){d, r}, 2), "upper");
    irb_return(&b, r);
    return b.f;
}

static bool check_cvp_remainder(const IrFunc *f, bool changed) {
    return changed && sc_test_count_op(f, IR_COND_FAIL_OP) == 1 && sc_test_count_bi(f, IR_BI_UREM) == 1;
}

static IrFunc *build_cvp_unbounded_divisor(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0], *d = b.block->params.items[1];
    IrValue *r = irb_builtin(&b, "urem_Int64", NULL, w->Int64, (IrValue *[]){x, d}, 2);
    irb_cond_fail(&b, irb_builtin(&b, "cmp_uge_Int64", NULL, w->Int1, (IrValue *[]){r, d}, 2), "unsigned");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sge_Int64", NULL, w->Int1, (IrValue *[]){r, d}, 2), "signed");
    irb_return(&b, r);
    return b.f;
}

static IrFunc *build_cvp_mask_shift(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *zero = irb_int(&b, w->Int64, 0), *one = irb_int(&b, w->Int64, 1);
    IrValue *n = irb_builtin(&b, "and_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, 63)}, 2);
    IrValue *p = irb_builtin(&b, "shl_Int64", NULL, w->Int64, (IrValue *[]){one, n}, 2);
    irb_cond_fail(&b, irb_builtin(&b, "cmp_eq_Int64", NULL, w->Int1, (IrValue *[]){p, zero}, 2), "zero");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){p, zero}, 2), "sign bit");
    irb_return(&b, p);
    return b.f;
}

static bool check_cvp_mask_shift(const IrFunc *f, bool changed) {
    return changed && sc_test_count_op(f, IR_COND_FAIL_OP) == 1;
}

static IrFunc *build_cvp_move_direction(World *w, const char *name) {
    const Ty *ptr = ty_builtin(w->cx, "RawPointer");
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(ptr, IR_IN_TRIVIAL), slot(ptr, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *pair[] = {b.block->params.items[0], b.block->params.items[1]};
    IrBlock *front = irb_block(&b), *rest = irb_block(&b);
    IrBlock *same = irb_block(&b), *back = irb_block(&b);
    irb_cond_br(&b, irb_builtin(&b, "cmp_ult_RawPointer", NULL, w->Int1, pair, 2), front, rest);
    irb_at(&b, front);
    irb_return(&b, irb_int(&b, w->Int64, 1));
    irb_at(&b, rest);
    irb_cond_br(&b, irb_builtin(&b, "cmp_eq_RawPointer", NULL, w->Int1, pair, 2), same, back);
    irb_at(&b, same);
    irb_return(&b, irb_int(&b, w->Int64, 0));
    irb_at(&b, back);
    irb_return(&b, irb_int(&b, w->Int64, -1));
    return b.f;
}

static bool check_cvp_move_direction(const IrFunc *f, bool changed) {
    (void)changed;
    return sc_test_count_op(f, IR_COND_BR_OP) == 2 && sc_test_count_op(f, IR_RETURN_OP) == 3;
}

/* 14. BDCE: redundant low-byte mask before lshr_Int64(_, 8) is eliminated. */
static IrFunc *build_bdce_mask(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *m = irb_builtin(&b, "and_Int64", NULL, w->Int64,
                             (IrValue *[]){x, irb_int(&b, w->Int64, (int64_t)UINT64_C(0xFFFFFFFFFFFFFF00))}, 2);
    IrValue *t = irb_builtin(&b, "lshr_Int64", NULL, w->Int64, (IrValue *[]){m, irb_int(&b, w->Int64, 8)}, 2);
    irb_return(&b, t);
    return b.f;
}
static bool check_bdce_mask(const IrFunc *a, bool ch) {
    return ch && sc_test_count_bi(a, IR_BI_AND) == 0;
}

/* A result outside the demand lattice must preserve its entire input. */
static IrFunc *build_bdce_roundtrip(World *w, const char *name, bool wide) {
    const Ty *mid = ty_builtin(w->cx, wide ? "Int128" : "FPIEEE64");
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *bits = irb_builtin(&b, "and_Int64", NULL, w->Int64,
                                (IrValue *[]){x, irb_int(&b, w->Int64, -256)}, 2);
    IrValue *inc = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                               (IrValue *[]){bits, irb_int(&b, w->Int64, 1)}, 2);
    const char *out = wide ? "zext_Int64_Int128" : "bitcast_Int64_FPIEEE64";
    const char *back = wide ? "trunc_Int128_Int64" : "bitcast_FPIEEE64_Int64";
    IrValue *value = irb_builtin(&b, out, NULL, mid, &inc, 1);
    irb_return(&b, irb_builtin(&b, back, NULL, w->Int64, &value, 1));
    return b.f;
}

static IrFunc *build_bdce_fp_bits(World *w, const char *name) {
    return build_bdce_roundtrip(w, name, false);
}

static IrFunc *build_bdce_wide_bits(World *w, const char *name) {
    return build_bdce_roundtrip(w, name, true);
}

static bool check_bdce_bits(const IrFunc *f, bool changed) {
    return !changed && sc_test_count_bi(f, IR_BI_AND) == 1 && sc_test_count_bi(f, IR_BI_ADD) == 1;
}

/* 15. BDCE: or with high byte shifted out by shl_Int64(_, 8) is eliminated. */
static IrFunc *build_bdce_or_dead_bits(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *o = irb_builtin(&b, "or_Int64", NULL, w->Int64,
                             (IrValue *[]){x, irb_int(&b, w->Int64, (int64_t)UINT64_C(0xFF00000000000000))}, 2);
    IrValue *t = irb_builtin(&b, "shl_Int64", NULL, w->Int64, (IrValue *[]){o, irb_int(&b, w->Int64, 8)}, 2);
    irb_return(&b, t);
    return b.f;
}
static bool check_bdce_or_dead_bits(const IrFunc *a, bool ch) {
    return ch && sc_test_count_bi(a, IR_BI_OR) == 0;
}

/* 17. CVP: SMUL_O and UMUL_O proven safe via 128-bit 4-corner range arithmetic. */
static IrFunc *build_cvp_mul_ov_safe(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *a = b.block->params.items[0];
    IrValue *c = b.block->params.items[1];
    /* Guard -1000 <= a <= 1000 and 0 <= c <= 1000. */
    irb_cond_fail(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){a, irb_int(&b, w->Int64, -1000)}, 2), "a_lo");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){a, irb_int(&b, w->Int64, 1000)}, 2), "a_hi");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){c, irb_int(&b, w->Int64, 0)}, 2), "c_lo");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){c, irb_int(&b, w->Int64, 1000)}, 2), "c_hi");
    const Ty *ov_ty = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int1}}, 2);
    IrValue *sm = irb_inst(&b, IR_BUILTIN_OP,
                           (IrValue *[]){a, c, irb_int(&b, w->Int1, 1)}, 3,
                           &(IrAttrs){.text = sv_make("smul_with_overflow_Int64", 24)}, &ov_ty, 1)->results[0];
    IrValue *sv = irb_elem(&b, sm, 0);
    irb_cond_fail(&b, irb_elem(&b, sm, 1), "smul_ov");
    IrValue *um = irb_inst(&b, IR_BUILTIN_OP,
                           (IrValue *[]){c, c, irb_int(&b, w->Int1, 1)}, 3,
                           &(IrAttrs){.text = sv_make("umul_with_overflow_Int64", 24)}, &ov_ty, 1)->results[0];
    IrValue *uv = irb_elem(&b, um, 0);
    irb_cond_fail(&b, irb_elem(&b, um, 1), "umul_ov");
    irb_return(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){sv, uv}, 2));
    return b.f;
}
static bool check_cvp_mul_ov_safe(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_COND_FAIL_OP) == 4;
}

/* 18. CVP: INT_MIN * -1 MUST NOT be folded away! */
static IrFunc *build_cvp_int_min_mul_m1(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *a = b.block->params.items[0];
    IrValue *c = b.block->params.items[1];
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){a, irb_int(&b, w->Int64, -1)}, 2), "a_hi");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){c, irb_int(&b, w->Int64, -1)}, 2), "c_lo");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){c, irb_int(&b, w->Int64, 1)}, 2), "c_hi");
    const Ty *ov_ty = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int1}}, 2);
    IrValue *sm = irb_inst(&b, IR_BUILTIN_OP,
                           (IrValue *[]){a, c, irb_int(&b, w->Int1, 1)}, 3,
                           &(IrAttrs){.text = sv_make("smul_with_overflow_Int64", 24)}, &ov_ty, 1)->results[0];
    IrValue *sv = irb_elem(&b, sm, 0);
    irb_cond_fail(&b, irb_elem(&b, sm, 1), "smul_ov");
    irb_return(&b, sv);
    return b.f;
}
static bool check_cvp_int_min_mul_m1(const IrFunc *a, bool ch) {
    (void)ch;
    return sc_test_count_op(a, IR_COND_FAIL_OP) == 4;
}

/* 19. CVP: diamond merge union hull range proves post-join check redundant. */
static IrFunc *build_cvp_diamond_range(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *cond = b.block->params.items[0];
    IrValue *x = b.block->params.items[1];
    IrBlock *t = irb_block(&b), *f = irb_block(&b), *join = irb_block(&b);
    irb_cond_br(&b, cond, t, f);
    irb_at(&b, t);
    irb_cond_fail(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){x, irb_int(&b, w->Int64, 0)}, 2), "t_lo");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sge_Int64", NULL, w->Int1, (IrValue *[]){x, irb_int(&b, w->Int64, 10)}, 2), "t_hi");
    irb_br(&b, join, NULL, 0);
    irb_at(&b, f);
    irb_cond_fail(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){x, irb_int(&b, w->Int64, 5)}, 2), "f_lo");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sge_Int64", NULL, w->Int1, (IrValue *[]){x, irb_int(&b, w->Int64, 20)}, 2), "f_hi");
    irb_br(&b, join, NULL, 0);
    irb_at(&b, join);
    /* Union hull is [0, 19]: x < 0 and x >= 20 are both impossible! */
    irb_cond_fail(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){x, irb_int(&b, w->Int64, 0)}, 2), "j_lo");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sge_Int64", NULL, w->Int1, (IrValue *[]){x, irb_int(&b, w->Int64, 20)}, 2), "j_hi");
    irb_return(&b, x);
    return b.f;
}
static bool check_cvp_diamond_range(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_COND_FAIL_OP) == 4;
}

/* 20. CVP: loop backedge MUST NOT leak entry range (iv == 0) into loop header. */
static IrFunc *build_cvp_backedge_no_leak(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *n = b.block->params.items[0];
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_b = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    IrValue *z = irb_int(&b, w->Int64, 0);
    irb_br(&b, hdr, &z, 1);
    irb_at(&b, hdr);
    /* iv is 0 on entry, but 1,2,... on backedge! cmp_sgt(iv, 0) MUST stay alive! */
    IrValue *gt0 = irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){iv, z}, 2);
    irb_cond_fail(&b, gt0, "must_keep");
    IrValue *lt = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){iv, n}, 2);
    irb_cond_br(&b, lt, body, exit_b);
    irb_at(&b, body);
    IrValue *nxt = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){iv, irb_int(&b, w->Int64, 1)}, 2);
    irb_br(&b, hdr, &nxt, 1);
    irb_at(&b, exit_b);
    irb_return(&b, iv);
    return b.f;
}
static bool check_cvp_backedge_no_leak(const IrFunc *a, bool ch) {
    (void)ch;
    return sc_test_count_op(a, IR_COND_FAIL_OP) == 1;
}

/* 21. CVP + KnownBits: redundant masks & trailing-zero checks from shl/add/lshr. */
static IrFunc *build_cvp_known_bits(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *x = b.block->params.items[0];
    IrValue *y = b.block->params.items[1];
    IrValue *sx = irb_builtin(&b, "shl_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, 3)}, 2);
    IrValue *sy = irb_builtin(&b, "shl_Int64", NULL, w->Int64, (IrValue *[]){y, irb_int(&b, w->Int64, 3)}, 2);
    IrValue *sum = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){sx, sy}, 2);
    /* Low 3 bits of sum are known 0 -> sum & 7 == 0 and cond_fail(cmp_ne(sum & 7, 0)) folds! */
    IrValue *m = irb_builtin(&b, "and_Int64", NULL, w->Int64, (IrValue *[]){sum, irb_int(&b, w->Int64, 7)}, 2);
    IrValue *bad = irb_builtin(&b, "cmp_ne_Int64", NULL, w->Int1, (IrValue *[]){m, irb_int(&b, w->Int64, 0)}, 2);
    irb_cond_fail(&b, bad, "aligned");
    /* Sign bit of lshr(x, 1) is known 0 -> cmp_slt(lshr(x, 1), 0) is always 0! */
    IrValue *ls = irb_builtin(&b, "lshr_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, 1)}, 2);
    IrValue *neg = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){ls, irb_int(&b, w->Int64, 0)}, 2);
    irb_cond_fail(&b, neg, "nonneg");
    irb_return(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){sum, ls}, 2));
    return b.f;
}
static bool check_cvp_known_bits(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_COND_FAIL_OP) == 0 && sc_test_count_bi(a, IR_BI_AND) == 0;
}

/* 22. CVP interval arithmetic: add/mul/ashr/zext/sext/urem chain proves overflow safe. */
static IrFunc *build_cvp_interval_arith(World *w, const char *name) {
    const Ty *i8 = sc_int8(w);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(i8, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *b8 = b.block->params.items[0];
    IrValue *x  = b.block->params.items[1];
    IrValue *zx = irb_builtin(&b, "zext_Int8_Int64", NULL, w->Int64, &b8, 1); /* [0, 255] */
    IrValue *rm = irb_builtin(&b, "urem_Int64", NULL, w->Int64, (IrValue *[]){x, irb_int(&b, w->Int64, 100)}, 2); /* [0, 99] */
    IrValue *p  = irb_builtin(&b, "mul_Int64", NULL, w->Int64, (IrValue *[]){zx, rm}, 2); /* [0, 25245] */
    IrValue *q  = irb_builtin(&b, "sdiv_Int64", NULL, w->Int64, (IrValue *[]){p, irb_int(&b, w->Int64, 5)}, 2); /* [0, 5049] */
    IrValue *sh = irb_builtin(&b, "shl_Int64", NULL, w->Int64, (IrValue *[]){q, irb_int(&b, w->Int64, 2)}, 2); /* [0, 20196] */
    IrValue *neg = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){sh, irb_int(&b, w->Int64, 0)}, 2);
    irb_cond_fail(&b, neg, "neg");
    IrValue *hi  = irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){sh, irb_int(&b, w->Int64, 30000)}, 2);
    irb_cond_fail(&b, hi, "hi");
    irb_return(&b, sh);
    return b.f;
}
static bool check_cvp_interval_arith(const IrFunc *a, bool ch) {
    return ch && sc_test_count_op(a, IR_COND_FAIL_OP) == 0;
}

/* 23. Cross-block DivRemPairs: dominating sdiv replaces dominated srem with a - q * d. */
static IrFunc *build_divrem_pairs_dom(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *a = b.block->params.items[0];
    IrValue *d = b.block->params.items[1];
    IrValue *c = b.block->params.items[2];
    IrValue *q = irb_builtin(&b, "sdiv_Int64", NULL, w->Int64, (IrValue *[]){a, d}, 2);
    IrBlock *t = irb_block(&b), *f = irb_block(&b);
    irb_cond_br(&b, c, t, f);
    irb_at(&b, t);
    IrValue *r = irb_builtin(&b, "srem_Int64", NULL, w->Int64, (IrValue *[]){a, d}, 2);
    irb_return(&b, irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){q, r}, 2));
    irb_at(&b, f);
    irb_return(&b, q);
    return b.f;
}
static bool check_divrem_pairs_dom(const IrFunc *a, bool ch) {
    return ch && sc_test_count_bi(a, IR_BI_SDIV) == 1 && sc_test_count_bi(a, IR_BI_SREM) == 0 &&
           sc_test_count_bi(a, IR_BI_MUL) == 1;
}

/* 24. Negative DivRemPairs: non-dominating sdiv in sibling branch MUST NOT replace srem. */
static IrFunc *build_divrem_pairs_nodom(World *w, const char *name) {
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *a = b.block->params.items[0];
    IrValue *d = b.block->params.items[1];
    IrValue *c = b.block->params.items[2];
    IrBlock *t = irb_block(&b), *f = irb_block(&b);
    irb_cond_br(&b, c, t, f);
    irb_at(&b, t);
    IrValue *q = irb_builtin(&b, "sdiv_Int64", NULL, w->Int64, (IrValue *[]){a, d}, 2);
    irb_return(&b, q);
    irb_at(&b, f);
    IrValue *r = irb_builtin(&b, "srem_Int64", NULL, w->Int64, (IrValue *[]){a, d}, 2);
    irb_return(&b, r);
    return b.f;
}
static bool check_divrem_pairs_nodom(const IrFunc *a, bool ch) {
    (void)ch;
    return sc_test_count_bi(a, IR_BI_SDIV) == 1 && sc_test_count_bi(a, IR_BI_SREM) == 1;
}

/* Planted-bug: dropping smul_with_overflow check when INT_MIN * -1 is possible! */
static bool test_planted_drop_int_min_mul(TvScalarOptStats *st) {
    World *w = world_new();
    IrFunc *before = build_cvp_int_min_mul_m1(w, "p_mul_b");
    IrB b = begin(w, "p_mul_a", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *a = b.block->params.items[0];
    IrValue *c = b.block->params.items[1];
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){a, irb_int(&b, w->Int64, -1)}, 2), "a_hi");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){c, irb_int(&b, w->Int64, -1)}, 2), "c_lo");
    irb_cond_fail(&b, irb_builtin(&b, "cmp_sgt_Int64", NULL, w->Int1, (IrValue *[]){c, irb_int(&b, w->Int64, 1)}, 2), "c_hi");
    irb_return(&b, irb_builtin(&b, "mul_Int64", NULL, w->Int64, (IrValue *[]){a, c}, 2));
    before->stage = IR_CANONICAL;
    b.f->stage = IR_CANONICAL;
    TvResult res = tv_validate_with(w, before, b.f, 16, 32, 0x106, TV_F_OPT_DEFAULT);
    world_free(w);
    return sc_record(!res.ok, "drop_int_min_mul_ov", st, true);
}

/* 16. -Onone guard: ir_opt_scalar_pass_with must be a strict no-op at -Onone. */
static bool test_onone_noop(TvScalarOptStats *st) {
    World *w = world_new();
    Arena a;
    arena_init(&a, 16u * 1024u);
    IrFunc *f = build_ic_bit_idioms(w, "onone_test");
    bool ch = false;
    bool ok = sc_test_run_pass(w, f, ONE_LEVEL_NONE, IR_SCALAR_ALL, &a, &ch) && !ch;
    arena_free(&a);
    world_free(w);
    return sc_record(ok, "onone_noop", st, false);
}

/* ---- Planted-bug negative tests (tv_validate_with must reject every one!) ---- */

static bool test_planted_drop_div_trap(TvScalarOptStats *st) {
    World *w = world_new();
    IrFunc *before = build_trap_div0(w, "p_before");
    IrB b = begin(w, "p_after", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    irb_return(&b, b.block->params.items[0]);
    before->stage = IR_CANONICAL;
    b.f->stage = IR_CANONICAL;
    TvResult r = tv_validate_with(w, before, b.f, 16, 16, 0x101, TV_F_OPT_DEFAULT);
    world_free(w);
    return sc_record(!r.ok, "drop_div0_trap", st, true);
}

static bool test_planted_fold_int_min(TvScalarOptStats *st) {
    World *w = world_new();
    IrFunc *before = build_trap_int_min(w, "p_before2");
    IrB b = begin(w, "p_after2", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    irb_return(&b, irb_int(&b, w->Int64, INT64_MIN));
    before->stage = IR_CANONICAL;
    b.f->stage = IR_CANONICAL;
    TvResult r = tv_validate_with(w, before, b.f, 16, 16, 0x102, TV_F_OPT_DEFAULT);
    world_free(w);
    return sc_record(!r.ok, "fold_int_min_div_m1", st, true);
}

static bool test_planted_drop_cond_fail(TvScalarOptStats *st) {
    World *w = world_new();
    IrFunc *before = build_cvp_bounds(w, "p_before3");
    IrB b = begin(w, "p_after3", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *i = b.block->params.items[0];
    IrValue *n = b.block->params.items[1];
    IrValue *s = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){i, irb_int(&b, w->Int64, 1)}, 2);
    IrValue *r = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){s, n}, 2);
    irb_return(&b, r);
    before->stage = IR_CANONICAL;
    b.f->stage = IR_CANONICAL;
    TvResult res = tv_validate_with(w, before, b.f, 16, 32, 0x103, TV_F_OPT_DEFAULT);
    world_free(w);
    return sc_record(!res.ok, "drop_live_cond_fail", st, true);
}

static bool test_planted_bad_sdiv_to_ashr(TvScalarOptStats *st) {
    World *w = world_new();
    IrB bb = begin(w, "p_before4", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    irb_return(&bb, irb_builtin(&bb, "sdiv_Int64", NULL, w->Int64,
                                (IrValue *[]){bb.block->params.items[0], irb_int(&bb, w->Int64, 2)}, 2));
    IrB ba = begin(w, "p_after4", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    }), NULL);
    irb_return(&ba, irb_builtin(&ba, "ashr_Int64", NULL, w->Int64,
                                (IrValue *[]){ba.block->params.items[0], irb_int(&ba, w->Int64, 1)}, 2));
    bb.f->stage = IR_CANONICAL;
    ba.f->stage = IR_CANONICAL;
    TvResult res = tv_validate_with(w, bb.f, ba.f, 16, 32, 0x104, TV_F_OPT_DEFAULT);
    world_free(w);
    return sc_record(!res.ok, "bad_sdiv2_to_ashr1", st, true);
}

static IrFunc *build_ic_range_and_bit_folds(World *w, const char *name) {
    const Ty *i8 = sc_int8(w);
    const Ty *i1 = w->Int1;
    const Ty *i64 = w->Int64;
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(i8, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL),
                   slot(i64, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL)},
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *ch = b.block->params.items[0];
    IrValue *x = b.block->params.items[1];
    IrValue *y = b.block->params.items[2];
    IrValue *z = b.block->params.items[3];
    /* Unsigned range: ch >= 48 && ch <= 57 -> (ch - 48) <=u 9. */
    IrValue *ge = irb_builtin(&b, "cmp_uge_Int8", NULL, i1, (IrValue *[]){ch, irb_int(&b, i8, 48)}, 2);
    IrValue *le = irb_builtin(&b, "cmp_ule_Int8", NULL, i1, (IrValue *[]){ch, irb_int(&b, i8, 57)}, 2);
    IrValue *rng = irb_builtin(&b, "and_Int1", NULL, i1, (IrValue *[]){ge, le}, 2);
    /* De Morgan range: ch < 48 || ch > 57 -> (ch - 48) >u 9. */
    IrValue *lt = irb_builtin(&b, "cmp_ult_Int8", NULL, i1, (IrValue *[]){ch, irb_int(&b, i8, 48)}, 2);
    IrValue *gt = irb_builtin(&b, "cmp_ugt_Int8", NULL, i1, (IrValue *[]){ch, irb_int(&b, i8, 57)}, 2);
    IrValue *nrng = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){lt, gt}, 2);
    /* Adjacent eq: ch == 10 || ch == 11 -> (ch - 10) <=u 1. */
    IrValue *e10 = irb_builtin(&b, "cmp_eq_Int8", NULL, i1, (IrValue *[]){ch, irb_int(&b, i8, 10)}, 2);
    IrValue *e11 = irb_builtin(&b, "cmp_eq_Int8", NULL, i1, (IrValue *[]){ch, irb_int(&b, i8, 11)}, 2);
    IrValue *e1011 = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){e10, e11}, 2);
    IrValue *b_or = irb_builtin(&b, "or_Int1", NULL, i1, (IrValue *[]){rng, e1011}, 2);
    IrValue *b_xor = irb_builtin(&b, "xor_Int1", NULL, i1, (IrValue *[]){b_or, nrng}, 2);
    IrValue *b64 = irb_builtin(&b, "zext_Int1_Int64", NULL, i64, &b_xor, 1);
    /* Bit folds: (x & 0xF) | (x & 0xF0), (x | y) ^ (x & y), x ^ (x ^ y), (x & y) ^ (~x & z). */
    IrValue *m1 = irb_builtin(&b, "and_Int64", NULL, i64, (IrValue *[]){x, irb_int(&b, i64, 0xF)}, 2);
    IrValue *m2 = irb_builtin(&b, "and_Int64", NULL, i64, (IrValue *[]){x, irb_int(&b, i64, 0xF0)}, 2);
    IrValue *dm = irb_builtin(&b, "or_Int64", NULL, i64, (IrValue *[]){m1, m2}, 2);
    IrValue *ox = irb_builtin(&b, "or_Int64", NULL, i64, (IrValue *[]){x, y}, 2);
    IrValue *ax = irb_builtin(&b, "and_Int64", NULL, i64, (IrValue *[]){x, y}, 2);
    IrValue *xa = irb_builtin(&b, "xor_Int64", NULL, i64, (IrValue *[]){ox, ax}, 2);
    IrValue *xx = irb_builtin(&b, "xor_Int64", NULL, i64, (IrValue *[]){x, y}, 2);
    IrValue *xc = irb_builtin(&b, "xor_Int64", NULL, i64, (IrValue *[]){x, xx}, 2);
    IrValue *nx = irb_builtin(&b, "xor_Int64", NULL, i64, (IrValue *[]){x, irb_int(&b, i64, ~UINT64_C(0))}, 2);
    IrValue *xy = irb_builtin(&b, "and_Int64", NULL, i64, (IrValue *[]){x, y}, 2);
    IrValue *nxz = irb_builtin(&b, "and_Int64", NULL, i64, (IrValue *[]){nx, z}, 2);
    IrValue *mux = irb_builtin(&b, "xor_Int64", NULL, i64, (IrValue *[]){xy, nxz}, 2);
    IrValue *r0 = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){dm, xa}, 2);
    IrValue *r1 = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){xc, mux}, 2);
    IrValue *r2 = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){r0, r1}, 2);
    irb_return(&b, irb_builtin(&b, "xor_Int64", NULL, i64, (IrValue *[]){r2, b64}, 2));
    return b.f;
}

static bool check_ic_range_and_bit_folds(const IrFunc *f, bool changed) {
    uint32_t uge = 0, ule = 0, ugt = 0, eq = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_BUILTIN_OP) continue;
            if (i->at.text.len == 12 && memcmp(i->at.text.ptr, "cmp_uge_Int8", 12) == 0) uge++;
            if (i->at.text.len == 12 && memcmp(i->at.text.ptr, "cmp_ule_Int8", 12) == 0) ule++;
            if (i->at.text.len == 12 && memcmp(i->at.text.ptr, "cmp_ugt_Int8", 12) == 0) ugt++;
            if (i->at.text.len == 11 && memcmp(i->at.text.ptr, "cmp_eq_Int8", 11) == 0) eq++;
        }
    }
    return changed && uge == 0 && eq == 0 && ule == 2 && ugt == 1;
}

static bool test_planted_bad_bdce_mask(TvScalarOptStats *st) {
    World *w = world_new();
    const Ty *i8 = sc_int8(w);
    IrB bb = begin(w, "p_before5", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(i8, IR_OUT_TRIVIAL)},
    }), NULL);
    IrValue *m = irb_builtin(&bb, "and_Int64", NULL, w->Int64,
                             (IrValue *[]){bb.block->params.items[0], irb_int(&bb, w->Int64, 0x7F)}, 2);
    irb_return(&bb, irb_builtin(&bb, "trunc_Int64_Int8", NULL, i8, &m, 1));
    IrB ba = begin(w, "p_after5", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(i8, IR_OUT_TRIVIAL)},
    }), NULL);
    irb_return(&ba, irb_builtin(&ba, "trunc_Int64_Int8", NULL, i8, &ba.block->params.items[0], 1));
    bb.f->stage = IR_CANONICAL;
    ba.f->stage = IR_CANONICAL;
    TvResult res = tv_validate_with(w, bb.f, ba.f, 16, 32, 0x105, TV_F_OPT_DEFAULT);
    world_free(w);
    return sc_record(!res.ok, "bad_bdce_drop_7f_mask", st, true);
}

static bool test_fp_bound(unsigned mode, unsigned bits, TvScalarOptStats *stats) {
    enum { SCALED, SWAPPED, NEGATIVE, MASKED, PROJECTED, BOTH_EDGES, FINITE, SUBNORMAL,
           TOO_CLOSE, INFINITE, UNKNOWN, VARIABLE, BAD_SCALE, OVERFLOW, OTHER_FIELD,
           MAYBE_NAN, ONE_EDGE, ZERO_FIELD };
    World *w = world_new();
    Arena arena;
    arena_init(&arena, 32768);
    const Ty *fp = ty_builtin(w->cx, bits == 32 ? "FPIEEE32" : "FPIEEE64");
    const Ty *word = ty_builtin(w->cx, bits == 32 ? "Int32" : "Int64");
    const Dcl *f0 = NULL, *f1 = NULL;
    bool boxed = mode == PROJECTED || mode == FINITE || mode == OTHER_FIELD;
    const Ty *ty = boxed ? tv_trivial_pair_struct(w, "ScFloatPair", fp, &f0, &f1) : fp;
    IrB b = begin(w, "fp_bound", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(fp, IR_IN_TRIVIAL),
            slot(w->Int1, IR_IN_TRIVIAL)}, .results = {slot(w->Int1, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *entry = b.block, *join = irb_block(&b);
    IrValue *arg = irb_param(&b, join, ty, false, IR_NONE);
    IrValue *x = entry->params.items[0], *y = entry->params.items[1], *c = entry->params.items[2];
    unsigned shift = bits == 32 ? 23 : 52;
    uint64_t bias = bits == 32 ? 127 : 1023, inf = (2 * bias + 1) << shift;
    uint64_t sign = UINT64_C(1) << (bits - 1);
    const char *cvt = one_printf(w->cx->arena, "uitofp_FPIEEE%u", bits);
    const char *as_int = one_printf(w->cx->arena, "bitcast_FPIEEE%u_Int%u", bits, bits);
    const char *bit_and = one_printf(w->cx->arena, "and_Int%u", bits);
    IrValue *a = irb_builtin(&b, cvt, NULL, fp, &x, 1);
    if (mode == MASKED || mode == MAYBE_NAN || boxed) {
        if (mode == MAYBE_NAN) a = y;
        IrValue *z = irb_builtin(&b, as_int, NULL, word, &a, 1);
        IrValue *mask = irb_int(&b, word, inf);
        z = irb_builtin(&b, bit_and, NULL, word, (IrValue *[]){z, mask}, 2);
        const char *as_fp = one_printf(w->cx->arena, "bitcast_Int%u_FPIEEE%u", bits, bits);
        a = irb_builtin(&b, as_fp, NULL, fp, &z, 1);
    }
    uint64_t factor = (bias - shift) << shift;
    if (mode == NEGATIVE) factor |= sign;
    if (mode == BAD_SCALE) ++factor;
    if (mode == OVERFLOW) factor = (2 * bias) << shift;
    IrValue *scale = mode == VARIABLE ? y : irb_float(&b, fp, factor);
    const char *mul = one_printf(w->cx->arena, "fmul_FPIEEE%u", bits);
    IrValue *pair[] = {mode == SWAPPED ? scale : a, mode == SWAPPED ? a : scale};
    a = irb_builtin(&b, mul, NULL, fp, pair, 2);
    IrValue *alt = irb_float(&b, fp, mode == INFINITE ? inf : UINT64_C(1) << shift);
    if (mode == UNKNOWN || mode == ONE_EDGE) alt = y;
    if (mode == SUBNORMAL) alt = irb_builtin(&b, mul, NULL, fp, (IrValue *[]){alt, scale}, 2);
    if (boxed) {
        a = irb_struct(&b, ty, (IrValue *[]){a, y}, 2);
        alt = irb_struct(&b, ty, (IrValue *[]){alt, y}, 2);
    }
    if (mode == BOTH_EDGES || mode == ONE_EDGE) {
        IrSucc es[] = {{.block = join, .first = 1, .count = 1}, {.block = join, .first = 2, .count = 1}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){c, a, alt}, 3,
                 &(IrAttrs){.succs = es, .succ_count = 2}, NULL, 0);
    } else {
        IrBlock *yes = irb_block(&b), *no = irb_block(&b);
        irb_cond_br(&b, c, yes, no);
        irb_at(&b, yes);
        irb_br(&b, join, &a, 1);
        irb_at(&b, no);
        irb_br(&b, join, &alt, 1);
    }
    irb_at(&b, join);
    if (boxed) arg = irb_field(&b, arg, mode == OTHER_FIELD ? f1 : f0);
    IrValue *check;
    if (mode == FINITE || mode == ZERO_FIELD) {
        IrValue *raw = irb_builtin(&b, as_int, NULL, word, &arg, 1);
        const char *shr = one_printf(w->cx->arena, "lshr_Int%u", bits);
        IrValue *hi = irb_builtin(&b, shr, NULL, word, (IrValue *[]){raw, irb_int(&b, word, shift)}, 2);
        IrValue *mask = irb_int(&b, word, 2 * bias + 1);
        IrValue *field = irb_builtin(&b, bit_and, NULL, word, (IrValue *[]){hi, mask}, 2);
        const char *cmp = one_printf(w->cx->arena, "cmp_%s_Int%u", mode == FINITE ? "ult" : "eq", bits);
        IrValue *rhs = mode == FINITE ? mask : irb_int(&b, word, 0);
        check = irb_builtin(&b, cmp, NULL, w->Int1, (IrValue *[]){field, rhs}, 2);
    } else {
        const char *cmp = one_printf(w->cx->arena, "fcmp_olt_FPIEEE%u", bits);
        uint64_t edge = ((bias + 64 - shift) << shift) + (mode != TOO_CLOSE);
        IrValue *rhs = irb_float(&b, fp, edge);
        check = irb_builtin(&b, cmp, NULL, w->Int1, (IrValue *[]){arg, rhs}, 2);
    }
    irb_return(&b, check);
    bool change = false;
    bool ok = sc_test_run_pass(w, b.f, ONE_LEVEL_SPEED, IR_SCALAR_INSTCOMBINE, &arena, &change);
    IrValue *r = join->last->operands[0];
    if (mode < TOO_CLOSE)
        ok = ok && change && r->def && r->def->op == IR_INTEGER_LITERAL_OP && sv_eq_cstr(r->def->at.text, "1");
    else ok = ok && r == check;
    if (!ok) fprintf(stderr, "FAIL fp bound mode %u width %u\n", mode, bits);
    arena_free(&arena);
    world_free(w);
    return sc_record(ok, "fp_bound", stats, false);
}

static bool test_fp_step(unsigned mode, unsigned bits, TvScalarOptStats *stats) {
    enum { LOWER, UPPER, FINITE, SWAP, UNSIGNED, SIGNED_EDGE, ROUNDED, VARIABLE,
           POSITIVE_STEP, LOGICAL, DIFFERENT, UNKNOWN, OFFSET, SMALL_SHIFT, SUBTRACT };
    World *w = world_new();
    Arena arena;
    arena_init(&arena, 32768);
    const Ty *fp = ty_builtin(w->cx, bits == 32 ? "FPIEEE32" : "FPIEEE64");
    const Ty *word = ty_builtin(w->cx, bits == 32 ? "Int32" : "Int64");
    IrB b = begin(w, "fp_step", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(w->Int64, IR_IN_TRIVIAL), slot(fp, IR_IN_TRIVIAL),
                                    slot(word, IR_IN_TRIVIAL)}, .results = {slot(w->Int1, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *entry = b.block;
    IrValue *x = entry->params.items[0], *y = entry->params.items[1], *z = entry->params.items[2];
    const char *cvt = one_printf(w->cx->arena, "%s_FPIEEE%u", mode == UNSIGNED ? "uitofp" : "sitofp", bits);
    const char *as_int = one_printf(w->cx->arena, "bitcast_FPIEEE%u_Int%u", bits, bits);
    const char *as_fp = one_printf(w->cx->arena, "bitcast_Int%u_FPIEEE%u", bits, bits);
    const char *shr = one_printf(w->cx->arena, "%s_Int%u", mode == LOGICAL ? "lshr" : "ashr", bits);
    const char *bit_or = one_printf(w->cx->arena, "or_Int%u", bits);
    const char *add = one_printf(w->cx->arena, "%s_Int%u", mode == SUBTRACT ? "sub" : "add", bits);
    IrValue *v = mode == UNKNOWN ? y : irb_builtin(&b, cvt, NULL, fp, &x, 1);
    IrValue *raw = irb_builtin(&b, as_int, NULL, word, &v, 1);
    IrValue *s = irb_int(&b, word, bits - 1 - (mode == SMALL_SHIFT));
    IrValue *hi = irb_builtin(&b, shr, NULL, word, (IrValue *[]){mode == DIFFERENT ? z : raw, s}, 2);
    IrValue *one = irb_int(&b, word, mode == OFFSET ? 2 : 1);
    IrValue *step = irb_builtin(&b, bit_or, NULL, word, (IrValue *[]){hi, one}, 2);
    if (mode == VARIABLE) step = z;
    if (mode == POSITIVE_STEP) step = one;
    IrValue *args[] = {mode == SWAP ? step : raw, mode == SWAP ? raw : step};
    IrValue *sum = irb_builtin(&b, add, NULL, word, args, 2);
    IrValue *a = irb_builtin(&b, as_fp, NULL, fp, &sum, 1);
    uint64_t sign = UINT64_C(1) << (bits - 1);
    uint64_t inf = bits == 32 ? UINT64_C(0x7f800000) : UINT64_C(0x7ff0000000000000);
    uint64_t end = bits == 32 ? UINT64_C(0x5f000000) : UINT64_C(0x43e0000000000000);
    bool positive = mode == UPPER || mode == FINITE || mode == ROUNDED || mode == SIGNED_EDGE;
    uint64_t edge = positive ? end + (mode == UPPER ? 2 : mode == ROUNDED) : sign + end + 1;
    IrValue *rhs = irb_float(&b, fp, mode == FINITE ? inf : edge);
    const char *cmp = one_printf(w->cx->arena, "fcmp_olt_FPIEEE%u", bits);
    IrValue *operands[] = {positive ? a : rhs, positive ? rhs : a};
    IrValue *check = irb_builtin(&b, cmp, NULL, w->Int1, operands, 2);
    irb_return(&b, check);
    bool change = false;
    bool ok = sc_test_run_pass(w, b.f, ONE_LEVEL_SPEED, IR_SCALAR_INSTCOMBINE, &arena, &change);
    IrValue *r = entry->last->operands[0];
    if (mode < SIGNED_EDGE)
        ok = ok && change && r->def && r->def->op == IR_INTEGER_LITERAL_OP && sv_eq_cstr(r->def->at.text, "1");
    else ok = ok && r == check;
    if (!ok) fprintf(stderr, "FAIL fp step mode %u width %u\n", mode, bits);
    arena_free(&arena);
    world_free(w);
    return sc_record(ok, "fp_step", stats, false);
}

static bool test_integer_fp(unsigned mode, unsigned bits, TvScalarOptStats *stats) {
    enum { ADD, LITERAL, CAST, NEG_ZERO, ARBITRARY, NONZERO, LESS, GREATER, NEGATIVE,
           REVERSE, EQUAL, DIFFERENT, LARGE, LIMIT, NAN_BITS, UNORDERED, FLOAT_IN };
    World *w = world_new();
    Arena arena;
    arena_init(&arena, 32768);
    const Ty *fp = ty_builtin(w->cx, bits == 32 ? "FPIEEE32" : "FPIEEE64");
    const Ty *word = ty_builtin(w->cx, bits == 32 ? "Int32" : "Int64");
    const Ty *src = mode == ARBITRARY || mode == FLOAT_IN ? fp : w->Int64;
    bool add = mode < LESS;
    IrB b = begin(w, "integer_fp", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(src, IR_IN_TRIVIAL)},
        .results = {slot(add ? fp : w->Int1, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *entry = b.block;
    IrValue *v = entry->params.items[0];
    if (src != fp) {
        const char *cvt = one_printf(w->cx->arena, "%s_FPIEEE%u", mode & 1 ? "uitofp" : "sitofp", bits);
        v = irb_builtin(&b, cvt, NULL, fp, &v, 1);
    }
    uint64_t sign = UINT64_C(1) << (bits - 1);
    uint64_t inf = bits == 32 ? UINT64_C(0x7f800000) : UINT64_C(0x7ff0000000000000);
    uint64_t end = bits == 32 ? UINT64_C(0x5f800000) : UINT64_C(0x43f0000000000000);
    uint64_t raw = add ? 0 : inf;
    if (mode == NEGATIVE || mode == NEG_ZERO) raw |= sign;
    if (mode == LARGE || mode == LIMIT) raw = end + (mode == LARGE);
    if (mode == NAN_BITS || mode == NONZERO) ++raw;
    IrValue *c;
    if (mode == LITERAL) {
        const char *name = one_printf(w->cx->arena, "itofp_with_overflow_IntLiteral_FPIEEE%u", bits);
        IrValue *z = irb_int(&b, ty_builtin(w->cx, "IntLiteral"), 0);
        c = irb_builtin(&b, name, NULL, fp, &z, 1);
    } else if (mode == CAST || mode == REVERSE) {
        const char *name = one_printf(w->cx->arena, "bitcast_Int%u_FPIEEE%u", bits, bits);
        IrValue *z = irb_int(&b, word, raw);
        c = irb_builtin(&b, name, NULL, fp, &z, 1);
    } else c = irb_float(&b, fp, raw);
    const char *op = add ? "fadd" : mode == GREATER ? "fcmp_oge" : mode == NEGATIVE ? "fcmp_ogt" :
                     mode == EQUAL ? "fcmp_oeq" : mode == DIFFERENT ? "fcmp_one" :
                     mode == UNORDERED ? "fcmp_ult" : mode == LARGE ? "fcmp_ole" : "fcmp_olt";
    const char *fn = one_printf(w->cx->arena, "%s_FPIEEE%u", op, bits);
    bool reverse = mode == REVERSE || mode == LITERAL;
    IrValue *args[] = {reverse ? c : v, reverse ? v : c};
    IrValue *check = irb_builtin(&b, fn, NULL, add ? fp : w->Int1, args, 2);
    irb_return(&b, check);
    bool change = false;
    bool ok = sc_test_run_pass(w, b.f, ONE_LEVEL_SPEED, IR_SCALAR_INSTCOMBINE, &arena, &change);
    IrValue *r = entry->last->operands[0];
    if (mode <= CAST) ok = ok && change && r == v && !sc_test_count_bi(b.f, IR_BI_LIT_TO_FP);
    else if (mode >= LESS && mode <= LARGE) {
        bool value = mode != GREATER && mode != REVERSE && mode != EQUAL;
        ok = ok && change && r->def && r->def->op == IR_INTEGER_LITERAL_OP &&
             sv_eq_cstr(r->def->at.text, value ? "1" : "0");
    } else ok = ok && r == check;
    if (!ok) fprintf(stderr, "FAIL integer_fp mode %u width %u\n", mode, bits);
    arena_free(&arena);
    world_free(w);
    return sc_record(ok, "integer_fp", stats, false);
}

static bool test_exponent(unsigned mode, unsigned bits, TvScalarOptStats *stats) {
    enum { FINITE, NONFINITE, BOUNDED, ZERO, NORMAL, INPUT, FRACTION, PARTIAL, VARYING, WIDE };
    World *w = world_new();
    Arena arena;
    arena_init(&arena, 32768);
    const Ty *fp = ty_builtin(w->cx, bits == 32 ? "FPIEEE32" : "FPIEEE64");
    const Ty *word = ty_builtin(w->cx, bits == 32 ? "Int32" : "Int64");
    const Ty *src = mode == INPUT ? fp : mode == WIDE ? ty_builtin(w->cx, "Int128") : w->Int64;
    IrB b = begin(w, "exponent", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(src, IR_IN_TRIVIAL)}, .results = {slot(w->Int1, IR_OUT_TRIVIAL)}
    }), NULL);
    IrBlock *entry = b.block;
    IrValue *v = entry->params.items[0];
    if (mode != INPUT) {
        const char *cvt = one_printf(w->cx->arena, "%s_FPIEEE%u", mode & 1 ? "uitofp" : "sitofp", bits);
        v = irb_builtin(&b, cvt, NULL, fp, &v, 1);
    }
    const char *cast = one_printf(w->cx->arena, "bitcast_FPIEEE%u_Int%u", bits, bits);
    IrValue *raw = irb_builtin(&b, cast, NULL, word, &v, 1);
    unsigned bias = bits == 32 ? 127 : 1023, width = bits == 32 ? 23 : 52;
    IrValue *shift = irb_int(&b, word, width - (mode == FRACTION));
    IrValue *mask = irb_int(&b, word, 2 * bias + (mode != PARTIAL));
    const char *shr = one_printf(w->cx->arena, "lshr_Int%u", bits);
    const char *bit_and = one_printf(w->cx->arena, "and_Int%u", bits);
    IrValue *hi = irb_builtin(&b, shr, NULL, word, (IrValue *[]){raw, shift}, 2);
    IrValue *field = irb_builtin(&b, bit_and, NULL, word, (IrValue *[]){hi, mask}, 2);
    const char *pred = mode == NONFINITE ? "uge" : mode == BOUNDED ? "ule" : mode == NORMAL ? "sge" :
                       mode == ZERO || mode == VARYING ? "eq" : "ult";
    unsigned rhs = mode == BOUNDED ? bias + 64 : mode == ZERO ? 0 : mode == NORMAL || mode == PARTIAL ? bias :
                   mode == VARYING ? bias + 7 : 2 * bias + 1;
    const char *cmp = one_printf(w->cx->arena, "cmp_%s_Int%u", pred, bits);
    IrValue *check = irb_builtin(&b, cmp, NULL, w->Int1,
                                 (IrValue *[]){field, irb_int(&b, word, rhs)}, 2);
    irb_return(&b, check);
    bool change = false;
    bool ok = sc_test_run_pass(w, b.f, ONE_LEVEL_SPEED, IR_SCALAR_INSTCOMBINE, &arena, &change);
    IrValue *r = entry->last->operands[0];
    if (mode < ZERO) {
        ok = ok && change && r->def && r->def->op == IR_INTEGER_LITERAL_OP &&
             sv_eq_cstr(r->def->at.text, mode == NONFINITE ? "0" : "1");
    } else if (mode < INPUT) {
        const char *expect = one_printf(w->cx->arena, "cmp_%s_Int%u", mode == ZERO ? "eq" : "ne", bits);
        ok = ok && change && r->def && r->def->op == IR_BUILTIN_OP && r->def->operands[0] == raw &&
             sv_eq_cstr(r->def->at.text, expect) && sv_eq_cstr(r->def->operands[1]->def->at.text, "0");
    } else ok = ok && r == check;
    if (!ok) fprintf(stderr, "FAIL exponent mode %u width %u\n", mode, bits);
    arena_free(&arena);
    world_free(w);
    return sc_record(ok, "integer_exponent", stats, false);
}

static bool check_reinterpretation(const IrFunc *f, bool changed) {
    return changed && !sc_test_count_bi(f, IR_BI_BITCAST) &&
           sc_test_count_bi(f, IR_BI_AND) == 1 && sc_test_count_bi(f, IR_BI_ADD) == 1;
}

static bool test_reference_bits(unsigned mode, TvScalarOptStats *stats) {
    enum { BORROW, COPY, NESTED, DOMINATED, SIZE, OTHER_FIELD, OTHER_BASE, OTHER_SLOT, RELOAD, WRITE };
    World *w = world_new();
    const Dcl *a, *b, *field;
    const Ty *raw = ty_builtin(w->cx, "BridgeObject");
    const Ty *pair = tv_trivial_pair_struct(w, "RefPair", raw, &a, &b);
    const Ty *holder = tv_ref_record(w, "RefHolder", pair, &field);
    const Ty *ty = ty_tuple(w->cx, (TyElem[]){{.type = w->Obj}, {.type = holder}, {.type = holder}}, 3);
    IrB builder = begin(w, "reference_bits", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(ty, IR_IN_GUARANTEED), slot(ty, IR_IN_GUARANTEED),
                                       slot(ty, IR_INDIRECT_INOUT)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue **p = builder.block->params.items, *bits[2];
    for (unsigned k = 0; k < 2; ++k) {
        IrValue *owner = p[k && mode == OTHER_BASE];
        bool copy = k && mode != BORROW && mode < RELOAD;
        if (copy) owner = irb_copy(&builder, owner);
        IrValue *scope = mode >= RELOAD ? irb_load_borrow(&builder, p[2]) : irb_borrow(&builder, owner);
        IrValue *value = mode == NESTED && k ? irb_borrow(&builder, scope) : scope;
        IrValue *part = irb_elem(&builder, value, k && mode == OTHER_SLOT ? 2 : 1);
        IrValue *ref = irb_field(&builder, irb_field(&builder, part, field), k && mode == OTHER_FIELD ? b : a);
        bits[k] = irb_builtin(&builder, "castBitPatternFromBridgeObject", NULL, w->Int64, &ref, 1);
        if (mode == NESTED && k) irb_end_borrow(&builder, value);
        irb_end_borrow(&builder, scope);
        if (copy) irb_destroy(&builder, owner);
        if (!k && mode == WRITE) irb_store(&builder, irb_copy(&builder, p[1]), p[2], IR_F_ASSIGN);
        if (!k && mode == DOMINATED) {
            IrBlock *next = irb_block(&builder);
            irb_br(&builder, next, NULL, 0);
            irb_at(&builder, next);
        }
    }
    IrValue *out = irb_builtin(&builder, "xor_Int64", NULL, w->Int64, bits, 2);
    irb_return(&builder, out);
    ir_preds(builder.f);
    Arena arena;
    arena_init(&arena, 16384);
    bool changed = false;
    bool ok = sc_test_run_pass(w, builder.f, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED,
                               IR_SCALAR_GVN, &arena, &changed);
    bool same = mode < OTHER_FIELD;
    ok = ok && changed == same && sc_test_count_bi(builder.f, IR_BI_BRIDGE_BITS) == (same ? 1u : 2u) &&
         (out->def->operands[0] == out->def->operands[1]) == same &&
         sc_test_count_op(builder.f, IR_END_BORROW_OP) == 2u + (mode == NESTED) &&
         sc_test_count_op(builder.f, IR_DESTROY_VALUE_OP) == (mode > BORROW && mode < RELOAD) &&
         sc_test_count_op(builder.f, IR_STORE_OP) == (mode == WRITE);
    if (!ok) fprintf(stderr, "FAIL reference bits %u\n", mode);
    arena_free(&arena);
    world_free(w);
    return sc_record(ok, "reference_bits", stats, !same);
}

static bool test_unused_load(unsigned mode, TvScalarOptStats *stats) {
    enum { INOUT, GUARANTEED, CAPTURE, TUPLE, FIELD, NESTED, SIZE, STATIC, MODIFY, LIVE,
           INDEX, DYNAMIC, LOCAL, POINTER };
    World *w = world_new();
    Arena arena;
    arena_init(&arena, 32768);
    const Dcl *field = NULL;
    const Ty *ty = w->Int64;
    if (mode == TUPLE || mode == NESTED)
        ty = ty_tuple(w->cx, (TyElem[]){{.type = w->Int1}, {.type = w->Int64}}, 2);
    if (mode == FIELD || mode == NESTED) ty = tv_ref_record(w, "LoadHolder", ty, &field);
    IrConv conv = mode == GUARANTEED ? IR_INDIRECT_IN_GUARANTEED :
                  mode == CAPTURE ? IR_INDIRECT_ALIASABLE : IR_INDIRECT_INOUT;
    IrB b = begin(w, "unused_load", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(ty, conv), slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}
    }), NULL);
    IrValue *p = b.block->params.items[0], *n = b.block->params.items[1];
    if (field) p = irb_field(&b, p, field);
    if (mode == TUPLE || mode == NESTED) p = irb_elem(&b, p, 1);
    if (mode == INDEX) p = irb_index_addr(&b, p, n);
    IrValue *modify = NULL;
    if (mode == MODIFY) p = modify = irb_begin_access(&b, p, IR_ACCESS_MODIFY, false);
    if (mode == DYNAMIC || mode == STATIC || mode == MODIFY)
        p = irb_begin_access(&b, p, IR_ACCESS_READ, mode == DYNAMIC);
    if (mode == LOCAL) {
        p = irb_alloc_stack(&b, w->Int64, NULL);
        irb_store(&b, n, p, IR_F_TRIVIAL);
    }
    if (mode == POINTER) {
        p = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &p, 1, NULL, NULL, 0)->results[0];
        p = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p, w->Int64);
    }
    IrValue *load = irb_load(&b, p, IR_F_TRIVIAL);
    if (mode == DYNAMIC || mode == STATIC || mode == MODIFY) irb_end_access(&b, p);
    if (modify) irb_end_access(&b, modify);
    if (mode == LOCAL) irb_dealloc_stack(&b, p);
    irb_return(&b, mode == LIVE ? load : n);
    bool changed = false;
    bool ok = sc_test_run_pass(w, b.f, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED,
                               IR_SCALAR_INSTCOMBINE, &arena, &changed);
    ok = ok && sc_test_count_op(b.f, IR_LOAD_OP) == (mode >= LIVE);
    if (mode < LIVE)
        ok = ok && changed && !sc_test_count_op(b.f, IR_STRUCT_ELEMENT_ADDR_OP) &&
             !sc_test_count_op(b.f, IR_TUPLE_ELEMENT_ADDR_OP);
    if (mode == DYNAMIC || mode == STATIC || mode == MODIFY)
        ok = ok && sc_test_count_op(b.f, IR_BEGIN_ACCESS_OP) == 1u + (modify != NULL) &&
             sc_test_count_op(b.f, IR_END_ACCESS_OP) == 1u + (modify != NULL);
    if (!ok) fprintf(stderr, "FAIL unused argument load %u\n", mode);
    arena_free(&arena);
    world_free(w);
    return sc_record(ok, "unused_argument_load", stats, false);
}

static bool test_vector_arguments(unsigned mode, TvScalarOptStats *stats) {
    enum { TWO, THREE, SIZE, INLINE, SHARED, TEMPLATE, TRANSPARENT, SHALLOW,
           MULTIPLE, EXTRA, OFFSET, WIDE, UNKNOWN };
    World *w = world_new();
    Arena arena;
    arena_init(&arena, 32768);
    const Ty *vec = ty_builtin(w->cx, "Vec8xInt32");
    const Dcl *field, *outer = NULL, *third = NULL;
    const Ty *ty = tv_ref_record(w, "WideStorage", vec, &field);
    if (mode == MULTIPLE) ty = tv_trivial_pair_struct(w, "WideGroup", ty, &outer, NULL);
    else if (mode != SHALLOW) {
        const char *name = mode == OFFSET ? "WideOffset" : mode == WIDE ? "PackedBlock" :
                           mode == UNKNOWN ? "NoLayout" : "WideGroup";
        ty = tv_ref_record(w, name, ty, &outer);
    }
    if (mode == THREE) ty = tv_ref_record(w, "WideOuter", ty, &third);
    IrB b = begin(w, "project_vector", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(ty, IR_IN_TRIVIAL), slot(vec, IR_IN_TRIVIAL)},
        .results = {slot(vec, IR_OUT_TRIVIAL)}
    }), NULL);
    b.f->file_bound = mode != INLINE;
    if (mode == SHARED) b.f->linkage = IR_SHARED;
    if (mode == TEMPLATE) b.f->inlinable_ext = 1;
    if (mode == TRANSPARENT) b.f->is_transparent = true;
    IrBlock *entry = b.block;
    IrValue *root = entry->params.items[0], *v = root;
    if (third) v = irb_field(&b, v, third);
    if (outer) v = irb_field(&b, v, outer);
    v = irb_field(&b, v, field);
    IrValue *args[] = {v, mode == EXTRA ? v : entry->params.items[1]};
    IrValue *add = irb_builtin(&b, "add_Vec8xInt32", NULL, vec, args, 2);
    irb_return(&b, add);
    bool changed = false;
    bool ok = sc_test_run_pass(w, b.f, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED,
                               IR_SCALAR_INSTCOMBINE, &arena, &changed);
    const IrInst *cast = add->def->operands[0]->def;
    if (mode <= THREE)
        ok = ok && changed && cast && cast->op == IR_UNCHECKED_BITCAST_OP &&
             cast->operands[0] == root && cast->results[0]->ty == vec &&
             !sc_test_count_op(b.f, IR_STRUCT_EXTRACT_OP);
    else ok = ok && cast == v->def && !sc_test_count_op(b.f, IR_UNCHECKED_BITCAST_OP);
    if (!ok) fprintf(stderr, "FAIL vector argument %u\n", mode);
    arena_free(&arena);
    world_free(w);
    return sc_record(ok, "vector_argument", stats, false);
}

static bool test_vector_fused(TvScalarOptStats *stats) {
    World *w = world_new();
    Arena arena;
    arena_init(&arena, 32768);
    const Ty *vec = ty_builtin(w->cx, "Vec4xFPIEEE32");
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(vec, IR_IN_TRIVIAL), slot(vec, IR_IN_TRIVIAL),
                                     slot(vec, IR_IN_TRIVIAL)},
        .results = {slot(vec, IR_OUT_TRIVIAL)}
    });
    IrB inner = begin(w, "add_product", sig, NULL);
    IrValue **p = inner.block->params.items;
    IrValue *args[] = {p[1], p[2], p[0]};
    irb_return(&inner, irb_builtin(&inner, "int_fma_Vec4xFPIEEE32", NULL, vec, args, 3));
    inner.f->stage = IR_CANONICAL;
    IrB b = begin(w, "caller", sig, NULL);
    IrBlock *entry = b.block;
    IrValue **actual = entry->params.items;
    irb_return(&b, irb_apply(&b, irb_func_ref(&b, inner.f), NULL, actual, 3, 0));
    bool changed = false;
    bool ok = ir_verify_func(w->m, inner.f) && sc_test_run_pass(w, b.f, ONE_LEVEL_SPEED,
                        IR_SCALAR_INSTCOMBINE, &arena, &changed);
    const IrInst *op = entry->last->operands[0]->def;
    ok = ok && changed && !sc_test_count_op(b.f, IR_APPLY_OP) && op &&
         op->op == IR_BUILTIN_OP && ir_find_builtin(op->at.text) == IR_BI_FP_FMA &&
         op->operand_count == 3 && op->operands[0] == actual[1] &&
         op->operands[1] == actual[2] && op->operands[2] == actual[0];
    arena_free(&arena);
    world_free(w);
    return sc_record(ok, "vector_add_product", stats, false);
}

static bool test_vector_mask(unsigned mode, TvScalarOptStats *stats) {
    enum { SIGNED, FLOATING, ZERO_EXTEND, EXTRA_USE, EXTRA_OP, SIZE };
    World *w = world_new();
    Arena arena;
    arena_init(&arena, 32768);
    const Ty *out = ty_builtin(w->cx, "Vec4xInt32"), *mask = ty_builtin(w->cx, "Vec4xInt1");
    const Ty *in = mode == FLOATING ? ty_builtin(w->cx, "Vec4xFPIEEE32") : out;
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(in, IR_IN_TRIVIAL), slot(in, IR_IN_TRIVIAL)},
        .results = {slot(out, IR_OUT_TRIVIAL)}
    });
    IrB inner = begin(w, "compare_lanes", sig, NULL);
    IrValue **p = inner.block->params.items;
    const char *compare = mode == FLOATING ? "fcmp_ole_Vec4xFPIEEE32" : "cmp_sgt_Vec4xInt32";
    IrValue *test = irb_builtin(&inner, compare, NULL, mask, p, 2);
    const char *extend = mode == ZERO_EXTEND ? "zext_Vec4xInt1_Vec4xInt32" : "sext_Vec4xInt1_Vec4xInt32";
    IrValue *v = irb_builtin(&inner, extend, NULL, out, &test, 1);
    if (mode == EXTRA_USE) irb_builtin(&inner, extend, NULL, out, &test, 1);
    if (mode == EXTRA_OP) v = irb_builtin(&inner, "xor_Vec4xInt32", NULL, out, (IrValue *[]){v, p[0]}, 2);
    irb_return(&inner, v);
    inner.f->stage = IR_CANONICAL;
    IrB outer = begin(w, "caller", sig, NULL);
    IrBlock *entry = outer.block;
    IrValue **args = entry->params.items;
    irb_return(&outer, irb_apply(&outer, irb_func_ref(&outer, inner.f), NULL, args, 2, 0));
    bool changed = false;
    bool ok = ir_verify_func(w->m, inner.f) && sc_test_run_pass(w, outer.f,
        mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED, IR_SCALAR_INSTCOMBINE, &arena, &changed);
    if (mode >= EXTRA_USE) ok = ok && !changed && sc_test_count_op(outer.f, IR_APPLY_OP) == 1;
    else {
        IrInst *cast = entry->last->operands[0]->def;
        ok = ok && changed && !sc_test_count_op(outer.f, IR_APPLY_OP) &&
             cast && cast->op == IR_BUILTIN_OP && sv_eq_cstr(cast->at.text, extend) &&
             cast->prev && cast->prev->op == IR_BUILTIN_OP && sv_eq_cstr(cast->prev->at.text, compare) &&
             cast->operands[0]->def == cast->prev && cast->prev->operands[0] == args[0] &&
             cast->prev->operands[1] == args[1];
    }
    arena_free(&arena);
    world_free(w);
    const char *names[] = {"mask_signed", "mask_float", "mask_zext", "mask_extra", "mask_op", "mask_size"};
    return sc_record(ok, names[mode], stats, false);
}

static bool test_vector_update(unsigned barrier, TvScalarOptStats *st) {
    World *w = world_new();
    Arena a;
    arena_init(&a, 32768);
    const Ty *vec = ty_builtin(w->cx, "Vec8xInt16");
    const IrSig *op = make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(vec, IR_IN_TRIVIAL), slot(vec, IR_IN_TRIVIAL)},
        .results = {slot(vec, IR_OUT_TRIVIAL)},
    });
    IrB inner = begin(w, "combine", op, NULL);
    IrValue *sum = irb_builtin(&inner, "add_Vec8xInt16", NULL, vec, inner.block->params.items, 2);
    irb_return(&inner, sum);
    inner.f->stage = IR_CANONICAL;
    inner.f->is_dynamic_replaceable = barrier == 2;
    const IrSig *update = make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(vec, IR_INDIRECT_INOUT), slot(vec, IR_IN_TRIVIAL)},
    });
    IrB wrapper = begin(w, "update", update, NULL);
    IrValue *addr = irb_begin_access(&wrapper, wrapper.block->params.items[0], IR_ACCESS_MODIFY, barrier == 1);
    IrValue *args[] = {irb_load(&wrapper, addr, IR_F_TRIVIAL), wrapper.block->params.items[1]};
    IrValue *r = irb_apply(&wrapper, irb_func_ref(&wrapper, inner.f), NULL, args, 2, 0);
    irb_store(&wrapper, r, addr, IR_F_TRIVIAL);
    irb_end_access(&wrapper, addr);
    irb_return(&wrapper, NULL);
    wrapper.f->stage = IR_CANONICAL;

    IrB b = begin(w, "caller", update, NULL);
    (void)irb_apply(&b, irb_func_ref(&b, wrapper.f), NULL, b.block->params.items, 2, 0);
    irb_return(&b, NULL);
    bool changed = false;
    bool ok = ir_verify_func(w->m, inner.f) && ir_verify_func(w->m, wrapper.f) &&
              sc_test_run_pass(w, b.f, barrier == 3 ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED,
                               IR_SCALAR_INSTCOMBINE, &a, &changed);
    if (barrier) {
        ok = ok && !changed && sc_test_count_op(b.f, IR_APPLY_OP) == 1 &&
             sc_test_count_op(b.f, IR_STORE_OP) == 0;
    } else {
        ok = ok && changed && !sc_test_count_op(b.f, IR_APPLY_OP) &&
             sc_test_count_bi(b.f, IR_BI_ADD) == 1 && sc_test_count_op(b.f, IR_LOAD_OP) == 1 &&
             sc_test_count_op(b.f, IR_STORE_OP) == 1;
    }
    arena_free(&a);
    world_free(w);
    const char *names[] = {"vector_inout", "vector_dynamic_access", "vector_replaceable", "vector_size"};
    return sc_record(ok, names[barrier], st, false);
}

static bool test_call_field(unsigned test, TvScalarOptStats *st) {
    World *w = world_new();
    IrFunc *use = declare(w, "use_field", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_GUARANTEED)}
    }), NULL);
    IrB b = begin(w, "call_field", make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(w->Pair, IR_IN_GUARANTEED), slot(w->Int1, IR_IN_TRIVIAL)}
    }), NULL);
    IrBlock *pre = b.block, *cold = irb_block(&b), *exit = irb_block(&b);
    IrValue *cond = pre->params.items[1];
    IrValue *field = irb_field(&b, pre->params.items[0], w->pair_x);
    IrValue *callee = irb_func_ref(&b, use);
    irb_cond_br(&b, cond, cold, exit);
    irb_at(&b, cold);
    irb_apply(&b, callee, NULL, &field, 1, 0);
    IrInst *call = cold->last;
    if (test == 1) irb_cond_br(&b, cond, cold, exit);
    else irb_br(&b, exit, NULL, 0);
    irb_at(&b, exit);
    if (test == 2) irb_apply(&b, callee, NULL, &field, 1, 0);
    irb_return(&b, NULL);
    ir_preds(b.f);
    Arena a;
    arena_init(&a, 8192);
    bool changed = false;
    bool ok = sc_test_run_pass(w, b.f, ONE_LEVEL_SPEED, IR_SCALAR_INSTCOMBINE, &a, &changed);
    ok &= changed == !test && field->def->block == (test ? pre : cold) &&
          (test || call->prev == field->def) && sc_test_count_op(b.f, IR_STRUCT_EXTRACT_OP) == 1;
    arena_free(&a);
    world_free(w);
    const char *names[] = {"sink_conditional_field", "keep_field_outside_loop", "keep_shared_field"};
    return sc_record(ok, names[test], st, false);
}

bool tv_run_scalar_opt_suite(TvScalarOptStats *stats) {
    memset(stats, 0, sizeof *stats);

    bool ok = true;
    for (unsigned bits = 32; bits <= 64; bits *= 2) {
        for (unsigned k = 0; k < 10; ++k) ok &= test_exponent(k, bits, stats);
        for (unsigned k = 0; k < 15; ++k) ok &= test_fp_step(k, bits, stats);
        for (unsigned k = 0; k < 18; ++k) ok &= test_fp_bound(k, bits, stats);
        for (unsigned k = 0; k < 17; ++k) ok &= test_integer_fp(k, bits, stats);
    }
    ok &= sc_validate_verify_only("repeated_bitcast", build_bdce_fp_bits, IR_SCALAR_INSTCOMBINE,
                                  check_reinterpretation, stats);
    for (unsigned k = 0; k < 10; ++k) ok &= test_reference_bits(k, stats);
    for (unsigned k = 0; k < 14; ++k) ok &= test_unused_load(k, stats);
    for (unsigned k = 0; k < 13; ++k) ok &= test_vector_arguments(k, stats);
    ok &= test_vector_fused(stats);
    for (unsigned k = 0; k < 6; ++k) ok &= test_vector_mask(k, stats);
    for (unsigned k = 0; k < 4; ++k) ok &= test_vector_update(k, stats);
    for (unsigned k = 0; k < 3; ++k) ok &= test_call_field(k, stats);
    ok &= sc_validate_case("sccp_diamond",       build_sccp_diamond,       IR_SCALAR_SCCP,        check_sccp_diamond,       0x1, stats);
    ok &= sc_validate_exec_case("sccp_constant_tail", build_constant_tail, IR_SCALAR_SCCP, check_constant_tail, 0x72, stats);
    ok &= sc_validate_exec_case("sccp_trapping_tail", build_trapping_tail, IR_SCALAR_SCCP, check_trapping_tail, 0x73, stats);
    ok &= sc_validate_verify_only("sccp_rot_struct_iv", build_sccp_rotated_struct_iv, IR_SCALAR_SCCP, check_sccp_rotated_struct_iv, stats);
    ok &= sc_validate_case("sccp_dead_branch",   build_sccp_dead_branch,   IR_SCALAR_SCCP,        check_sccp_dead_branch,   0x2, stats);
    ok &= sc_validate_case("sccp_switch_enum",   build_sccp_switch_enum,   IR_SCALAR_SCCP,        check_sccp_switch_enum,   0x21, stats);
    ok &= sc_validate_case("trap_int_min_m1",    build_trap_int_min,       IR_SCALAR_ALL,         check_trap_int_min,       0x3, stats);
    ok &= sc_validate_case("trap_shift_oob",     build_trap_shift_oob,     IR_SCALAR_ALL,         check_trap_shift_oob,     0x4, stats);
    ok &= sc_validate_case("trap_div0",          build_trap_div0,          IR_SCALAR_ALL,         check_trap_div0,          0x5, stats);
    ok &= sc_validate_exec_case("ic_divisible", build_ic_divisible, IR_SCALAR_INSTCOMBINE, check_ic_divisible, 0x71, stats);
    ok &= sc_validate_case("ic_bit_idioms",      build_ic_bit_idioms,      IR_SCALAR_INSTCOMBINE, check_ic_bit_idioms,      0x6, stats);
    ok &= sc_validate_exec_case("ic_cast_cmp",        build_ic_cast_cmp,        IR_SCALAR_INSTCOMBINE, check_ic_cast_cmp,        0x7, stats);
    ok &= sc_validate_case("ic_range_bit_folds", build_ic_range_and_bit_folds, IR_SCALAR_INSTCOMBINE, check_ic_range_and_bit_folds, 0x2C, stats);
    ok &= sc_validate_verify_only("ic_tuple_reconst",   build_ic_tuple_reconstruct, IR_SCALAR_INSTCOMBINE, check_ic_tuple_reconstruct, stats);
    ok &= sc_validate_verify_only("ic_struct_reconst",  build_ic_struct_reconstruct, IR_SCALAR_INSTCOMBINE, check_ic_struct_reconstruct, stats);
    ok &= sc_validate_case("reassoc_add",        build_reassoc_add,        IR_SCALAR_REASSOCIATE, check_reassoc_add,        0x9, stats);
    ok &= sc_validate_case("reassoc_sub",        build_reassoc_sub,        IR_SCALAR_REASSOCIATE, check_reassoc_sub,        0x2D, stats);
    ok &= sc_validate_exec_case("gvn_dom",            build_gvn_dom,            IR_SCALAR_GVN,         check_gvn_dom,            0xA, stats);
    ok &= sc_validate_case("gvn_load_cse",       build_gvn_load_cse,       IR_SCALAR_GVN,         check_gvn_load_cse,       0x23, stats);
    ok &= test_indexed_reload(stats);
    ok &= sc_validate_verify_only("gvn_no_cse_matvec", build_gvn_no_cse_across_matvec, IR_SCALAR_GVN, check_gvn_no_cse_across_matvec, stats);
    ok &= sc_validate_exec_case("cvp_bounds",         build_cvp_bounds,         IR_SCALAR_CVP,         check_cvp_bounds,         0xB, stats);
    ok &= sc_validate_exec_case("cvp_remainder", build_cvp_remainder, IR_SCALAR_CVP, check_cvp_remainder, 0x2C, stats);
    ok &= sc_validate_exec_case("cvp_unbounded_divisor", build_cvp_unbounded_divisor, IR_SCALAR_CVP,
                                check_cvp_remainder, 0x2E, stats);
    ok &= sc_validate_exec_case("cvp_mask_shift", build_cvp_mask_shift, IR_SCALAR_CVP, check_cvp_mask_shift, 0x2D, stats);
    ok &= sc_validate_exec_case("cvp_branch_bounds",  build_cvp_branch_bounds,  IR_SCALAR_CVP,         check_cvp_branch_bounds,  0xC, stats);
    ok &= sc_validate_exec_case("cvp_positive_rhs", build_cvp_positive_rhs, IR_SCALAR_CVP, check_cvp_branch_bounds, 0x2F, stats);
    ok &= sc_validate_exec_case("cvp_negative_rhs", build_cvp_negative_rhs, IR_SCALAR_CVP, check_cvp_branch_bounds, 0x30, stats);
    ok &= sc_validate_verify_only("cvp_move_direction", build_cvp_move_direction, IR_SCALAR_ALL,
                                  check_cvp_move_direction, stats);
    ok &= sc_validate_verify_only("cvp_enum_tag",       build_cvp_enum_tag,       IR_SCALAR_CVP,         check_cvp_enum_tag,       stats);
    ok &= sc_validate_exec_case("cvp_mul_ov_safe",    build_cvp_mul_ov_safe,    IR_SCALAR_CVP,         check_cvp_mul_ov_safe,    0x24, stats);
    ok &= sc_validate_exec_case("cvp_int_min_mul_m1", build_cvp_int_min_mul_m1, IR_SCALAR_CVP,         check_cvp_int_min_mul_m1, 0x25, stats);
    ok &= sc_validate_exec_case("cvp_diamond_range",  build_cvp_diamond_range,  IR_SCALAR_CVP,         check_cvp_diamond_range,  0x26, stats);
    ok &= sc_validate_exec_case("cvp_backedge_noleak",build_cvp_backedge_no_leak,IR_SCALAR_CVP,        check_cvp_backedge_no_leak,0x27, stats);
    ok &= sc_validate_exec_case("cvp_known_bits",     build_cvp_known_bits,     IR_SCALAR_CVP,         check_cvp_known_bits,     0x28, stats);
    ok &= sc_validate_exec_case("cvp_interval_arith", build_cvp_interval_arith, IR_SCALAR_CVP,         check_cvp_interval_arith, 0x29, stats);
    ok &= sc_validate_exec_case("divrem_pairs_dom",   build_divrem_pairs_dom,   IR_SCALAR_CVP,         check_divrem_pairs_dom,   0x2A, stats);
    ok &= sc_validate_exec_case("divrem_pairs_nodom", build_divrem_pairs_nodom, IR_SCALAR_CVP,         check_divrem_pairs_nodom, 0x2B, stats);
    ok &= sc_validate_case("bdce_mask",          build_bdce_mask,          IR_SCALAR_BDCE,        check_bdce_mask,          0xD, stats);
    ok &= sc_validate_case("bdce_fp_bits", build_bdce_fp_bits, IR_SCALAR_BDCE, check_bdce_bits, 0x31, stats);
    ok &= sc_validate_verify_only("bdce_wide_bits", build_bdce_wide_bits, IR_SCALAR_BDCE, check_bdce_bits, stats);
    ok &= sc_validate_case("bdce_or_dead_bits",  build_bdce_or_dead_bits,  IR_SCALAR_BDCE,        check_bdce_or_dead_bits,  0xE, stats);
    ok &= test_onone_noop(stats);

    ok &= test_planted_drop_div_trap(stats);
    ok &= test_planted_fold_int_min(stats);
    ok &= test_planted_drop_cond_fail(stats);
    ok &= test_planted_bad_sdiv_to_ashr(stats);
    ok &= test_planted_bad_bdce_mask(stats);
    ok &= test_planted_drop_int_min_mul(stats);

    return ok;
}
