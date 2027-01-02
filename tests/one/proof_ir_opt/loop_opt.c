/*
 * loop_opt.c: bounded-unroll symbolic, multi-seed concrete, and negative/refusal
 * tests for the general loop optimization pipeline in one/ir_opt_loop.c.
 */
#include "ir_opt_loop.h"
#include "tv.h"

#include <stdio.h>
#include <string.h>

static IrValue *lp_bi(IrB *b, const char *name, const Ty *ty,
                      IrValue *const *ops, uint32_t n) {
    IrInst *i = irb_inst(b, IR_BUILTIN_OP, ops, n,
                         &(IrAttrs){.text = sv_from_cstr(name)}, &ty, 1);
    return i->results[0];
}

static uint32_t lp_count_op(const IrFunc *f, IrOp op) {
    uint32_t n = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *i = f->blocks.items[bi]->first; i; i = i->next) {
            if (i->op == op) n++;
        }
    }
    return n;
}

static uint32_t lp_count_bi(const IrFunc *f, const char *name) {
    uint32_t n = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *i = f->blocks.items[bi]->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, name)) n++;
        }
    }
    return n;
}

static IrFunc *lp_new_func(World *w, const char *sym, const IrSlotTy *params,
                           uint32_t np, const Ty *ret_ty) {
    IrSlotTy res = {.ty = ret_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = np,
        .results = ret_ty ? &res : NULL, .result_count = ret_ty ? 1 : 0,
    };
    IrFunc *f = ir_func(w->m, sym, IR_PUBLIC, ir_sig(w->cx, &s), NULL);
    f->stage = IR_CANONICAL;
    return f;
}

static bool lp_verify_and_check(World *w, const IrFunc *before, const IrFunc *after,
                                const char *label, uint32_t sym_paths, uint32_t seeds) {
    if (!ir_verify_func(w->m, (IrFunc *)after)) {
        fprintf(stderr, "FAIL loop_opt verify %s: %s\n", label,
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "(no msg)");
        return false;
    }
    TvResult r = tv_validate_with(w, before, after, sym_paths, seeds,
                                  UINT64_C(0x1005beef2026), TV_F_OPT_DEFAULT);
    if (!r.ok) {
        fprintf(stderr, "FAIL loop_opt tv %s: %s\n", label, r.why);
        return false;
    }
    return true;
}

/* 1. LoopRotate + LICM pure expr hoisting: invariant (a * b + c) hoisted to preheader. */
static bool test_rotate_and_licm(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[3] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_rot_licm_b", ps, 3, i64);
    IrFunc *fa = lp_new_func(w, "lp_rot_licm_a", ps, 3, i64);

    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrBlock *entry = b.block;
        IrValue *n = entry->params.items[0];
        IrValue *x = entry->params.items[1];
        IrValue *y = entry->params.items[2];
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *z = irb_int(&b, i64, 0);
        irb_br(&b, hdr, (IrValue *const[]){z, z}, 2);

        irb_at(&b, hdr);
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
        irb_cond_br(&b, c, body, exit_bb);

        irb_at(&b, body);
        IrValue *inv = lp_bi(&b, "mul_Int64", i64, (IrValue *const[]){x, y}, 2);
        IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, inv}, 2);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);

        irb_at(&b, exit_bb);
        irb_return(&b, acc);
    }

    Arena a; arena_init(&a, 32u * 1024u);
    bool changed = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_ROTATE | IR_LOOP_LICM);
    arena_free(&a);

    bool ok = changed && lp_verify_and_check(w, fb, fa, "rotate_licm", 16, 48);
    /* Verify mul_Int64 was hoisted out of the loop body into a pre-loop block. */
    bool in_loop_after = false, in_pre = false;
    for (uint32_t bi = 0; bi < fa->blocks.count; bi++) {
        IrBlock *bb = fa->blocks.items[bi];
        bool is_self = bb->last && ((bb->last->at.succ_count >= 1 && bb->last->at.succs[0].block == bb) ||
                                    (bb->last->at.succ_count >= 2 && bb->last->at.succs[1].block == bb));
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, "mul_Int64")) {
                if (is_self) in_loop_after = true;
                else in_pre = true;
            }
        }
    }
    if (!in_pre || in_loop_after) {
        fprintf(stderr, "FAIL loop_opt rotate_licm: mul_Int64 not hoisted (in_pre=%d in_loop=%d)\n",
                in_pre, in_loop_after);
        ok = false;
    }
    world_free(w);
    return ok;
}

static bool test_descending_reads(void) {
    enum { SHIFT, MUL, WRAPPER, SMALL, DIFFERENT, NONADJACENT, GAP, OVERLAP, BAD_STEP, BAD_NEXT,
           BAD_START, BAD_INDEX, BAD_LIMIT, BEFORE, LATE, REVERSE, CHANGE, ADDITIONAL, DEBUG, SIZE };
    for (unsigned mode = SHIFT; mode <= SIZE; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const OneOptions *saved = w->cx->options;
        OneOptions options = *saved;
        options.debug_variables = mode == DEBUG;
        w->cx->options = &options;
        const Ty *word = w->Int64, *ptr = w->Pointer;
        const Ty *ty = mode == SMALL ? ty_builtin(w->cx, "Int16") : word;
        IrSlotTy ps[] = {slot(ptr, IR_IN_TRIVIAL), slot(ptr, IR_IN_TRIVIAL),
                         slot(word, IR_IN_TRIVIAL), slot(word, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "lp_descending", ps, 4, ty);
        IrB b = ir_builder(f);
        IrValue **p = b.block->params.items;
        IrBlock *pre = b.block, *head = irb_block(&b), *tail = irb_block(&b), *done = irb_block(&b);
        IrValue *iv = irb_param(&b, head, word, false, IR_NONE);
        IrValue *a[2], *first[3] = {p[2]}, *back[4];
        int width = mode == SMALL ? 1 : mode == OVERLAP ? 2 : 3;
        IrValue *zero = irb_int(&b, word, 0), *one = irb_int(&b, word, 1);
        IrValue *offset = mode == GAP ? irb_int(&b, word, 2) : one;
        IrValue *prev = lp_bi(&b, "sub_Int64", word, (IrValue *[]){p[2], offset}, 2);
        for (unsigned k = 0; k < 2; ++k) {
            a[k] = irb_param(&b, head, ptr, false, IR_NONE);
            IrValue *start = k ? (mode == BAD_START ? p[3] : p[2]) : prev;
            if (mode == NONADJACENT && !k) start = p[2];
            IrValue *scale = irb_int(&b, word, mode == MUL ? 8 : width);
            IrValue *bytes = lp_bi(&b, mode == MUL ? "mul_Int64" : "shl_Int64", word,
                                   (IrValue *[]){start, scale}, 2);
            IrValue *base = k && mode == DIFFERENT ? p[1] : p[0];
            first[k+1] = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){base, bytes}, 2,
                                    NULL, NULL, 0)->results[0];
        }
        irb_br(&b, head, first, 3);
        irb_at(&b, head);
        IrValue *next = lp_bi(&b, "sub_Int64", word, (IrValue *[]){iv, one}, 2);
        IrValue *addr[2], *v[2];
        for (unsigned k = 0; k < 2; ++k) {
            IrValue *index = k || mode == BAD_INDEX ? iv : next;
            IrValue *limit = mode == BAD_LIMIT ? iv : p[3];
            IrValue *bad = lp_bi(&b, "cmp_uge_Int64", w->Int1, (IrValue *[]){index, limit}, 2);
            irb_cond_fail(&b, bad, k ? "high" : "low");
            addr[k] = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, a[k], ty);
            v[k] = irb_load(&b, addr[k], IR_F_TRIVIAL);
            if (mode == BEFORE && !k) irb_store(&b, v[k], addr[k], IR_F_TRIVIAL);
        }
        IrValue *c = lp_bi(&b, mode == SMALL ? "cmp_sgt_Int16" : "cmp_sgt_Int64", w->Int1,
                           (IrValue *[]){v[0], v[1]}, 2);
        irb_cond_br(&b, c, tail, done);
        irb_at(&b, tail);
        if (mode == LATE) irb_cond_fail(&b, c, "recheck");
        irb_store(&b, v[mode == CHANGE ? 0 : 1], addr[mode == REVERSE ? 1 : 0], IR_F_TRIVIAL);
        irb_store(&b, v[0], addr[1], IR_F_TRIVIAL);
        if (mode == ADDITIONAL) irb_store(&b, v[0], addr[0], IR_F_TRIVIAL);
        if (mode == WRAPPER) {
            const Dcl *field;
            const Ty *counter = tv_ref_record(w, "Counter", word, &field);
            next = irb_field(&b, irb_struct(&b, counter, &next, 1), field);
        }
        back[0] = lp_bi(&b, "cmp_sgt_Int64", w->Int1, (IrValue *[]){next, zero}, 2);
        back[1] = mode == BAD_NEXT ? iv : next;
        for (unsigned k = 0; k < 2; ++k) {
            IrValue *step = irb_int(&b, word, k && mode == BAD_STEP ? -16 : -(1 << width));
            back[k+2] = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){a[k], step}, 2,
                                  NULL, NULL, 0)->results[0];
        }
        IrSucc edges[] = {{head, 1, 3}, {done, 4, 0}};
        irb_inst(&b, IR_COND_BR_OP, back, 4, &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, done);
        irb_return(&b, v[1]);
        Arena arena;
        arena_init(&arena, 65536);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_INDVAR);
        bool fold = mode <= SMALL;
        ok = ok && ir_verify_func(w->m, f) && v[1]->def->block == (fold ? pre : head) &&
             v[0]->def->block == head && lp_count_op(f, IR_LOAD_OP) == 2;
        if (ok && fold) {
            IrInst *read = v[1]->def, *hi = read->prev->prev, *lo = hi->prev->prev;
            ok = read->prev->op == IR_POINTER_TO_ADDRESS_OP && read->prev->operands[0] == first[2] &&
                 hi->op == IR_COND_FAIL_OP && lo->op == IR_COND_FAIL_OP &&
                 hi->prev->operands[0] == p[2] && lo->prev->operands[0] == prev;
        }
        if (!ok) fprintf(stderr, "FAIL descending reads %u (%s)\n", mode,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected shape");
        arena_free(&arena);
        w->cx->options = saved;
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_self_tail(void) {
    enum { DIRECT, JOIN, NESTED, CHECKED, AFTER, DIFFERENT, DYNAMIC, FRAME, OTHER_CALL, GUARD,
           SIDE_EXIT, NO_BASE_EDGE, SIZE, DEBUG };
    for (unsigned mode = DIRECT; mode <= DEBUG; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const OneOptions *saved = w->cx->options;
        OneOptions options = *saved;
        options.debug_variables = mode == DEBUG;
        w->cx->options = &options;
        const Ty *ty = w->Int64;
        IrSlotTy ps[] = {slot(ty, IR_IN_TRIVIAL), slot(ty, IR_IN_TRIVIAL), slot(ty, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "lp_self_tail", ps, 3, ty);
        f->is_dynamic_replaceable = mode == DYNAMIC;
        IrFunc *other = lp_new_func(w, "lp_other", ps, 3, ty);
        IrB b = ir_builder(f);
        IrBlock *entry = b.block, *base = irb_block(&b), *again = irb_block(&b);
        IrBlock *exit = mode == DIRECT ? NULL : irb_block(&b);
        IrValue **p = entry->params.items;
        IrValue *zero = irb_int(&b, ty, 0), *one = irb_int(&b, ty, 1);
        IrValue *stop = lp_bi(&b, "cmp_sle_Int64", w->Int1, (IrValue *[]){p[0], zero}, 2);
        irb_cond_br(&b, stop, base, again);
        irb_at(&b, base);
        if (exit && mode != NO_BASE_EDGE) irb_br(&b, exit, &p[1], 1);
        else irb_return(&b, p[1]);
        irb_at(&b, again);
        if (mode == FRAME) {
            IrValue *tmp = irb_alloc_stack(&b, ty, NULL);
            irb_store(&b, p[1], tmp, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, tmp);
        }
        IrValue *next = lp_bi(&b, "sub_Int64", ty, (IrValue *[]){p[0], one}, 2);
        IrValue *args[] = {next, p[2], p[1]};
        IrValue *fn = irb_func_ref(&b, mode == DIFFERENT ? other : f);
        if (mode == CHECKED) irb_cond_fail(&b, stop, "count");
        if (mode == OTHER_CALL) irb_apply(&b, irb_func_ref(&b, other), NULL, args, 3, 0);
        if (mode == NESTED) args[2] = irb_apply(&b, fn, NULL, args, 3, 0);
        IrValue *r = irb_apply(&b, fn, NULL, args, 3, 0);
        if (mode == GUARD) irb_cond_fail(&b, stop, "result");
        if (mode == AFTER) r = lp_bi(&b, "add_Int64", ty, (IrValue *[]){r, one}, 2);
        if (exit) {
            irb_br(&b, exit, &r, 1);
            irb_at(&b, exit);
            r = irb_param(&b, exit, ty, false, IR_NONE);
            if (mode == SIDE_EXIT) r = lp_bi(&b, "add_Int64", ty, (IrValue *[]){r, one}, 2);
        }
        irb_return(&b, r);
        Arena arena;
        arena_init(&arena, 65536);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_IDIOM);
        bool fold = mode <= CHECKED;
        unsigned calls = !fold + (mode == NESTED || mode == OTHER_CALL);
        ok = ok && ir_verify_func(w->m, f) && lp_count_op(f, IR_APPLY_OP) == calls &&
             lp_count_op(f, IR_COND_FAIL_OP) == (mode == CHECKED || mode == GUARD);
        if (ok && fold) {
            IrInst *t = entry->last, *back = again->last;
            ok = t->op == IR_BR_OP && back->op == IR_BR_OP && back->operand_count == 3;
            if (ok) {
                IrBlock *head = t->at.succs[0].block;
                IrValue **q = head->params.items;
                ok = head == back->at.succs[0].block && head->params.count == 3 &&
                     head->last->op == IR_COND_BR_OP && next->def->operands[0] == q[0] &&
                     back->operands[0] == next && back->operands[1] == q[2] &&
                     back->operands[2] == (mode == NESTED ? args[2] : q[1]);
                for (unsigned k = 0; k < 3 && ok; ++k) ok = t->operands[k] == p[k];
            }
        } else if (ok) ok = entry->last->op == IR_COND_BR_OP;
        if (!ok) fprintf(stderr, "FAIL self tail %u (%s)\n", mode,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected shape");
        arena_free(&arena);
        w->cx->options = saved;
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

/* The call may mutate a pointee. Only the immutable binding, and only
 * after the entry guard, can be reused for later iterations. */
static bool test_once_address(void) {
    enum { DIRECT, FIELD, FIXED_SLOT, POINTER, CONDITIONAL, TRAP, EFFECT, MUTABLE, TLS, IMPORT,
           EXTERNAL, REPLACEABLE, NO_TOKEN, NO_INIT, EXTERNAL_INIT, SIZE, DEBUG };
    for (unsigned mode = DIRECT; mode <= DEBUG; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const OneOptions *saved = w->cx->options;
        OneOptions options = *saved;
        options.debug_variables = mode == DEBUG;
        w->cx->options = &options;
        const Dcl *field = NULL, *other = NULL;
        const Ty *ty = mode == FIELD ? tv_trivial_pair_struct(w, "LazyPair", w->Int64, &field, &other) :
                       mode == POINTER ? w->Pointer : w->Int64;
        IrGlobal *g = ir_global(w->m, "lazy_data", IR_PRIVATE, ty, NULL);
        g->is_let = mode != MUTABLE;
        g->is_tls = mode == TLS;
        g->is_declaration = mode == IMPORT;
        g->token = mode == NO_TOKEN ? NULL : "lazy_token";
        if (mode != NO_INIT) {
            g->init_once = lp_new_func(w, "initialize", NULL, 0, NULL);
            if (mode != EXTERNAL_INIT) {
                IrB ib = ir_builder(g->init_once);
                irb_return(&ib, NULL);
            }
        }
        g->addressor = lp_new_func(w, "address", NULL, 0, w->Pointer);
        g->addressor->is_dynamic_replaceable = mode == REPLACEABLE;
        if (mode != EXTERNAL) {
            IrB ab = ir_builder(g->addressor);
            IrValue *raw = irb_global_addr(&ab, g, false);
            irb_return(&ab, irb_inst(&ab, IR_ADDRESS_TO_POINTER_OP, &raw, 1, NULL, NULL, 0)->results[0]);
        }
        IrSlotTy ps[] = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)};
        IrFunc *use = lp_new_func(w, "consume", ps, 1, NULL);
        IrFunc *f = lp_new_func(w, "repeat_read", ps, 2, NULL);
        IrB b = ir_builder(f);
        IrBlock *pre = irb_block(&b), *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
        IrValue *n = b.block->params.items[0], *flag = b.block->params.items[1];
        IrValue *iv = irb_param(&b, head, w->Int64, false, IR_NONE);
        IrValue *fn = irb_func_ref(&b, use);
        IrValue *zero = irb_int(&b, w->Int64, 0);
        irb_cond_br(&b, lp_bi(&b, "cmp_sgt_Int64", w->Int1, (IrValue *[]){n, zero}, 2), pre, exit);
        irb_at(&b, pre);
        irb_br(&b, head, &zero, 1);
        irb_at(&b, head);
        IrValue *next = lp_bi(&b, "add_Int64", w->Int64,
                              (IrValue *[]){iv, irb_int(&b, w->Int64, 1)}, 2);
        if (mode == CONDITIONAL) irb_cond_br(&b, flag, body, exit);
        else irb_br(&b, body, NULL, 0);
        irb_at(&b, body);
        IrValue *tmp = mode == FIXED_SLOT ? irb_alloc_stack(&b, w->Int64, NULL) : NULL;
        if (mode == TRAP) irb_cond_fail(&b, flag, "guard");
        if (mode == EFFECT) (void)irb_apply(&b, fn, NULL, &iv, 1, 0);
        IrValue *addr = irb_global_addr(&b, g, true);
        IrValue *read = irb_load(&b, field ? irb_field(&b, addr, field) : addr, IR_F_TRIVIAL);
        IrValue *v = read;
        if (mode == POINTER)
            v = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, read, w->Int64), IR_F_TRIVIAL);
        if (tmp) irb_dealloc_stack(&b, tmp);
        (void)irb_apply(&b, fn, NULL, &v, 1, 0);
        IrValue *more = lp_bi(&b, "cmp_slt_Int64", w->Int1, (IrValue *[]){next, n}, 2);
        IrSucc edges[] = {{head, 1, 1}, {exit, 2, 0}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, exit);
        irb_return(&b, NULL);

        Arena arena;
        arena_init(&arena, 32768);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_LICM);
        IrBlock *target = mode <= POINTER ? pre : body;
        ok = ok && ir_verify_func(w->m, f) && !f->refused && lp_count_op(f, IR_GLOBAL_INIT_ADDR_OP) == 1 &&
             addr->def->block == target && read->def->block == target &&
             (mode != POINTER || v->def->block == body);
        if (!ok) fprintf(stderr, "FAIL lazy address %u, address in %u, read in %u, expected %u %s\n",
                         mode, addr->def->block->id, read->def->block->id, target->id,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        w->cx->options = saved;
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

/* 2. Scalar accumulator promotion: alloc_stack Int64 loop counter & accumulator. */
static bool test_scalar_promote(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_prom_b", ps, 2, i64);
    IrFunc *fa = lp_new_func(w, "lp_prom_a", ps, 2, i64);

    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrBlock *entry = b.block;
        IrValue *n = entry->params.items[0];
        IrValue *k = entry->params.items[1];
        IrValue *si = irb_alloc_stack(&b, i64, NULL);
        IrValue *sa = irb_alloc_stack(&b, i64, NULL);
        IrValue *z = irb_int(&b, i64, 0);
        irb_store(&b, z, si, IR_F_TRIVIAL);
        irb_store(&b, z, sa, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, hdr);
        IrValue *iv = irb_load(&b, si, IR_F_TRIVIAL);
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
        irb_cond_br(&b, c, body, exit_bb);

        irb_at(&b, body);
        IrValue *ac = irb_load(&b, sa, IR_F_TRIVIAL);
        IrValue *ac2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){ac, k}, 2);
        irb_store(&b, ac2, sa, IR_F_TRIVIAL);
        IrValue *iv_b = irb_load(&b, si, IR_F_TRIVIAL);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv_b, one}, 2);
        irb_store(&b, iv2, si, IR_F_TRIVIAL);
        irb_br(&b, hdr, NULL, 0);

        irb_at(&b, exit_bb);
        IrValue *res = irb_load(&b, sa, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, sa);
        irb_dealloc_stack(&b, si);
        irb_return(&b, res);
    }

    Arena a; arena_init(&a, 32u * 1024u);
    bool changed = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_LICM | IR_LOOP_ROTATE);
    arena_free(&a);
    uint32_t ld_after = lp_count_op(fa, IR_LOAD_OP);

    /* Both initial values are already available. Only the final load remains. */
    bool ok = changed && ld_after == 1 && lp_verify_and_check(w, fb, fa, "scalar_promote", 16, 48);
    world_free(w);
    return ok;
}

static bool test_promoted_seed(void) {
    enum { LAST, ACCESS, PREVIOUS, JOIN, REPLACED };
    for (unsigned mode = LAST; mode <= REPLACED; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        IrSlotTy args[] = {slot(w->Int64, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)};
        IrFunc *before = lp_new_func(w, "promote_before", args, 2, w->Int64);
        IrFunc *after = lp_new_func(w, "promote_after", args, 2, w->Int64);
        for (unsigned k = 0; k < 2; ++k) {
            IrB b = ir_builder(k ? after : before);
            IrValue *x = b.block->params.items[0], *flag = b.block->params.items[1];
            IrValue *a = irb_alloc_stack(&b, w->Int64, NULL);
            IrValue *z = irb_int(&b, w->Int64, 0), *one = irb_int(&b, w->Int64, 1);
            irb_store(&b, z, a, IR_F_TRIVIAL);
            if (mode == JOIN || mode == REPLACED) {
                IrBlock *write = irb_block(&b), *pre = irb_block(&b);
                irb_cond_br(&b, flag, write, pre);
                irb_at(&b, write);
                irb_store(&b, one, a, IR_F_TRIVIAL);
                irb_br(&b, pre, NULL, 0);
                irb_at(&b, pre);
            }
            if (mode != JOIN) {
                IrValue *addr = mode == ACCESS ? irb_begin_access(&b, a, IR_ACCESS_MODIFY, false) : a;
                irb_store(&b, x, addr, IR_F_TRIVIAL);
                if (mode == ACCESS) irb_end_access(&b, addr);
            }
            if (mode == PREVIOUS) {
                IrBlock *pre = irb_block(&b);
                irb_br(&b, pre, NULL, 0);
                irb_at(&b, pre);
            }
            IrBlock *h = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
            IrValue *iv = irb_param(&b, h, w->Int64, false, IR_NONE);
            irb_br(&b, h, &z, 1);
            irb_at(&b, h);
            IrValue *more = lp_bi(&b, "cmp_ult_Int64", w->Int1, (IrValue *[]){iv, one}, 2);
            irb_cond_br(&b, more, body, exit);
            irb_at(&b, body);
            IrValue *old = irb_load(&b, a, IR_F_TRIVIAL);
            IrValue *sum = lp_bi(&b, "add_Int64", w->Int64, (IrValue *[]){old, one}, 2);
            irb_store(&b, sum, a, IR_F_TRIVIAL);
            irb_br(&b, h, &one, 1);
            irb_at(&b, exit);
            IrValue *result = irb_load(&b, a, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, a);
            irb_return(&b, result);
            ir_preds(b.f);
        }
        Arena arena;
        arena_init(&arena, 32768);
        bool changed = ir_opt_loop_pass_with(w->m, after, &arena, IR_LOOP_LICM);
        uint32_t loads = lp_count_op(after, IR_LOAD_OP);
        bool ok = changed && loads == (mode == JOIN ? 2u : 1u) &&
                  lp_verify_and_check(w, before, after, "promoted_seed", 16, 48);
        if (!ok) fprintf(stderr, "FAIL promoted seed %u with %u loads\n", mode, loads);
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

/* 3. IndVarSimplify: eliminate sadd_with_overflow(iv, 1) cond_fail under iv <s limit. */
static bool test_indvar_overflow_elim(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *ov_ty = ty_tuple(w->cx, (TyElem[]){{.type = i64}, {.type = i1}}, 2);
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_ov_b", ps, 1, i64);
    IrFunc *fa = lp_new_func(w, "lp_ov_a", ps, 1, i64);

    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrBlock *entry = b.block;
        IrValue *n = entry->params.items[0];
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *z = irb_int(&b, i64, 0);
        irb_br(&b, hdr, (IrValue *const[]){z, z}, 2);

        irb_at(&b, hdr);
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
        irb_cond_br(&b, c, body, exit_bb);

        irb_at(&b, body);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *z1 = irb_int(&b, i1, 0);
        IrValue *ov = lp_bi(&b, "sadd_with_overflow_Int64", ov_ty,
                            (IrValue *const[]){iv, one, z1}, 3);
        IrValue *next_iv = irb_elem(&b, ov, 0);
        IrValue *did_ov = irb_elem(&b, ov, 1);
        irb_cond_fail(&b, did_ov, "Arithmetic overflow");
        IrValue *acc2 = lp_bi(&b, "xor_Int64", i64, (IrValue *const[]){acc, iv}, 2);
        irb_br(&b, hdr, (IrValue *const[]){next_iv, acc2}, 2);

        irb_at(&b, exit_bb);
        irb_return(&b, acc);
    }

    Arena a; arena_init(&a, 32u * 1024u);
    bool changed = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR);
    arena_free(&a);

    bool ok = changed && lp_count_op(fa, IR_COND_FAIL_OP) == 0 &&
              lp_verify_and_check(w, fb, fa, "indvar_ov_elim", 16, 48);
    world_free(w);
    return ok;
}

/* 4. LoopDeletion: delete provably terminating pure loop with constant trip count. */
static bool test_loop_deletion(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_del_b", ps, 1, i64);
    IrFunc *fa = lp_new_func(w, "lp_del_a", ps, 1, i64);

    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrBlock *entry = b.block;
        IrValue *ret_v = entry->params.items[0];
        IrBlock *hdr = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *z = irb_int(&b, i64, 0);
        irb_br(&b, hdr, &z, 1);

        irb_at(&b, hdr);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *lim = irb_int(&b, i64, 3);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv2, lim}, 2);
        IrSucc sc[2] = {{hdr, 1, 1}, {exit_bb, 2, 0}};
        (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){c, iv2}, 2,
                       &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);

        irb_at(&b, exit_bb);
        irb_return(&b, ret_v);
    }

    Arena a; arena_init(&a, 32u * 1024u);
    bool changed = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_DELETE);
    arena_free(&a);

    bool ok = changed && fa->blocks.count == 2 &&
              lp_verify_and_check(w, fb, fa, "loop_delete", 16, 32);
    world_free(w);
    return ok;
}

static bool test_post_tested_unroll(void) {
    enum { DYNAMIC, OLD_IV, WRAP_STEP, WRAP_END, UNSIGNED_END, LOW_START };
    for (unsigned mode = DYNAMIC; mode <= LOW_START; mode++) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i64 = ty_builtin(w->cx, "Int64"), *i1 = ty_builtin(w->cx, "Int1");
        IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
        IrFunc *before = lp_new_func(w, "lp_post_b", ps, 2, i64);
        IrFunc *after = lp_new_func(w, "lp_post_a", ps, 2, i64);
        for (int which = 0; which < 2; which++) {
            IrB b = ir_builder(which ? after : before);
            IrValue *cell = irb_alloc_stack(&b, i64, NULL);
            irb_store(&b, irb_int(&b, i64, 0), cell, IR_F_TRIVIAL);
            int64_t first[] = {0, 0, INT64_MAX - 1, INT64_MAX, -2, INT64_MIN};
            int64_t end[] = {0, 4, INT64_MAX, INT64_MAX, -1, INT64_MIN + 3};
            IrValue *bounds[2];
            for (int k = 0; k < 2; k++) {
                if (mode == DYNAMIC) {
                    IrValue *mask = irb_int(&b, i64, 7);
                    bounds[k] = lp_bi(&b, "and_Int64", i64,
                                      (IrValue *const[]){b.block->params.items[k], mask}, 2);
                } else bounds[k] = irb_int(&b, i64, k ? end[mode] : first[mode]);
            }
            IrBlock *hdr = irb_block(&b), *exit_bb = irb_block(&b);
            IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
            irb_br(&b, hdr, bounds, 1);
            irb_at(&b, hdr);
            IrValue *count = irb_load(&b, cell, IR_F_TRIVIAL);
            IrValue *one = irb_int(&b, i64, 1);
            IrValue *inc = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){count, one}, 2);
            irb_store(&b, inc, cell, IR_F_TRIVIAL);
            IrValue *step = mode == WRAP_STEP || mode == LOW_START ? irb_int(&b, i64, 2) : one;
            IrValue *next = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, step}, 2);
            const char *cmp = mode == WRAP_END ? "cmp_sle_Int64" :
                              mode == UNSIGNED_END ? "cmp_ule_Int64" : "cmp_slt_Int64";
            IrValue *test = mode == OLD_IV ? iv : next;
            IrValue *c = lp_bi(&b, cmp, i1, (IrValue *const[]){test, bounds[1]}, 2);
            IrSucc sc[2] = {{hdr, 1, 1}, {exit_bb, 2, 0}};
            (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){c, next}, 2,
                           &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);
            irb_at(&b, exit_bb);
            IrValue *res = irb_load(&b, cell, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, cell);
            irb_return(&b, res);
        }
        Arena a; arena_init(&a, 32u * 1024u);
        (void)ir_opt_loop_pass_with(w->m, after, &a, IR_LOOP_UNROLL);
        arena_free(&a);
        bool ok = ir_verify_func(w->m, after);
        if (mode == DYNAMIC)
            ok &= lp_count_bi(after, "lshr_Int64") > 0 && lp_count_bi(after, "and_Int1") > 0;
        else if (mode == LOW_START)
            ok &= lp_count_bi(after, "add_Int64") == 4;
        else
            ok &= lp_count_bi(after, "add_Int64") == 2;
        /* Wrapping cases can run forever, so check only that the loop survives. */
        if (ok && (mode == DYNAMIC || mode == OLD_IV || mode == LOW_START))
            ok = tv_check_exec_with(w, before, after, 256, UINT64_C(0x1005beef2026),
                                    TV_F_OPT_DEFAULT).ok;
        world_free(w);
        if (!ok) { fprintf(stderr, "FAIL post_tested %u\n", mode); return false; }
    }
    return true;
}

