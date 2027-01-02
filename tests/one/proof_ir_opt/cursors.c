#include "tv.h"
#include "ir_join.h"
#include "ir_opt_cfg.h"
#include "ir_opt_scalar.h"
#include <stdio.h>

enum Variant { SUM, MINIMUM, MAXIMUM, EFFECT, LOADED, MUTATED, CARRIED, STRIDE, WEAK, INVERT, OTHER_LIMIT, PROGRESS };

static IrValue *binary(IrB *b, const char *name, const Ty *ty, IrValue *x, IrValue *y) {
    return irb_builtin(b, name, NULL, ty, (IrValue *[]){x, y}, 2);
}

/* Vary the signed bounds independently, including invalid and empty
 * walks. The seed is a full word, so wrapping results occur as well. */
static IrFunc *walk(World *w, const char *name, enum Variant variant) {
    const Dcl *field, *flag;
    const Ty *word = tv_swift_value_struct(w, "Int64", w->Int64, &field);
    const Ty *boolean = tv_swift_value_struct(w, "Bool", w->Int1, &flag);
    IrSlotTy input = slot(w->Int64, IR_IN_TRIVIAL);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {input, input, input},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    IrValue *mask = irb_int(&b, w->Int64, 15);
    IrValue *base = binary(&b, "and_Int64", w->Int64, param(&b, 0), mask);
    IrValue *end = binary(&b, "and_Int64", w->Int64, param(&b, 1), mask);
    IrValue *start = binary(&b, "sub_Int64", w->Int64, base, irb_int(&b, w->Int64, 4));
    IrValue *lo = irb_int(&b, w->Int64, -2);
    IrValue *seed = param(&b, 2);
    IrValue *init = irb_struct(&b, word, &start, 1);
    IrValue *prior = irb_struct(&b, word, &seed, 1);
    IrValue *one = irb_int(&b, w->Int1, 1);
    IrValue *reversed = binary(&b, "cmp_sgt_Int64", w->Int1, start, end);
    IrValue *limit = NULL;
    if (variant == LOADED || variant == MUTATED) {
        limit = irb_alloc_stack(&b, word, NULL);
        irb_store(&b, irb_struct(&b, word, &end, 1), limit, IR_F_TRIVIAL);
    }
    IrBlock *head = irb_block(&b), *low = irb_block(&b), *high = irb_block(&b);
    IrBlock *body = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, word, false, IR_NONE);
    IrValue *acc = irb_param(&b, head, word, false, IR_NONE);
    irb_br(&b, head, (IrValue *[]){init, prior}, 2);
    irb_at(&b, head);
    IrValue *bound = limit ? irb_load(&b, limit, IR_F_TRIVIAL) : NULL;
    IrValue *x = irb_field(&b, iv, field);
    if (bound) end = irb_field(&b, bound, field);
    if (variant == CARRIED) end = irb_field(&b, acc, field);
    IrValue *done = binary(&b, "cmp_eq_Int64", w->Int1, x, end);
    IrSucc leave[] = {{exit, 1, 1}, {low, 2, 0}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){done, acc}, 2,
             &(IrAttrs){.succs = leave, .succ_count = 2}, NULL, 0);
    irb_at(&b, low);
    irb_cond_fail(&b, reversed, "invalid");
    IrValue *valid = binary(&b, "cmp_sge_Int64", w->Int1, x, lo);
    IrValue *pass = irb_struct(&b, boolean, &valid, 1);
    IrSucc check[] = {{high, 1, 0}, {body, 1, 1}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){valid, pass}, 2,
             &(IrAttrs){.succs = check, .succ_count = 2}, NULL, 0);
    irb_at(&b, high);
    IrValue *below = binary(&b, variant == WEAK ? "cmp_sle_Int64" : "cmp_slt_Int64",
                        w->Int1, x, variant == OTHER_LIMIT ? mask : end);
    IrValue *upper = irb_struct(&b, boolean, &below, 1);
    irb_br(&b, body, &upper, 1);
    irb_at(&b, body);
    IrValue *ok = irb_param(&b, body, boolean, false, IR_NONE);
    IrValue *yes = irb_field(&b, ok, flag);
    IrValue *no = binary(&b, variant == INVERT ? "and_Int1" : "xor_Int1", w->Int1, yes, one);
    irb_cond_fail(&b, no, "bounds");
    IrValue *unit = irb_int(&b, w->Int64, variant == STRIDE ? 2 : 1);
    const Ty *pair = ty_tuple(w->cx, (TyElem[]){{.type = w->Int64}, {.type = w->Int1}}, 2);
    IrValue *ov = irb_builtin(&b, "sadd_with_overflow_Int64", NULL, pair,
                              (IrValue *[]){x, unit, one}, 3);
    irb_cond_fail(&b, irb_elem(&b, ov, 1), "overflow");
    IrValue *inc = binary(&b, "add_Int64", w->Int64, x, unit);
    IrValue *next = irb_struct(&b, word, &inc, 1);
    IrValue *old = irb_field(&b, acc, field);
    if (variant == MUTATED) irb_store(&b, acc, limit, IR_F_TRIVIAL);
    if (variant == SUM || variant == EFFECT || variant == LOADED) {
        if (variant == EFFECT)
            irb_cond_fail(&b, binary(&b, "cmp_eq_Int64", w->Int1, x, unit), "stop");
        IrValue *sum = binary(&b, "add_Int64", w->Int64, old, x);
        IrValue *value = irb_struct(&b, word, &sum, 1);
        irb_br(&b, head, (IrValue *[]){next, value}, 2);
    } else {
        IrValue *pick = binary(&b, "cmp_slt_Int64", w->Int1, variant == MAXIMUM ? old : x,
                           variant == MAXIMUM ? x : old);
        IrSucc back[] = {{head, 1, 2}, {head, 3, 2}};
        IrValue *args[] = {pick, next, iv, variant == PROGRESS ? iv : next, acc};
        irb_inst(&b, IR_COND_BR_OP, args, 5, &(IrAttrs){.succs = back, .succ_count = 2}, NULL, 0);
    }
    irb_at(&b, exit);
    IrValue *result = irb_param(&b, exit, word, false, IR_NONE);
    if (limit) irb_dealloc_stack(&b, limit);
    irb_return(&b, irb_field(&b, result, field));
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static bool check(World *w, enum Variant variant) {
    IrFunc *original = walk(w, "before", variant), *optimized = walk(w, "after", variant);
    Arena *a = w->cx->scratch;
    if (!ir_verify_func(w->m, original) || !ir_verify_func(w->m, optimized)) return false;
    bool changed = ir_join_cursor_guards(optimized, a);
    if (changed != (variant <= LOADED) || !ir_verify_func(w->m, optimized)) return false;
    if (!changed) return true;
    /* Check the loaded bound immediately after hoisting. Later stack
     * promotion can erase the local write recorded by the interpreter. */
    if (variant != LOADED) {
        ir_opt_cfg_pass(w->m, optimized, a);
        ir_opt_scalar_pass(w->m, optimized, a);
        bool folded = ir_join_fold_intervals(optimized);
        if (folded != (variant <= MAXIMUM) || !ir_verify_func(w->m, optimized)) return false;
    }
    TvResult r = tv_check_exec(w, original, optimized, 256, 137);
    if (!r.ok) fprintf(stderr, "%s\n", r.why);
    return r.ok && !r.hit_timeout && r.paths_checked == 256;
}

