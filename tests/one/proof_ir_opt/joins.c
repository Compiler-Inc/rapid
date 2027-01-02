#include "tv.h"
#include "ir_join.h"
#include <stdio.h>

enum Change { MINIMUM, MAXIMUM, UNSIGNED_MIN, UNSIGNED_MAX, STRIDE, INCLUSIVE, MIXED, REVERSED, TRAP };

static IrValue *binary(IrB *b, const char *op, const Ty *type, IrValue *x, IrValue *y) {
    return irb_builtin(b, op, NULL, type, (IrValue *[]){x, y}, 2);
}

/* Bound the trip count but let the incoming best range over the whole
 * word. Empty, singleton and nonempty paths all run in the evaluator. */
static IrFunc *extrema(World *w, const char *name, enum Change variant) {
    const Dcl *field;
    const Ty *word = tv_swift_value_struct(w, "Int64", w->Int64, &field);
    IrSlotTy input = slot(w->Int64, IR_IN_TRIVIAL);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {input, input, input},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    bool is_unsigned = variant == UNSIGNED_MIN || variant == UNSIGNED_MAX;
    bool maximum = variant == MAXIMUM || variant == UNSIGNED_MAX;
    const char *less = is_unsigned ? "cmp_ult_Int64" : "cmp_slt_Int64";
    IrValue *mask = irb_int(&b, w->Int64, 15);
    IrValue *start = binary(&b, "and_Int64", w->Int64, param(&b, 0), mask);
    if (!is_unsigned)
        start = binary(&b, "sub_Int64", w->Int64, start, irb_int(&b, w->Int64, 5));
    IrValue *end = binary(&b, "and_Int64", w->Int64, param(&b, 1), mask);
    IrValue *seed = param(&b, 2);
    IrValue *initial = irb_struct(&b, word, &start, 1);
    IrValue *prior = irb_struct(&b, word, &seed, 1);
    IrBlock *head = irb_block(&b), *body = irb_block(&b), *exit = irb_block(&b);
    IrValue *iv = irb_param(&b, head, word, false, IR_NONE);
    IrValue *best = irb_param(&b, head, word, false, IR_NONE);
    irb_br(&b, head, (IrValue *[]){initial, prior}, 2);
    irb_at(&b, head);
    IrValue *current = irb_field(&b, iv, field);
    IrValue *more = binary(&b, variant == INCLUSIVE ? "cmp_sle_Int64" : less, w->Int1, current, end);
    irb_cond_br(&b, more, body, exit);
    irb_at(&b, body);
    IrValue *step = irb_int(&b, w->Int64, variant == STRIDE ? 2 : 1);
    IrValue *sum = binary(&b, "add_Int64", w->Int64, current, step);
    IrValue *next = irb_struct(&b, word, &sum, 1);
    IrValue *old = irb_field(&b, best, field);
    IrValue *test = binary(&b, variant == MIXED ? "cmp_ult_Int64" : less, w->Int1,
                           maximum ? old : sum, maximum ? sum : old);
    if (variant == TRAP) irb_cond_fail(&b, test, "guard");
    IrSucc edges[] = {{head, 1, 2}, {head, 3, 2}};
    IrValue *args[] = {test, next, variant == REVERSED ? best : next, next,
                       variant == REVERSED ? next : best};
    irb_inst(&b, IR_COND_BR_OP, args, 5, &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, exit);
    irb_return(&b, irb_field(&b, best, field));
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static bool check_extrema(World *w, enum Change variant) {
    IrFunc *original = extrema(w, "original", variant);
    IrFunc *optimized = extrema(w, "optimized", variant);
    if (!ir_verify_func(w->m, original) || !ir_verify_func(w->m, optimized)) return false;
    bool changed = ir_join_fold_intervals(optimized);
    if (changed != (variant <= UNSIGNED_MAX) || !ir_verify_func(w->m, optimized)) return false;
    if (!changed) return true;
    TvResult r = tv_check_exec(w, original, optimized, 128, 73);
    if (!r.ok) fprintf(stderr, "%s\n", r.why);
    return r.ok && r.paths_checked == 128 && !r.hit_timeout;
}

/* Both successors have the same destination but carry different columns.
 * Only the two equal columns can be merged. */
static IrFunc *edge_pair(World *w, const char *name) {
    IrSlotTy input = slot(w->Int64, IR_IN_TRIVIAL);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(w->Int1, IR_IN_TRIVIAL), input, input},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    IrValue *left = param(&b, 1), *right = param(&b, 2);
    IrValue *one = irb_int(&b, w->Int1, 1), *zero = irb_int(&b, w->Int1, 0);
    IrBlock *join = irb_block(&b), *yes = irb_block(&b), *no = irb_block(&b);
    IrValue *flag = irb_param(&b, join, w->Int1, false, IR_NONE);
    IrValue *x = irb_param(&b, join, w->Int64, false, IR_NONE);
    IrValue *y = irb_param(&b, join, w->Int64, false, IR_NONE);
    IrValue *z = irb_param(&b, join, w->Int64, false, IR_NONE);
    IrSucc edges[] = {{join, 1, 4}, {join, 5, 4}};
    IrValue *args[] = {param(&b, 0), one, left, left, right, zero, right, right, left};
    irb_inst(&b, IR_COND_BR_OP, args, 9, &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, join);
    irb_cond_br(&b, flag, yes, no);
    irb_at(&b, yes);
    irb_return(&b, binary(&b, "add_Int64", w->Int64, x, y));
    irb_at(&b, no);
    irb_return(&b, binary(&b, "sub_Int64", w->Int64, y, z));
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static bool check_edges(World *w) {
    IrFunc *original = edge_pair(w, "branches");
    IrFunc *f = edge_pair(w, "shortened");
    if (!ir_verify_func(w->m, original) || !ir_verify_func(w->m, f)) return false;
    Arena *a = w->cx->scratch;
    bool *pinned = ONE_NEW_N(a, bool, f->value_count);
    IrBlock *join = f->blocks.items[1];
    const uint32_t id = join->params.items[2]->id;
    pinned[id] = true;
    if (ir_join_coalesce(f, a, pinned) || ir_join_thread(f, a, pinned)) return false;
    pinned[id] = false;
    if (!ir_join_coalesce(f, a, pinned) || join->params.count != 3 ||
        !ir_verify_func(w->m, f) || !ir_join_thread(f, a, pinned) ||
        f->blocks.count != 3 || !ir_verify_func(w->m, f)) return false;
    TvResult r = tv_check_exec(w, original, f, 64, 39);
    return r.ok && r.paths_checked == 64 && !r.hit_timeout;
}

/* An enum travels through a temporary to an observable field and a
 * subsequent switch. The default arm receives the entire enum. */
static IrFunc *dispatch(World *w, const char *name, bool reload) {
    const Dcl *some, *none;
    const Ty *type = tv_trivial_opt_enum(w, "Item", w->Int64, &some, &none);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {slot(w->Int1, IR_IN_TRIVIAL), slot(w->Int64, IR_IN_TRIVIAL),
                                       slot(type, IR_INDIRECT_INOUT)},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    IrValue *arg = param(&b, 1), *field = param(&b, 2);
    IrValue *out = irb_alloc_stack(&b, type, NULL), *tmp = irb_alloc_stack(&b, type, NULL);
    IrBlock *yes = irb_block(&b), *no = irb_block(&b), *join = irb_block(&b);
    IrBlock *test = irb_block(&b), *hit = irb_block(&b), *miss = irb_block(&b);
    irb_cond_br(&b, param(&b, 0), yes, no);
    irb_at(&b, yes);
    irb_store(&b, irb_enum(&b, type, some, arg), tmp, IR_F_INIT);
    irb_br(&b, join, NULL, 0);
    irb_at(&b, no);
    irb_store(&b, irb_enum(&b, type, none, NULL), tmp, IR_F_INIT);
    irb_br(&b, join, NULL, 0);
    irb_at(&b, join);
    IrValue *v = irb_load(&b, tmp, IR_F_TRIVIAL);
    irb_store(&b, v, field, IR_F_ASSIGN);
    irb_store(&b, v, out, IR_F_INIT);
    irb_dealloc_stack(&b, tmp);
    irb_br(&b, test, NULL, 0);
    irb_at(&b, test);
    IrValue *tag = irb_load(&b, out, IR_F_TRIVIAL);
    irb_switch_enum(&b, tag, (IrCase[]){{.decl = some}, {.is_default = true}},
                    (IrBlock *[]){hit, miss}, 2);
    irb_at(&b, hit);
    IrValue *payload = irb_param(&b, hit, w->Int64, false, IR_NONE);
    if (reload) {
        IrValue *p = irb_inst(&b, IR_ENUM_DATA_ADDR_OP, &out, 1,
                              &(IrAttrs){.decl = some}, NULL, 0)->results[0];
        payload = irb_load(&b, p, IR_F_TRIVIAL);
    }
    irb_dealloc_stack(&b, out);
    irb_return(&b, payload);
    irb_at(&b, miss);
    irb_param(&b, miss, type, false, IR_NONE);
    irb_dealloc_stack(&b, out);
    irb_return(&b, irb_int(&b, w->Int64, -1));
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static bool check_cases(World *w) {
    IrFunc *original = dispatch(w, "cases", false);
    IrFunc *f = dispatch(w, "direct", true);
    if (!ir_verify_func(w->m, original) || !ir_verify_func(w->m, f)) return false;
    Arena *a = w->cx->scratch;
    bool *pinned = ONE_NEW_N(a, bool, f->value_count);
    const uint32_t temp = f->blocks.items[3]->first->operands[0]->id;
    const uint32_t addr = f->blocks.items[5]->first->results[0]->id;
    pinned[addr] = true;
    if (ir_join_payloads(f, a, pinned)) return false;
    pinned[addr] = false;
    if (!ir_join_payloads(f, a, pinned) || !ir_verify_func(w->m, f)) return false;
    pinned[temp] = true;
    if (ir_forward_enum_stores(f, a, pinned)) return false;
    pinned[temp] = false;
    if (!ir_forward_enum_stores(f, a, pinned) || f->blocks.count != 5 ||
        !ir_verify_func(w->m, f)) return false;
    TvResult r = tv_check_exec_with(w, original, f, 64, 7, TV_F_IGNORE_LOCAL_WRITES);
    if (!r.ok) fprintf(stderr, "%s\n", r.why);
    return r.ok && r.paths_checked == 64 && !r.hit_timeout;
}

/* The first case receives both an implicit payload and an explicit
 * argument. The second case has only a normal argument. */
static IrFunc *case_args(World *w, const char *name, bool hit) {
    const Dcl *some, *none;
    const Ty *type = tv_trivial_opt_enum(w, "Item", w->Int64, &some, &none);
    IrSlotTy input = slot(w->Int64, IR_IN_TRIVIAL);
    IrB b = begin(w, name, make_sig(w, &(SigText){
        .rep = IR_REP_THIN, .params = {input, input, input},
        .results = {slot(w->Int64, IR_OUT_TRIVIAL)}}), NULL);
    IrValue *tag = irb_enum(&b, type, hit ? some : none, hit ? param(&b, 0) : NULL);
    IrBlock *yes = irb_block(&b), *no = irb_block(&b);
    IrSucc edges[] = {{yes, 1, 1}, {no, 2, 1}};
    IrCase cases[] = {{.decl = some}, {.decl = none}};
    IrValue *args[] = {tag, param(&b, 1), param(&b, 2)};
    irb_inst(&b, IR_SWITCH_ENUM_OP, args, 3,
             &(IrAttrs){.cases = cases, .case_count = 2, .succs = edges, .succ_count = 2}, NULL, 0);
    irb_at(&b, yes);
    IrValue *x = irb_param(&b, yes, w->Int64, false, IR_NONE);
    IrValue *y = irb_param(&b, yes, w->Int64, false, IR_NONE);
    irb_return(&b, binary(&b, "sub_Int64", w->Int64, x, y));
    irb_at(&b, no);
    irb_return(&b, irb_param(&b, no, w->Int64, false, IR_NONE));
    b.f->stage = IR_CANONICAL;
    ir_preds(b.f);
    return b.f;
}

static bool check_split(World *w, bool hit) {
    IrFunc *original = case_args(w, hit ? "caseHit" : "caseMiss", hit);
    IrFunc *f = case_args(w, hit ? "splitHit" : "splitMiss", hit);
    if (!ir_verify_func(w->m, original) || !ir_verify_func(w->m, f) ||
        !ir_split_payload_edges(f, w->cx->scratch) || !ir_verify_func(w->m, f) ||
        f->blocks.count != 4 || ir_split_payload_edges(f, w->cx->scratch)) return false;
    TvResult r = tv_check_exec(w, original, f, 64, 23);
    return r.ok && r.paths_checked == 64 && !r.hit_timeout;
}

bool tv_check_joins(void) {
    for (int k = MINIMUM; k <= TRAP; ++k) {
        World *w = world_new();
        bool ok = check_extrema(w, k);
        if (!ok) {
            fprintf(stderr, "FAIL extrema variant %d\n", k);
            print_refusals(w, 0);
        }
        world_free(w);
        if (!ok) return false;
    }
    World *w = world_new();
    bool ok = check_edges(w);
    if (ok) ok = check_cases(w) && check_split(w, true) && check_split(w, false);
    if (!ok) {
        fprintf(stderr, "FAIL join forwarding\n");
        print_refusals(w, 0);
    }
    world_free(w);
    return ok;
}