/* 5. IEEE-754 bit-exact FP loop (no contraction / no reassociation) with partial unroll. */
static bool test_fp_exact_unroll(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *f64 = ty_builtin(w->cx, "FPIEEE64");
    IrSlotTy ps[3] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = f64, .conv = IR_IN_TRIVIAL}, {.ty = f64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_fp_b", ps, 3, f64);
    IrFunc *fa = lp_new_func(w, "lp_fp_a", ps, 3, f64);

    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrBlock *entry = b.block;
        IrValue *n = entry->params.items[0];
        IrValue *a_v = entry->params.items[1];
        IrValue *b_v = entry->params.items[2];
        IrValue *sacc = irb_alloc_stack(&b, f64, NULL);
        IrValue *zfp = irb_float(&b, f64, 0);
        irb_store(&b, zfp, sacc, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *z = irb_int(&b, i64, 0);
        irb_br(&b, hdr, &z, 1);

        irb_at(&b, hdr);
        IrValue *ac = irb_load(&b, sacc, IR_F_TRIVIAL);
        IrValue *prod = lp_bi(&b, "fmul_FPIEEE64", f64, (IrValue *const[]){a_v, b_v}, 2);
        IrValue *sum = lp_bi(&b, "fadd_FPIEEE64", f64, (IrValue *const[]){ac, prod}, 2);
        irb_store(&b, sum, sacc, IR_F_TRIVIAL);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv2, n}, 2);
        IrSucc sc[2] = {{hdr, 1, 1}, {exit_bb, 2, 0}};
        (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){c, iv2}, 2,
                       &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);

        irb_at(&b, exit_bb);
        IrValue *res = irb_load(&b, sacc, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, sacc);
        irb_return(&b, res);
    }

    Arena a; arena_init(&a, 32u * 1024u);
    (void)ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_ALL);
    arena_free(&a);

    /* Must never emit FMA contraction. */
    bool ok = lp_count_bi(fa, "int_fma_FPIEEE64") == 0 &&
              lp_verify_and_check(w, fb, fa, "fp_exact_unroll", 16, 48);
    world_free(w);
    return ok;
}

/* The end of the range is also the first invalid index. A post-test can
 * reach that index on entry and a pre-test header sees it again on exit. */
static bool test_offset_guard_edges(void) {
    enum { POST, HEADER, BODY };
    for (int mode = POST; mode <= BODY; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i64 = ty_builtin(w->cx, "Int64"), *i1 = ty_builtin(w->cx, "Int1");
        IrSlotTy ps[] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
        IrFunc *before = lp_new_func(w, "offset_b", ps, 1, i64);
        IrFunc *after = lp_new_func(w, "offset_a", ps, 1, i64);
        for (int which = 0; which < 2; ++which) {
            IrB b = ir_builder(which ? after : before);
            IrValue *mask = irb_int(&b, i64, 7);
            IrValue *n = lp_bi(&b, "and_Int64", i64, (IrValue *[]){b.block->params.items[0], mask}, 2);
            IrValue *start = irb_int(&b, i64, 4);
            IrValue *base = irb_int(&b, i64, 13);
            IrValue *cnt = lp_bi(&b, "add_Int64", i64, (IrValue *[]){base, n}, 2);
            IrValue *step = irb_int(&b, i64, 1);
            IrBlock *loop = irb_block(&b), *done = irb_block(&b);
            IrBlock *body = mode == POST ? loop : irb_block(&b);
            IrValue *iv = irb_param(&b, loop, i64, false, IR_NONE);
            irb_br(&b, loop, &start, 1);
            irb_at(&b, mode == BODY ? body : loop);
            IrValue *idx = lp_bi(&b, "add_Int64", i64, (IrValue *[]){base, iv}, 2);
            IrValue *bad = lp_bi(&b, "cmp_uge_Int64", i1, (IrValue *[]){idx, cnt}, 2);
            irb_cond_fail(&b, bad, "range");
            if (mode != POST) {
                irb_at(&b, loop);
                IrValue *enter = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *[]){iv, n}, 2);
                irb_cond_br(&b, enter, body, done);
                irb_at(&b, body);
            }
            IrValue *next = lp_bi(&b, "add_Int64", i64, (IrValue *[]){iv, step}, 2);
            if (mode != POST) irb_br(&b, loop, &next, 1);
            else {
                IrValue *more = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *[]){next, n}, 2);
                IrSucc sc[2] = {{loop, 1, 1}, {done, 2, 0}};
                irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
                         &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);
            }
            irb_at(&b, done);
            irb_return(&b, n);
        }
        ir_opt_loop_pass_with(w->m, after, w->cx->arena, IR_LOOP_INDVAR | IR_LOOP_UNSWITCH);
        bool ok = ir_verify_func(w->m, after);
        if (ok) {
            TvResult r = tv_check_exec_with(w, before, after, 96, 1889, TV_F_OPT_DEFAULT);
            if (!r.ok) fprintf(stderr, "FAIL offset guard %d %s\n", mode, r.why);
            ok = r.ok;
        }
        ok &= lp_count_bi(after, "sadd_with_overflow_Int64") == (unsigned)(mode != HEADER);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_mixed_index_guards(void) {
    enum { LINEAR, PREVIOUS, INCLUSIVE, STRIDED, SHIFTED, CHANGING };
    for (unsigned mode = LINEAR; mode <= CHANGING; mode++) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i64 = ty_builtin(w->cx, "Int64"), *i1 = ty_builtin(w->cx, "Int1");
        IrSlotTy ps[5];
        for (int k = 0; k < 5; k++) ps[k] = (IrSlotTy){.ty = i64, .conv = IR_IN_TRIVIAL};
        IrFunc *before = lp_new_func(w, "mixed_b", ps, 5, i64);
        IrFunc *after = lp_new_func(w, "mixed_a", ps, 5, i64);
        for (int which = 0; which < 2; which++) {
            IrB b = ir_builder(which ? after : before);
            IrValue **a = b.block->params.items;
            IrValue *mask = irb_int(&b, i64, 7);
            IrValue *low = lp_bi(&b, "and_Int64", i64, (IrValue *[]){a[0], mask}, 2);
            IrValue *two = irb_int(&b, i64, 2);
            IrValue *start = lp_bi(&b, "sub_Int64", i64, (IrValue *[]){low, two}, 2);
            IrValue *end = lp_bi(&b, "and_Int64", i64, (IrValue *[]){a[1], mask}, 2);
            IrBlock *loop = irb_block(&b), *done = irb_block(&b);
            IrValue *iv = irb_param(&b, loop, i64, false, IR_NONE);
            irb_br(&b, loop, &start, 1);
            irb_at(&b, loop);
            IrValue *step = mode == STRIDED ? two : irb_int(&b, i64, 1);
            IrValue *next = lp_bi(&b, "add_Int64", i64, (IrValue *[]){iv, step}, 2);
            IrValue *idx = lp_bi(&b, "and_Int64", i64, (IrValue *[]){iv, mask}, 2);
            IrValue *count = mode == CHANGING ? next : a[3];
            IrValue *indices[] = {idx, mode == SHIFTED ? next : iv, iv};
            IrValue *counts[] = {a[2], count, mode == LINEAR ? a[4] : count};
            for (int k = 0; k < 3; k++) {
                IrValue *bad = lp_bi(&b, "cmp_uge_Int64", i1, (IrValue *[]){indices[k], counts[k]}, 2);
                irb_cond_fail(&b, bad, "range");
            }
            IrValue *test = mode == PREVIOUS ? iv : next;
            IrValue *more = lp_bi(&b, mode == INCLUSIVE ? "cmp_sle_Int64" : "cmp_slt_Int64",
                                  i1, (IrValue *[]){test, end}, 2);
            IrSucc sc[2] = {{loop, 1, 1}, {done, 2, 0}};
            irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
                     &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);
            irb_at(&b, done);
            irb_return(&b, end);
        }
        bool ok = true;
        for (int pass = 0; ok && pass < 2; pass++) {
            ir_opt_loop_pass_with(w->m, after, w->cx->arena, IR_LOOP_UNSWITCH);
            ok = ir_verify_func(w->m, after);
        }
        bool guarded = mode == LINEAR || mode == SHIFTED;
        ok &= lp_count_bi(after, "cmp_ugt_Int64") == 1 &&
              lp_count_bi(after, "cmp_ule_Int64") == (unsigned)guarded &&
              lp_count_op(after, IR_COND_FAIL_OP) == (guarded ? 4u : 5u);
        if (ok) ok = tv_check_exec_with(w, before, after, 256, 0x7af3, TV_F_OPT_DEFAULT).ok;
        if (!ok) fprintf(stderr, "FAIL mixed index %u guards=%u traps=%u\n", mode,
                         lp_count_bi(after, "cmp_ugt_Int64"), lp_count_op(after, IR_COND_FAIL_OP));
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

/* 6. SimpleLoopUnswitch: hoist loop-invariant cond_br outside loop. */
static bool test_simple_unswitch(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[3] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i1, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_usw_b", ps, 3, i64);
    IrFunc *fa = lp_new_func(w, "lp_usw_a", ps, 3, i64);

    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrBlock *entry = b.block;
        IrValue *n = entry->params.items[0];
        IrValue *flag = entry->params.items[1];
        IrValue *k = entry->params.items[2];
        IrValue *sacc = irb_alloc_stack(&b, i64, NULL);
        IrValue *z = irb_int(&b, i64, 0);
        irb_store(&b, z, sacc, IR_F_TRIVIAL);
        IrBlock *hdr = irb_block(&b);
        IrBlock *tbb = irb_block(&b);
        IrBlock *fbb = irb_block(&b);
        IrBlock *latch = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, &z, 1);

        irb_at(&b, hdr);
        irb_cond_br(&b, flag, tbb, fbb);

        irb_at(&b, tbb);
        IrValue *a1 = irb_load(&b, sacc, IR_F_TRIVIAL);
        IrValue *a1n = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){a1, k}, 2);
        irb_store(&b, a1n, sacc, IR_F_TRIVIAL);
        irb_br(&b, latch, NULL, 0);

        irb_at(&b, fbb);
        IrValue *a2 = irb_load(&b, sacc, IR_F_TRIVIAL);
        IrValue *a2n = lp_bi(&b, "sub_Int64", i64, (IrValue *const[]){a2, k}, 2);
        irb_store(&b, a2n, sacc, IR_F_TRIVIAL);
        irb_br(&b, latch, NULL, 0);

        irb_at(&b, latch);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv2, n}, 2);
        IrSucc sc[2] = {{hdr, 1, 1}, {exit_bb, 2, 0}};
        (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){c, iv2}, 2,
                       &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);

        irb_at(&b, exit_bb);
        IrValue *res = irb_load(&b, sacc, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, sacc);
        irb_return(&b, res);
    }

    Arena a; arena_init(&a, 32u * 1024u);
    bool changed = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_UNSWITCH);
    arena_free(&a);

    bool ok = changed && ir_verify_func(w->m, fa);
    if (ok) {
        TvResult r = tv_check_exec_with(w, fb, fa, 64, UINT64_C(0x1005beef2026), TV_F_OPT_DEFAULT);
        if (!r.ok) {
            fprintf(stderr, "FAIL loop_opt exec simple_unswitch: %s\n", r.why);
            ok = false;
        }
    }
    world_free(w);
    return ok;
}

/* Negative 1: Never hoist trapping sdiv_Int64 with unknown divisor. */
static bool test_neg_trapping_sdiv(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[3] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *f = lp_new_func(w, "lp_neg_sdiv", ps, 3, i64);
    IrB b = ir_builder(f);
    IrValue *n = b.block->params.items[0];
    IrValue *x = b.block->params.items[1];
    IrValue *d = b.block->params.items[2];
    IrBlock *hdr = irb_block(&b);
    IrBlock *body = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
    IrValue *z = irb_int(&b, i64, 0);
    irb_br(&b, hdr, (IrValue *const[]){z, z}, 2);

    irb_at(&b, hdr);
    IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
    irb_cond_br(&b, c, body, exit_bb);

    irb_at(&b, body);
    IrValue *q = lp_bi(&b, "sdiv_Int64", i64, (IrValue *const[]){x, d}, 2);
    IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, q}, 2);
    IrValue *one = irb_int(&b, i64, 1);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
    irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);

    irb_at(&b, exit_bb);
    irb_return(&b, acc);

    Arena a; arena_init(&a, 32u * 1024u);
    (void)ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_LICM);
    arena_free(&a);

    bool sdiv_in_entry = false;
    for (const IrInst *i = f->blocks.items[0]->first; i; i = i->next) {
        if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, "sdiv_Int64")) sdiv_in_entry = true;
    }
    world_free(w);
    return !sdiv_in_entry;
}

/* Negative 2: Never delete loop with unknown (potentially non-terminating) bound. */
static bool test_neg_no_delete_unknown_trip(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *f = lp_new_func(w, "lp_neg_inf", ps, 1, i64);
    IrB b = ir_builder(f);
    IrValue *n = b.block->params.items[0];
    IrBlock *hdr = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    IrValue *z = irb_int(&b, i64, 0);
    irb_br(&b, hdr, &z, 1);

    irb_at(&b, hdr);
    IrValue *one = irb_int(&b, i64, 1);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
    IrValue *c = lp_bi(&b, "cmp_ne_Int64", i1, (IrValue *const[]){iv2, n}, 2);
    IrSucc sc[2] = {{hdr, 1, 1}, {exit_bb, 2, 0}};
    (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){c, iv2}, 2,
                   &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);

    irb_at(&b, exit_bb);
    irb_return(&b, n);

    Arena a; arena_init(&a, 32u * 1024u);
    bool changed = ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_DELETE);
    arena_free(&a);
    bool ok = !changed && f->blocks.count == 3;
    world_free(w);
    return ok;
}

/* Negative 3: Never promote escaping alloc_stack (address_to_pointer). */
static bool test_neg_escaping_slot(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *f = lp_new_func(w, "lp_neg_esc", ps, 1, i64);
    IrB b = ir_builder(f);
    IrValue *n = b.block->params.items[0];
    IrValue *sa = irb_alloc_stack(&b, i64, NULL);
    IrValue *z = irb_int(&b, i64, 0);
    irb_store(&b, z, sa, IR_F_TRIVIAL);
    IrValue *rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &sa, 1, NULL, NULL, 0)->results[0];
    (void)rp;
    IrBlock *hdr = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    irb_br(&b, hdr, &z, 1);

    irb_at(&b, hdr);
    IrValue *ac = irb_load(&b, sa, IR_F_TRIVIAL);
    IrValue *one = irb_int(&b, i64, 1);
    IrValue *ac2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){ac, one}, 2);
    irb_store(&b, ac2, sa, IR_F_TRIVIAL);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
    IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv2, n}, 2);
    IrSucc sc[2] = {{hdr, 1, 1}, {exit_bb, 2, 0}};
    (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){c, iv2}, 2,
                   &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);

    irb_at(&b, exit_bb);
    IrValue *res = irb_load(&b, sa, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, sa);
    irb_return(&b, res);

    uint32_t ld_before = lp_count_op(f, IR_LOAD_OP);
    Arena a; arena_init(&a, 32u * 1024u);
    (void)ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_LICM);
    arena_free(&a);
    uint32_t ld_after = lp_count_op(f, IR_LOAD_OP);
    world_free(w);
    return ld_after == ld_before;
}

static bool test_srem_pow2_strength_reduce(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_sr_b", ps, 2, i64);
    IrFunc *fa = lp_new_func(w, "lp_sr_a", ps, 2, i64);

    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrValue *n = b.block->params.items[0];
        IrValue *d = b.block->params.items[1];
        IrValue *z = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *d_safe = lp_bi(&b, "or_Int64", i64, (IrValue *const[]){d, one}, 2);
        IrValue *n_lim = lp_bi(&b, "and_Int64", i64,
                               (IrValue *const[]){n, irb_int(&b, i64, 15)}, 2);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){z, z}, 2);

        irb_at(&b, hdr);
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n_lim}, 2);
        irb_cond_br(&b, c, body, exit_bb);

        irb_at(&b, body);
        IrValue *x = lp_bi(&b, "sub_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 5)}, 2);
        IrValue *rem = lp_bi(&b, "srem_Int64", i64, (IrValue *const[]){x, d_safe}, 2);
        IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, rem}, 2);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);

        irb_at(&b, exit_bb);
        irb_return(&b, acc);
    }

    Arena a; arena_init(&a, 32u * 1024u);
    bool changed = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR | IR_LOOP_LICM);
    arena_free(&a);

    bool ok = changed && lp_count_bi(fa, "ashr_Int64") >= 1 && ir_verify_func(w->m, fa);
    if (ok) {
        TvResult r = tv_check_exec_with(w, fb, fa, 64, UINT64_C(0x1005beef2026), TV_F_OPT_DEFAULT);
        if (!r.ok) {
            fprintf(stderr, "FAIL loop_opt exec srem_pow2_sr: %s\n", r.why);
            ok = false;
        }
    }
    world_free(w);
    return ok;
}

static bool test_srem_const_pow2_exact(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_src_b", ps, 1, i64);
    IrFunc *fa = lp_new_func(w, "lp_src_a", ps, 1, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrValue *n = b.block->params.items[0];
        IrValue *z = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *n_lim = lp_bi(&b, "and_Int64", i64,
                               (IrValue *const[]){n, irb_int(&b, i64, 15)}, 2);
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){z, z}, 2);
        irb_at(&b, hdr);
        irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n_lim}, 2),
                    body, exit_bb);
        irb_at(&b, body);
        IrValue *x = lp_bi(&b, "sub_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 5)}, 2);
        IrValue *rem = lp_bi(&b, "srem_Int64", i64, (IrValue *const[]){x, irb_int(&b, i64, 8)}, 2);
        IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, rem}, 2);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);
        irb_at(&b, exit_bb);
        irb_return(&b, acc);
    }
    Arena a; arena_init(&a, 32u * 1024u);
    bool changed = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR | IR_LOOP_LICM);
    arena_free(&a);
    bool ok = changed && lp_count_bi(fa, "srem_Int64") == 0 &&
              lp_count_bi(fa, "ashr_Int64") == 1 &&
              lp_verify_and_check(w, fb, fa, "srem_const_pow2_exact", 16, 48);
    world_free(w);
    return ok;
}

static bool test_licm_pure_call_hoist(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps1[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *pure_fn = lp_new_func(w, "lp_pure_helper", ps1, 1, i64);
    {
        IrB b = ir_builder(pure_fn);
        IrValue *x = b.block->params.items[0];
        IrValue *k = irb_int(&b, i64, 7);
        IrValue *r = lp_bi(&b, "mul_Int64", i64, (IrValue *const[]){x, k}, 2);
        irb_return(&b, r);
    }
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_pcall_b", ps, 2, i64);
    IrFunc *fa = lp_new_func(w, "lp_pcall_a", ps, 2, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrValue *n = b.block->params.items[0];
        IrValue *x = b.block->params.items[1];
        IrValue *z = irb_int(&b, i64, 0);
        IrBlock *hdr = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *ok0 = lp_bi(&b, "cmp_sgt_Int64", i1, (IrValue *const[]){n, z}, 2);
        IrSucc sc0[2] = {{hdr, 1, 2}, {exit_bb, 3, 1}};
        (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){ok0, z, z, z}, 4,
                       &(IrAttrs){.succs = sc0, .succ_count = 2}, NULL, 0);
        irb_at(&b, hdr);
        IrValue *fr = irb_func_ref(&b, pure_fn);
        IrValue *hv = irb_apply(&b, fr, NULL, &x, 1, 0);
        IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, hv}, 2);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv2, n}, 2);
        IrSucc sc[2] = {{hdr, 1, 2}, {exit_bb, 3, 1}};
        (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){c, iv2, acc2, acc2}, 4,
                       &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);
        irb_at(&b, exit_bb);
        IrValue *res = irb_param(&b, exit_bb, i64, false, IR_NONE);
        irb_return(&b, res);
    }
    Arena a; arena_init(&a, 32u * 1024u);
    bool changed = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_LICM);
    arena_free(&a);
    bool in_loop = false, in_pre = false;
    for (uint32_t bi = 0; bi < fa->blocks.count; bi++) {
        IrBlock *bb = fa->blocks.items[bi];
        bool is_self = bb->last && ((bb->last->at.succ_count >= 1 && bb->last->at.succs[0].block == bb) ||
                                    (bb->last->at.succ_count >= 2 && bb->last->at.succs[1].block == bb));
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP) {
                if (is_self) in_loop = true;
                else in_pre = true;
            }
        }
    }
    bool ok = changed && in_pre && !in_loop && ir_verify_func(w->m, fa);
    world_free(w);
    return ok;
}

static bool test_neg_licm_impure_call_no_hoist(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps1[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrSlotTy res1[1] = {{.ty = i64, .conv = IR_OUT_TRIVIAL}};
    IrSig ext_sig = {.rep = IR_REP_THIN, .params = ps1, .param_count = 1,
                     .results = res1, .result_count = 1};
    IrFunc *ext_fn = ir_func(w->m, "lp_ext_opaque", IR_PUBLIC, ir_sig(w->cx, &ext_sig), NULL);
    ext_fn->is_declaration = true;
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *f = lp_new_func(w, "lp_neg_ext", ps, 2, i64);
    IrB b = ir_builder(f);
    IrValue *n = b.block->params.items[0];
    IrValue *x = b.block->params.items[1];
    IrValue *z = irb_int(&b, i64, 0);
    IrBlock *hdr = irb_block(&b);
    IrBlock *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
    IrValue *ok0 = lp_bi(&b, "cmp_sgt_Int64", i1, (IrValue *const[]){n, z}, 2);
    IrSucc sc0[2] = {{hdr, 1, 2}, {exit_bb, 3, 1}};
    (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){ok0, z, z, z}, 4,
                   &(IrAttrs){.succs = sc0, .succ_count = 2}, NULL, 0);
    irb_at(&b, hdr);
    IrValue *fr = irb_func_ref(&b, ext_fn);
    IrValue *hv = irb_apply(&b, fr, NULL, &x, 1, 0);
    IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, hv}, 2);
    IrValue *one = irb_int(&b, i64, 1);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
    IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv2, n}, 2);
    IrSucc sc[2] = {{hdr, 1, 2}, {exit_bb, 3, 1}};
    (void)irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){c, iv2, acc2, acc2}, 4,
                   &(IrAttrs){.succs = sc, .succ_count = 2}, NULL, 0);
    irb_at(&b, exit_bb);
    IrValue *res = irb_param(&b, exit_bb, i64, false, IR_NONE);
    irb_return(&b, res);

    Arena a; arena_init(&a, 32u * 1024u);
    (void)ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_LICM);
    arena_free(&a);
    bool in_loop = false;
    for (const IrInst *i = hdr->first; i; i = i->next) {
        if (i->op == IR_APPLY_OP) in_loop = true;
    }
    world_free(w);
    return in_loop;
}

/* 10. Invariant-branch hoist with switch_enum loop exit + local enum slot folding. */
static bool test_inv_branch_switch_enum_and_fold_slot(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Dcl *c_some = NULL, *c_none = NULL;
    const Ty *opt_ty = tv_trivial_opt_enum(w, "OptVal", i64, &c_some, &c_none);
    IrFunc *slow_fn = declare(w, "slow_step_i64", make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(i64, IR_IN_TRIVIAL)},
        .results = {slot(i64, IR_OUT_TRIVIAL)},
    }), NULL);
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i1, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_inv_sw_b", ps, 2, i64);
    IrFunc *fa = lp_new_func(w, "lp_inv_sw_a", ps, 2, i64);

    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrBlock *entry = b.block;
        IrValue *n = entry->params.items[0];
        IrValue *flag = entry->params.items[1];
        IrBlock *hdr = irb_block(&b);
        IrBlock *fast_bb = irb_block(&b);
        IrBlock *fast_some = irb_block(&b);
        IrBlock *fast_none = irb_block(&b);
        IrBlock *slow_bb = irb_block(&b);
        IrBlock *join_bb = irb_block(&b);
        IrBlock *body_bb = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);

        IrValue *z = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        irb_br(&b, hdr, (IrValue *const[]){z, z}, 2);

        irb_at(&b, hdr);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *slot = irb_alloc_stack(&b, opt_ty, NULL);
        irb_cond_br(&b, flag, fast_bb, slow_bb);

        irb_at(&b, fast_bb);
        IrValue *has = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
        irb_cond_br(&b, has, fast_some, fast_none);

        irb_at(&b, fast_some);
        IrValue *ev_s = irb_enum(&b, opt_ty, c_some, iv);
        irb_store(&b, ev_s, slot, IR_F_TRIVIAL);
        irb_br(&b, join_bb, NULL, 0);

        irb_at(&b, fast_none);
        IrValue *ev_n = irb_enum(&b, opt_ty, c_none, NULL);
        irb_store(&b, ev_n, slot, IR_F_TRIVIAL);
        irb_br(&b, join_bb, NULL, 0);

        irb_at(&b, slow_bb);
        IrValue *fr = irb_func_ref(&b, slow_fn);
        IrValue *sv = irb_apply(&b, fr, NULL, &iv, 1, 0);
        IrValue *ev_sl = irb_enum(&b, opt_ty, c_some, sv);
        irb_store(&b, ev_sl, slot, IR_F_TRIVIAL);
        irb_br(&b, join_bb, NULL, 0);

        irb_at(&b, join_bb);
        IrValue *lv = irb_load(&b, slot, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, slot);
        IrCase cs[2] = {{.decl = c_some}, {.decl = c_none}};
        IrBlock *bs[2] = {body_bb, exit_bb};
        irb_switch_enum(&b, lv, cs, bs, 2);

        irb_at(&b, body_bb);
        IrValue *pv = irb_param(&b, body_bb, i64, false, IR_NONE);
        IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, pv}, 2);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);

        irb_at(&b, exit_bb);
        irb_return(&b, acc);
    }

    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_UNSWITCH | IR_LOOP_LICM);
    arena_free(&a);
    bool ok = ch && ir_verify_func(w->m, fa) && lp_count_op(fa, IR_ALLOC_STACK_OP) <= 1u;
    if (ok) {
        TvResult r = tv_check_exec_with(w, fb, fa, 64, UINT64_C(0x1005beef2026), TV_F_OPT_DEFAULT);
        if (!r.ok) {
            fprintf(stderr, "FAIL loop_opt exec inv_branch_sw_enum_fold: %s\n", r.why);
            ok = false;
        }
    }
    world_free(w);
    return ok;
}