enum SeedCase { FIRST, REVERSE_ADD, BY_TWO, CHANGED_LIMIT, TRAP, RESTART, WRONG_CARRY };

static IrFunc *seeded(World *w, const char *name, enum SeedCase mode) {
    const Dcl *field, *flag;
    const Ty *word = tv_swift_value_struct(w, "Int64", w->Int64, &field);
    const Ty *boolean = tv_swift_value_struct(w, "Bool", w->Int1, &flag);
    IrSlotTy input = slot(w->Int64, IR_IN_TRIVIAL);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {input, input, input},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    IrValue *mask = irb_int(&b, w->Int64, 15);
    IrValue *base = binary(&b, "and_Int64", w->Int64, param(&b, 0), mask);
    IrValue *start = binary(&b, "sub_Int64", w->Int64, base, irb_int(&b, w->Int64, 4));
    IrValue *end = binary(&b, "and_Int64", w->Int64, param(&b, 1), mask);
    IrValue *seed = param(&b, 2);
    IrValue *bit = binary(&b, "cmp_slt_Int64", w->Int1, seed, base);
    IrValue *next = irb_int(&b, w->Int1, mode == RESTART);
    IrValue *again = irb_struct(&b, boolean, &next, 1);
    IrBlock *head = irb_block(&b), *test = irb_block(&b), *step = irb_block(&b);
    IrBlock *add = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, word, false, IR_NONE);
    IrValue *acc = irb_param(&b, head, word, false, IR_NONE);
    IrValue *first = irb_param(&b, head, boolean, false, IR_NONE);
    IrValue *item = irb_param(&b, add, word, false, IR_NONE);
    IrValue *args[] = {irb_struct(&b, word, &start, 1), irb_struct(&b, word, &seed, 1),
                       irb_struct(&b, boolean, &bit, 1)};
    irb_br(&b, head, args, 3);
    irb_at(&b, head);
    IrSucc edges[] = {{add, 1, 1}, {test, 2, 0}};
    irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){irb_field(&b, first, flag), iv}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, test);
    IrValue *x = irb_field(&b, iv, field);
    if (mode == CHANGED_LIMIT) end = irb_field(&b, acc, field);
    irb_cond_br(&b, binary(&b, "cmp_slt_Int64", w->Int1, x, end), step, exit);
    irb_at(&b, step);
    IrValue *stride = irb_int(&b, w->Int64, mode == BY_TWO ? 2 : 1);
    IrValue *inc = binary(&b, "add_Int64", w->Int64, x, stride);
    IrValue *wrapped = irb_struct(&b, word, &inc, 1);
    irb_br(&b, add, &wrapped, 1);
    irb_at(&b, add);
    IrValue *old = irb_field(&b, acc, field), *value = irb_field(&b, item, field);
    if (mode == TRAP) irb_cond_fail(&b, bit, "stop");
    IrValue *total = binary(&b, "add_Int64", w->Int64, mode == REVERSE_ADD ? value : old,
                            mode == REVERSE_ADD ? old : value);
    IrValue *result = irb_struct(&b, word, &total, 1);
    irb_br(&b, head, (IrValue *[]){mode == WRONG_CARRY ? iv : item, result, again}, 3);
    irb_at(&b, exit);
    irb_return(&b, irb_field(&b, acc, field));
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