static bool test_local_lane_read(void) {
    enum { DIRECT, WRAPPER, FLOATING, TRUNCATED, MASKED, LARGE_MASK, REWRITE, ENDED,
           SHARED, LATE, UNKNOWN, EXTERNAL, SMALL, SIZE };
    for (unsigned mode = DIRECT; mode <= SIZE; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *i32 = ty_builtin(w->cx, "Int32");
        const Ty *elem = mode == FLOATING ? ty_builtin(w->cx, "FPIEEE64") : w->Int64;
        const char *shape = mode == FLOATING ? "Vec64xFPIEEE64" : mode == SMALL ? "Vec2xInt32" : "Vec64xInt64";
        if (mode == SMALL) elem = i32;
        const Ty *vec = ty_builtin(w->cx, shape);
        const Dcl *field = NULL;
        const Ty *ty = mode == WRAPPER || mode == UNKNOWN ?
            tv_swift_value_struct(w, mode == WRAPPER ? "PackedBlock" : "UnknownGroup", vec, &field) : vec;
        IrSlotTy ps[] = {slot(ty, IR_IN_TRIVIAL), slot(ty, IR_IN_TRIVIAL),
                         slot(w->Int64, IR_IN_TRIVIAL), slot(i32, IR_IN_TRIVIAL),
                         slot(ty, IR_INDIRECT_INOUT)};
        IrFunc *f = lp_new_func(w, "local_lane_read", ps, 5, elem);
        IrB b = ir_builder(f);
        IrValue **p = b.block->params.items;
        IrValue *src = mode == EXTERNAL ? p[4] : irb_alloc_stack(&b, ty, NULL);
        irb_store(&b, p[0], src, IR_F_TRIVIAL);
        IrBlock *body = irb_block(&b);
        irb_br(&b, body, NULL, 0);
        irb_at(&b, body);
        IrValue *index = p[2];
        if (mode == MASKED || mode == LARGE_MASK)
            index = lp_bi(&b, "and_Int64", w->Int64, (IrValue *[]){index,
                           irb_int(&b, w->Int64, mode == MASKED ? 31 : 127)}, 2);
        IrValue *v = irb_load(&b, src, IR_F_TRIVIAL);
        if (field) v = irb_field(&b, v, field);
        if (mode == REWRITE) irb_store(&b, p[1], src, IR_F_TRIVIAL);
        if (mode == ENDED) irb_dealloc_stack(&b, src);
        if (mode == LATE) index = lp_bi(&b, "add_Int64", w->Int64, (IrValue *[]){index, index}, 2);
        IrValue *idx = mode == DIRECT ? p[3] :
            lp_bi(&b, mode == TRUNCATED ? "trunc_Int64_Int32" : "truncOrBitCast_Int64_Int32", i32, &index, 1);
        const char *name = one_printf(w->cx->arena, "extractelement_%s_Int32", shape);
        IrValue *got = lp_bi(&b, name, elem, (IrValue *[]){v, idx}, 2);
        if (mode == SHARED) irb_store(&b, v, p[4], IR_F_TRIVIAL);
        if (mode != ENDED && mode != EXTERNAL) irb_dealloc_stack(&b, src);
        irb_return(&b, got);
        Arena arena;
        arena_init(&arena, 32768);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_IDIOM);
        bool narrow = mode < SHARED;
        ok = ok && ir_verify_func(w->m, f) && !f->refused && lp_count_bi(f, name) == !narrow &&
             lp_count_op(f, IR_LOAD_OP) == 1 && lp_count_op(f, IR_INDEX_ADDR_OP) == narrow;
        if (narrow && ok) {
            IrInst *load = got->def;
            ok = load->op == IR_LOAD_OP && load->operands[0]->ty == elem &&
                 lp_count_bi(f, mode == DIRECT ? "and_Int32" : "and_Int64") == (mode == LARGE_MASK ? 2 : 1);
            if (mode == ENDED) ok &= load->next->op == IR_DEALLOC_STACK_OP;
            if (mode == REWRITE) ok &= load->next->op == IR_STORE_OP && load->next->operands[0] == p[1];
        }
        if (!ok) fprintf(stderr, "FAIL local lane read %u\n", mode);
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_local_lane_update(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *vec = ty_builtin(w->cx, "Vec4xInt32"), *i32 = ty_builtin(w->cx, "Int32");
    IrSlotTy ps[] = {slot(vec, IR_IN_TRIVIAL), slot(i32, IR_IN_TRIVIAL), slot(i32, IR_IN_TRIVIAL),
                     slot(ty_builtin(w->cx, "Int1"), IR_IN_TRIVIAL)};
    bool ok = true;
    enum { SIMPLE, CHANGED, ESCAPED, OLD, LIVE, OVERWRITE, EARLY };
    for (unsigned mode = SIMPLE; mode <= EARLY; ++mode) {
        IrFunc *f = lp_new_func(w, one_printf(w->cx->arena, "lane_update_%u", mode), ps, 4, vec);
        IrB b = ir_builder(f);
        IrValue **p = b.block->params.items;
        IrValue *addr = irb_alloc_stack(&b, vec, NULL);
        irb_store(&b, p[0], addr, IR_F_TRIVIAL);
        IrValue *old = irb_load(&b, addr, IR_F_TRIVIAL);
        IrBlock *middle = irb_block(&b), *join = irb_block(&b);
        irb_cond_br(&b, p[3], middle, join);
        irb_at(&b, middle);
        if (mode == CHANGED) irb_store(&b, p[0], addr, IR_F_TRIVIAL);
        if (mode == ESCAPED) (void)irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &addr, 1, NULL, NULL, 0);
        irb_br(&b, join, NULL, 0);
        irb_at(&b, join);
        const char *set = "insertelement_Vec4xInt32_Int32_Int32";
        IrValue *v = lp_bi(&b, set, vec, (IrValue *[]){old, p[1], p[2]}, 3);
        IrValue *out = mode == EARLY ? lp_bi(&b, "xor_Vec4xInt32", vec, (IrValue *[]){v, p[0]}, 2) : NULL;
        irb_store(&b, v, addr, IR_F_TRIVIAL);
        if (mode == OVERWRITE) {
            irb_store(&b, p[0], addr, IR_F_TRIVIAL);
            out = lp_bi(&b, "add_Vec4xInt32", vec, (IrValue *[]){v, v}, 2);
        }
        if (!out) out = mode == OLD ? old : mode == LIVE ? v : irb_load(&b, addr, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, addr);
        irb_return(&b, out);
        Arena a;
        arena_init(&a, 32768);
        ok &= ir_verify_func(w->m, f);
        ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_IDIOM);
        bool narrow = mode == SIMPLE || mode == LIVE || mode == OVERWRITE;
        ok &= ir_verify_func(w->m, f) && lp_count_bi(f, set) == !narrow &&
              lp_count_op(f, IR_INDEX_ADDR_OP) == narrow && lp_count_bi(f, "and_Int32") == narrow;
        if (mode == LIVE || mode == OVERWRITE) {
            IrInst *snap = old->def;
            ok &= snap->block == join && snap->prev && snap->prev->op == IR_STORE_OP &&
                  snap->prev->operands[0] == p[1] && snap->operands[0] == addr;
            if (mode == LIVE) ok &= join->last->operands[0] == old;
            else ok &= snap->next && snap->next->op == IR_STORE_OP &&
                       snap->next->operands[1] == addr && out->def->operands[0] == old &&
                       out->def->operands[1] == old;
        }
        arena_free(&a);
    }
    world_free(w);
    return ok;
}

/* An enum tag selects an element and the matching next state. The state
 * must not be forwarded when both cases can reach its use. */
static bool test_enum_join_args(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = w->Int64;
    const Dcl *some, *none;
    const Ty *opt = tv_trivial_opt_enum(w, "Maybe", i64, &some, &none);
    IrSlotTy ps[] = {slot(i64, IR_IN_TRIVIAL), slot(ty_builtin(w->cx, "Int1"), IR_IN_TRIVIAL)};
    bool ok = true;
    for (unsigned shared = 0; shared < 2; ++shared) {
        IrFunc *pair[2];
        for (unsigned z = 0; z < 2; ++z) {
            const char *name = one_printf(w->cx->arena, "join_%u_%u", shared, z);
            pair[z] = lp_new_func(w, name, ps, 2, i64);
            IrB b = ir_builder(pair[z]);
            IrValue *x = b.block->params.items[0], *flag = b.block->params.items[1];
            IrBlock *yes = irb_block(&b), *no = irb_block(&b), *join = irb_block(&b);
            IrBlock *hit = irb_block(&b), *miss = irb_block(&b);
            IrValue *addr = irb_alloc_stack(&b, opt, NULL);
            irb_cond_br(&b, flag, yes, no);
            irb_at(&b, yes);
            IrValue *next = irb_int(&b, i64, 13);
            irb_store(&b, irb_enum(&b, opt, some, x), addr, IR_F_TRIVIAL);
            irb_br(&b, join, &next, 1);
            irb_at(&b, no);
            irb_store(&b, irb_enum(&b, opt, none, NULL), addr, IR_F_TRIVIAL);
            irb_br(&b, join, &x, 1);
            irb_at(&b, join);
            IrValue *state = irb_param(&b, join, i64, false, IR_NONE);
            IrValue *v = irb_load(&b, addr, IR_F_TRIVIAL);
            irb_dealloc_stack(&b, addr);
            irb_switch_enum(&b, v, (IrCase[]){{.decl=some}, {.decl=none}}, (IrBlock *[]){hit, miss}, 2);
            irb_at(&b, hit);
            IrValue *payload = irb_param(&b, hit, i64, false, IR_NONE);
            irb_return(&b, lp_bi(&b, "add_Int64", i64, (IrValue *[]){payload, state}, 2));
            irb_at(&b, miss);
            irb_return(&b, shared ? state : x);
        }
        Arena a;
        arena_init(&a, 32768);
        ir_opt_loop_pass_with(w->m, pair[1], &a, IR_LOOP_IDIOM);
        ok &= lp_count_op(pair[1], IR_ALLOC_STACK_OP) == shared && ir_verify_func(w->m, pair[1]);
        if (ok) ok &= tv_check_exec_with(w, pair[0], pair[1], 64, 1719, TV_F_OPT_DEFAULT).ok;
        arena_free(&a);
    }
    world_free(w);
    return ok;
}

static bool test_dup_cmp_uge_elim(void) {
    World *w = world_new();
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_dup_uge_b", ps, 2, i64);
    IrFunc *fa = lp_new_func(w, "lp_dup_uge_a", ps, 2, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrValue *idx = b.block->params.items[0];
        IrValue *cnt = b.block->params.items[1];
        IrValue *c1 = lp_bi(&b, "cmp_uge_Int64", i1, (IrValue *const[]){idx, cnt}, 2);
        irb_inst(&b, IR_COND_FAIL_OP, &c1, 1, NULL, NULL, 0);
        IrBlock *bb2 = irb_block(&b);
        irb_br(&b, bb2, NULL, 0);
        irb_at(&b, bb2);
        IrValue *c2 = lp_bi(&b, "cmp_uge_Int64", i1, (IrValue *const[]){idx, cnt}, 2);
        irb_inst(&b, IR_COND_FAIL_OP, &c2, 1, NULL, NULL, 0);
        irb_return(&b, idx);
    }
    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR | IR_LOOP_UNSWITCH);
    arena_free(&a);
    bool ok = ch && ir_verify_func(w->m, fa) && lp_count_op(fa, IR_COND_FAIL_OP) == 1u;
    if (ok) {
        TvResult r = tv_check_exec_with(w, fb, fa, 64, UINT64_C(0x1005a1b2c3d4), TV_F_OPT_DEFAULT);
        if (!r.ok) {
            fprintf(stderr, "FAIL loop_opt exec dup_cmp_uge_elim: %s\n", r.why);
            ok = false;
        }
    }
    world_free(w);
    return ok;
}

static bool test_neg_dup_cmp_uge_clobber(void) {
    World *w = world_new();
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy sp_p[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrSlotTy sp_r[1] = {{.ty = i64, .conv = IR_OUT_TRIVIAL}};
    IrFunc *clob_fn = ir_func(w->m, "lp_ext_clob", IR_EXTERNAL, ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_THIN,
        .param_count = 1,
        .result_count = 1,
        .params = sp_p,
        .results = sp_r,
    }), NULL);
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fa = lp_new_func(w, "lp_neg_dup_uge", ps, 2, i64);
    IrB b = ir_builder(fa);
    IrValue *idx = b.block->params.items[0];
    IrValue *cnt = b.block->params.items[1];
    IrValue *c1 = lp_bi(&b, "cmp_uge_Int64", i1, (IrValue *const[]){idx, cnt}, 2);
    irb_inst(&b, IR_COND_FAIL_OP, &c1, 1, NULL, NULL, 0);
    IrBlock *bb2 = irb_block(&b);
    irb_br(&b, bb2, NULL, 0);
    irb_at(&b, bb2);
    IrValue *fr = irb_func_ref(&b, clob_fn);
    IrValue *rv = irb_apply(&b, fr, NULL, &idx, 1, 0);
    IrValue *c2 = lp_bi(&b, "cmp_uge_Int64", i1, (IrValue *const[]){idx, cnt}, 2);
    irb_inst(&b, IR_COND_FAIL_OP, &c2, 1, NULL, NULL, 0);
    irb_return(&b, rv);
    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR | IR_LOOP_UNSWITCH);
    arena_free(&a);
    bool ok = !ch && ir_verify_func(w->m, fa) && lp_count_op(fa, IR_COND_FAIL_OP) == 2u;
    world_free(w);
    return ok;
}

static bool test_inv_branch_hoist_with_call(void) {
    World *w = world_new();
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy sp_p[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrSlotTy sp_r[1] = {{.ty = i64, .conv = IR_OUT_TRIVIAL}};
    IrFunc *live_fn = ir_func(w->m, "lp_ext_step", IR_EXTERNAL, ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_THIN,
        .param_count = 1,
        .result_count = 1,
        .params = sp_p,
        .results = sp_r,
    }), NULL);
    IrFunc *cold_fn = ir_func(w->m, "lp_ext_cold", IR_EXTERNAL, ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_THIN,
        .param_count = 1,
        .result_count = 1,
        .params = sp_p,
        .results = sp_r,
    }), NULL);
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i1, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_inv_call_b", ps, 2, i64);
    IrFunc *fa = lp_new_func(w, "lp_inv_call_a", ps, 2, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrValue *n_raw = b.block->params.items[0];
        IrValue *flag = b.block->params.items[1];
        IrValue *seven = irb_int(&b, i64, 7);
        IrValue *n = lp_bi(&b, "and_Int64", i64, (IrValue *const[]){n_raw, seven}, 2);
        IrBlock *hdr = irb_block(&b);
        IrBlock *fast_bb = irb_block(&b);
        IrBlock *slow_bb = irb_block(&b);
        IrBlock *latch = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *z = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        irb_br(&b, hdr, (IrValue *const[]){z, z}, 2);

        irb_at(&b, hdr);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *cond = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
        irb_cond_br(&b, cond, fast_bb, exit_bb);

        irb_at(&b, fast_bb);
        IrBlock *live_bb = irb_block(&b);
        irb_cond_br(&b, flag, slow_bb, live_bb);

        irb_at(&b, slow_bb);
        IrValue *cf = irb_func_ref(&b, cold_fn);
        IrValue *cv = irb_apply(&b, cf, NULL, &iv, 1, 0);
        irb_br(&b, latch, &cv, 1);

        irb_at(&b, live_bb);
        IrValue *lf = irb_func_ref(&b, live_fn);
        IrValue *lv = irb_apply(&b, lf, NULL, &iv, 1, 0);
        irb_br(&b, latch, &lv, 1);

        irb_at(&b, latch);
        IrValue *stepv = irb_param(&b, latch, i64, false, IR_NONE);
        IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, stepv}, 2);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);

        irb_at(&b, exit_bb);
        irb_return(&b, acc);
    }
    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_UNSWITCH);
    arena_free(&a);
    bool ok = ch && ir_verify_func(w->m, fa);
    if (ok) {
        TvResult r = tv_check_exec_with(w, fb, fa, 32, UINT64_C(0x1005c0de2026), TV_F_OPT_DEFAULT);
        if (!r.ok) {
            fprintf(stderr, "FAIL loop_opt exec inv_branch_hoist_with_call: %s\n", r.why);
            ok = false;
        }
    }
    world_free(w);
    return ok;
}

static bool test_dom_cmp_uge_cond_entry_loop(void) {
    World *w = world_new();
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i1, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_dom_uge_ce_b", ps, 2, i64);
    IrFunc *fa = lp_new_func(w, "lp_dom_uge_ce_a", ps, 2, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrValue *n_raw = b.block->params.items[0];
        IrValue *flag = b.block->params.items[1];
        IrValue *n = lp_bi(&b, "and_Int64", i64, (IrValue *const[]){n_raw, irb_int(&b, i64, 7)}, 2);
        IrValue *z = irb_int(&b, i64, 0);
        IrValue *one = irb_int(&b, i64, 1);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        /* Enter loop via cond_br so no pre-existing unconditional preheader exists. */
        IrSucc entry_succs[2] = {
            {.block = hdr, .first = 1, .count = 2},
            {.block = exit_bb, .first = 3, .count = 1},
        };
        irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){flag, z, z, z}, 4,
                 &(IrAttrs){.succs = entry_succs, .succ_count = 2}, NULL, 0);

        irb_at(&b, hdr);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *lt = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
        IrSucc hdr_succs[2] = {
            {.block = body, .first = 1, .count = 0},
            {.block = exit_bb, .first = 1, .count = 1},
        };
        irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){lt, acc}, 2,
                 &(IrAttrs){.succs = hdr_succs, .succ_count = 2}, NULL, 0);

        irb_at(&b, body);
        IrValue *uge = lp_bi(&b, "cmp_uge_Int64", i1, (IrValue *const[]){iv, n}, 2);
        irb_inst(&b, IR_COND_FAIL_OP, &uge, 1, NULL, NULL, 0);
        IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, iv}, 2);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);

        irb_at(&b, exit_bb);
        IrValue *rv = irb_param(&b, exit_bb, i64, false, IR_NONE);
        irb_return(&b, rv);
    }
    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR | IR_LOOP_UNSWITCH);
    arena_free(&a);
    bool ok = ch && ir_verify_func(w->m, fa) && lp_count_op(fa, IR_COND_FAIL_OP) == 0u;
    if (ok) {
        TvResult r = tv_check_exec_with(w, fb, fa, 64, UINT64_C(0x1005d0ce2026), TV_F_OPT_DEFAULT);
        if (!r.ok) {
            fprintf(stderr, "FAIL loop_opt exec dom_cmp_uge_cond_entry_loop: %s\n", r.why);
            ok = false;
        }
    }
    world_free(w);
    return ok;
}

static bool test_fwd_hdr_count_across_payload_store(void) {
    World *w = world_new();
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fa = lp_new_func(w, "lp_fwd_hdr_ok", ps, 2, i64);
    IrB b = ir_builder(fa);
    IrValue *bits = b.block->params.items[0];
    IrValue *val = b.block->params.items[1];
    IrValue *mask = irb_int(&b, i64, -8);
    IrValue *o16 = irb_int(&b, i64, 16);
    IrValue *o32 = irb_int(&b, i64, 32);
    IrValue *base_i = lp_bi(&b, "and_Int64", i64, (IrValue *const[]){bits, mask}, 2);
    IrValue *base_p = lp_bi(&b, "inttoptr_RawPointer", raw, &base_i, 1);
    IrValue *p16a = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, o16}, 2, NULL, NULL, 0)->results[0];
    IrValue *a16a = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &p16a, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
    IrValue *c1 = irb_inst(&b, IR_LOAD_OP, &a16a, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    /* Store into payload at +32 must not clobber +16 count. */
    IrValue *p32 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, o32}, 2, NULL, NULL, 0)->results[0];
    IrValue *a32 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &p32, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
    irb_inst(&b, IR_STORE_OP, (IrValue *const[]){val, a32}, 2, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
    /* Second block ensures ir_opt_loop_pass_with runs (requires >= 2 blocks). */
    IrBlock *bb2 = irb_block(&b);
    irb_br(&b, bb2, NULL, 0);
    irb_at(&b, bb2);
    IrValue *p16b = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, o16}, 2, NULL, NULL, 0)->results[0];
    IrValue *a16b = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &p16b, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
    IrValue *c2 = irb_inst(&b, IR_LOAD_OP, &a16b, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *sum = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){c1, c2}, 2);
    irb_return(&b, sum);

    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR | IR_LOOP_UNSWITCH);
    arena_free(&a);
    bool ok = ch && ir_verify_func(w->m, fa) && lp_count_op(fa, IR_LOAD_OP) == 1u;
    world_free(w);
    return ok;
}

static bool test_neg_fwd_hdr_count_across_call(void) {
    World *w = world_new();
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    IrSlotTy sp_p[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrSlotTy sp_r[1] = {{.ty = i64, .conv = IR_OUT_TRIVIAL}};
    IrFunc *clob_fn = ir_func(w->m, "lp_ext_hdr_clob", IR_EXTERNAL, ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_THIN,
        .param_count = 1,
        .result_count = 1,
        .params = sp_p,
        .results = sp_r,
    }), NULL);
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fa = lp_new_func(w, "lp_neg_fwd_hdr", ps, 1, i64);
    IrB b = ir_builder(fa);
    IrValue *bits = b.block->params.items[0];
    IrValue *mask = irb_int(&b, i64, -8);
    IrValue *o16 = irb_int(&b, i64, 16);
    IrValue *base_i = lp_bi(&b, "and_Int64", i64, (IrValue *const[]){bits, mask}, 2);
    IrValue *base_p = lp_bi(&b, "inttoptr_RawPointer", raw, &base_i, 1);
    IrValue *p16a = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, o16}, 2, NULL, NULL, 0)->results[0];
    IrValue *a16a = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &p16a, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
    IrValue *c1 = irb_inst(&b, IR_LOAD_OP, &a16a, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrBlock *bb2 = irb_block(&b);
    irb_br(&b, bb2, NULL, 0);
    irb_at(&b, bb2);
    IrValue *fr = irb_func_ref(&b, clob_fn);
    (void)irb_apply(&b, fr, NULL, &bits, 1, 0);
    IrValue *p16b = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, o16}, 2, NULL, NULL, 0)->results[0];
    IrValue *a16b = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &p16b, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
    IrValue *c2 = irb_inst(&b, IR_LOAD_OP, &a16b, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *sum = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){c1, c2}, 2);
    irb_return(&b, sum);

    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR | IR_LOOP_UNSWITCH);
    arena_free(&a);
    bool ok = !ch && ir_verify_func(w->m, fa) && lp_count_op(fa, IR_LOAD_OP) == 2u;
    world_free(w);
    return ok;
}

static bool test_memchr_byte_scan_idiom(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i8 = ty_builtin(w->cx, "Int8");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    IrSlotTy ps[4] = {
        {.ty = raw, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i8,  .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fa = lp_new_func(w, "lp_memchr_scan", ps, 4, i64);
    IrB b = ir_builder(fa);
    IrValue *base = b.block->params.items[0];
    IrValue *lo = b.block->params.items[1];
    IrValue *hi = b.block->params.items[2];
    IrValue *needle = b.block->params.items[3];
    IrBlock *scan = irb_block(&b);
    IrBlock *found = irb_block(&b);
    IrBlock *step = irb_block(&b);
    IrBlock *exit = irb_block(&b);
    IrValue *j = irb_param(&b, scan, i64, false, IR_NONE);
    irb_br(&b, scan, &lo, 1);

    irb_at(&b, scan);
    IrValue *rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base, j}, 2, NULL, NULL, 0)->results[0];
    IrValue *ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp, 1, &(IrAttrs){.ty = i8}, NULL, 0)->results[0];
    IrValue *bv = irb_inst(&b, IR_LOAD_OP, &ad, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *eq = lp_bi(&b, "cmp_eq_Int8", i1, (IrValue *const[]){bv, needle}, 2);
    irb_cond_br(&b, eq, found, step);

    irb_at(&b, found);
    irb_return(&b, j);

    irb_at(&b, step);
    IrValue *one = irb_int(&b, i64, 1);
    IrValue *j1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){j, one}, 2);
    IrValue *more = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){j1, hi}, 2);
    IrSucc ss[2] = {{.block = scan, .first = 1, .count = 1}, {.block = exit, .first = 2, .count = 0}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){more, j1}, 2, &(IrAttrs){.succs = ss, .succ_count = 2}, NULL, 0);

    irb_at(&b, exit);
    irb_return(&b, irb_int(&b, i64, -1));

    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass(w->m, fa, &a);
    arena_free(&a);
    bool saw_call = false;
    for (uint32_t bi = 0; bi < fa->blocks.count; bi++) {
        for (const IrInst *it = fa->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_APPLY_OP && it->operands[0]->def &&
                it->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                it->operands[0]->def->at.func && it->operands[0]->def->at.func->symbol &&
                strcmp(it->operands[0]->def->at.func->symbol, "memchr") == 0)
                saw_call = true;
        }
    }
    bool ok = ch && saw_call && ir_verify_func(w->m, fa);
    world_free(w);
    return ok;
}

static bool test_neg_memchr_impure_scan(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i8 = ty_builtin(w->cx, "Int8");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    IrSlotTy sp_p[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrSlotTy sp_r[1] = {{.ty = i64, .conv = IR_OUT_TRIVIAL}};
    IrFunc *obs = ir_func(w->m, "lp_ext_scan_obs", IR_EXTERNAL, ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_THIN, .param_count = 1, .result_count = 1, .params = sp_p, .results = sp_r,
    }), NULL);
    IrSlotTy ps[4] = {
        {.ty = raw, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i8,  .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fa = lp_new_func(w, "lp_neg_memchr_obs", ps, 4, i64);
    IrB b = ir_builder(fa);
    IrValue *base = b.block->params.items[0];
    IrValue *lo = b.block->params.items[1];
    IrValue *hi = b.block->params.items[2];
    IrValue *needle = b.block->params.items[3];
    IrBlock *scan = irb_block(&b);
    IrBlock *found = irb_block(&b);
    IrBlock *step = irb_block(&b);
    IrBlock *exit = irb_block(&b);
    IrValue *j = irb_param(&b, scan, i64, false, IR_NONE);
    irb_br(&b, scan, &lo, 1);

    irb_at(&b, scan);
    (void)irb_apply(&b, irb_func_ref(&b, obs), NULL, &j, 1, 0);
    IrValue *rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base, j}, 2, NULL, NULL, 0)->results[0];
    IrValue *ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp, 1, &(IrAttrs){.ty = i8}, NULL, 0)->results[0];
    IrValue *bv = irb_inst(&b, IR_LOAD_OP, &ad, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *eq = lp_bi(&b, "cmp_eq_Int8", i1, (IrValue *const[]){bv, needle}, 2);
    irb_cond_br(&b, eq, found, step);

    irb_at(&b, found);
    irb_return(&b, j);

    irb_at(&b, step);
    IrValue *one = irb_int(&b, i64, 1);
    IrValue *j1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){j, one}, 2);
    IrValue *more = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){j1, hi}, 2);
    IrSucc ss[2] = {{.block = scan, .first = 1, .count = 1}, {.block = exit, .first = 2, .count = 0}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){more, j1}, 2, &(IrAttrs){.succs = ss, .succ_count = 2}, NULL, 0);

    irb_at(&b, exit);
    irb_return(&b, irb_int(&b, i64, -1));

    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_loop_pass(w->m, fa, &a);
    arena_free(&a);
    bool saw_memchr = false;
    for (uint32_t bi = 0; bi < fa->blocks.count; bi++) {
        for (const IrInst *it = fa->blocks.items[bi]->first; it; it = it->next) {
            if (it->op == IR_APPLY_OP && it->operands[0]->def &&
                it->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                it->operands[0]->def->at.func && it->operands[0]->def->at.func->symbol &&
                strcmp(it->operands[0]->def->at.func->symbol, "memchr") == 0)
                saw_memchr = true;
        }
    }
    bool ok = !saw_memchr && ir_verify_func(w->m, fa);
    world_free(w);
    return ok;
}

static bool build_select_min_diamond(World *w, IrFunc *f, bool use_hdr_lim) {
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    const Dcl *fa = NULL, *fb = NULL;
    const Ty *pair = tv_trivial_pair_struct(w, "HeapPair", i64, &fa, &fb);
    (void)fb;
    IrB b = ir_builder(f);
    IrValue *bits = b.block->params.items[0];
    IrValue *idx = b.block->params.items[1];
    IrValue *param_lim = b.block->params.items[2];
    IrValue *mask = irb_int(&b, i64, -8);
    IrValue *o16 = irb_int(&b, i64, 16);
    IrValue *o32 = irb_int(&b, i64, 32);
    IrValue *one = irb_int(&b, i64, 1);
    IrValue *two = irb_int(&b, i64, 2);
    IrValue *four = irb_int(&b, i64, 4);
    IrValue *base_i = lp_bi(&b, "and_Int64", i64, (IrValue *const[]){bits, mask}, 2);
    IrValue *hdr_p = lp_bi(&b, "inttoptr_RawPointer", raw, &base_i, 1);
    IrValue *lim = param_lim;
    if (use_hdr_lim) {
        IrValue *p16 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){hdr_p, o16}, 2, NULL, NULL, 0)->results[0];
        IrValue *a16 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &p16, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        lim = irb_inst(&b, IR_LOAD_OP, &a16, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    }
    IrValue *base = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){hdr_p, o32}, 2, NULL, NULL, 0)->results[0];
    IrBlock *bb_pred = irb_block(&b);
    IrBlock *bb_cmp_a = irb_block(&b);
    IrBlock *bb_join = irb_block(&b);
    IrBlock *bb_cmp_b = irb_block(&b);
    IrBlock *bb_exit = irb_block(&b);
    IrBlock *bb_done = irb_block(&b);
    IrBlock *bb_swap = irb_block(&b);
    irb_br(&b, bb_pred, &idx, 1);

    irb_at(&b, bb_pred);
    IrValue *i = irb_param(&b, bb_pred, i64, false, IR_NONE);
    IrValue *sh = lp_bi(&b, "shl_Int64", i64, (IrValue *const[]){i, one}, 2);
    IrValue *l = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){sh, one}, 2);
    IrValue *r = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){sh, two}, 2);
    IrValue *cl = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){l, lim}, 2);
    IrSucc ps[2] = {{.block = bb_cmp_a, .first = 1, .count = 0}, {.block = bb_join, .first = 1, .count = 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){cl, i}, 2, &(IrAttrs){.succs = ps, .succ_count = 2}, NULL, 0);

    irb_at(&b, bb_cmp_a);
    IrValue *ol = lp_bi(&b, "shl_Int64", i64, (IrValue *const[]){l, four}, 2);
    IrValue *pl = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base, ol}, 2, NULL, NULL, 0)->results[0];
    IrValue *al = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &pl, 1, &(IrAttrs){.ty = pair}, NULL, 0)->results[0];
    IrValue *fl = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &al, 1, &(IrAttrs){.decl = fa}, NULL, 0)->results[0];
    IrValue *vl = irb_inst(&b, IR_LOAD_OP, &fl, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *oi = lp_bi(&b, "shl_Int64", i64, (IrValue *const[]){i, four}, 2);
    IrValue *pi = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base, oi}, 2, NULL, NULL, 0)->results[0];
    IrValue *ai = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &pi, 1, &(IrAttrs){.ty = pair}, NULL, 0)->results[0];
    IrValue *fi = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ai, 1, &(IrAttrs){.decl = fa}, NULL, 0)->results[0];
    IrValue *vi = irb_inst(&b, IR_LOAD_OP, &fi, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *ca = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){vl, vi}, 2);
    IrSucc cas[2] = {{.block = bb_join, .first = 1, .count = 1}, {.block = bb_join, .first = 2, .count = 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){ca, l, i}, 3, &(IrAttrs){.succs = cas, .succ_count = 2}, NULL, 0);

    irb_at(&b, bb_join);
    IrValue *best = irb_param(&b, bb_join, i64, false, IR_NONE);
    IrValue *cr = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){r, lim}, 2);
    IrSucc js[2] = {{.block = bb_cmp_b, .first = 1, .count = 0}, {.block = bb_exit, .first = 1, .count = 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){cr, best}, 2, &(IrAttrs){.succs = js, .succ_count = 2}, NULL, 0);

    irb_at(&b, bb_cmp_b);
    IrValue *orv = lp_bi(&b, "shl_Int64", i64, (IrValue *const[]){r, four}, 2);
    IrValue *prv = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base, orv}, 2, NULL, NULL, 0)->results[0];
    IrValue *arv = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &prv, 1, &(IrAttrs){.ty = pair}, NULL, 0)->results[0];
    IrValue *frv = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arv, 1, &(IrAttrs){.decl = fa}, NULL, 0)->results[0];
    IrValue *vrv = irb_inst(&b, IR_LOAD_OP, &frv, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *ob = lp_bi(&b, "shl_Int64", i64, (IrValue *const[]){best, four}, 2);
    IrValue *pb = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base, ob}, 2, NULL, NULL, 0)->results[0];
    IrValue *ab = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &pb, 1, &(IrAttrs){.ty = pair}, NULL, 0)->results[0];
    IrValue *fb_a = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ab, 1, &(IrAttrs){.decl = fa}, NULL, 0)->results[0];
    IrValue *vb = irb_inst(&b, IR_LOAD_OP, &fb_a, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *cb = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){vrv, vb}, 2);
    IrSucc cbs[2] = {{.block = bb_exit, .first = 1, .count = 1}, {.block = bb_exit, .first = 2, .count = 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){cb, r, best}, 3, &(IrAttrs){.succs = cbs, .succ_count = 2}, NULL, 0);

    irb_at(&b, bb_exit);
    IrValue *best2 = irb_param(&b, bb_exit, i64, false, IR_NONE);
    IrValue *eq = lp_bi(&b, "cmp_eq_Int64", i1, (IrValue *const[]){best2, i}, 2);
    irb_cond_br(&b, eq, bb_done, bb_swap);

    irb_at(&b, bb_done);
    irb_return(&b, i);

    irb_at(&b, bb_swap);
    irb_return(&b, best2);
    return ir_verify_func(w->m, f);
}

static bool test_fwd_select_min_field_load(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    IrSlotTy ps[3] = {
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fa = lp_new_func(w, "lp_fwd_selmin_ok", ps, 3, i64);
    if (!build_select_min_diamond(w, fa, true)) { world_free(w); return false; }
    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass(w->m, fa, &a);
    arena_free(&a);
    bool ok = ch && ir_verify_func(w->m, fa) && lp_count_op(fa, IR_LOAD_OP) == 4u;
    world_free(w);
    return ok;
}

static bool test_neg_fwd_select_min_non_hdr_lim(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    IrSlotTy ps[3] = {
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fa = lp_new_func(w, "lp_neg_selmin_lim", ps, 3, i64);
    if (!build_select_min_diamond(w, fa, false)) { world_free(w); return false; }
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_loop_pass(w->m, fa, &a);
    arena_free(&a);
    bool ok = ir_verify_func(w->m, fa) && lp_count_op(fa, IR_LOAD_OP) == 4u;
    world_free(w);
    return ok;
}

static bool test_if_conv_cond_inc_arm(bool on_true_arm) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[2] = {
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
    };
    IrFunc *f = lp_new_func(w, on_true_arm ? "lp_ifconv_t" : "lp_ifconv_f", ps, 2, i64);
    f->is_declaration = false;
    IrB b = {.m = w->m, .f = f};
    IrBlock *bb0 = irb_block(&b);
    IrBlock *bb_hdr = irb_block(&b);
    IrBlock *bb_body = irb_block(&b);
    IrBlock *bb_inc = irb_block(&b);
    IrBlock *bb_exit = irb_block(&b);

    irb_at(&b, bb0);
    IrValue *n = irb_param(&b, bb0, i64, false, IR_NONE);
    IrValue *k = irb_param(&b, bb0, i64, false, IR_NONE);
    IrValue *zero = irb_int(&b, i64, 0);
    IrValue *one = irb_int(&b, i64, 1);
    irb_br(&b, bb_hdr, (IrValue *const[]){zero, zero}, 2);

    irb_at(&b, bb_hdr);
    IrValue *iv = irb_param(&b, bb_hdr, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, bb_hdr, i64, false, IR_NONE);
    IrValue *lt = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
    IrSucc hs[2] = {{.block = bb_body, .first = 1, .count = 0},
                    {.block = bb_exit, .first = 1, .count = 0}};
    irb_inst(&b, IR_COND_BR_OP, &lt, 1, &(IrAttrs){.succs = hs, .succ_count = 2}, NULL, 0);

    irb_at(&b, bb_body);
    IrValue *iv1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
    IrValue *pred = lp_bi(&b, "cmp_sgt_Int64", i1, (IrValue *const[]){iv, k}, 2);
    if (on_true_arm) {
        IrSucc bs[2] = {{.block = bb_inc, .first = 1, .count = 0},
                        {.block = bb_hdr, .first = 1, .count = 2}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){pred, iv1, acc}, 3,
                 &(IrAttrs){.succs = bs, .succ_count = 2}, NULL, 0);
    } else {
        IrSucc bs[2] = {{.block = bb_hdr, .first = 1, .count = 2},
                        {.block = bb_inc, .first = 3, .count = 0}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){pred, iv1, acc}, 3,
                 &(IrAttrs){.succs = bs, .succ_count = 2}, NULL, 0);
    }

    irb_at(&b, bb_inc);
    IrValue *acc1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, one}, 2);
    irb_br(&b, bb_hdr, (IrValue *const[]){iv1, acc1}, 2);

    irb_at(&b, bb_exit);
    irb_return(&b, acc);

    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  ifconv verify fail: %s\n",
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "(no msg)");
        world_free(w);
        return false;
    }
    uint32_t cb_before = lp_count_op(f, IR_COND_BR_OP);
    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass(w->m, f, &a);
    arena_free(&a);
    uint32_t cb_after = lp_count_op(f, IR_COND_BR_OP);
    bool ok = ch && ir_verify_func(w->m, f) && cb_after < cb_before;
    world_free(w);
    return ok;
}

static bool test_if_conv_cond_inc_true_arm(void) { return test_if_conv_cond_inc_arm(true); }
static bool test_if_conv_cond_inc_false_arm(void) { return test_if_conv_cond_inc_arm(false); }

static bool test_neg_if_conv_two_diff_args(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[2] = {
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
    };
    IrFunc *f = lp_new_func(w, "lp_neg_ifconv_2diff", ps, 2, i64);
    f->is_declaration = false;
    IrB b = {.m = w->m, .f = f};
    IrBlock *bb0 = irb_block(&b);
    IrBlock *bb_hdr = irb_block(&b);
    IrBlock *bb_body = irb_block(&b);
    IrBlock *bb_inc = irb_block(&b);
    IrBlock *bb_exit = irb_block(&b);

    irb_at(&b, bb0);
    IrValue *n = irb_param(&b, bb0, i64, false, IR_NONE);
    IrValue *k = irb_param(&b, bb0, i64, false, IR_NONE);
    IrValue *zero = irb_int(&b, i64, 0);
    IrValue *one = irb_int(&b, i64, 1);
    irb_br(&b, bb_hdr, (IrValue *const[]){zero, zero}, 2);

    irb_at(&b, bb_hdr);
    IrValue *iv = irb_param(&b, bb_hdr, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, bb_hdr, i64, false, IR_NONE);
    IrValue *lt = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
    IrSucc hs[2] = {{.block = bb_body, .first = 1, .count = 0},
                    {.block = bb_exit, .first = 1, .count = 0}};
    irb_inst(&b, IR_COND_BR_OP, &lt, 1, &(IrAttrs){.succs = hs, .succ_count = 2}, NULL, 0);

    irb_at(&b, bb_body);
    IrValue *iv1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
    IrValue *pred = lp_bi(&b, "cmp_sgt_Int64", i1, (IrValue *const[]){iv, k}, 2);
    IrSucc bs[2] = {{.block = bb_inc, .first = 1, .count = 0},
                    {.block = bb_hdr, .first = 1, .count = 2}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *const[]){pred, iv1, acc}, 3,
             &(IrAttrs){.succs = bs, .succ_count = 2}, NULL, 0);

    irb_at(&b, bb_inc);
    IrValue *acc1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, one}, 2);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv1, one}, 2);
    irb_br(&b, bb_hdr, (IrValue *const[]){iv2, acc1}, 2);

    irb_at(&b, bb_exit);
    irb_return(&b, acc);

    if (!ir_verify_func(w->m, f)) {
        fprintf(stderr, "  ifconv verify fail: %s\n",
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "(no msg)");
        world_free(w);
        return false;
    }
    uint32_t cb_before = lp_count_op(f, IR_COND_BR_OP);
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_loop_pass(w->m, f, &a);
    arena_free(&a);
    bool ok = ir_verify_func(w->m, f) && lp_count_op(f, IR_COND_BR_OP) == cb_before;
    world_free(w);
    return ok;
}

/* 19. IndVarSimplify: <= with limit < SMAX drops sadd_o(iv, 1) cond_fail. */
static bool test_indvar_sle_lt_smax_elim(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *ov_ty = ty_tuple(w->cx, (TyElem[]){{.type = i64}, {.type = i1}}, 2);
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_sle_b", ps, 1, i64);
    IrFunc *fa = lp_new_func(w, "lp_sle_a", ps, 1, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrValue *acc0 = b.block->params.items[0];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0), acc0}, 2);
        irb_at(&b, hdr);
        irb_cond_br(&b, lp_bi(&b, "cmp_sle_Int64", i1, (IrValue *const[]){iv, irb_int(&b, i64, 16)}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *ov = lp_bi(&b, "sadd_with_overflow_Int64", ov_ty,
                            (IrValue *const[]){iv, irb_int(&b, i64, 1), irb_int(&b, i1, 0)}, 3);
        IrValue *niv = irb_elem(&b, ov, 0);
        irb_cond_fail(&b, irb_elem(&b, ov, 1), "ov");
        irb_br(&b, hdr, (IrValue *const[]){niv, lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, iv}, 2)}, 2);
        irb_at(&b, exit_bb);
        irb_return(&b, acc);
    }
    Arena a; arena_init(&a, 32u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR);
    arena_free(&a);
    bool ok = ch && lp_count_op(fa, IR_COND_FAIL_OP) == 0 &&
              lp_verify_and_check(w, fb, fa, "indvar_sle_lt_smax", 16, 48);
    world_free(w);
    return ok;
}

/* 20. Negative: <= Int64.max MUST NOT drop sadd_o(iv, 1) cond_fail! */
static bool test_neg_indvar_sle_int_max(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *ov_ty = ty_tuple(w->cx, (TyElem[]){{.type = i64}, {.type = i1}}, 2);
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *f = lp_new_func(w, "lp_neg_sle_max", ps, 1, i64);
    IrB b = ir_builder(f);
    IrValue *start = b.block->params.items[0];
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    irb_br(&b, hdr, &start, 1);
    irb_at(&b, hdr);
    irb_cond_br(&b, lp_bi(&b, "cmp_sle_Int64", i1, (IrValue *const[]){iv, irb_int(&b, i64, INT64_MAX)}, 2), body, exit_bb);
    irb_at(&b, body);
    IrValue *ov = lp_bi(&b, "sadd_with_overflow_Int64", ov_ty,
                        (IrValue *const[]){iv, irb_int(&b, i64, 1), irb_int(&b, i1, 0)}, 3);
    IrValue *niv = irb_elem(&b, ov, 0);
    irb_cond_fail(&b, irb_elem(&b, ov, 1), "ov_max");
    irb_br(&b, hdr, &niv, 1);
    irb_at(&b, exit_bb);
    irb_return(&b, iv);
    Arena a; arena_init(&a, 32u * 1024u);
    (void)ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_INDVAR);
    arena_free(&a);
    bool ok = lp_count_op(f, IR_COND_FAIL_OP) == 1u && ir_verify_func(w->m, f);
    world_free(w);
    return ok;
}

/* 21. IndVarSimplify: down-count iv > limit (ssub_o(iv, 1)) & unsigned up-count uadd_o(iv, 1) & k<=step. */
static bool test_indvar_down_and_unsigned_and_step(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *ov_ty = ty_tuple(w->cx, (TyElem[]){{.type = i64}, {.type = i1}}, 2);
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    bool ok = true;

    /* 21a. Down-count iv > limit with ssub_o(iv, 1). */
    IrFunc *fdb = lp_new_func(w, "lp_dn_b", ps, 1, i64);
    IrFunc *fda = lp_new_func(w, "lp_dn_a", ps, 1, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fda : fdb;
        IrB b = ir_builder(f);
        IrValue *lim = b.block->params.items[0];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 10)}, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, lp_bi(&b, "cmp_sgt_Int64", i1, (IrValue *const[]){iv, lim}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *ov = lp_bi(&b, "ssub_with_overflow_Int64", ov_ty,
                            (IrValue *const[]){iv, irb_int(&b, i64, 1), irb_int(&b, i1, 0)}, 3);
        IrValue *niv = irb_elem(&b, ov, 0);
        irb_cond_fail(&b, irb_elem(&b, ov, 1), "underflow");
        irb_br(&b, hdr, &niv, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, iv);
    }
    Arena a; arena_init(&a, 32u * 1024u);
    ok &= ir_opt_loop_pass_with(w->m, fda, &a, IR_LOOP_INDVAR) &&
          lp_count_op(fda, IR_COND_FAIL_OP) == 0 &&
          lp_verify_and_check(w, fdb, fda, "indvar_down_ssub", 16, 48);

    /* 21b. Unsigned up-count iv <u limit with uadd_o(iv, 1). */
    IrFunc *fub = lp_new_func(w, "lp_up_u_b", ps, 1, i64);
    IrFunc *fua = lp_new_func(w, "lp_up_u_a", ps, 1, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fua : fub;
        IrB b = ir_builder(f);
        IrValue *lim = b.block->params.items[0];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0)}, 1);
        irb_at(&b, hdr);
        irb_cond_br(&b, lp_bi(&b, "cmp_ult_Int64", i1, (IrValue *const[]){iv, lim}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *ov = lp_bi(&b, "uadd_with_overflow_Int64", ov_ty,
                            (IrValue *const[]){iv, irb_int(&b, i64, 1), irb_int(&b, i1, 0)}, 3);
        IrValue *niv = irb_elem(&b, ov, 0);
        irb_cond_fail(&b, irb_elem(&b, ov, 1), "u_ov");
        irb_br(&b, hdr, &niv, 1);
        irb_at(&b, exit_bb);
        irb_return(&b, iv);
    }
    ok &= ir_opt_loop_pass_with(w->m, fua, &a, IR_LOOP_INDVAR) &&
          lp_count_op(fua, IR_COND_FAIL_OP) == 0 &&
          lp_verify_and_check(w, fub, fua, "indvar_up_uadd", 16, 48);

    /* 21c. Signed up-count k <= step with const limit. */
    IrFunc *fkb = lp_new_func(w, "lp_ks_b", ps, 1, i64);
    IrFunc *fka = lp_new_func(w, "lp_ks_a", ps, 1, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fka : fkb;
        IrB b = ir_builder(f);
        IrValue *acc0 = b.block->params.items[0];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0), acc0}, 2);
        irb_at(&b, hdr);
        irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, irb_int(&b, i64, 40)}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *ov = lp_bi(&b, "sadd_with_overflow_Int64", ov_ty,
                            (IrValue *const[]){iv, irb_int(&b, i64, 4), irb_int(&b, i1, 0)}, 3);
        IrValue *niv = irb_elem(&b, ov, 0);
        irb_cond_fail(&b, irb_elem(&b, ov, 1), "step_ov");
        irb_br(&b, hdr, (IrValue *const[]){niv, lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, iv}, 2)}, 2);
        irb_at(&b, exit_bb);
        irb_return(&b, acc);
    }
    ok &= ir_opt_loop_pass_with(w->m, fka, &a, IR_LOOP_INDVAR) &&
          lp_count_op(fka, IR_COND_FAIL_OP) == 0 &&
          lp_verify_and_check(w, fkb, fka, "indvar_k_le_step", 16, 48);

    arena_free(&a);
    world_free(w);
    return ok;
}

/* 22. LSR: 2D symbolic loop-invariant stride on multi-block loop. */
static bool test_lsr_2d_symbolic_stride(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    IrSlotTy ps[3] = {
        {.ty = raw, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fa = lp_new_func(w, "lp_lsr_2d", ps, 3, i64);
    IrB b = ir_builder(fa);
    IrValue *base = b.block->params.items[0];
    IrValue *n = b.block->params.items[1];
    IrValue *stride = b.block->params.items[2];
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *latch = irb_block(&b), *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
    irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0), irb_int(&b, i64, 0)}, 2);

    irb_at(&b, hdr);
    irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2), body, exit_bb);

    irb_at(&b, body);
    IrValue *off = lp_bi(&b, "mul_Int64", i64, (IrValue *const[]){iv, stride}, 2);
    IrValue *rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base, off}, 2, NULL, NULL, 0)->results[0];
    IrValue *ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
    IrValue *v = irb_inst(&b, IR_LOAD_OP, &ad, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, v}, 2);
    irb_br(&b, latch, NULL, 0);

    irb_at(&b, latch);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 1)}, 2);
    irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);

    irb_at(&b, exit_bb);
    irb_return(&b, acc);

    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR);
    arena_free(&a);
    bool has_ptr_param = (hdr->params.count == 3u && hdr->params.items[2]->ty == raw);
    bool body_has_mul = false;
    for (const IrInst *i = body->first; i; i = i->next) {
        if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, "mul_Int64")) body_has_mul = true;
    }
    bool ok = ch && has_ptr_param && !body_has_mul && ir_verify_func(w->m, fa);
    world_free(w);
    return ok;
}

/* 23. LSR + LFTR: affine (iv + 1) * 8 with const limit drops dead integer IV! */
static bool test_lsr_affine_lftr(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    IrSlotTy ps[1] = {{.ty = raw, .conv = IR_IN_TRIVIAL}};
    IrFunc *fa = lp_new_func(w, "lp_lsr_lftr", ps, 1, i64);
    IrB b = ir_builder(fa);
    IrValue *base = b.block->params.items[0];
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
    irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0), irb_int(&b, i64, 0)}, 2);
    irb_at(&b, hdr);
    irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, irb_int(&b, i64, 8)}, 2), body, exit_bb);
    irb_at(&b, body);
    IrValue *ip1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 1)}, 2);
    IrValue *off = lp_bi(&b, "mul_Int64", i64, (IrValue *const[]){ip1, irb_int(&b, i64, 8)}, 2);
    IrValue *rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base, off}, 2, NULL, NULL, 0)->results[0];
    IrValue *ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
    IrValue *v = irb_inst(&b, IR_LOAD_OP, &ad, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, v}, 2);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 1)}, 2);
    irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);
    irb_at(&b, exit_bb);
    irb_return(&b, acc);

    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR);
    arena_free(&a);
    bool ver = ir_verify_func(w->m, fa);
    uint32_t p2i = lp_count_bi(fa, "ptrtoint_Int64");
    bool ok = ch && hdr->params.count == 2u &&
              (hdr->params.items[0]->ty == raw || hdr->params.items[1]->ty == raw) &&
              p2i >= 2u && ver;
    if (!ok) {
        fprintf(stderr, "  [lsr_affine_lftr: ch=%d params=%u p2i=%u ver=%d err=%s]\n",
                ch, hdr->params.count, p2i, ver,
                w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
    }
    world_free(w);
    return ok;
}

/* 24. Negative LSR: conditional IV step MUST NOT be strength-reduced! */
static bool test_neg_lsr_conditional_step(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    IrSlotTy ps[3] = {
        {.ty = raw, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i1,  .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fa = lp_new_func(w, "lp_neg_lsr_cond", ps, 3, i64);
    IrB b = ir_builder(fa);
    IrValue *base = b.block->params.items[0];
    IrValue *n = b.block->params.items[1];
    IrValue *flag = b.block->params.items[2];
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *tbb = irb_block(&b), *fbb = irb_block(&b);
    IrBlock *latch = irb_block(&b), *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
    irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0), irb_int(&b, i64, 0)}, 2);
    irb_at(&b, hdr);
    irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2), body, exit_bb);
    irb_at(&b, body);
    IrValue *off = lp_bi(&b, "mul_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 8)}, 2);
    IrValue *rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base, off}, 2, NULL, NULL, 0)->results[0];
    IrValue *ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp, 1, &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
    IrValue *v = irb_inst(&b, IR_LOAD_OP, &ad, 1, &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, v}, 2);
    irb_cond_br(&b, flag, tbb, fbb);
    irb_at(&b, tbb);
    IrValue *iv_t = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 1)}, 2);
    irb_br(&b, latch, &iv_t, 1);
    irb_at(&b, fbb);
    IrValue *iv_f = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 2)}, 2);
    irb_br(&b, latch, &iv_f, 1);
    irb_at(&b, latch);
    IrValue *iv_next = irb_param(&b, latch, i64, false, IR_NONE);
    irb_br(&b, hdr, (IrValue *const[]){iv_next, acc2}, 2);
    irb_at(&b, exit_bb);
    irb_return(&b, acc);

    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR);
    arena_free(&a);
    bool ok = !ch && hdr->params.count == 2u && ir_verify_func(w->m, fa);
    world_free(w);
    return ok;
}

/* 25. Raised LP_MAX_BLOCKS: 300-block function containing a loop gets optimized! */
static bool test_300_block_loop_optimized(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[3] = {
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fa = lp_new_func(w, "lp_300blk", ps, 3, i64);
    IrB b = ir_builder(fa);
    IrValue *n = b.block->params.items[0];
    IrValue *x = b.block->params.items[1];
    IrValue *y = b.block->params.items[2];
    IrBlock *prev = b.block;
    for (uint32_t k = 0; k < 296u; k++) {
        IrBlock *mid = irb_block(&b);
        irb_at(&b, prev);
        irb_br(&b, mid, NULL, 0);
        prev = mid;
    }
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
    irb_at(&b, prev);
    irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0), irb_int(&b, i64, 0)}, 2);
    irb_at(&b, hdr);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
    irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2), body, exit_bb);
    irb_at(&b, body);
    IrValue *inv = lp_bi(&b, "mul_Int64", i64, (IrValue *const[]){x, y}, 2);
    IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, inv}, 2);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 1)}, 2);
    irb_br(&b, hdr, (IrValue *const[]){iv2, acc2}, 2);
    irb_at(&b, exit_bb);
    irb_return(&b, acc);

    Arena a; arena_init(&a, 128u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_LICM);
    arena_free(&a);
    bool mul_in_body = false, mul_in_prev = false;
    for (const IrInst *i = body->first; i; i = i->next) {
        if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, "mul_Int64")) mul_in_body = true;
    }
    for (const IrInst *i = prev->first; i; i = i->next) {
        if (i->op == IR_BUILTIN_OP && sv_eq_cstr(i->at.text, "mul_Int64")) mul_in_prev = true;
    }
    bool ok = ch && !mul_in_body && mul_in_prev && ir_verify_func(w->m, fa);
    world_free(w);
    return ok;
}

/* 26. LICM pure literal constructor hoisted even out of a loop with a store! */
static bool test_licm_literal_address(void) {
    enum { TEXT, C_STRING, BYTES, OPTIONAL, SIZE, LOG, DEBUG };
    for (unsigned mode = TEXT; mode <= DEBUG; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        OneOptions opts = *w->cx->options;
        opts.debug_variables = mode == DEBUG;
        w->cx->options = &opts;
        const Ty *word = ty_builtin(w->cx, "Word");
        IrSlotTy ps[] = {slot(word, IR_INDIRECT_INOUT), slot(w->Int64, IR_IN_TRIVIAL),
                         slot(w->Int1, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "lp_licm_address", ps, 3, NULL);
        IrB b = ir_builder(f);
        IrBlock *pre = b.block, *head = irb_block(&b), *body = irb_block(&b);
        IrBlock *back = irb_block(&b), *exit = irb_block(&b);
        IrValue **p = pre->params.items;
        IrValue *iv = irb_param(&b, head, w->Int64, false, IR_NONE);
        IrValue *start = irb_int(&b, w->Int64, 0);
        irb_br(&b, head, &start, 1);
        irb_at(&b, head);
        if (mode == OPTIONAL) irb_cond_br(&b, p[2], body, back);
        else irb_br(&b, body, NULL, 0);
        irb_at(&b, body);
        IrStrKind kind = mode == C_STRING ? IR_STR_C : mode == BYTES ? IR_STR_BYTES :
                         mode == LOG ? IR_STR_LOG : IR_STR_UTF8;
        IrValue *text = irb_string(&b, sv_from_cstr("literal"), kind);
        IrValue *ptr = lp_bi(&b, "ptrtoint_Word", word, &text, 1);
        irb_store(&b, ptr, p[0], IR_F_TRIVIAL);
        irb_br(&b, back, NULL, 0);
        irb_at(&b, back);
        IrValue *one = irb_int(&b, w->Int64, 1);
        IrValue *next = lp_bi(&b, "add_Int64", w->Int64, (IrValue *[]){iv, one}, 2);
        IrValue *more = lp_bi(&b, "cmp_slt_Int64", w->Int1, (IrValue *[]){next, p[1]}, 2);
        IrSucc edges[] = {{head, 1, 1}, {exit, 2, 0}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, exit);
        irb_return(&b, NULL);
        ir_preds(f);
        Arena arena;
        arena_init(&arena, 32768);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_LICM);
        IrBlock *where = mode < OPTIONAL ? pre : body;
        ok = ok && ir_verify_func(w->m, f) && lp_count_op(f, IR_STRING_LITERAL_OP) == 1 &&
             text->block == where && text->def->block == where && text->def->at.number == kind &&
             ptr->block == where && ptr->def->block == where &&
             body->last->prev->op == IR_STORE_OP && body->last->prev->operands[0] == ptr;
        if (!ok) fprintf(stderr, "FAIL invariant literal address %u\n", mode);
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_licm_pure_literal_ctor_hoist(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *f64 = ty_builtin(w->cx, "FPIEEE64");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    IrSlotTy cp[1] = {{.ty = f64, .conv = IR_IN_TRIVIAL}};
    IrSlotTy cr[1] = {{.ty = f64, .conv = IR_OUT_TRIVIAL}};
    IrFunc *ctor_fn = ir_func(w->m, "$sSd20_builtinFloatLiteralSdBf64__tcfC", IR_PUBLIC,
                              ir_sig(w->cx, &(IrSig){.rep = IR_REP_THIN, .params = cp, .param_count = 1, .results = cr, .result_count = 1}),
                              NULL);
    ctor_fn->is_declaration = true;
    IrSlotTy ps[2] = {{.ty = raw, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fa = lp_new_func(w, "lp_licm_fctor", ps, 2, i64);
    IrB b = ir_builder(fa);
    IrValue *dst = b.block->params.items[0];
    IrValue *n = b.block->params.items[1];
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0)}, 1);
    irb_at(&b, hdr);
    irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2), body, exit_bb);
    irb_at(&b, body);
    IrValue *flit = irb_float(&b, f64, 1);
    IrValue *fv = irb_apply(&b, irb_func_ref(&b, ctor_fn), NULL, &flit, 1, 0);
    IrValue *ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &dst, 1, &(IrAttrs){.ty = f64}, NULL, 0)->results[0];
    irb_store(&b, fv, ad, IR_F_TRIVIAL);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 1)}, 2);
    irb_br(&b, hdr, &iv2, 1);
    irb_at(&b, exit_bb);
    irb_return(&b, n);

    Arena a; arena_init(&a, 32u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_LICM);
    arena_free(&a);
    bool in_body = false, in_entry = false;
    for (const IrInst *i = body->first; i; i = i->next) if (i->op == IR_APPLY_OP) in_body = true;
    for (const IrInst *i = fa->blocks.items[0]->first; i; i = i->next) if (i->op == IR_APPLY_OP) in_entry = true;
    bool ok = ch && !in_body && in_entry && ir_verify_func(w->m, fa);
    world_free(w);
    return ok;
}

/* 27. Invariant header block-param folding. */
static bool test_fold_inv_header_params(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[2] = {{.ty = i64, .conv = IR_IN_TRIVIAL}, {.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fb = lp_new_func(w, "lp_invh_b", ps, 2, i64);
    IrFunc *fa = lp_new_func(w, "lp_invh_a", ps, 2, i64);
    IrBlock *hdr_a = NULL;
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrValue *n = b.block->params.items[0];
        IrValue *k = b.block->params.items[1];
        IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        if (which) hdr_a = hdr;
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *lim = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *step = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0), n, k}, 3);
        irb_at(&b, hdr);
        irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, lim}, 2), body, exit_bb);
        irb_at(&b, body);
        IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, step}, 2);
        irb_br(&b, hdr, (IrValue *const[]){iv2, lim, step}, 3);
        irb_at(&b, exit_bb);
        irb_return(&b, iv);
    }
    Arena a; arena_init(&a, 32u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR);
    arena_free(&a);
    bool ok = ch && hdr_a && hdr_a->params.count == 1u &&
              lp_verify_and_check(w, fb, fa, "fold_inv_header_params", 16, 48);
    world_free(w);
    return ok;
}

/* 28. Positive-stride StrideTo loop simplified to rotated `m < lim - step`. */
static bool test_simplify_stride_loop(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    const Ty *ov_ty = ty_tuple(w->cx, (TyElem[]){{.type = i64}, {.type = i1}}, 2);
    IrSlotTy ps[4] = {
        {.ty = raw, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fb = lp_new_func(w, "lp_stride_b", ps, 4, i64);
    IrFunc *fa = lp_new_func(w, "lp_stride_a", ps, 4, i64);
    for (int which = 0; which < 2; which++) {
        IrFunc *f = which ? fa : fb;
        IrB b = ir_builder(f);
        IrValue *base = b.block->params.items[0];
        IrValue *start_in = b.block->params.items[1];
        IrValue *lim_in = b.block->params.items[2];
        IrValue *step = b.block->params.items[3];
        IrBlock *pre = irb_block(&b), *hdr = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *z64 = irb_int(&b, i64, 0);
        IrValue *z1 = irb_int(&b, i1, 0);
        /* Guard entry with 0 <= start < lim (bounded so interpreter runs to completion). */
        IrValue *start = lp_bi(&b, "and_Int64", i64, (IrValue *const[]){start_in, irb_int(&b, i64, 63)}, 2);
        IrValue *lim = lp_bi(&b, "and_Int64", i64, (IrValue *const[]){lim_in, irb_int(&b, i64, 63)}, 2);
        IrValue *lt_lim = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){start, lim}, 2);
        irb_cond_br(&b, lt_lim, pre, exit_bb);
        irb_at(&b, pre);
        IrValue *done0 = lp_bi(&b, "cmp_sle_Int64", i1, (IrValue *const[]){step, z64}, 2);
        IrValue *done_p = irb_param(&b, hdr, i1, false, IR_NONE);
        IrValue *m_p = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *lim_p = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *step_p = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){done0, start, lim, step}, 4);
        irb_at(&b, hdr);
        irb_cond_br(&b, done_p, exit_bb, body);
        irb_at(&b, body);
        IrValue *ovp = lp_bi(&b, "sadd_with_overflow_Int64", ov_ty,
                             (IrValue *const[]){m_p, step_p, z1}, 3);
        IrValue *next = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){m_p, step_p}, 2);
        IrValue *ov = irb_elem(&b, ovp, 1);
        IrValue *pos = lp_bi(&b, "cmp_sgt_Int64", i1, (IrValue *const[]){step_p, z64}, 2);
        IrValue *npos = lp_bi(&b, "cmp_sle_Int64", i1, (IrValue *const[]){step_p, z64}, 2);
        IrValue *ge = lp_bi(&b, "cmp_sge_Int64", i1, (IrValue *const[]){next, lim_p}, 2);
        IrValue *le = lp_bi(&b, "cmp_sle_Int64", i1, (IrValue *const[]){next, lim_p}, 2);
        IrValue *a1 = lp_bi(&b, "and_Int1", i1, (IrValue *const[]){pos, ge}, 2);
        IrValue *a2 = lp_bi(&b, "and_Int1", i1, (IrValue *const[]){npos, le}, 2);
        IrValue *d1 = lp_bi(&b, "or_Int1", i1, (IrValue *const[]){a1, a2}, 2);
        IrValue *dn = lp_bi(&b, "or_Int1", i1, (IrValue *const[]){ov, d1}, 2);
        IrValue *rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                               (IrValue *const[]){base, m_p}, 2, NULL, NULL, 0)->results[0];
        IrValue *ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                               &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        irb_store(&b, z64, ad, IR_F_TRIVIAL);
        irb_br(&b, hdr, (IrValue *const[]){dn, next, lim_p, step_p}, 4);
        irb_at(&b, exit_bb);
        irb_return(&b, z64);
    }
    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR);
    arena_free(&a);
    bool ok = ch && lp_count_bi(fa, "sadd_with_overflow_Int64") == 0 &&
              lp_count_bi(fa, "cmp_slt_Int64") >= 2u &&
              lp_verify_and_check(w, fb, fa, "simplify_stride_loop", 0, 128);
    world_free(w);
    return ok;
}