enum PairCase { EQUAL, UNEQUAL, DIFFERENT_END, DIFFERENT_STEP, DIFFERENT_TEST, DIFFERENT_NEXT, OBSERVED };

static IrFunc *paired(World *w, const char *name, enum PairCase mode) {
    const Dcl *field, *flag;
    const Ty *word = tv_swift_value_struct(w, "Int64", w->Int64, &field);
    const Ty *boolean = tv_swift_value_struct(w, "Bool", w->Int1, &flag);
    IrSlotTy input = slot(w->Int64, IR_IN_TRIVIAL);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {input, input, input},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    IrValue *mask = irb_int(&b, w->Int64, 15);
    IrValue *x = binary(&b, "and_Int64", w->Int64, param(&b, 0), mask);
    IrValue *y = mode == EQUAL ? x : binary(&b, "and_Int64", w->Int64, param(&b, 1), mask);
    IrValue *end = binary(&b, "and_Int64", w->Int64, param(&b, 2), mask);
    IrValue *bit = binary(&b, "cmp_slt_Int64", w->Int1, param(&b, 1), x);
    IrValue *off = irb_int(&b, w->Int1, 0);
    IrValue *again = irb_struct(&b, boolean, &off, 1);
    IrBlock *head = irb_block(&b), *exit = irb_block(&b);
    IrValue *first = irb_param(&b, head, boolean, false, IR_NONE);
    IrValue *iv[] = {irb_param(&b, head, word, false, IR_NONE), irb_param(&b, head, word, false, IR_NONE)};
    IrValue *args[] = {irb_struct(&b, boolean, &bit, 1), irb_struct(&b, word, &x, 1),
                       irb_struct(&b, word, &y, 1)};
    irb_br(&b, head, args, 3);
    irb_at(&b, head);
    IrValue *initial = irb_field(&b, first, flag), *item[2];
    for (unsigned k = 0; k < 2; ++k) {
        IrBlock *test = irb_block(&b), *step = irb_block(&b), *join = irb_block(&b);
        item[k] = irb_param(&b, join, word, false, IR_NONE);
        IrSucc edges[] = {{join, 1, 1}, {test, 2, 0}};
        irb_inst(&b, IR_COND_BR_OP, (IrValue *[]){initial, iv[k]}, 2,
                 &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
        irb_at(&b, test);
        IrValue *value = irb_field(&b, iv[k], field);
        IrValue *limit = k && mode == DIFFERENT_END ? mask : end;
        irb_cond_br(&b, binary(&b, "cmp_slt_Int64", w->Int1, value, limit), step, exit);
        irb_at(&b, step);
        IrValue *unit = irb_int(&b, w->Int64, k && mode == DIFFERENT_STEP ? 2 : 1);
        IrValue *inc = binary(&b, "add_Int64", w->Int64, value, unit);
        IrValue *next = irb_struct(&b, word, &inc, 1);
        if (k && mode == OBSERVED) irb_cond_fail(&b, bit, "stop");
        irb_br(&b, join, &next, 1);
        irb_at(&b, join);
    }
    IrValue *a = irb_field(&b, item[0], field), *z = irb_field(&b, item[1], field);
    const char *op = mode == UNEQUAL ? "cmp_ne_Int64" : mode == DIFFERENT_TEST ? "cmp_slt_Int64" : "cmp_eq_Int64";
    IrValue *cond = binary(&b, op, w->Int1, a, z);
    IrSucc loop = {head, 1, 3}, leave = {exit, mode == UNEQUAL ? 1u : 4u, 0};
    IrSucc edges[] = {mode == UNEQUAL ? leave : loop, mode == UNEQUAL ? loop : leave};
    IrValue *back[] = {cond, again, item[0], mode == DIFFERENT_NEXT ? iv[1] : item[1]};
    irb_inst(&b, IR_COND_BR_OP, back, 4, &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, exit);
    IrValue *left = irb_field(&b, iv[0], field), *right = irb_field(&b, iv[1], field);
    irb_return(&b, binary(&b, "add_Int64", w->Int64, left, right));
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static bool check_seeded(World *w, int mode, bool pair) {
    IrFunc *original = pair ? paired(w, "before", mode) : seeded(w, "before", mode);
    IrFunc *optimized = pair ? paired(w, "after", mode) : seeded(w, "after", mode);
    bool expect = pair ? mode <= UNEQUAL : mode <= REVERSE_ADD;
    if (!ir_verify_func(w->m, original) || !ir_verify_func(w->m, optimized)) return false;
    bool changed = mode == 0 ? ir_join_fold_sum(optimized, w->cx->scratch)
                             : ir_join_fold_intervals(optimized);
    if (changed != expect || !ir_verify_func(w->m, optimized)) return false;
    if (!changed) return true;
    TvResult r = tv_check_exec(w, original, optimized, 512, 713);
    if (!r.ok) fprintf(stderr, "%s\n", r.why);
    return r.ok && !r.hit_timeout && r.paths_checked == 512;
}

static bool seeded_cases(bool pair) {
    int last = pair ? OBSERVED : WRONG_CARRY;
    for (int k = 0; k <= last; ++k) {
        World *w = world_new();
        bool ok = check_seeded(w, k, pair);
        if (!ok) {
            fprintf(stderr, "FAIL %s cursor variant %d\n", pair ? "paired" : "seeded", k);
            print_refusals(w, 0);
        }
        world_free(w);
        if (!ok) return false;
    }
    return true;
}

bool tv_check_cursors(void) {
    if (!seeded_cases(false) || !seeded_cases(true)) return false;
    for (int k = SUM; k <= PROGRESS; ++k) {
        World *w = world_new();
        bool ok = check(w, k);
        if (!ok) {
            fprintf(stderr, "FAIL cursor variant %d\n", k);
            print_refusals(w, 0);
        }
        world_free(w);
        if (!ok) return false;
    }
    return true;
}