/* 29. promote_loop_allocs handles unreachable single-pred loop block without NULL deref. */
static bool test_neg_promote_out_of_topo_block(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fa = lp_new_func(w, "lp_neg_topo_prom", ps, 1, i64);
    IrB b = ir_builder(fa);
    IrValue *n = b.block->params.items[0];
    IrValue *slot = irb_alloc_stack(&b, i64, NULL);
    irb_store(&b, irb_int(&b, i64, 0), slot, IR_F_TRIVIAL);
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *self = irb_block(&b), *exit_bb = irb_block(&b);
    irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0)}, 1);
    irb_at(&b, hdr);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2), body, exit_bb);
    irb_at(&b, body);
    IrValue *cur = irb_load(&b, slot, IR_F_TRIVIAL);
    IrValue *nxt = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){cur, iv}, 2);
    irb_store(&b, nxt, slot, IR_F_TRIVIAL);
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 1)}, 2);
    irb_br(&b, hdr, &iv2, 1);
    /* Disconnected single-pred loop block referencing slot (self-edge). */
    irb_at(&b, self);
    IrValue *sv = irb_load(&b, slot, IR_F_TRIVIAL);
    irb_store(&b, sv, slot, IR_F_TRIVIAL);
    irb_br(&b, self, NULL, 0);
    irb_at(&b, exit_bb);
    IrValue *res = irb_load(&b, slot, IR_F_TRIVIAL);
    irb_dealloc_stack(&b, slot);
    irb_return(&b, res);

    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_LICM);
    arena_free(&a);
    bool ok = ir_verify_func(w->m, fa);
    world_free(w);
    return ok;
}

/* 30. Unswitch inv-branch must NOT drop a trivial store to a struct_element_addr of inout self. */
static bool test_neg_inv_branch_preserves_field_store(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Dcl *fld = NULL;
    const Ty *box_ty = tv_swift_value_struct(w, "FieldBox", i64, &fld);
    IrSlotTy cold_p[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrSlotTy cold_r[1] = {{.ty = i64, .conv = IR_OUT_TRIVIAL}};
    IrFunc *cold_fn = ir_func(w->m, "lp_ext_cold_fld", IR_EXTERNAL, ir_sig(w->cx, &(IrSig){
        .rep = IR_REP_THIN,
        .param_count = 1,
        .result_count = 1,
        .params = cold_p,
        .results = cold_r,
    }), NULL);
    cold_fn->is_declaration = true;
    IrSlotTy ps[3] = {
        {.ty = box_ty, .conv = IR_INDIRECT_INOUT},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i1, .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fa = lp_new_func(w, "lp_neg_inv_fld_store", ps, 3, i64);
    IrB b = ir_builder(fa);
    IrValue *self = b.block->params.items[0];
    IrValue *n = b.block->params.items[1];
    IrValue *flag = b.block->params.items[2];
    IrBlock *hdr = irb_block(&b), *body = irb_block(&b), *slow_bb = irb_block(&b);
    IrBlock *live_bb = irb_block(&b), *latch = irb_block(&b), *exit_bb = irb_block(&b);
    irb_br(&b, hdr, (IrValue *const[]){irb_int(&b, i64, 0)}, 1);

    irb_at(&b, hdr);
    IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
    irb_cond_br(&b, lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2), body, exit_bb);

    irb_at(&b, body);
    irb_cond_br(&b, flag, slow_bb, live_bb);

    irb_at(&b, slow_bb);
    IrValue *cv = irb_apply(&b, irb_func_ref(&b, cold_fn), NULL, &iv, 1, 0);
    irb_br(&b, latch, &cv, 1);

    irb_at(&b, live_bb);
    IrValue *fa_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1,
                              &(IrAttrs){.decl = fld}, NULL, 0)->results[0];
    irb_store(&b, iv, fa_ad, IR_F_TRIVIAL);
    IrValue *lv = irb_int(&b, i64, 1);
    irb_br(&b, latch, &lv, 1);

    irb_at(&b, latch);
    IrValue *stepv = irb_param(&b, latch, i64, false, IR_NONE);
    (void)stepv;
    IrValue *iv2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, irb_int(&b, i64, 1)}, 2);
    irb_br(&b, hdr, &iv2, 1);

    irb_at(&b, exit_bb);
    IrValue *ex_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &self, 1,
                              &(IrAttrs){.decl = fld}, NULL, 0)->results[0];
    irb_return(&b, irb_load(&b, ex_ad, IR_F_TRIVIAL));

    Arena a; arena_init(&a, 64u * 1024u);
    bool ch = ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_UNSWITCH);
    arena_free(&a);
    bool ok = ir_verify_func(w->m, fa) && lp_count_op(fa, IR_STORE_OP) >= (ch ? 2u : 1u);
    world_free(w);
    return ok;
}

/* P1 regression: read-only callee taking &local_slot must NOT be hoisted when loop writes local_slot. */
static bool test_neg_licm_readonly_call_aliases_local_store(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");

    IrSlotTy rps[1] = {{.ty = i64, .conv = IR_INDIRECT_IN_GUARANTEED}};
    IrFunc *reader = lp_new_func(w, "lp_ro_read_slot", rps, 1, i64);
    {
        IrB b = ir_builder(reader);
        IrInst *ld = irb_inst(&b, IR_LOAD_OP, &b.block->params.items[0], 1,
                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        irb_return(&b, ld->results[0]);
    }

    IrSlotTy ps[1] = {{.ty = i64, .conv = IR_IN_TRIVIAL}};
    IrFunc *fa = lp_new_func(w, "lp_ro_alias_a", ps, 1, i64);
    {
        IrB b = ir_builder(fa);
        IrValue *n = b.block->params.items[0];
        IrValue *slot = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                 &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *z = irb_int(&b, i64, 0);
        irb_inst(&b, IR_STORE_OP, (IrValue *const[]){z, slot}, 2,
                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        irb_br(&b, hdr, (IrValue *const[]){z, z}, 2);

        irb_at(&b, hdr);
        IrValue *fref = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                 &(IrAttrs){.func = reader}, NULL, 0)->results[0];
        IrValue *val = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){fref, slot}, 2,
                                NULL, NULL, 0)->results[0];
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
        IrValue *cops[3] = {c, val, acc};
        IrSucc succs[2] = {
            {.block = body, .first = 1, .count = 1},
            {.block = exit_bb, .first = 2, .count = 1},
        };
        irb_inst(&b, IR_COND_BR_OP, cops, 3, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);

        irb_at(&b, body);
        IrValue *bval = irb_param(&b, body, i64, false, IR_NONE);
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *iv1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, one}, 2);
        irb_inst(&b, IR_STORE_OP, (IrValue *const[]){iv1, slot}, 2,
                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
        IrValue *acc1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, bval}, 2);
        irb_br(&b, hdr, (IrValue *const[]){iv1, acc1}, 2);

        irb_at(&b, exit_bb);
        IrValue *eacc = irb_param(&b, exit_bb, i64, false, IR_NONE);
        irb_inst(&b, IR_DEALLOC_STACK_OP, &slot, 1, NULL, NULL, 0);
        irb_return(&b, eacc);
    }

    bool ok = ir_verify_func(w->m, fa);
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_LICM);
    arena_free(&a);
    ok = ok && ir_verify_func(w->m, fa);
    /* The apply must remain inside the loop header, not hoisted to entry. */
    uint32_t entry_applies = 0, hdr_applies = 0;
    for (uint32_t bi = 0; bi < fa->blocks.count; bi++) {
        IrBlock *bb = fa->blocks.items[bi];
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_APPLY_OP) {
                if (bi == 0) entry_applies++;
                else hdr_applies++;
            }
        }
    }
    ok = ok && entry_applies == 0u && hdr_applies == 1u;
    world_free(w);
    return ok;
}

/* P0 regression: unrelated shl_Int64(x, 3) must NOT let bounds elim drop 2*i+2
 * overflow checks for a storage whose indexing does not prove stride >= 8. */
static bool test_neg_bounds_stride_unrelated_shl(void) {
    World *w = world_new();
    tv_set_opt_level(w, ONE_LEVEL_SPEED);
    const Ty *i64 = ty_builtin(w->cx, "Int64");
    const Ty *i1 = ty_builtin(w->cx, "Int1");
    const Ty *raw = ty_builtin(w->cx, "RawPointer");
    const Ty *u8 = ty_builtin(w->cx, "Int8");
    const Ty *ov_ty = ty_tuple(w->cx, (const TyElem[]){{.type = i64}, {.type = i1}}, 2);

    IrSlotTy ps[3] = {
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
        {.ty = i64, .conv = IR_IN_TRIVIAL},
    };
    IrFunc *fa = lp_new_func(w, "lp_stride_unrel_a", ps, 3, i64);
    {
        IrB b = ir_builder(fa);
        IrValue *bridge = b.block->params.items[0];
        IrValue *other = b.block->params.items[1];
        IrValue *n = b.block->params.items[2];
        IrValue *mask = irb_int(&b, i64, -8);
        IrValue *masked = lp_bi(&b, "and_Int64", i64, (IrValue *const[]){bridge, mask}, 2);
        IrValue *ptr = lp_bi(&b, "inttoptr_RawPointer", raw, &masked, 1);
        IrValue *c16 = irb_int(&b, i64, 16);
        IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                   (IrValue *const[]){ptr, c16}, 2, NULL, NULL, 0)->results[0];
        IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                   &(IrAttrs){.ty = i64}, NULL, 0)->results[0];
        IrValue *cnt = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *c32 = irb_int(&b, i64, 32);
        IrValue *pay_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                                   (IrValue *const[]){ptr, c32}, 2, NULL, NULL, 0)->results[0];
        IrBlock *hdr = irb_block(&b);
        IrBlock *body = irb_block(&b);
        IrBlock *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, hdr, i64, false, IR_NONE);
        IrValue *z = irb_int(&b, i64, 0);
        irb_br(&b, hdr, (IrValue *const[]){z, z}, 2);

        irb_at(&b, hdr);
        IrValue *c = lp_bi(&b, "cmp_slt_Int64", i1, (IrValue *const[]){iv, n}, 2);
        irb_cond_br(&b, c, body, exit_bb);

        irb_at(&b, body);
        /* Direct 1-byte load from cnt's storage. */
        IrValue *ep = irb_inst(&b, IR_INDEX_RAW_POINTER_OP,
                               (IrValue *const[]){pay_rp, iv}, 2, NULL, NULL, 0)->results[0];
        IrValue *ea = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ep, 1,
                               &(IrAttrs){.ty = u8}, NULL, 0)->results[0];
        IrValue *bv = irb_inst(&b, IR_LOAD_OP, &ea, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *bv64 = lp_bi(&b, "zext_Int8_Int64", i64, &bv, 1);
        /* Unrelated shift by 3 (NOT used to index cnt's storage!). */
        IrValue *c3 = irb_int(&b, i64, 3);
        IrValue *unrel = lp_bi(&b, "shl_Int64", i64, (IrValue *const[]){other, c3}, 2);
        /* Overflow check on 2*iv that must NOT be dropped. */
        IrValue *c2 = irb_int(&b, i64, 2);
        IrValue *f0 = irb_int(&b, i1, 0);
        IrValue *mulov = lp_bi(&b, "smul_with_overflow_Int64", ov_ty,
                               (IrValue *const[]){iv, c2, f0}, 3);
        IrValue *ovf = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &mulov, 1,
                                &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        irb_inst(&b, IR_COND_FAIL_OP, &ovf, 1, NULL, NULL, 0);
        /* Also a bounds check against cnt so elim_dom_bounds_checks_in_loop activates. */
        IrValue *uge = lp_bi(&b, "cmp_uge_Int64", i1, (IrValue *const[]){iv, cnt}, 2);
        irb_inst(&b, IR_COND_FAIL_OP, &uge, 1, NULL, NULL, 0);
        IrValue *acc1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc, bv64}, 2);
        IrValue *acc2 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){acc1, unrel}, 2);
        IrValue *c1 = irb_int(&b, i64, 1);
        IrValue *iv1 = lp_bi(&b, "add_Int64", i64, (IrValue *const[]){iv, c1}, 2);
        irb_br(&b, hdr, (IrValue *const[]){iv1, acc2}, 2);

        irb_at(&b, exit_bb);
        irb_return(&b, acc);
    }

    bool ok = ir_verify_func(w->m, fa);
    Arena a; arena_init(&a, 64u * 1024u);
    (void)ir_opt_loop_pass_with(w->m, fa, &a, IR_LOOP_INDVAR);
    arena_free(&a);
    ok = ok && ir_verify_func(w->m, fa);
    /* smul_with_overflow_Int64 check must STILL be present. */
    ok = ok && lp_count_bi(fa, "smul_with_overflow_Int64") >= 1u &&
         lp_count_op(fa, IR_COND_FAIL_OP) >= 1u;
    world_free(w);
    return ok;
}

static bool test_indvar_rotated_param_init_and_count_join(void) {
    World *w = world_new();
    const IrSig *sig = make_sig(w, &(SigText){
        .rep = IR_REP_THIN,
        .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                   slot(w->Int64, IR_IN_TRIVIAL)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)},
    });
    IrB b = begin(w, "indvar_rot_param_init_cnt_join", sig, NULL);
    IrValue *nonnat = b.block->params.items[0];
    IrValue *cnt_fast = b.block->params.items[1];
    IrValue *cnt_slow = b.block->params.items[2];
    IrBlock *p_fast = irb_block(&b), *p_slow = irb_block(&b);
    IrBlock *jb = irb_block(&b);
    IrValue *n = irb_param(&b, jb, w->Int64, false, IR_NONE);
    IrBlock *slow_out = irb_block(&b), *ph = irb_block(&b);
    IrBlock *hdr = irb_block(&b);
    IrValue *iv = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    IrValue *acc = irb_param(&b, hdr, w->Int64, false, IR_NONE);
    IrBlock *body = irb_block(&b), *exit_bb = irb_block(&b);

    irb_cond_br(&b, nonnat, p_slow, p_fast);
    irb_at(&b, p_slow); irb_br(&b, jb, &cnt_slow, 1);
    irb_at(&b, p_fast); irb_br(&b, jb, &cnt_fast, 1);
    irb_at(&b, jb); irb_cond_br(&b, nonnat, slow_out, ph);
    irb_at(&b, slow_out); irb_return(&b, n);

    irb_at(&b, ph);
    IrValue *z0 = irb_int(&b, w->Int64, 0);
    irb_br(&b, hdr, (IrValue *[]){z0, z0}, 2);

    irb_at(&b, hdr);
    IrValue *lt = irb_builtin(&b, "cmp_slt_Int64", NULL, w->Int1, (IrValue *[]){iv, n}, 2);
    irb_cond_br(&b, lt, body, exit_bb);

    irb_at(&b, body);
    IrValue *oob = irb_builtin(&b, "cmp_uge_Int64", NULL, w->Int1, (IrValue *[]){iv, cnt_fast}, 2);
    (void)irb_inst(&b, IR_COND_FAIL_OP, &oob, 1, &(IrAttrs){.text = sv_from_cstr("oob")}, NULL, 0);
    IrValue *nacc = irb_builtin(&b, "add_Int64", NULL, w->Int64, (IrValue *[]){acc, iv}, 2);
    IrValue *niv = irb_builtin(&b, "add_Int64", NULL, w->Int64,
                               (IrValue *[]){iv, irb_int(&b, w->Int64, 1)}, 2);
    irb_br(&b, hdr, (IrValue *[]){niv, nacc}, 2);

    irb_at(&b, exit_bb);
    irb_return(&b, acc);

    b.f->stage = IR_CANONICAL;
    Arena a; arena_init(&a, 64u * 1024u);
    bool chg = ir_opt_loop_pass_with(w->m, b.f, &a, IR_LOOP_ROTATE | IR_LOOP_INDVAR);
    arena_free(&a);
    uint32_t cfs = 0;
    for (uint32_t bi = 0; bi < b.f->blocks.count; bi++) {
        for (const IrInst *i = b.f->blocks.items[bi]->first; i; i = i->next) {
            if (i->op == IR_COND_FAIL_OP) cfs++;
        }
    }
    bool ok = ir_verify_func(w->m, b.f) && chg && cfs == 0;
    world_free(w);
    return ok;
}

/* The first store is observable even when the second index fails.
 * Validate complete, partial and empty prefixes with real write traces. */
static bool test_checked_prefix(void) {
    enum { WHOLE, SUFFIX, OVERSHOOT, BELOW, NEGATIVE, NEG_LIMIT, OVERFLOW, VARIABLE,
           COUNT_ARG, OFFSET_ARG, STEP_ARG, START_ARG, EXIT_ARG, EXIT_INDEX, EXIT_PAIR, EXIT_TRAP,
           OTHER_COUNT, WRONG_STEP, EXTRA, VARYING, ESCAPE, EXIT_ADDR, DYNAMIC, SIZE };
    for (int mode = WHOLE; mode <= SIZE; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *word = w->Int64, *bit = w->Int1;
        const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = word}, {.type = bit}}, 2);
        IrSlotTy ps[] = {slot(word, IR_INDIRECT_INOUT), slot(word, IR_IN_TRIVIAL)};
        IrFunc *before = lp_new_func(w, "prefix_before", ps, 2, word);
        IrFunc *after = lp_new_func(w, "prefix_after", ps, 2, word);
        for (unsigned copy = 0; copy < 2; ++copy) {
            IrB b = ir_builder(copy ? after : before);
            IrValue *dst = b.block->params.items[0], *arg = b.block->params.items[1];
            IrBlock *h = irb_block(&b), *out = irb_block(&b);
            IrValue *iv = irb_param(&b, h, word, false, IR_NONE);
            IrValue *val = irb_param(&b, h, word, false, IR_NONE);
            IrValue *start = irb_int(&b, word, mode == BELOW ? -1 : 1);
            IrValue *step = irb_int(&b, word, mode == OVERFLOW ? INT64_MAX : 2);
            IrValue *off = irb_int(&b, word, mode == NEGATIVE ? -1 : 3);
            IrValue *count = irb_int(&b, word, mode == OVERSHOOT ? 9 : 10);
            IrValue *limit = mode == VARIABLE ? arg : irb_int(&b, word,
                mode == NEG_LIMIT ? INT64_MIN : (mode == SUFFIX || mode == EXIT_TRAP) ? 9 : 7);
            if (mode == COUNT_ARG) count = arg;
            if (mode == OFFSET_ARG) off = arg;
            if (mode == STEP_ARG) step = lp_bi(&b, "or_Int64", word, (IrValue *[]){arg, start}, 2);
            if (mode == START_ARG) start = arg;
            IrValue *flag = irb_int(&b, bit, 0);
            irb_br(&b, h, (IrValue *[]){start, arg}, 2);
            irb_at(&b, h);
            IrValue *bad = lp_bi(&b, "cmp_uge_Int64", bit, (IrValue *[]){iv, count}, 2);
            irb_cond_fail(&b, bad, "bounds");
            IrValue *access = irb_begin_access(&b, dst, IR_ACCESS_MODIFY, mode == DYNAMIC);
            irb_store(&b, val, access, IR_F_TRIVIAL);
            irb_end_access(&b, access);
            IrValue *a = lp_bi(&b, "sadd_with_overflow_Int64", pair,
                               (IrValue *[]){mode == VARYING ? val : off, iv, flag}, 3);
            irb_cond_fail(&b, irb_elem(&b, a, 1), "overflow");
            IrValue *idx = irb_elem(&b, a, 0);
            bad = lp_bi(&b, "cmp_uge_Int64", bit,
                        (IrValue *[]){idx, mode == OTHER_COUNT ? limit : count}, 2);
            irb_cond_fail(&b, bad, "bounds");
            if (mode == EXTRA) irb_cond_fail(&b, flag, "extra");
            IrValue *inc = lp_bi(&b, "sadd_with_overflow_Int64", pair,
                                 (IrValue *[]){iv, mode == WRONG_STEP ? count : step, flag}, 3);
            irb_cond_fail(&b, irb_elem(&b, inc, 1), "overflow");
            IrValue *next = lp_bi(&b, "add_Int64", word, (IrValue *[]){iv, step}, 2);
            IrValue *more = lp_bi(&b, "cmp_slt_Int64", bit, (IrValue *[]){next, limit}, 2);
            uint32_t exits = mode == EXIT_PAIR || mode == EXIT_TRAP ? 2 :
                             mode == EXIT_INDEX || mode == EXIT_ARG || mode == EXIT_ADDR ? 1 : 0;
            IrValue *ret = exits ? irb_param(&b, out, word, mode == EXIT_ADDR, IR_NONE) : NULL;
            IrValue *last = exits == 2 ? irb_param(&b, out, word, false, IR_NONE) : NULL;
            IrValue *value = mode == EXIT_ADDR ? dst : mode == EXIT_ARG ? arg : idx;
            IrSucc edges[] = {{h, 1, 2}, {out, 3, exits}};
            irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next, idx, value, iv}, 3 + exits,
                     &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
            irb_at(&b, out);
            if (last) ret = lp_bi(&b, "sub_Int64", word, (IrValue *[]){ret, last}, 2);
            if (mode == EXIT_ADDR) ret = irb_load(&b, ret, IR_F_TRIVIAL);
            if (!ret) ret = mode == ESCAPE ? idx : irb_load(&b, dst, IR_F_TRIVIAL);
            irb_return(&b, ret);
            ir_preds(b.f);
        }
        Arena a;
        arena_init(&a, 65536);
        bool ok = ir_verify_func(w->m, before) && ir_verify_func(w->m, after);
        if (ok) ir_opt_loop_pass_with(w->m, after, &a, IR_LOOP_UNSWITCH);
        if (ok) ir_opt_loop_pass_with(w->m, after, &a, IR_LOOP_UNSWITCH);
        bool split = mode < OTHER_COUNT;
        ok = ok && ir_verify_func(w->m, after) &&
             lp_count_op(after, IR_STORE_OP) == (split ? 2u : 1u) &&
             lp_count_op(after, IR_COND_FAIL_OP) == (mode == EXTRA ? 5u : 4u) &&
             (mode >= VARIABLE || lp_verify_and_check(w, before, after, "checked_prefix", 32, 64));
        /* Splitting on a variable range changes the symbolic branch trace. */
        if (ok && split && mode >= VARIABLE) {
            TvResult r = tv_check_exec_with(w, before, after, 512, UINT64_C(0x1005beef2026),
                                            TV_F_OPT_DEFAULT);
            if (!r.ok) fprintf(stderr, "FAIL checked prefix exec: %s\n", r.why);
            ok = r.ok;
        }
        if (!ok) fprintf(stderr, "FAIL checked prefix %d (%u stores)\n", mode,
                         lp_count_op(after, IR_STORE_OP));
        arena_free(&a);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_dynamic_step(void) {
    enum { BIASED, CHECKED, BACK_FALSE, COMMUTED, VARYING, WRONG_STEP, ESCAPE, SIZE, COUNT };
    for (int mode = BIASED; mode < COUNT; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *raw = ty_builtin(w->cx, "RawPointer"), *word = w->Int64;
        const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = word}, {.type = w->Int1}}, 2);
        IrSlotTy p = slot(word, IR_IN_TRIVIAL), ps[] = {slot(raw, IR_IN_TRIVIAL), p, p, p, p};
        IrFunc *f = lp_new_func(w, "dynamic_step", ps, 5, word);
        IrB b = ir_builder(f);
        IrBlock *pre = b.block, *h = irb_block(&b), *out = irb_block(&b);
        IrValue **arg = pre->params.items;
        IrValue *acc = irb_param(&b, h, word, false, IR_NONE);
        IrValue *iv = irb_param(&b, h, word, false, IR_NONE);
        IrValue *zero = irb_int(&b, word, 0), *shift = irb_int(&b, word, 3);
        IrValue *flag = irb_int(&b, w->Int1, 0);
        irb_br(&b, h, (IrValue *[]){zero, arg[1]}, 2);
        irb_at(&b, h);
        IrValue *index = lp_bi(&b, "add_Int64", word, (IrValue *[]){iv, arg[4]}, 2);
        IrValue *bytes = lp_bi(&b, "shl_Int64", word, (IrValue *[]){index, shift}, 2);
        IrValue *ptr = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){arg[0], bytes}, 2, NULL, NULL, 0)->results[0];
        IrValue *addr = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, ptr, word);
        IrValue *x = irb_load(&b, addr, IR_F_TRIVIAL);
        IrValue *sum = lp_bi(&b, "add_Int64", word, (IrValue *[]){acc, x}, 2);
        IrValue *step = mode == VARYING ? x : arg[3];
        IrValue *next;
        if (mode == CHECKED) {
            IrValue *v = lp_bi(&b, "sadd_with_overflow_Int64", pair, (IrValue *[]){iv, step, flag}, 3);
            irb_cond_fail(&b, irb_elem(&b, v, 1), "overflow");
            next = irb_elem(&b, v, 0);
        } else {
            IrValue *ops[] = {mode == COMMUTED ? step : iv, mode == COMMUTED ? iv : step};
            next = lp_bi(&b, mode == WRONG_STEP ? "mul_Int64" : "add_Int64", word, ops, 2);
        }
        unsigned back = mode == BACK_FALSE;
        IrValue *more = lp_bi(&b, back ? "cmp_sge_Int64" : "cmp_slt_Int64", w->Int1,
                              (IrValue *[]){next, arg[2]}, 2);
        IrSucc edges[2];
        edges[back] = (IrSucc){h, 1, 2};
        edges[1 - back] = (IrSucc){out, back ? 1 : 3, 0};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, sum, next}, 3,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, out);
        if (mode == ESCAPE) (void)irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, ptr, word);
        irb_return(&b, sum);
        bool ok = ir_verify_func(w->m, f);
        Arena a;
        arena_init(&a, 65536);
        if (ok) ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_INDVAR);
        arena_free(&a);
        bool reduced = mode < VARYING;
        ok = ok && ir_verify_func(w->m, f) && h->params.count == (reduced ? 3u : 2u) &&
             lp_count_op(f, IR_COND_FAIL_OP) == (uint32_t)(mode == CHECKED) && h->last->operands[0] == more;
        if (ok && reduced) {
            IrInst *br = h->last;
            IrInst *inc = br->operands[br->at.succs[back].first + 2]->def;
            ok = inc && inc->op == IR_INDEX_RAW_POINTER_OP && inc->operands[0] == h->params.items[2] &&
                 addr->def->operands[0] == h->params.items[2] && inc->operands[1]->def &&
                 inc->operands[1]->def->block == pre && inc->operands[1]->def->operands[0] == step;
        }
        if (!ok) fprintf(stderr, "FAIL dynamic step mode %d\n", mode);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_scaled_pair(void) {
    enum { DOUBLE, SINGLE, CHECK, STRIDE, START, STEP, EARLY, WRITE, GUARD, OTHER, LIVE, SIZE, COUNT };
    for (int mode = DOUBLE; mode < COUNT; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *i64 = w->Int64, *ptr = ty_builtin(w->cx, "RawPointer");
        const Ty *lane = ty_builtin(w->cx, mode == SINGLE ? "FPIEEE32" : "FPIEEE64");
        IrSlotTy ps[] = {slot(ptr, IR_IN_TRIVIAL), slot(ptr, IR_IN_TRIVIAL), slot(ptr, IR_IN_TRIVIAL),
                         slot(i64, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL),
                         slot(lane, IR_IN_TRIVIAL), slot(lane, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "lp_scaled_pair", ps, 7, i64);
        IrB b = ir_builder(f);
        IrValue **args = b.block->params.items;
        IrBlock *h = irb_block(&b), *body = irb_block(&b), *out = irb_block(&b);
        IrValue *iv = irb_param(&b, h, i64, false, IR_NONE);
        IrValue *p[3], *addr[3], *next[4];
        for (unsigned j = 0; j < 3; ++j) p[j] = irb_param(&b, h, ptr, false, IR_NONE);
        IrValue *start = irb_int(&b, i64, mode == START);
        IrValue *step = irb_int(&b, i64, mode == STEP ? 2 : 1);
        IrValue *width = irb_int(&b, i64, mode == SINGLE ? 4 : 8);
        irb_br(&b, h, (IrValue *[]){start, args[1], args[2], args[0]}, 4);
        irb_at(&b, h);
        IrValue *more = lp_bi(&b, "cmp_slt_Int64", w->Int1, (IrValue *[]){iv, args[3]}, 2);
        irb_cond_br(&b, more, body, out);
        irb_at(&b, body);
        for (unsigned j = 0; j < 3; ++j)
            addr[(j + 1) % 3] = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p[j], lane);
        IrValue *early = mode == EARLY ? irb_load(&b, addr[2], IR_F_TRIVIAL) : NULL;
        for (unsigned j = 0; j < 2; ++j) {
            if (j && (mode == CHECK || mode == GUARD)) {
                IrValue *bad = lp_bi(&b, mode == GUARD ? "cmp_ugt_Int64" : "cmp_uge_Int64", w->Int1,
                                     (IrValue *[]){iv, args[4]}, 2);
                irb_cond_fail(&b, bad, "bounds");
            }
            IrValue *dst = irb_load(&b, addr[j], IR_F_TRIVIAL);
            IrValue *src = j && early ? early : irb_load(&b, addr[mode == OTHER ? 2 : j + 1], IR_F_TRIVIAL);
            IrValue *operands[] = {j ? args[6] : src, j ? src : args[5]};
            IrValue *mul = lp_bi(&b, mode == SINGLE ? "fmul_FPIEEE32" : "fmul_FPIEEE64", lane, operands, 2);
            const char *op = mode == SINGLE ? (j ? "fsub_FPIEEE32" : "fadd_FPIEEE32")
                                            : (j ? "fsub_FPIEEE64" : "fadd_FPIEEE64");
            IrValue *sum = lp_bi(&b, op, lane, (IrValue *[]){dst, mul}, 2);
            irb_store(&b, sum, addr[j], IR_F_TRIVIAL);
            if (mode == WRITE) irb_store(&b, sum, addr[2], IR_F_TRIVIAL);
        }
        next[0] = lp_bi(&b, "add_Int64", i64, (IrValue *[]){iv, step}, 2);
        for (unsigned j = 0; j < 3; ++j) {
            IrValue *inc = mode == STRIDE && j == 1 ? step : width;
            next[j + 1] = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){p[j], inc},
                                   2, NULL, NULL, 0)->results[0];
        }
        irb_br(&b, h, next, 4);
        irb_at(&b, out);
        irb_return(&b, mode == LIVE ? iv : args[3]);
        bool ok = ir_verify_func(w->m, f);
        Arena a;
        arena_init(&a, 65536);
        for (unsigned pass = 0; pass < 2 && ok; ++pass) {
            ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_IDIOM);
            ok = ir_verify_func(w->m, f);
        }
        arena_free(&a);
        const char *name = mode == SINGLE ? "rapid_fp_affine_map_pair_arsl_FPIEEE32"
                                          : "rapid_fp_affine_map_pair_arsl_FPIEEE64";
        ok = ok && lp_count_bi(f, name) == (uint32_t)(mode <= CHECK) &&
             lp_count_bi(f, "cmp_ule_Int64") == (uint32_t)(mode == CHECK) &&
             lp_count_op(f, IR_COND_FAIL_OP) == (uint32_t)(mode == CHECK || mode == GUARD);
        if (!ok) fprintf(stderr, "FAIL scaled pair mode %d\n", mode);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

/* The entry test can leave early. A second input chooses between
 * two paths on each visit. The guard at the join needs agreement on
 * both the incoming values and the full set of reachable iterations. */
static bool test_branched_checks(void) {
    enum { ALL_SAFE, LATE, VARIABLE, DISAGREE, OVERFLOW, BAD_SHIFT, BUDGET, COUNT };
    for (int mode = ALL_SAFE; mode < COUNT; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Ty *i64 = w->Int64, *i1 = w->Int1;
        const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = i64}, {.type = i1}}, 2);
        IrSlotTy ps[] = {slot(i1, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "lp_join_checks", ps, 2, i64);
        IrB b = ir_builder(f);
        IrValue *choose = b.block->params.items[0], *limit = b.block->params.items[1];
        IrValue *n = mode == VARIABLE ? limit : irb_int(&b, i64, mode == BUDGET ? 65 : mode == LATE ? 5 : 4);
        IrValue *z = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1), *flag = irb_int(&b, i1, 0);
        IrValue *scale = irb_int(&b, i64, mode == OVERFLOW ? INT64_MAX : 8);
        IrValue *by = irb_int(&b, i64, mode == BAD_SHIFT ? 64 : 3);
        IrValue *width = irb_int(&b, i64, 32);
        IrBlock *head = irb_block(&b), *check = irb_block(&b), *body = irb_block(&b);
        IrBlock *yes = irb_block(&b), *no = irb_block(&b), *join = irb_block(&b), *out = irb_block(&b);
        IrValue *iv = irb_param(&b, head, i64, false, IR_NONE);
        IrValue *offset = irb_param(&b, join, i64, false, IR_NONE);
        irb_br(&b, head, &z, 1);
        irb_at(&b, head);
        IrValue *more = lp_bi(&b, "cmp_ne_Int64", i1, (IrValue *[]){iv, limit}, 2);
        irb_cond_br(&b, more, check, out);
        irb_at(&b, check);
        IrValue *take = lp_bi(&b, "cmp_ult_Int64", i1, (IrValue *[]){iv, n}, 2);
        irb_cond_br(&b, take, body, out);
        irb_at(&b, body);
        IrValue *mul = lp_bi(&b, "smul_with_overflow_Int64", pair, (IrValue *[]){iv, scale, flag}, 3);
        IrValue *ov = irb_inst(&b, IR_TUPLE_EXTRACT_OP, &mul, 1, &(IrAttrs){.index = 1}, NULL, 0)->results[0];
        irb_cond_fail(&b, ov, "overflow");
        irb_cond_br(&b, choose, yes, no);
        irb_at(&b, yes);
        IrValue *left = lp_bi(&b, "shl_Int64", i64, (IrValue *[]){iv, by}, 2);
        irb_br(&b, join, &left, 1);
        irb_at(&b, no);
        IrValue *right = mode == DISAGREE ? width : lp_bi(&b, "mul_Int64", i64, (IrValue *[]){iv, scale}, 2);
        irb_br(&b, join, &right, 1);
        irb_at(&b, join);
        IrValue *bad = lp_bi(&b, "cmp_uge_Int64", i1, (IrValue *[]){offset, width}, 2);
        irb_cond_fail(&b, bad, "out of range");
        IrValue *inc = lp_bi(&b, "add_Int64", i64, (IrValue *[]){iv, one}, 2);
        irb_br(&b, head, &inc, 1);
        irb_at(&b, out);
        irb_return(&b, iv);
        bool ok = ir_verify_func(w->m, f);
        Arena a;
        arena_init(&a, 65536);
        if (ok) ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_INDVAR);
        arena_free(&a);
        bool safe_mul = mode != OVERFLOW && mode != VARIABLE && mode != BUDGET;
        ok = ok && ir_verify_func(w->m, f) && more->uses && choose->uses && take->uses &&
             (ov->uses == 0) == safe_mul && (bad->uses == 0) == (mode == ALL_SAFE);
        if (!ok) fprintf(stderr, "FAIL join mode %d, overflow %u, bounds %u\n", mode, ov->uses, bad->uses);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_lane_cast(void) {
    static const struct {
        const char *op, *from, *to, *extend;
        bool refuse;
    } cases[] = {
        {"sext", "Int8", "Int32", NULL, false}, {"zext", "Int16", "Int64", NULL, false},
        {"zextOrBitCast", "Int8", "Int16", NULL, false}, {"sextOrBitCast", "Int8", "Int64", NULL, false},
        {"trunc", "Int64", "Int8", NULL, false}, {"truncOrBitCast", "Int32", "Int16", NULL, false},
        {"sitofp", "Int32", "FPIEEE32", NULL, false}, {"uitofp", "Int8", "FPIEEE64", NULL, false},
        {"sitofp", "Int16", "FPIEEE32", "sextOrBitCast", false},
        {"uitofp", "Int32", "FPIEEE64", "zext", false},
        {"fptosi", "FPIEEE64", "Int16", NULL, false}, {"fptoui", "FPIEEE32", "Int8", NULL, false},
        {"fpext", "FPIEEE32", "FPIEEE64", NULL, false}, {"fptrunc", "FPIEEE64", "FPIEEE32", NULL, false},
        {"sitofp", "Int16", "FPIEEE32", "zext", true},
        {"uitofp", "Int32", "FPIEEE64", "sext", true},
        {"sitofp", "Int64", "FPIEEE32", NULL, true},
        {"fptosi", "FPIEEE32", "Int64", NULL, true},
        {"fpext", "FPIEEE16", "FPIEEE32", NULL, true}
    };
    const unsigned last = sizeof cases / sizeof cases[0];
    for (unsigned test = 0; test < 2 * (last + 3); ++test) {
        const unsigned mode = test % (last + 3), lanes = test < last + 3 ? 4 : 64;
        const unsigned k = mode < last ? mode : 0;
        bool mismatch = mode == last, trap = mode == last + 1, short_loop = mode == last + 2;
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const char *src = cases[k].from, *dst = cases[k].to;
        const char *input = one_printf(w->cx->arena, "Vec%ux%s", mismatch ? 8 : lanes, src);
        const char *output = one_printf(w->cx->arena, "Vec%ux%s", lanes, dst);
        const Ty *a = ty_builtin(w->cx, input), *r = ty_builtin(w->cx, output);
        const Ty *in = ty_builtin(w->cx, src), *out = ty_builtin(w->cx, dst);
        IrSlotTy args[] = {slot(a, IR_IN_TRIVIAL), slot(w->Int1, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "cast_elements", args, 2, r);
        IrB b = ir_builder(f);
        IrBlock *entry = b.block, *header = irb_block(&b), *body = irb_block(&b), *done = irb_block(&b);
        IrValue *iv = irb_param(&b, header, w->Int64, false, IR_NONE);
        IrValue *storage = irb_alloc_stack(&b, r, NULL);
        IrValue *ptr = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &storage, 1, NULL, NULL, 0)->results[0];
        IrValue *data = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, ptr, out);
        IrValue *zero = irb_int(&b, w->Int64, 0), *one = irb_int(&b, w->Int64, 1);
        IrValue *limit = irb_int(&b, w->Int64, lanes - short_loop);
        irb_br(&b, header, &zero, 1);
        irb_at(&b, header);
        IrValue *end = lp_bi(&b, "cmp_eq_Int64", w->Int1, (IrValue *[]){iv, limit}, 2);
        irb_cond_br(&b, end, done, body);
        irb_at(&b, body);
        if (trap) irb_cond_fail(&b, entry->params.items[1], "stop");
        IrValue *idx = lp_bi(&b, "trunc_Int64_Int32", ty_builtin(w->cx, "Int32"), &iv, 1);
        const char *get = one_printf(w->cx->arena, "extractelement_%s_Int32", input);
        IrValue *v = lp_bi(&b, get, in, (IrValue *[]){entry->params.items[0], idx}, 2);
        if (cases[k].extend) {
            const char *extend = one_printf(w->cx->arena, "%s_%s_Int64", cases[k].extend, src);
            v = lp_bi(&b, extend, w->Int64, &v, 1);
            src = "Int64";
        }
        const char *name = one_printf(w->cx->arena, "%s_%s_%s", cases[k].op, src, dst);
        IrValue *value = lp_bi(&b, name, out, &v, 1);
        irb_store(&b, value, irb_index_addr(&b, data, iv), IR_F_TRIVIAL);
        IrValue *next = lp_bi(&b, "add_Int64", w->Int64, (IrValue *[]){iv, one}, 2);
        irb_br(&b, header, &next, 1);
        irb_at(&b, done);
        IrValue *result = irb_load(&b, storage, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, storage);
        irb_return(&b, result);
        ir_preds(f);
        Arena arena;
        arena_init(&arena, 65536);
        bool ok = ir_verify_func(w->m, f);
        for (int j = 0; j < 2 && ok; ++j) {
            ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_IDIOM);
            ok = ir_verify_func(w->m, f) && !f->refused;
        }
        const char *packed = one_printf(w->cx->arena, "%s_%s_%s", cases[k].op, input, output);
        if (cases[k].refuse || mode >= last) ok = ok && !lp_count_bi(f, packed) && lp_count_bi(f, name);
        else ok = ok && lp_count_bi(f, packed) == 1 && !lp_count_bi(f, get) &&
                  entry->last->op == IR_BR_OP && entry->last->at.succs[0].block == done;
        if (!ok) fprintf(stderr, "FAIL cast mode %u (%s)\n", mode, packed);
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_lane_map(void) {
    enum { BINARY, SAME, FUSED, ZEROS, LAST, ROTATED, SHIFT, RIGHT, CONSTANT, SCALAR, PRODUCT, OFFSET,
           STACK_IV, SCOPED_IV, WIDE, WORD_INDEX, TEMP, ESCAPING_IV, CHECKED_IV, SKIPPED_IV, TRAPPING_IV, WIDE_SHORT,
           SHORT, STALE, REPEAT, FLIPPED, EXTERNAL, READ, DEPENDENT, TRAP, DYNAMIC, EXTRA,
           VARYING_MASK, VARYING_OPERAND, NO_VECTOR, SIZE };
    for (int mode = BINARY; mode <= SIZE; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        bool fp = mode == FUSED || mode == PRODUCT || mode == OFFSET;
        bool shift = mode == SHIFT || mode == RIGHT || mode == CONSTANT || mode == VARYING_MASK;
        bool wide = mode == WIDE || mode == WIDE_SHORT;
        const Ty *vec = ty_builtin(w->cx, fp ? "Vec4xFPIEEE32" : wide ? "Vec64xInt32" : "Vec4xInt32");
        const Ty *elem = ty_builtin(w->cx, fp ? "FPIEEE32" : "Int32");
        IrSlotTy p = slot(vec, IR_IN_TRIVIAL);
        IrSlotTy params[] = {p, p, p, slot(vec, IR_INDIRECT_INOUT), slot(w->Int64, IR_INDIRECT_INOUT),
                             slot(elem, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "map_elements", params, 6, vec);
        IrB b = ir_builder(f);
        IrBlock *entry = b.block, *header = irb_block(&b), *body = irb_block(&b), *done = irb_block(&b);
        IrValue **v = entry->params.items;
        bool local = mode == STACK_IV || mode == SCOPED_IV || (mode >= ESCAPING_IV && mode <= TRAPPING_IV);
        IrValue *iv = local ? NULL : irb_param(&b, header, w->Int64, false, IR_NONE);
        IrValue *storage = mode == EXTERNAL ? v[3] : irb_alloc_stack(&b, vec, NULL);
        irb_store(&b, v[0], storage, IR_F_TRIVIAL);
        IrValue *ptr = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &storage, 1, NULL, NULL, 0)->results[0];
        IrValue *data = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, ptr, elem);
        IrValue *zero = irb_int(&b, w->Int64, 0), *one = irb_int(&b, w->Int64, 1);
        IrValue *limit = irb_int(&b, w->Int64, (wide ? 64 : 4) - (mode == SHORT || mode == WIDE_SHORT));
        IrValue *counter = NULL;
        if (local) {
            counter = irb_alloc_stack(&b, w->Int64, NULL);
            irb_store(&b, zero, counter, IR_F_TRIVIAL);
            if (mode == ESCAPING_IV) irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &counter, 1, NULL, NULL, 0);
        }
        irb_br(&b, header, &zero, !local);
        irb_at(&b, header);
        if (local) iv = irb_load(&b, counter, IR_F_TRIVIAL);
        IrValue *end = lp_bi(&b, "cmp_eq_Int64", w->Int1, (IrValue *[]){iv, limit}, 2);
        if (mode == ROTATED) irb_br(&b, body, NULL, 0);
        else irb_cond_br(&b, end, done, body);
        irb_at(&b, body);
        if (mode == TRAP || mode == TRAPPING_IV) {
            IrValue *bad = lp_bi(&b, "cmp_eq_Int64", w->Int1, (IrValue *[]){iv, one}, 2);
            irb_cond_fail(&b, bad, "stop");
        }
        IrValue *idx = lp_bi(&b, "trunc_Int64_Int32", ty_builtin(w->cx, "Int32"), &iv, 1);
        if (mode == TEMP || mode == DYNAMIC) {
            IrValue *a = irb_alloc_stack(&b, idx->ty, NULL);
            IrValue *acc = irb_begin_access(&b, a, IR_ACCESS_MODIFY, mode == DYNAMIC);
            irb_store(&b, idx, acc, IR_F_TRIVIAL);
            irb_end_access(&b, acc);
            irb_dealloc_stack(&b, a);
        }
        IrValue *args[3];
        unsigned inputs = mode == FUSED ? 3 : mode == ZEROS ? 1 : 2;
        for (unsigned k = 0; k < inputs; ++k) {
            IrValue *input = mode == DEPENDENT ? irb_load(&b, storage, IR_F_TRIVIAL) : v[k];
            IrValue *index = mode == STALE && k ? irb_int(&b, idx->ty, 0) : idx;
            const char *name = fp ? "extractelement_Vec4xFPIEEE32_Int32" :
                               wide ? "extractelement_Vec64xInt32_Int32" : "extractelement_Vec4xInt32_Int32";
            args[k] = lp_bi(&b, name, elem, (IrValue *[]){input, index}, 2);
        }
        if (mode == SAME) args[1] = args[0];
        if (mode == ZEROS) args[1] = irb_int(&b, w->Int1, 0);
        if (mode == SHIFT || mode == RIGHT || mode == VARYING_MASK) {
            IrValue *mask = mode == SHIFT ? irb_int(&b, elem, 31) : mode == RIGHT ? v[5] : idx;
            IrValue *pair[] = {mode == RIGHT ? mask : args[1], mode == RIGHT ? args[1] : mask};
            args[1] = lp_bi(&b, "and_Int32", elem, pair, 2);
        }
        if (mode == CONSTANT) args[1] = irb_int(&b, elem, 23);
        if (mode == SCALAR || mode == PRODUCT) args[0] = v[5];
        if (mode == OFFSET) args[1] = irb_float(&b, elem, 0x80000000u);
        if (mode == VARYING_OPERAND) args[1] = idx;
        if (mode == NO_VECTOR) args[0] = args[1] = v[5];
        const char *stem = mode == FUSED ? "int_fma" : mode == ZEROS ? "int_ctlz" : mode == PRODUCT ? "fmul" :
                           mode == OFFSET ? "fadd" : mode == RIGHT ? "ashr" : shift ? "shl" : "sub";
        const char *opcode = one_printf(w->cx->arena, "%s_%s", stem, fp ? "FPIEEE32" : "Int32");
        IrValue *value = lp_bi(&b, opcode, elem, args, mode == FUSED ? 3 : 2);
        IrValue *pos = mode == REPEAT ? zero : iv;
        if (mode == WORD_INDEX) {
            IrValue *idx64 = lp_bi(&b, "and_Int64", w->Int64,
                                  (IrValue *[]){iv, irb_int(&b, w->Int64, 3)}, 2);
            pos = lp_bi(&b, "truncOrBitCast_Int64_Word", ty_builtin(w->cx, "Word"), &idx64, 1);
        }
        if (mode == FLIPPED)
            pos = lp_bi(&b, "sub_Int64", w->Int64, (IrValue *[]){irb_int(&b, w->Int64, 3), iv}, 2);
        IrValue *addr = irb_index_addr(&b, data, pos);
        if (mode == READ) irb_load(&b, addr, IR_F_TRIVIAL);
        if (mode == EXTRA) irb_store(&b, iv, v[4], IR_F_TRIVIAL);
        irb_store(&b, value, addr, IR_F_TRIVIAL);
        IrValue *step = mode == SKIPPED_IV ? irb_int(&b, w->Int64, 2) : one;
        IrValue *next = lp_bi(&b, "add_Int64", w->Int64, (IrValue *[]){iv, step}, 2);
        if (local) {
            IrValue *slot = counter;
            if (mode == SCOPED_IV || mode == CHECKED_IV)
                slot = irb_begin_access(&b, counter, IR_ACCESS_MODIFY, mode == CHECKED_IV);
            irb_store(&b, next, slot, IR_F_TRIVIAL);
            if (slot != counter) irb_end_access(&b, slot);
            irb_br(&b, header, NULL, 0);
        } else if (mode == ROTATED) {
            IrValue *finished = lp_bi(&b, "cmp_eq_Int64", w->Int1, (IrValue *[]){next, limit}, 2);
            irb_param(&b, done, w->Int64, false, IR_NONE);
            IrSucc edges[] = {{done, 1, 1}, {header, 2, 1}};
            irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){finished, next, next}, 3,
                     &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        } else irb_br(&b, header, &next, 1);
        irb_at(&b, done);
        if (mode == LAST) irb_store(&b, iv, v[4], IR_F_TRIVIAL);
        if (mode == ROTATED) irb_store(&b, done->params.items[0], v[4], IR_F_TRIVIAL);
        if (local) {
            IrValue *final = irb_load(&b, counter, IR_F_TRIVIAL);
            irb_store(&b, final, v[4], IR_F_TRIVIAL);
            irb_dealloc_stack(&b, counter);
        }
        IrValue *result = irb_load(&b, storage, IR_F_TRIVIAL);
        if (mode != EXTERNAL) irb_dealloc_stack(&b, storage);
        irb_return(&b, result);
        ir_preds(f);
        Arena arena;
        arena_init(&arena, 65536);
        bool ok = ir_verify_func(w->m, f);
        for (int j = 0; j < 2 && ok; ++j) {
            ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_IDIOM);
            ok = ir_verify_func(w->m, f) && !f->refused;
        }
        const char *packed = one_printf(w->cx->arena, "%s_Vec%ux%s", stem, wide ? 64u : 4u,
                                        fp ? "FPIEEE32" : "Int32");
        if (mode <= TEMP) {
            ok = ok && lp_count_bi(f, packed) == 1 && !lp_count_bi(f, opcode) &&
                 (local || entry->last->at.succs[0].block == done) && entry->last->op == IR_BR_OP;
            if (local && ok) {
                IrBlock *exit = entry->last->at.succs[0].block;
                IrInst *write = exit->first;
                ok = write->op == IR_STORE_OP && write->operands[1] == counter &&
                     write->operands[0]->def && sv_eq_cstr(write->operands[0]->def->at.text, "4") &&
                     exit->last->op == IR_BR_OP && exit->last->at.succs[0].block == done;
            }
            if (mode >= SHIFT && mode <= OFFSET) {
                const char *splat = fp ? "shufflevector_FPIEEE32_Vec4xInt8" : "shufflevector_Int32_Vec4xInt8";
                ok = ok && lp_count_bi(f, splat) == 1 && lp_count_bi(f, "zeroInitializer") == 1 &&
                     lp_count_bi(f, "and_Vec4xInt32") == (mode == SHIFT || mode == RIGHT);
            }
            if (ok && (mode == LAST || mode == ROTATED)) {
                IrValue *final = mode == LAST ? done->first->operands[0] : entry->last->operands[0];
                ok = final->def && sv_eq_cstr(final->def->at.text, "4");
            }
        } else ok = ok && lp_count_bi(f, opcode) == 1 && !lp_count_bi(f, packed);
        if (!ok) fprintf(stderr, "FAIL map mode %d (%s)\n", mode,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected shape");
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_adjacent_local_map(void) {
    enum { SIMPLE, LEFT_A, LEFT_B, RIGHT_A, RIGHT_B, WRAPPED, FLOAT_OP,
           UNKNOWN, ALIAS, INPUT_LIVE, RESULT_LIVE, WRITE, OTHER_INPUT,
           BAD_MUL, NONLOCAL, SIZE };
    for (int mode = SIMPLE; mode <= SIZE; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        bool fp = mode == FLOAT_OP, reverse = mode == RIGHT_A || mode == RIGHT_B;
        bool first = mode == LEFT_A || mode == RIGHT_A;
        const Ty *vec = ty_builtin(w->cx, fp ? "Vec4xFPIEEE32" : "Vec64xInt64");
        const Dcl *field = NULL;
        const Ty *ty = mode == WRAPPED || mode == UNKNOWN ?
            tv_swift_value_struct(w, mode == WRAPPED ? "PackedBlock" : "OpaqueBlock", vec, &field) : vec;
        IrSlotTy args[] = {slot(ty, IR_IN_TRIVIAL), slot(vec, IR_IN_TRIVIAL), slot(vec, IR_INDIRECT_INOUT)};
        IrFunc *f = lp_new_func(w, "adjacent_local_map", args, 3, ty);
        IrB b = ir_builder(f);
        IrValue **p = b.block->params.items;
        IrValue *dst = mode == NONLOCAL ? p[2] : irb_alloc_stack(&b, ty, NULL);
        IrValue *src = irb_alloc_stack(&b, vec, NULL);
        irb_store(&b, p[0], dst, IR_F_TRIVIAL);
        irb_store(&b, p[1], src, IR_F_TRIVIAL);
        IrBlock *body = irb_block(&b);
        irb_br(&b, body, NULL, 0);
        irb_at(&b, body);
        IrValue *y = irb_load(&b, mode == ALIAS ? dst : src, IR_F_TRIVIAL);
        if (mode == WRITE) irb_store(&b, p[0], src, IR_F_TRIVIAL);
        IrValue *x = irb_load(&b, dst, IR_F_TRIVIAL);
        if (field) {
            irb_int(&b, w->Int64, 17);
            x = irb_field(&b, x, field);
        }
        const char *op = fp ? "fmul_Vec4xFPIEEE32" : mode == BAD_MUL ? "mul_Vec64xInt64" : "xor_Vec64xInt64";
        IrValue *v = lp_bi(&b, op, vec, (IrValue *[]){x, y}, 2);
        IrValue *again = mode == OTHER_INPUT ? p[1] : first ? x : y;
        IrValue *result = v;
        if (mode != SIMPLE)
            result = lp_bi(&b, fp ? "fsub_Vec4xFPIEEE32" : "sub_Vec64xInt64", vec,
                           (IrValue *[]){reverse ? again : v, reverse ? v : again}, 2);
        if (field) result = irb_struct(&b, ty, &result, 1);
        irb_store(&b, result, dst, IR_F_TRIVIAL);
        if (mode == INPUT_LIVE || mode == RESULT_LIVE)
            irb_store(&b, mode == INPUT_LIVE ? y : v, p[2], IR_F_TRIVIAL);
        IrValue *out = irb_load(&b, dst, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, src);
        if (mode != NONLOCAL) irb_dealloc_stack(&b, dst);
        irb_return(&b, out);
        ir_preds(f);
        Arena arena;
        arena_init(&arena, 65536);
        bool ok = ir_verify_func(w->m, f);
        for (unsigned j = 0; j < 2 && ok; ++j) {
            ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_IDIOM);
            ok = ir_verify_func(w->m, f) && !f->refused;
        }
        if (mode < UNKNOWN) {
            const char *form = mode == SIMPLE ? "" : reverse ? (first ? "r0_sub_" : "r1_sub_") :
                               first ? "l0_sub_" : "l1_sub_";
            const char *name = fp ? "rapid_fp_affine_map_binary_fmul_l1_fsub_Vec4xFPIEEE32" :
                one_printf(w->cx->arena, "rapid_fp_affine_map_binary_xor_%sVec16xInt64", form);
            IrInst *call = body->first;
            while (call && call->op != IR_BUILTIN_OP) call = call->next;
            ok = ok && call && sv_eq_cstr(call->at.text, name) && call->operand_count == 5 &&
                 call->operands[0] == call->operands[2] && call->operands[0]->def->operands[0] == dst &&
                 call->operands[1]->def->operands[0] == src && lp_count_op(f, IR_LOAD_OP) == 1;
        } else ok = ok && lp_count_bi(f, op) == 1 && lp_count_op(f, IR_LOAD_OP) == 3;
        if (!ok) fprintf(stderr, "FAIL adjacent map %d\n", mode);
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

/* Cover complete straight-line and grouped predicate fills, including
 * the repeated-record encoding used for the largest integer vectors. */
static bool test_complemented_map(void) {
    enum { XOR, OR, AND, GROUP, WIDE, READ, ESCAPE, EXTRA, OTHER, MIXED, UNSIGNED, SHARED,
           HALF, MASK, ADD, STRIDE, COUNT, GAP, START, LIMIT, STEP, SIZE };
    for (unsigned mode = XOR; mode <= SIZE; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *word = w->Int64, *idx = ty_builtin(w->cx, "Word");
        bool grouped = mode == GROUP || mode == WIDE || (mode >= GAP && mode <= STEP);
        unsigned lanes = grouped ? 64 : 16, width = mode == WIDE ? 8 : 1;
        const Ty *elem = ty_builtin(w->cx, width == 8 ? "Int64" : "Int8");
        const Ty *vec = ty_builtin(w->cx, one_printf(w->cx->arena, "Vec%uxInt%u", lanes, width * 8));
        IrSlotTy args[] = {slot(w->Pointer, IR_IN_TRIVIAL), slot(word, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "inverted_lanes", args, 2, NULL);
        IrB b = ir_builder(f);
        IrBlock *head = b.block, *body = grouped ? irb_block(&b) : head, *exit = irb_block(&b);
        IrValue *dst = head->params.items[0], *x = head->params.items[1];
        IrValue *tmp = irb_alloc_stack(&b, vec, NULL);
        IrValue *raw = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &tmp, 1, NULL, NULL, 0)->results[0];
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, raw, elem);
        if (mode == READ) irb_load(&b, tmp, IR_F_TRIVIAL);
        if (mode == ESCAPE) irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, raw, elem);
        if (mode == EXTRA) irb_load(&b, base, IR_F_TRIVIAL);
        IrValue *zero = irb_int(&b, word, 0), *one = irb_int(&b, word, 1);
        IrValue *mask = mode == MASK ? irb_int(&b, word, 3) : one;
        IrValue *shift = irb_int(&b, word, 35), *iv = NULL;
        if (grouped) {
            iv = irb_param(&b, body, word, false, IR_NONE);
            irb_br(&b, body, mode == START ? &one : &zero, 1);
            irb_at(&b, body);
        }
        unsigned n = grouped ? 8 : mode == HALF ? 8 : lanes;
        for (unsigned k = 0; k < n; ++k) {
            IrValue *p = lp_bi(&b, "lshr_Int64", word, (IrValue *[]){x, shift}, 2);
            p = lp_bi(&b, "and_Int64", word, (IrValue *[]){p, mask}, 2);
            bool ne = mode == OR || (mode == MIXED && k);
            p = lp_bi(&b, ne ? "cmp_ne_Int64" : "cmp_eq_Int64", w->Int1,
                      (IrValue *[]){p, mode == OR ? one : zero}, 2);
            if (mode == SHARED) irb_cond_fail(&b, p, "shared");
            const char *ext = mode == UNSIGNED ? "zext_Int1_Int8" :
                              width == 8 ? "sext_Int1_Int64" : "sext_Int1_Int8";
            IrValue *val = lp_bi(&b, ext, elem, &p, 1);
            unsigned lane = (mode == GAP || mode == OTHER) && k == 3 ? 2 : k;
            IrValue *pos = irb_int(&b, grouped ? word : idx, lane);
            if (grouped) {
                pos = k ? lp_bi(&b, "add_Int64", word, (IrValue *[]){iv, pos}, 2) : iv;
                pos = lp_bi(&b, "truncOrBitCast_Int64_Word", idx, &pos, 1);
            }
            irb_store(&b, val, irb_index_addr(&b, base, pos), IR_F_TRIVIAL);
        }
        if (grouped) {
            IrValue *step = irb_int(&b, word, mode == STEP ? 4 : n);
            IrValue *next = lp_bi(&b, "add_Int64", word, (IrValue *[]){iv, step}, 2);
            IrValue *limit = irb_int(&b, word, mode == LIMIT ? 56 : lanes);
            IrValue *more = lp_bi(&b, "cmp_ult_Int64", w->Int1, (IrValue *[]){next, limit}, 2);
            IrSucc edges[] = {{body, 1, 1}, {exit, 2, 0}};
            irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
                     &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        } else irb_br(&b, exit, NULL, 0);
        irb_at(&b, exit);
        IrValue *src = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &tmp, 1, NULL, NULL, 0)->results[0];
        unsigned chunk = mode == WIDE ? 128 : lanes;
        IrValue *count = irb_int(&b, word, mode == COUNT ? 2 : lanes * width / chunk);
        IrValue *stride = irb_int(&b, word, mode == STRIDE ? 8 : chunk);
        const char *op = mode == OR ? "or" : mode == AND ? "and" : mode == ADD ? "add" : "xor";
        const char *pattern = "rapid_fp_affine_map_binary_%s_%sVec%uxInt%u";
        const char *name = one_printf(w->cx->arena, pattern, op, "", chunk / width, width * 8);
        irb_builtin(&b, name, NULL, NULL, (IrValue *[]){dst, src, dst, count, stride}, 5);
        irb_dealloc_stack(&b, tmp);
        irb_return(&b, NULL);
        bool ok = ir_verify_func(w->m, f);
        for (unsigned pass = 0; pass < 2 && ok; ++pass) {
            Arena a;
            arena_init(&a, 65536);
            ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_IDIOM);
            arena_free(&a);
            ok = ir_verify_func(w->m, f);
        }
        const char *want = one_printf(w->cx->arena, pattern, op, mode <= WIDE ? "not_" : "",
                                      chunk / width, width * 8);
        unsigned eq = mode == MIXED ? 1 : ((mode == OR) == (mode <= WIDE) ? n : 0);
        ok = ok && lp_count_bi(f, want) == 1 && lp_count_bi(f, "cmp_eq_Int64") == eq &&
             lp_count_bi(f, "cmp_ne_Int64") == n - eq;
        if (!ok) fprintf(stderr, "FAIL complemented map %u (%s)\n", mode,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "shape");
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_private_lane_reduction(void) {
    enum { XOR, AND, OR, ADD, OCTET, BIT_XOR, BIT_AND, BIT_OR, BIT_INV_AND, BIT_INV_OR, BIT_ZERO,
           BIT_ONE, BIT_MANY, BIT_SHARED, BIT_PLUS, BIT_STEP, GROUP_TWO, GROUP_FOUR, GROUP_EIGHT,
           GROUP_MASK, GROUP_SHIFT, GROUP_CONST, EVEN_BITS, ODD_BITS, NONZERO_BITS, ODD, NONZERO,
           WRONG_GUARD, OLD_IV, WRONG_STEP, SHARED_CMP, TRAP, ACCESS,
           OTHER_EXIT, SUB, HALF, DUPLICATE, OFFSET, EXTRA, LOAD_SLOT, LOAD_LANE,
           OBSERVE, ESCAPE, NONLOCAL, DYNAMIC, STRIDE, COUNT, LIVE, SIZE };
    for (unsigned mode = XOR; mode <= SIZE; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *elem = w->Int64;
        unsigned lanes = mode == OCTET || mode == BIT_XOR ? 8 : 2;
        bool group = mode >= GROUP_TWO && mode <= OTHER_EXIT;
        bool predicate = mode >= BIT_XOR && mode <= BIT_STEP;
        bool masked = mode >= EVEN_BITS && mode <= NONZERO_BITS;
        const Ty *vec = ty_builtin(w->cx, lanes == 8 ? "Vec8xInt64" : "Vec2xInt64");
        IrSlotTy ps[] = {slot(vec, IR_IN_TRIVIAL), slot(elem, IR_IN_TRIVIAL),
                         slot(vec, IR_INDIRECT_INOUT)};
        IrFunc *f = lp_new_func(w, "private_lane_reduction", ps, 3, vec);
        IrB b = ir_builder(f);
        IrValue **p = b.block->params.items;
        IrValue *dst = mode == NONLOCAL ? p[2] : irb_alloc_stack(&b, vec, NULL);
        irb_store(&b, p[0], dst, IR_F_TRIVIAL);
        if (mode == ESCAPE) irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &dst, 1, NULL, NULL, 0);
        IrBlock *head = irb_block(&b), *tail = irb_block(&b), *exit = irb_block(&b);
        IrValue *iv = irb_param(&b, head, elem, false, IR_NONE);
        IrValue *zero = irb_int(&b, elem, 0), *one = irb_int(&b, elem, 1);
        IrValue *limit = p[1], *fn = NULL;
        IrBlock *done = exit;
        if (group) {
            int factor = mode == GROUP_TWO ? 6 : mode == GROUP_FOUR ? 12 :
                         mode == GROUP_MASK ? -8 : mode == GROUP_SHIFT ? 3 :
                         mode == ODD || mode == ODD_BITS ? 7 : 8;
            IrValue *m = irb_int(&b, elem, factor);
            const char *scale = mode == GROUP_MASK ? "and_Int64" :
                                mode == GROUP_SHIFT ? "shl_Int64" : "mul_Int64";
            limit = mode == GROUP_CONST ? m : lp_bi(&b, scale, elem, (IrValue *[]){p[1], m}, 2);
            IrBlock *pre = irb_block(&b);
            IrValue *guard = lp_bi(&b, "cmp_sgt_Int64", w->Int1,
                                   (IrValue *[]){mode == WRONG_GUARD ? p[1] : limit, zero}, 2);
            irb_cond_br(&b, guard, pre, exit);
            irb_at(&b, pre);
            fn = irb_func_ref(&b, lp_new_func(w, "produce_lane", ps + 1, 1, elem));
            if (mode == OTHER_EXIT) done = irb_block(&b);
        }
        IrValue *start = mode == NONZERO || mode == NONZERO_BITS ? one : zero;
        irb_br(&b, head, &start, 1);
        irb_at(&b, head);
        IrValue *step = mode == WRONG_STEP ? irb_int(&b, elem, 2) : one;
        IrValue *next = lp_bi(&b, "add_Int64", elem, (IrValue *[]){iv, step}, 2);
        IrValue *scope = group ? irb_begin_access(&b, p[2], IR_ACCESS_MODIFY, mode == ACCESS) : NULL;
        if (mode == TRAP)
            irb_cond_fail(&b, lp_bi(&b, "cmp_eq_Int64", w->Int1, (IrValue *[]){iv, one}, 2), "lane");
        IrValue *tmp = irb_alloc_stack(&b, vec, NULL);
        IrValue *raw = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &tmp, 1, NULL, NULL, 0)->results[0];
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, raw, elem);
        if (mode == EXTRA) irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, raw, elem);
        for (unsigned k = 0; k < lanes - (mode == HALF); ++k) {
            IrValue *idx = mode == OFFSET ? iv : irb_int(&b, elem, mode == DUPLICATE ? 0 : k);
            IrValue *addr = irb_index_addr(&b, base, idx);
            IrValue *val = k ? next : iv;
            if (group) val = irb_apply(&b, fn, NULL, &val, 1, 0);
            if (predicate || masked) {
                IrValue *shift = mode == BIT_STEP ? iv : irb_int(&b, elem, k ? 63 : 0);
                IrValue *x = lp_bi(&b, "lshr_Int64", elem, (IrValue *[]){val, shift}, 2);
                IrValue *mask = mode == BIT_MANY ? irb_int(&b, elem, 3) : one;
                x = lp_bi(&b, "and_Int64", elem, (IrValue *[]){x, mask}, 2);
                const char *cmp = mode == BIT_AND || mode == BIT_ONE ? "cmp_ne_Int64" : "cmp_eq_Int64";
                IrValue *test = mode == BIT_ONE || mode == BIT_OR ? one : zero;
                x = lp_bi(&b, cmp, w->Int1, (IrValue *[]){x, test}, 2);
                if (mode == BIT_SHARED) irb_cond_fail(&b, x, "predicate");
                val = lp_bi(&b, mode == BIT_ZERO ? "zext_Int1_Int64" : "sext_Int1_Int64", elem, &x, 1);
            }
            irb_store(&b, val, addr, IR_F_TRIVIAL);
            if (mode == LOAD_LANE) irb_load(&b, addr, IR_F_TRIVIAL);
        }
        if (mode == LOAD_SLOT) irb_load(&b, tmp, IR_F_TRIVIAL);
        if (mode == OBSERVE) irb_load(&b, dst, IR_F_TRIVIAL);
        irb_br(&b, tail, NULL, 0);
        irb_at(&b, tail);
        if (scope) irb_end_access(&b, scope);
        IrValue *access = irb_begin_access(&b, dst, IR_ACCESS_MODIFY, mode == DYNAMIC);
        IrValue *a = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &access, 1, NULL, NULL, 0)->results[0];
        IrValue *v = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &tmp, 1, NULL, NULL, 0)->results[0];
        IrValue *count = irb_int(&b, elem, mode == COUNT ? 2 : 1);
        IrValue *stride = irb_int(&b, elem, mode == STRIDE ? 8 : lanes * 8);
        const char *op = mode == OR || mode == BIT_OR || mode == BIT_INV_OR ? "or" :
                         mode == AND || mode == BIT_AND || mode == BIT_INV_AND ? "and" :
                         mode == ADD || mode == BIT_PLUS ? "add" : mode == SUB ? "sub" : "xor";
        const char *name = one_printf(w->cx->arena, "rapid_fp_affine_map_binary_%s_Vec%uxInt64", op, lanes);
        IrInst *map = irb_inst(&b, IR_BUILTIN_OP, (IrValue *[]){a, v, a, count, stride}, 5,
                               &(IrAttrs){.text = sv_from_cstr(name)}, NULL, 0);
        irb_dealloc_stack(&b, tmp);
        irb_end_access(&b, access);
        IrValue *more = lp_bi(&b, "cmp_slt_Int64", w->Int1,
                              (IrValue *[]){mode == OLD_IV ? iv : next, mode == LIVE ? stride : limit}, 2);
        if (mode == SHARED_CMP) irb_cond_fail(&b, more, "used");
        IrSucc edges[] = {{head, 1, 1}, {done, 2, 0}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        if (done != exit) {
            irb_at(&b, done);
            irb_apply(&b, fn, NULL, &next, 1, 0);
            irb_br(&b, exit, NULL, 0);
        }
        irb_at(&b, exit);
        IrValue *out = irb_load(&b, dst, IR_F_TRIVIAL);
        if (mode != NONLOCAL) irb_dealloc_stack(&b, dst);
        irb_return(&b, out);
        Arena arena;
        arena_init(&arena, 65536);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_IDIOM);
        ok = ok && ir_verify_func(w->m, f);
        if (ok && predicate) {
            bool sink = mode <= BIT_ONE || mode == BIT_STEP;
            bool invert = mode == BIT_XOR || mode == BIT_ZERO || mode == BIT_ONE || mode == BIT_STEP;
            const char *combine = mode == BIT_INV_AND ? "or" : mode == BIT_INV_OR ? "and" : op;
            ok = head->params.count == lanes + 1 && map->block == tail->last->at.succs[1].block;
            for (unsigned k = 1; ok && k <= lanes; ++k) {
                IrInst *step = tail->last->operands[k + 1]->def;
                ok = step && step->op == IR_BUILTIN_OP && step->operands[0] == head->params.items[k] &&
                     sv_eq_cstr(step->at.text, one_printf(w->cx->arena, "%s_Int64", combine));
                IrValue *seed = f->blocks.items[0]->last->operands[k];
                ok = ok && sv_eq_cstr(seed->def->at.text, !strcmp(combine, "and") ? "-1" : "0");
                if (!ok) break;
                IrValue *input = step->operands[1];
                if (invert) {
                    IrInst *flip = input->def;
                    ok = flip && flip->op == IR_BUILTIN_OP && sv_eq_cstr(flip->at.text, "xor_Int64") &&
                         flip->operands[1]->def && sv_eq_cstr(flip->operands[1]->def->at.text, "-1");
                    if (!ok) break;
                    input = flip->operands[0];
                }
                if (mode == BIT_STEP)
                    ok = input->def && sv_eq_cstr(input->def->at.text, "lshr_Int64");
                else if (sink) ok = input == (k == 1 ? iv : next);
                else ok = input->def && sv_eq_cstr(input->def->at.text, "sext_Int1_Int64");
            }
            unsigned tests = 0;
            for (IrInst *i = map->block->first; i; i = i->next) {
                if (i->op != IR_BUILTIN_OP || i->operand_count != 1 ||
                    !sv_eq_cstr(i->at.text, mode == BIT_ZERO ? "zext_Int1_Int64" : "sext_Int1_Int64")) continue;
                IrInst *cmp = i->operands[0]->def;
                bool eq = mode == BIT_ONE || mode == BIT_OR || mode == BIT_INV_AND || mode == BIT_INV_OR;
                ok = ok && cmp && sv_eq_cstr(cmp->at.text, eq ? "cmp_eq_Int64" : "cmp_ne_Int64");
                ++tests;
            }
            ok = ok && tests == (sink ? lanes : 0);
        } else if (ok && group) {
            unsigned times = mode == GROUP_TWO ? 2 : mode == GROUP_FOUR ? 4 : mode <= EVEN_BITS ? 8 : 1;
            ok = head->params.count == 3 && map->block == tail->last->at.succs[1].block;
            IrValue *cursor = iv;
            unsigned calls = 0, opens = 0, closes = 0, stores = 0;
            for (unsigned pass = 0; ok && pass < 2; ++pass) {
                for (IrInst *i = (pass ? tail : head)->first; i; i = i->next) {
                    opens += i->op == IR_BEGIN_ACCESS_OP;
                    closes += i->op == IR_END_ACCESS_OP;
                    if (i->op != IR_APPLY_OP) continue;
                    IrValue *arg = i->operands[1];
                    if (calls++ % 2) {
                        ok = ok && arg->def && sv_eq_cstr(arg->def->at.text, "add_Int64") &&
                             arg->def->operands[0] == cursor;
                        cursor = arg;
                    } else ok = ok && arg == cursor;
                }
            }
            for (IrInst *i = map->block->first; ok && i; i = i->next)
                if (i->op == IR_STORE_OP) {
                    IrValue *x = i->operands[0];
                    if (masked) {
                        IrInst *ext = x->def;
                        IrInst *cmp = ext && ext->operand_count ? ext->operands[0]->def : NULL;
                        IrInst *mask = cmp && cmp->operand_count ? cmp->operands[0]->def : NULL;
                        IrInst *shift = mask && mask->operand_count ? mask->operands[0]->def : NULL;
                        ok = shift && sv_eq_cstr(ext->at.text, "sext_Int1_Int64") &&
                             sv_eq_cstr(cmp->at.text, "cmp_ne_Int64") &&
                             sv_eq_cstr(mask->at.text, "and_Int64") && sv_eq_cstr(shift->at.text, "lshr_Int64");
                        if (!ok) break;
                        x = shift->operands[0];
                    }
                    ok = stores < 2 && x == tail->last->operands[2 + stores];
                    ++stores;
                }
            if (masked) ok = ok && lp_count_bi(f, "xor_Int64") == 2 * times + 2 * (mode != EVEN_BITS);
            ok = ok && calls == times * 2 && opens == times && closes == times && stores == 2 &&
                 cursor == tail->last->operands[1] &&
                 (mode == OLD_IV || tail->last->operands[0]->def->operands[0] == cursor);
        } else if (ok && mode <= OCTET) {
            const char *scalar = one_printf(w->cx->arena, "%s_Int64", op);
            ok = head->params.count == lanes + 1 && map->block == tail->last->at.succs[1].block &&
                 tmp->def->block == map->block && map->block->last->at.succs[0].block == exit &&
                 lp_count_bi(f, scalar) == lanes + (mode == ADD);
            for (unsigned k = 1; ok && k <= lanes; ++k) {
                IrValue *seed = f->blocks.items[0]->last->operands[k];
                IrInst *step = tail->last->operands[k + 1]->def;
                ok = sv_eq_cstr(seed->def->at.text, mode == AND ? "-1" : "0") &&
                     step->operands[0] == head->params.items[k] && step->operands[1] == (k == 1 ? iv : next);
            }
        } else ok = ok && head->params.count == 1 && map->block == tail;
        if (!ok) fprintf(stderr, "FAIL private lane reduction %u (%s)\n", mode,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected shape");
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_local_vector_map(void) {
    enum { DIRECT, WRAPPED, REVERSED, FLOATING, PAIR, QUAD, SMALL, DYNAMIC, INTERVENING,
           SECOND_USE, NONLOCAL, WIDE_MUL, UNKNOWN_LAYOUT, SIZE };
    for (int mode = DIRECT; mode <= SIZE; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *vec = ty_builtin(w->cx, mode == PAIR ? "Vec2xInt64" : mode == QUAD ? "Vec4xInt64" :
            mode == SMALL ? "Vec2xInt32" :
            mode == FLOATING ? "Vec16xFPIEEE32" : "Vec64xInt64");
        const Dcl *field = NULL;
        const Ty *ty = mode == WRAPPED || mode == UNKNOWN_LAYOUT ?
            tv_swift_value_struct(w, mode == WRAPPED ? "PackedBlock" : "OpaqueBlock", vec, &field) : vec;
        IrSlotTy args[] = {slot(ty, IR_IN_TRIVIAL), slot(vec, IR_IN_TRIVIAL), slot(ty, IR_INDIRECT_INOUT)};
        IrFunc *f = lp_new_func(w, "local_vector_map", args, 3, ty);
        IrB b = ir_builder(f);
        IrValue **p = b.block->params.items;
        IrValue *dst = mode == NONLOCAL ? p[2] : irb_alloc_stack(&b, ty, NULL);
        irb_store(&b, p[0], dst, IR_F_TRIVIAL);
        IrValue *tmp = irb_alloc_stack(&b, vec, NULL);
        irb_store(&b, p[1], tmp, IR_F_TRIVIAL);
        IrBlock *body = irb_block(&b);
        irb_br(&b, body, NULL, 0);
        irb_at(&b, body);
        IrValue *a = irb_load(&b, tmp, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, tmp);
        if (mode == INTERVENING) irb_store(&b, a, p[2], IR_F_TRIVIAL);
        IrValue *access = irb_begin_access(&b, dst, IR_ACCESS_MODIFY, mode == DYNAMIC);
        IrValue *loc = field ? irb_field(&b, access, field) : access;
        IrValue *d = irb_load(&b, loc, IR_F_TRIVIAL);
        const char *op = mode == FLOATING ? "fmul_Vec16xFPIEEE32" : mode == PAIR ? "sub_Vec2xInt64" :
            mode == QUAD ? "sub_Vec4xInt64" : mode == SMALL ? "sub_Vec2xInt32" :
            mode == WIDE_MUL ? "mul_Vec64xInt64" : "sub_Vec64xInt64";
        IrValue *v = lp_bi(&b, op, vec,
                           (IrValue *[]){mode == REVERSED ? a : d, mode == REVERSED ? d : a}, 2);
        if (field) v = irb_struct(&b, ty, &v, 1);
        irb_store(&b, v, access, IR_F_TRIVIAL);
        irb_end_access(&b, access);
        if (mode == SECOND_USE) irb_store(&b, a, p[2], IR_F_TRIVIAL);
        IrValue *out = irb_load(&b, dst, IR_F_TRIVIAL);
        if (mode != NONLOCAL) irb_dealloc_stack(&b, dst);
        irb_return(&b, out);
        ir_preds(f);
        Arena arena;
        arena_init(&arena, 65536);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_IDIOM);
        ok = ok && ir_verify_func(w->m, f);
        const char *map = mode == FLOATING ? "rapid_fp_affine_map_binary_fmul_Vec16xFPIEEE32" :
                          mode == PAIR ? "rapid_fp_affine_map_binary_sub_Vec2xInt64" :
                          mode == QUAD ? "rapid_fp_affine_map_binary_sub_Vec4xInt64" :
                                             "rapid_fp_affine_map_binary_sub_Vec16xInt64";
        if (ok && mode < SMALL) {
            IrInst *call = body->first;
            while (call && call->op != IR_BUILTIN_OP) call = call->next;
            unsigned source = mode == REVERSED ? 0 : 1;
            ok = call && sv_eq_cstr(call->at.text, map) && call->operand_count == 5 &&
                 call->operands[source]->def->operands[0] == tmp &&
                 call->operands[1 - source] == call->operands[2] &&
                 call->operands[2]->def->operands[0] == loc &&
                 sv_eq_cstr(call->operands[3]->def->at.text, mode >= FLOATING ? "1" : "4") &&
                 sv_eq_cstr(call->operands[4]->def->at.text, mode == PAIR ? "16" : mode == QUAD ? "32" :
                            mode == FLOATING ? "64" : "128") &&
                 call->next->op == IR_DEALLOC_STACK_OP && call->next->operands[0] == tmp &&
                 lp_count_op(f, IR_LOAD_OP) == 1;
        } else ok = ok && lp_count_bi(f, op) == 1 && lp_count_op(f, IR_LOAD_OP) == 3;
        if (!ok) fprintf(stderr, "FAIL local vector map %d (%s)\n", mode,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected shape");
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_covered_initializer(void) {
    enum { FULL, REVERSE, LONG, PARTIAL, WRAP, READ_SLOT, READ_RAW, READ_BASE,
           READ_LANE, VARIABLE, SIZE };
    for (int mode = FULL; mode <= SIZE; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *word = w->Int64;
        const Ty *vec = ty_builtin(w->cx, mode == LONG ? "Vec64xInt64" : "Vec4xInt64");
        IrSlotTy input = slot(word, IR_IN_TRIVIAL);
        IrFunc *f = lp_new_func(w, "covered_initializer", &input, 1, vec);
        IrB b = ir_builder(f);
        IrBlock *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
        IrValue *iv = irb_param(&b, head, word, false, IR_NONE);
        IrValue *v = b.block->params.items[0], *tmp = irb_alloc_stack(&b, vec, NULL);
        IrValue *init = lp_bi(&b, "zeroInitializer", vec, NULL, 0);
        irb_store(&b, init, tmp, IR_F_TRIVIAL);
        IrValue *raw = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &tmp, 1, NULL, NULL, 0)->results[0];
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, raw, word);
        if (mode == READ_SLOT) irb_load(&b, tmp, IR_F_TRIVIAL);
        if (mode == READ_RAW) irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, raw, word), IR_F_TRIVIAL);
        if (mode == READ_BASE) irb_load(&b, base, IR_F_TRIVIAL);
        IrValue *zero = irb_int(&b, word, 0), *one = irb_int(&b, word, 1);
        IrValue *n = irb_int(&b, word, mode == LONG ? 64 : mode == PARTIAL ? 3 : 4);
        irb_br(&b, head, &zero, 1);
        irb_at(&b, head);
        IrValue *done = lp_bi(&b, "cmp_eq_Int64", w->Int1, (IrValue *[]){iv, n}, 2);
        irb_cond_br(&b, done, exit, body);
        irb_at(&b, body);
        IrValue *index = iv;
        if (mode == WRAP) index = lp_bi(&b, "and_Int64", word, (IrValue *[]){iv, one}, 2);
        if (mode == REVERSE)
            index = lp_bi(&b, "sub_Int64", word, (IrValue *[]){irb_int(&b, word, 3), iv}, 2);
        if (mode == VARIABLE)
            index = lp_bi(&b, "and_Int64", word, (IrValue *[]){v, irb_int(&b, word, 3)}, 2);
        IrValue *addr = irb_index_addr(&b, base, index);
        if (mode == READ_LANE) v = irb_load(&b, addr, IR_F_TRIVIAL);
        irb_store(&b, v, addr, IR_F_TRIVIAL);
        IrValue *next = lp_bi(&b, "add_Int64", word, (IrValue *[]){iv, one}, 2);
        irb_br(&b, head, &next, 1);
        irb_at(&b, exit);
        IrValue *result = irb_load(&b, tmp, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, tmp);
        irb_return(&b, result);
        Arena a;
        arena_init(&a, 65536);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_INDVAR | IR_LOOP_UNROLL);
        ok = ok && ir_verify_func(w->m, f) &&
             lp_count_bi(f, "zeroInitializer") == (uint32_t)(mode >= PARTIAL) &&
             (mode >= PARTIAL || lp_count_op(f, IR_STORE_OP) == (mode == LONG ? 8u : 4u));
        if (!ok) fprintf(stderr, "FAIL covered initializer %d (%u stores)\n", mode,
                         lp_count_op(f, IR_STORE_OP));
        arena_free(&a);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

/* A call produces the value for every index except the second. Check
 * the ordered effects and each substituted index after unrolling. */
static bool test_counted_fill(void) {
    enum { SHORT, TRAP, DYNAMIC, LONG, LIVE, SIZE, NO_UNROLL,
           GROUP4, GROUP8, THREE_GROUPS, GROUP_LIMIT, GROUP_OVER, GROUP2, GROUP1,
           MASK_WRAP, DIFFERENT_CALLS, GROUP_TRAP, COUNT };
    for (int mode = SHORT; mode < COUNT; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *i64 = w->Int64;
        IrSlotTy ps[] = {slot(w->Pointer, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL)};
        IrFunc *fn = lp_new_func(w, "produce", ps + 1, 1, i64);
        fn->is_declaration = true;
        IrFunc *f = lp_new_func(w, "lp_counted_fill", ps, 2, i64);
        IrB b = ir_builder(f);
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, b.block->params.items[0], i64);
        unsigned trips = mode == GROUP2 ? 22 : mode == GROUP1 ? 21 : mode == GROUP4 ? 20 :
                         mode == THREE_GROUPS ? 24 : mode >= GROUP4 ? 32 : mode == LONG ? 17 : 4;
        IrValue *n = mode == DYNAMIC ? b.block->params.items[1] : irb_int(&b, i64, trips);
        IrValue *z = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1);
        IrBlock *head = irb_block(&b), *body = irb_block(&b), *call = irb_block(&b);
        IrBlock *skip = irb_block(&b), *put = irb_block(&b), *out = irb_block(&b);
        IrValue *iv = irb_param(&b, head, i64, false, IR_NONE);
        IrValue *val = irb_param(&b, put, i64, false, IR_NONE);
        irb_br(&b, head, &z, 1);
        irb_at(&b, head);
        IrValue *end = lp_bi(&b, "cmp_eq_Int64", w->Int1, (IrValue *[]){iv, n}, 2);
        irb_cond_br(&b, end, out, body);
        irb_at(&b, body);
        IrValue *second = lp_bi(&b, "cmp_eq_Int64", w->Int1, (IrValue *[]){iv, one}, 2);
        if (mode == TRAP || mode == GROUP_TRAP) irb_cond_fail(&b, second, "trap");
        irb_cond_br(&b, mode < GROUP4 || mode == DIFFERENT_CALLS ? second : end, skip, call);
        irb_at(&b, skip);
        irb_br(&b, put, &z, 1);
        irb_at(&b, call);
        IrValue *v = irb_apply(&b, irb_func_ref(&b, fn), NULL, &iv, 1, 0);
        unsigned extra = mode == GROUP_LIMIT ? 16 : mode == GROUP_OVER ? 17 : 0;
        for (unsigned k = 0; k < extra; ++k)
            v = lp_bi(&b, "add_Int64", i64, (IrValue *[]){v, one}, 2);
        irb_br(&b, put, &v, 1);
        irb_at(&b, put);
        IrValue *idx = mode == MASK_WRAP ?
            lp_bi(&b, "and_Int64", i64, (IrValue *[]){iv, irb_int(&b, i64, 15)}, 2) : iv;
        irb_store(&b, val, irb_index_addr(&b, base, idx), IR_F_TRIVIAL);
        IrValue *inc = lp_bi(&b, "add_Int64", i64, (IrValue *[]){iv, one}, 2);
        irb_br(&b, head, &inc, 1);
        irb_at(&b, out);
        irb_return(&b, mode == LIVE ? iv : z);
        bool ok = ir_verify_func(w->m, f);
        Arena a;
        arena_init(&a, 65536);
        if (ok) ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_INDVAR | (mode == NO_UNROLL ? 0 : IR_LOOP_UNROLL));
        arena_free(&a);
        unsigned group = mode >= GROUP8 && mode <= GROUP_LIMIT ? 8 :
                         mode == GROUP4 || mode == GROUP_OVER ? 4 : mode == GROUP2 ? 2 : 1;
        ok = ok && ir_verify_func(w->m, f) && lp_count_op(f, IR_STORE_OP) == (mode == SHORT ? 4u : group) &&
             lp_count_op(f, IR_APPLY_OP) == (mode == SHORT ? 3u : group) &&
             lp_count_op(f, IR_COND_FAIL_OP) == (uint32_t)(mode == TRAP || mode == GROUP_TRAP);
        if (ok && mode >= GROUP4 && mode <= GROUP1) {
            IrBlock *loop = f->blocks.items[0]->last->at.succs[0].block;
            IrInst *last = loop->last;
            ok = last->op == IR_COND_BR_OP && last->at.succs[0].block == loop &&
                 last->at.succs[1].block == out && last->operand_count == 2;
            IrInst *step = ok ? last->operands[1]->def : NULL;
            ok = ok && step && step->op == IR_BUILTIN_OP && sv_eq_cstr(step->at.text, "add_Int64") &&
                 step->operands[0] == loop->params.items[0] && step->operands[1]->def &&
                 sv_eq_cstr(step->operands[1]->def->at.text, one_printf(w->cx->arena, "%u", group));
            unsigned stores = 0;
            for (IrInst *i = loop->first; i && ok; i = i->next) {
                if (i->op != IR_STORE_OP) continue;
                IrInst *at = i->operands[1]->def, *producer = i->operands[0]->def;
                for (unsigned k = 0; producer && k < extra; ++k) {
                    ok &= producer->op == IR_BUILTIN_OP && sv_eq_cstr(producer->at.text, "add_Int64");
                    producer = producer->operand_count ? producer->operands[0]->def : NULL;
                }
                ok = ok && at && at->op == IR_INDEX_ADDR_OP && producer && producer->op == IR_APPLY_OP &&
                     at->operands[1] == producer->operands[1];
                ++stores;
            }
            ok = ok && stores == group;
        }
        if (mode == SHORT) {
            unsigned step = 0;
            IrValue *last = NULL;
            for (IrInst *i = f->blocks.items[0]->first; i && ok; i = i->next) {
                if (i->op == IR_APPLY_OP) {
                    ok = !last && step != 1;
                    last = i->results[0];
                }
                if (i->op != IR_STORE_OP) continue;
                IrInst *at = i->operands[1]->def;
                const char *lit = one_printf(w->cx->arena, "%u", step);
                ok = at && at->op == IR_INDEX_ADDR_OP && at->operands[1]->def &&
                     sv_eq_cstr(at->operands[1]->def->at.text, lit) &&
                     i->operands[0] == (step == 1 ? z : last) &&
                     (step == 1 || (last && last->def->operands[1] == at->operands[1]));
                last = NULL;
                step++;
            }
            ok = ok && step == 4 && !last;
        }
        world_free(w);
        if (!ok) {
            fprintf(stderr, "FAIL counted fill %d\n", mode);
            return false;
        }
    }
    return true;
}

static bool test_record_tail(void) {
    enum { COPY, TAKE, PROJECTED, DYNAMIC, EXPOSE, OTHER_USE, EXTRA_TAIL, INTERPOSE, COUNT };
    for (unsigned mode = COPY; mode < COUNT; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *field;
        const Ty *box = tv_ref_record(w, "Pack", w->Root, &field);
        const Dcl *nested = NULL;
        const Ty *object = ty_builtin(w->cx, "NativeObject");
        const Ty *in = mode == PROJECTED ? tv_ref_record(w, "Outer", object, &nested) : object;
        IrSlotTy ps[] = {slot(in, IR_IN_GUARANTEED)};
        IrFunc *f = lp_new_func(w, "lp_record_tail", ps, 1, ty_builtin(w->cx, "RawPointer"));
        IrB b = ir_builder(f);
        IrBlock *out = irb_block(&b);
        IrValue *src = b.block->params.items[0];
        if (nested) src = irb_field(&b, src, nested);
        IrValue *ref = irb_cast(&b, IR_UNCHECKED_REF_CAST_OP, irb_copy(&b, src), w->Root);
        IrValue *tmp = irb_alloc_stack(&b, box, NULL);
        if (mode == EXPOSE) irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &tmp, 1, NULL, NULL, 0);
        IrValue *stored = mode == TAKE ? ref : irb_copy(&b, ref);
        IrValue *dest = mode == TAKE ? tmp : irb_begin_access(&b, tmp, IR_ACCESS_MODIFY, mode == DYNAMIC);
        irb_store(&b, stored, irb_field(&b, dest, field), IR_F_INIT);
        if (dest != tmp) irb_end_access(&b, dest);
        IrValue *val = irb_load(&b, tmp, mode == TAKE ? IR_F_TAKE : IR_F_COPY);
        if (mode != TAKE) irb_destroy_addr(&b, tmp);
        irb_dealloc_stack(&b, tmp);
        if (mode != TAKE) irb_destroy(&b, ref);
        IrValue *record = irb_borrow(&b, val);
        IrValue *owner = irb_field(&b, record, field);
        if (mode == OTHER_USE) irb_destroy(&b, irb_copy(&b, owner));
        IrValue *addr = irb_cast(&b, IR_REF_TAIL_ADDR_OP, owner, w->Int64);
        if (mode == INTERPOSE) irb_load(&b, addr, IR_F_TRIVIAL);
        IrValue *ptr = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &addr, 1, NULL, NULL, 0)->results[0];
        if (mode == EXTRA_TAIL) irb_cast(&b, IR_REF_TAIL_ADDR_OP, owner, w->Int64);
        irb_end_borrow(&b, record);
        irb_destroy(&b, val);
        irb_br(&b, out, NULL, 0);
        irb_at(&b, out);
        irb_return(&b, ptr);
        Arena arena;
        arena_init(&arena, 65536);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_LICM);
        bool fold = mode <= PROJECTED;
        ok = ok && ir_verify_func(w->m, f) && lp_count_op(f, IR_ALLOC_STACK_OP) == !fold &&
             lp_count_op(f, IR_REF_TAIL_ADDR_OP) == 1u + (mode == EXTRA_TAIL);
        if (ok && fold) {
            IrValue *base = addr->def->operands[0];
            ok = !lp_count_op(f, IR_COPY_VALUE_OP) && !lp_count_op(f, IR_DESTROY_VALUE_OP) &&
                 base->own == IR_GUARANTEED && base->def && base->def->op == IR_UNCHECKED_REF_CAST_OP &&
                 base->def->operands[0] == src;
        }
        if (!ok) fprintf(stderr, "FAIL record tail %u (%s)\n", mode,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected shape");
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_record_observation(void) {
    enum { COPY, TAKE, ESCAPE, DYNAMIC, WRITE, COUNT };
    for (int mode = COPY; mode < COUNT; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, ONE_LEVEL_SPEED);
        const Dcl *object, *field;
        const Ty *source = tv_ref_record(w, "Source", ty_builtin(w->cx, "NativeObject"), &object);
        const Ty *box = tv_ref_record(w, "BoxRef", w->Root, &field);
        IrSlotTy ps[] = {slot(source, IR_INDIRECT_INOUT)};
        IrFunc *f = lp_new_func(w, "lp_record_read", ps, 1, w->Int64);
        IrB b = ir_builder(f);
        IrValue *arg = b.block->params.items[0];
        IrBlock *out = irb_block(&b);
        IrValue *tmp = irb_alloc_stack(&b, source, NULL);
        IrValue *read = irb_begin_access(&b, arg, IR_ACCESS_READ, false);
        irb_copy_addr(&b, read, tmp, IR_F_INIT);
        irb_end_access(&b, read);
        IrValue *snap = irb_load_borrow(&b, tmp);
        IrValue *ref = irb_copy(&b, irb_field(&b, snap, object));
        IrValue *cast = irb_cast(&b, IR_UNCHECKED_REF_CAST_OP, ref, w->Root);
        IrValue *slot = irb_alloc_stack(&b, box, NULL);
        IrValue *init = mode == TAKE ? cast : irb_copy(&b, cast);
        IrValue *access = irb_begin_access(&b, slot, IR_ACCESS_MODIFY, false);
        irb_store(&b, init, irb_field(&b, access, field), IR_F_INIT);
        irb_end_access(&b, access);
        IrValue *loaded = irb_load(&b, slot, mode == TAKE ? IR_F_TAKE : IR_F_COPY);
        if (mode != TAKE) irb_destroy_addr(&b, slot);
        irb_dealloc_stack(&b, slot);
        if (mode != TAKE) irb_destroy(&b, cast);
        IrValue *record = irb_borrow(&b, loaded);
        IrValue *owner = irb_borrow(&b, irb_field(&b, record, field));
        IrValue *address = irb_field(&b, owner, w->root_fields[2]);
        IrValue *r = irb_begin_access(&b, address, mode == WRITE ? IR_ACCESS_MODIFY : IR_ACCESS_READ,
                                     mode == DYNAMIC);
        IrValue *value = irb_load(&b, r, IR_F_TRIVIAL);
        if (mode == WRITE) irb_store(&b, value, r, IR_F_TRIVIAL);
        irb_end_access(&b, r);
        irb_end_borrow(&b, owner);
        irb_end_borrow(&b, record);
        irb_destroy(&b, loaded);
        irb_end_borrow(&b, snap);
        if (mode == ESCAPE) irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &tmp, 1, NULL, NULL, 0);
        irb_destroy_addr(&b, tmp);
        irb_dealloc_stack(&b, tmp);
        irb_br(&b, out, NULL, 0);
        irb_at(&b, out);
        irb_return(&b, value);
        bool ok = ir_verify_func(w->m, f);
        Arena a;
        arena_init(&a, 65536);
        if (ok) ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_LICM);
        arena_free(&a);
        bool fold = mode == COPY || mode == TAKE;
        ok = ok && ir_verify_func(w->m, f) && lp_count_op(f, IR_COPY_ADDR_OP) == !fold &&
             lp_count_op(f, IR_UNCHECKED_REF_CAST_OP) == 1 && lp_count_op(f, IR_REF_ELEMENT_ADDR_OP) == 1;
        if (fold) ok = ok && !lp_count_op(f, IR_ALLOC_STACK_OP) && !lp_count_op(f, IR_COPY_VALUE_OP) &&
                             snap->def->operands[0] == arg;
        if (!ok) fprintf(stderr, "FAIL record observation %d %s\n", mode,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "");
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

static bool test_packed_product(void) {
    enum { SQUARE, PAIR, WIDE, WIDEST, GUARDED, REINIT, EXPOSE, STRIDE, OFFSET, SIGNED,
           ESCAPE, DYNAMIC, TRAP, LIVE, SUB, SIZE, COUNT };
    for (int mode = SQUARE; mode < COUNT; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const char *type = mode == WIDE ? "Vec32xInt32" : mode == WIDEST ? "Vec64xInt32" : "Vec4xInt32";
        const char *dot = one_printf(w->cx->arena, "rapid_fp_dot_%s", type);
        const Ty *vec = ty_builtin(w->cx, type), *ptr = ty_builtin(w->cx, "RawPointer");
        bool guard = mode == GUARDED || mode == REINIT || mode == EXPOSE;
        const Dcl *field = NULL;
        const Ty *item = guard ? tv_swift_value_struct(w, "SIMD4", vec, &field) : vec;
        IrSlotTy ps[] = {slot(ptr, IR_IN_TRIVIAL), slot(ptr, IR_IN_TRIVIAL),
                         slot(w->Int64, IR_IN_TRIVIAL), slot(item, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "lp_packed_product", ps, 4, item);
        IrB b = ir_builder(f);
        IrValue **args = b.block->params.items;
        IrValue *s = irb_alloc_stack(&b, item, NULL);
        irb_store(&b, args[3], s, IR_F_TRIVIAL);
        if (mode == ESCAPE) irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &s, 1, NULL, NULL, 0);
        IrValue *start = irb_int(&b, w->Int64, mode == OFFSET);
        IrBlock *head = irb_block(&b), *read = irb_block(&b), *body = irb_block(&b), *out = irb_block(&b);
        if (guard) {
            IrBlock *pre = irb_block(&b);
            IrValue *some = lp_bi(&b, "cmp_ult_Int64", w->Int1, (IrValue *[]){start, args[2]}, 2);
            irb_cond_br(&b, some, pre, out);
            irb_at(&b, pre);
            if (mode == REINIT) irb_store(&b, args[3], s, IR_F_TRIVIAL);
            if (mode == EXPOSE) irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &s, 1, NULL, NULL, 0);
        }
        IrBlock *entry = b.block;
        IrValue *base = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[0], item);
        IrValue *rhs = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, args[1], item);
        IrValue *iv = irb_param(&b, head, w->Int64, false, IR_NONE);
        IrValue *x = irb_param(&b, body, item, false, IR_NONE);
        irb_br(&b, head, &start, 1);
        irb_at(&b, head);
        IrValue *lt = lp_bi(&b, mode == SIGNED ? "cmp_slt_Int64" : "cmp_ult_Int64", w->Int1,
                            (IrValue *[]){iv, args[2]}, 2);
        irb_cond_br(&b, lt, read, out);
        irb_at(&b, read);
        IrValue *a = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *[]){base, iv}, 2, NULL, NULL, 0)->results[0];
        IrValue *load = irb_load(&b, a, IR_F_TRIVIAL);
        irb_br(&b, body, &load, 1);
        irb_at(&b, body);
        if (field) x = irb_field(&b, x, field);
        IrValue *y = x;
        bool pair = mode == PAIR || mode == WIDEST;
        if (pair) {
            IrValue *r = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *[]){rhs, iv}, 2, NULL, NULL, 0)->results[0];
            y = irb_load(&b, r, IR_F_TRIVIAL);
        }
        if (mode == TRAP) irb_inst(&b, IR_COND_FAIL_OP, &lt, 1, NULL, NULL, 0);
        IrValue *prod = lp_bi(&b, one_printf(w->cx->arena, "mul_%s", type), vec, (IrValue *[]){x, y}, 2);
        IrValue *access = irb_begin_access(&b, s, IR_ACCESS_MODIFY, mode == DYNAMIC);
        IrValue *old = irb_load(&b, access, IR_F_TRIVIAL);
        if (field) old = irb_field(&b, old, field);
        IrValue *sum = lp_bi(&b, one_printf(w->cx->arena, "%s_%s", mode == SUB ? "sub" : "add", type), vec,
                             (IrValue *[]){prod, old}, 2);
        if (field) sum = irb_struct(&b, item, &sum, 1);
        irb_store(&b, sum, access, IR_F_TRIVIAL);
        irb_end_access(&b, access);
        IrValue *step = irb_int(&b, w->Int64, mode == STRIDE ? 2 : 1);
        IrValue *next = lp_bi(&b, "add_Int64", w->Int64, (IrValue *[]){iv, step}, 2);
        irb_br(&b, head, &next, 1);
        irb_at(&b, out);
        if (mode == LIVE) (void)lp_bi(&b, "add_Int64", w->Int64, (IrValue *[]){iv, args[2]}, 2);
        IrValue *value = irb_load(&b, s, IR_F_TRIVIAL);
        irb_dealloc_stack(&b, s);
        irb_return(&b, value);
        bool ok = ir_verify_func(w->m, f);
        Arena arena;
        arena_init(&arena, 32768);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_IDIOM);
        arena_free(&arena);
        bool fold = mode <= GUARDED;
        ok = ok && ir_verify_func(w->m, f) &&
             lp_count_bi(f, dot) == (uint32_t)fold &&
             lp_count_op(f, IR_COND_BR_OP) == (uint32_t)(guard + !fold);
        for (uint32_t k = 0; k < f->blocks.count; k++) {
            for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
                if (i->op != IR_BUILTIN_OP || !sv_eq_cstr(i->at.text, dot)) continue;
                IrValue *seed = i->operands[3];
                if (field) {
                    IrInst *ex = seed->def;
                    ok = ok && ex && ex->op == IR_STRUCT_EXTRACT_OP && ex->at.decl == field &&
                         ex->block == entry && i->block == entry;
                    if (ok) seed = ex->operands[0];
                }
                ok = ok && i->operands[0] == args[0] && i->operands[1] == args[pair] &&
                     i->operands[2] == args[2] && seed == args[3];
            }
        }
        world_free(w);
        if (!ok) {
            fprintf(stderr, "FAIL packed product %d\n", mode);
            return false;
        }
    }
    return true;
}

/* Only complete, effect-free traversals can be replaced by a lane sum. */
static bool test_counted_lane_sum(void) {
    enum { SUM, REPEAT, PARTIAL, MAY_TRAP, LIVE_IV, DYNAMIC, SUBTRACT, SIZE, COUNT };
    for (int kind = SUM; kind < COUNT; ++kind) {
        World *w = world_new();
        tv_set_opt_level(w, kind == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *vec = ty_builtin(w->cx, "Vec4xInt32"), *i32 = ty_builtin(w->cx, "Int32");
        const Ty *i64 = w->Int64;
        IrSlotTy ps[] = {slot(vec, IR_IN_TRIVIAL), slot(i32, IR_IN_TRIVIAL), slot(i64, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "lp_lane_sum", ps, 3, i32);
        IrB b = ir_builder(f);
        IrValue *v = b.block->params.items[0], *init = b.block->params.items[1];
        IrValue *end = kind == DYNAMIC ? b.block->params.items[2] : irb_int(&b, i64, kind == PARTIAL ? 3 : 4);
        IrValue *limit = irb_int(&b, i64, kind == MAY_TRAP ? 3 : 4);
        IrValue *z = irb_int(&b, i64, 0), *step = irb_int(&b, i64, 1);
        IrBlock *head = irb_block(&b), *body = irb_block(&b), *exit_bb = irb_block(&b);
        IrValue *iv = irb_param(&b, head, i64, false, IR_NONE);
        IrValue *acc = irb_param(&b, head, i32, false, IR_NONE);
        irb_br(&b, head, (IrValue *[]){z, init}, 2);
        irb_at(&b, head);
        IrValue *done = lp_bi(&b, "cmp_eq_Int64", w->Int1, (IrValue *[]){iv, end}, 2);
        irb_cond_br(&b, done, exit_bb, body);
        irb_at(&b, body);
        IrValue *oob = lp_bi(&b, "cmp_uge_Int64", w->Int1, (IrValue *[]){iv, limit}, 2);
        irb_inst(&b, IR_COND_FAIL_OP, &oob, 1, NULL, NULL, 0);
        IrValue *idx = lp_bi(&b, "truncOrBitCast_Int64_Int32", i32, kind == REPEAT ? &z : &iv, 1);
        const char *read = "extractelement_Vec4xInt32_Int32";
        IrValue *lane = lp_bi(&b, read, i32, (IrValue *[]){v, idx}, 2);
        IrValue *sum = lp_bi(&b, kind == SUBTRACT ? "sub_Int32" : "add_Int32", i32,
                             (IrValue *[]){acc, lane}, 2);
        IrValue *inc = lp_bi(&b, "add_Int64", i64, (IrValue *[]){iv, step}, 2);
        irb_br(&b, head, (IrValue *[]){inc, sum}, 2);
        irb_at(&b, exit_bb);
        irb_return(&b, kind == LIVE_IV ? lp_bi(&b, "truncOrBitCast_Int64_Int32", i32, &iv, 1) : acc);
        bool ok = ir_verify_func(w->m, f);
        Arena a;
        arena_init(&a, 65536);
        if (ok) (void)ir_opt_loop_pass_with(w->m, f, &a, IR_LOOP_INDVAR);
        arena_free(&a);
        ok = ok && ir_verify_func(w->m, f) && lp_count_bi(f, read) == (kind == SUM ? 4u : 1u) &&
             lp_count_op(f, IR_COND_FAIL_OP) == (uint32_t)(kind == MAY_TRAP || kind == DYNAMIC);
        if (kind == SUM) ok = ok && lp_count_bi(f, "add_Int32") == 4u;
        world_free(w);
        if (!ok) {
            fprintf(stderr, "FAIL counted lane sum %d\n", kind);
            return false;
        }
    }
    return true;
}

static bool test_invariant_read_scope(void) {
    enum { LOCAL, WRITTEN, EXPOSED, DYNAMIC, SUBFIELD, SIZE, COUNT };
    for (int test = LOCAL; test < COUNT; ++test) {
        World *w = world_new();
        tv_set_opt_level(w, test == SIZE ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Dcl *x, *y;
        const Ty *i64 = w->Int64;
        const Ty *pair = tv_trivial_pair_struct(w, "Point", i64, &x, &y);
        IrSlotTy ps[] = {slot(pair, IR_IN_TRIVIAL), slot(i64, IR_INDIRECT_INOUT),
                         slot(w->Int1, IR_IN_TRIVIAL)};
        IrFunc *f = lp_new_func(w, "invariant_fields", ps, 3, NULL);
        IrB b = ir_builder(f);
        IrBlock *entry = b.block, *body = irb_block(&b), *done = irb_block(&b);
        IrValue **args = entry->params.items;
        IrValue *r = irb_alloc_stack(&b, pair, NULL);
        irb_store(&b, args[0], r, IR_F_TRIVIAL);
        IrValue *member = test == SUBFIELD || test == EXPOSED ? irb_field(&b, r, x) : NULL;
        if (test == EXPOSED)
            irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &member, 1, NULL, NULL, 0);
        irb_br(&b, body, NULL, 0);
        irb_at(&b, body);
        IrValue *a = irb_begin_access(&b, r, IR_ACCESS_READ, test == DYNAMIC);
        IrValue *u = irb_load(&b, irb_field(&b, a, x), IR_F_TRIVIAL);
        IrValue *v = irb_load(&b, irb_field(&b, a, y), IR_F_TRIVIAL);
        irb_end_access(&b, a);
        IrInst *end = b.block->last;
        IrValue *sum = lp_bi(&b, "add_Int64", i64, (IrValue *[]){u, v}, 2);
        irb_store(&b, sum, args[1], IR_F_TRIVIAL);
        if (test == WRITTEN) irb_store(&b, args[0], r, IR_F_TRIVIAL);
        if (test == SUBFIELD) irb_store(&b, sum, member, IR_F_TRIVIAL);
        irb_cond_br(&b, args[2], body, done);
        irb_at(&b, done);
        irb_dealloc_stack(&b, r);
        irb_return(&b, NULL);
        Arena arena;
        arena_init(&arena, 32768);
        ir_preds(f);
        bool ok = ir_verify_func(w->m, f);
        if (ok) ir_opt_loop_pass_with(w->m, f, &arena, IR_LOOP_LICM);
        IrBlock *expected = test == LOCAL ? entry : body;
        ok = ok && ir_verify_func(w->m, f) && a->def->block == expected &&
             u->def->block == expected && v->def->block == expected && end->block == expected;
        arena_free(&arena);
        world_free(w);
        if (!ok) {
            fprintf(stderr, "FAIL invariant read scope %d\n", test);
            return false;
        }
    }
    return true;
}

/* Both the empty path and the early exit observe the current value.
 * A loop with only one block left in its budget cannot split both exits. */
static bool test_exclusive_scalar(void) {
    enum { PLAIN, WRAPPED, PROJECTED, ALIASABLE, ESCAPED, DYNAMIC, LIMITED, SMALL };
    for (unsigned mode = PLAIN; mode <= SMALL; ++mode) {
        World *w = world_new();
        tv_set_opt_level(w, mode == SMALL ? ONE_LEVEL_SIZE : ONE_LEVEL_SPEED);
        const Ty *word = ty_builtin(w->cx, "Int64");
        const Dcl *field = NULL;
        const Ty *ty = mode == WRAPPED || mode == PROJECTED ?
            tv_swift_value_struct(w, "Int", word, &field) : word;
        IrSlotTy ps[] = {slot(ty, mode == ALIASABLE ? IR_INDIRECT_ALIASABLE : IR_INDIRECT_INOUT),
                         slot(w->Int1, IR_IN_TRIVIAL)};
        IrFunc *before = lp_new_func(w, "exclusive_before", ps, 2, word);
        IrFunc *after = lp_new_func(w, "exclusive_after", ps, 2, word);
        IrBlock *head = NULL, *body = NULL;
        IrInst *store = NULL, *load = NULL;
        for (unsigned copy = 0; copy < 2; ++copy) {
            IrB b = ir_builder(copy ? after : before);
            IrValue *arg = b.block->params.items[0], *early = b.block->params.items[1];
            head = irb_block(&b);
            body = irb_block(&b);
            IrBlock *exit = irb_block(&b);
            IrValue *ptr = mode == PROJECTED ? irb_field(&b, arg, field) : arg;
            if (mode == LIMITED) {
                ptr = irb_alloc_stack(&b, word, NULL);
                irb_store(&b, irb_load(&b, arg, IR_F_TRIVIAL), ptr, IR_F_TRIVIAL);
            }
            if (mode == ESCAPED) irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &arg, 1, NULL, NULL, 0);
            IrValue *base = irb_load(&b, ptr, IR_F_TRIVIAL);
            if (mode == WRAPPED) base = irb_field(&b, base, field);
            IrValue *four = irb_int(&b, word, 4);
            IrValue *limit = lp_bi(&b, "add_Int64", word, (IrValue *[]){base, four}, 2);
            irb_br(&b, head, NULL, 0);
            irb_at(&b, head);
            IrValue *read = irb_begin_access(&b, ptr, IR_ACCESS_READ, mode == DYNAMIC);
            IrValue *val = irb_load(&b, read, IR_F_TRIVIAL);
            load = val->def;
            irb_end_access(&b, read);
            if (mode == WRAPPED) val = irb_field(&b, val, field);
            IrValue *more = lp_bi(&b, "cmp_slt_Int64", w->Int1, (IrValue *[]){val, limit}, 2);
            irb_cond_br(&b, more, body, exit);
            irb_at(&b, body);
            IrValue *one = irb_int(&b, word, 1);
            IrValue *next = lp_bi(&b, "add_Int64", word, (IrValue *[]){val, one}, 2);
            IrValue *write = irb_begin_access(&b, ptr, IR_ACCESS_MODIFY, false);
            if (mode == WRAPPED) next = irb_struct(&b, ty, &next, 1);
            irb_store(&b, next, write, IR_F_TRIVIAL);
            store = body->last;
            irb_end_access(&b, write);
            irb_cond_br(&b, early, exit, head);
            irb_at(&b, exit);
            IrValue *out = irb_load(&b, ptr, IR_F_TRIVIAL);
            if (mode == LIMITED) irb_dealloc_stack(&b, ptr);
            if (mode == WRAPPED) out = irb_field(&b, out, field);
            irb_return(&b, out);
            ir_preds(b.f);
        }
        if (mode == LIMITED) after->block_count = 1023;
        Arena arena;
        arena_init(&arena, 32768);
        bool ok = ir_verify_func(w->m, before) && ir_verify_func(w->m, after);
        if (ok) ir_opt_loop_pass_with(w->m, after, &arena, IR_LOOP_LICM);
        ok = ok && ir_verify_func(w->m, after);
        if (mode <= PROJECTED) {
            ok = ok && head->params.count == 1 && !load->block && store->block == body &&
                 lp_count_op(after, IR_STORE_OP) == 1 &&
                 lp_verify_and_check(w, before, after, "exclusive_scalar", 16, 64);
        } else ok &= !head->params.count && store->block == body && load->block == head;
        if (!ok) fprintf(stderr, "FAIL exclusive scalar %u (%s)\n", mode,
                         w->cx->refusals.count ? w->cx->refusals.items[0].text : "unexpected change");
        arena_free(&arena);
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

bool tv_run_loop_opt_suite(TvArrayOptStats *stats) {
    bool (*hand_tests[])(void) = {
        test_rotate_and_licm,
        test_descending_reads,
        test_self_tail,
        test_once_address,
        test_invariant_read_scope,
        test_promoted_seed,
        test_scalar_promote,
        test_exclusive_scalar,
        test_indvar_overflow_elim,
        test_loop_deletion,
        test_post_tested_unroll,
        test_fp_exact_unroll,
        test_offset_guard_edges,
        test_mixed_index_guards,
        test_simple_unswitch,
        test_srem_pow2_strength_reduce,
        test_srem_const_pow2_exact,
        test_licm_pure_call_hoist,
        test_checked_prefix,
        test_dynamic_step,
        test_scaled_pair,
        test_branched_checks,
        test_lane_cast,
        test_lane_map,
        test_complemented_map,
        test_private_lane_reduction,
        test_local_vector_map,
        test_adjacent_local_map,
        test_covered_initializer,
        test_counted_fill,
        test_record_tail,
        test_record_observation,
        test_packed_product,
        test_counted_lane_sum,
        test_local_lane_read,
        test_local_lane_update,
        test_enum_join_args,
        test_inv_branch_switch_enum_and_fold_slot,
        test_dup_cmp_uge_elim,
        test_inv_branch_hoist_with_call,
        test_dom_cmp_uge_cond_entry_loop,
        test_fwd_hdr_count_across_payload_store,
        test_memchr_byte_scan_idiom,
        test_fwd_select_min_field_load,
        test_if_conv_cond_inc_true_arm,
        test_if_conv_cond_inc_false_arm,
        test_indvar_sle_lt_smax_elim,
        test_indvar_down_and_unsigned_and_step,
        test_lsr_2d_symbolic_stride,
        test_lsr_affine_lftr,
        test_300_block_loop_optimized,
        test_licm_literal_address,
        test_licm_pure_literal_ctor_hoist,
        test_fold_inv_header_params,
        test_simplify_stride_loop,
        test_indvar_rotated_param_init_and_count_join,
    };
    bool (*neg_tests[])(void) = {
        test_neg_trapping_sdiv,
        test_neg_no_delete_unknown_trip,
        test_neg_escaping_slot,
        test_neg_licm_impure_call_no_hoist,
        test_neg_dup_cmp_uge_clobber,
        test_neg_fwd_hdr_count_across_call,
        test_neg_memchr_impure_scan,
        test_neg_fwd_select_min_non_hdr_lim,
        test_neg_if_conv_two_diff_args,
        test_neg_indvar_sle_int_max,
        test_neg_lsr_conditional_step,
        test_neg_promote_out_of_topo_block,
        test_neg_inv_branch_preserves_field_store,
        test_neg_licm_readonly_call_aliases_local_store,
        test_neg_bounds_stride_unrelated_shl,
    };
    uint32_t nh = (uint32_t)(sizeof hand_tests / sizeof hand_tests[0]);
    uint32_t nn = (uint32_t)(sizeof neg_tests / sizeof neg_tests[0]);
    uint32_t hp = 0, np = 0;
    for (uint32_t i = 0; i < nh; i++) {
        if (hand_tests[i]()) hp++;
        else fprintf(stderr, "FAIL loop_opt hand test %u\n", i);
    }
    for (uint32_t i = 0; i < nn; i++) {
        if (neg_tests[i]()) np++;
        else fprintf(stderr, "FAIL loop_opt neg test %u\n", i);
    }
    if (stats) {
        stats->hand_passed = hp;
        stats->hand_total = nh;
        stats->planted_rejected = np;
        stats->planted_total = nn;
    }
    return hp == nh && np == nn;
}
