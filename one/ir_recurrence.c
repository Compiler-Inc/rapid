/*
 * Close scalar recurrences over unit increments. A first-iteration
 * guard can separate an arbitrary first path from a repeatable one.
 * Only replace paths that have no effects or observable traps.
 */
#include "ir_join.h"
#include "ir_loop.h"
#include "ir_opt.h"

static IrValue *incoming(const IrInst *br, uint32_t edge, const IrValue *param) {
    const IrSucc *s = &br->at.succs[edge];
    if (param->def || param->block != s->block || param->index >= s->count) return NULL;
    return br->operands[s->first + param->index];
}

static bool all_incoming(const IrBlock *bb, const IrValue *param, const IrValue *value) {
    for (uint32_t k = 0; k < bb->preds.count; ++k) {
        const IrInst *br = bb->preds.items[k]->last;
        for (uint32_t n = 0; n < br->at.succ_count; ++n) {
            if (br->at.succs[n].block == bb && incoming(br, n, param) != value) return false;
        }
    }
    return true;
}

static bool arithmetic_only(const IrBlock *bb) {
    for (uint32_t k = 0; k < bb->params.count; ++k) {
        if (bb->params.items[k]->is_addr || bb->params.items[k]->own != IR_NONE) return false;
    }
    for (const IrInst *i = bb->first; i != bb->last; i = i->next) {
        if (i->result_count != 1 || i->results[0]->own != IR_NONE || i->results[0]->is_addr)
            return false;
        if (i->op == IR_STRUCT_OP || i->op == IR_STRUCT_EXTRACT_OP ||
            i->op == IR_TUPLE_EXTRACT_OP || i->op == IR_INTEGER_LITERAL_OP)
            continue;
        if (i->op != IR_BUILTIN_OP) return false;
        IrBuiltin id = ir_find_builtin(i->at.text);
        /* An overflow tuple is pure. A live overflow trap is still
         * rejected above, even when its increment is otherwise valid. */
        if (id != IR_BI_CMP && id != IR_BI_ADD && id != IR_BI_ZEXT &&
            id != IR_BI_SADD_O && id != IR_BI_XOR) return false;
    }
    return true;
}

/* Trace a latch parameter back through the selected header edge and
 * then through the backedge. No computation may intervene. */
static IrValue *carried(const IrInst *head, uint32_t side, const IrInst *test, const IrValue *param) {
    IrValue *through = incoming(head, side, param);
    return through ? incoming(test, 1, through) : NULL;
}

static bool operation(const IrValue *v, const IrBlock *bb, const char *name) {
    return v && v->def && v->def->block == bb && v->def->op == IR_BUILTIN_OP &&
           v->def->operand_count == 2 && sv_eq_cstr(v->def->at.text, name);
}

static bool stable_step(const IrLoop *loop, const IrInst *head, uint32_t side,
                        const IrInst *test, IrValue *v) {
    while (v->def && v->def->block == test->block) {
        const IrInst *i = v->def;
        if (i->op == IR_INTEGER_LITERAL_OP) return true;
        if (i->op != IR_STRUCT_EXTRACT_OP &&
            (i->op != IR_BUILTIN_OP || ir_find_builtin(i->at.text) != IR_BI_ZEXT)) return false;
        v = i->operands[0];
    }
    return ir_loop_is_invariant_val(loop, v) || carried(head, side, test, v) == v;
}

static bool seeded_loop(IrBlock *header, bool have_preds);

bool ir_join_fold_sum(IrFunc *f, Arena *arena) {
    if (!f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE || f->generics ||
        f->blocks.count > 2048) return false;
    IrLoopInfo *info = NULL;
    for (uint32_t b = 1; b < f->blocks.count; ++b) {
        IrBlock *body = f->blocks.items[b];
        IrInst *test = body->last;
        if (seeded_loop(body, info != NULL)) {
            ir_preds(f);
            return true;
        }
        if (test->op != IR_COND_BR_OP || test->at.succs[0].count != 1 ||
            test->at.succs[1].count < 2 || test->operands[0]->def || test->operands[0]->block != body)
            continue;
        IrBlock *header = test->at.succs[1].block;
        IrInst *head = header->last;
        if (header == body || head->op != IR_COND_BR_OP || head->operands[0]->def ||
            head->operands[0]->block != header) continue;
        uint64_t bit;
        if (!ir_opt_integer_literal(incoming(test, 1, head->operands[0]), &bit, NULL)) continue;
        uint32_t side = bit ? 0 : 1;
        if (head->at.succs[side].block != body || !arithmetic_only(body) || !arithmetic_only(header))
            continue;

        /* Every path, including the initial one, must carry the same
         * equality test and the same wrapping unit increment. */
        IrValue *done = incoming(head, side, test->operands[0]);
        if (!operation(done, header, "cmp_eq_Int64")) continue;
        IrValue *iv = done->def->operands[0], *limit = done->def->operands[1];
        if (iv->def || iv->block != header) {
            iv = done->def->operands[1];
            limit = done->def->operands[0];
        }
        IrValue *counter = incoming(test, 1, iv);
        IrValue *inc = counter ? incoming(head, side, counter) : NULL;
        uint64_t unit;
        if (!operation(inc, header, "add_Int64") || inc->def->operands[0] != iv ||
            !ir_opt_integer_literal(inc->def->operands[1], &unit, NULL) || unit != 1) continue;

        IrValue *wrap = test->operands[test->at.succs[0].first];
        if (!wrap->def || wrap->def->block != body || wrap->def->op != IR_STRUCT_OP ||
            wrap->def->operand_count != 1) continue;
        IrValue *sum = wrap->def->operands[0];
        if (!operation(sum, body, "add_Int64")) continue;
        IrValue *step = NULL;
        for (uint32_t k = 0; k < 2; ++k) {
            const IrInst *read = sum->def->operands[k]->def;
            if (read && read->block == body && read->op == IR_STRUCT_EXTRACT_OP &&
                carried(head, side, test, read->operands[0]) == wrap)
                step = sum->def->operands[1 - k];
        }
        if (!step) continue;
        if (!info) {
            ir_preds(f);
            info = ir_loop_build(f, NULL, arena);
        }
        if (info->has_irreducible_cycles) return false;
        const IrLoop *loop = ir_loop_of(info, header);
        if (!loop || loop->header != header || !loop->is_single_entry ||
            ir_loop_single_latch(loop) != body || ir_loop_contains(loop, test->at.succs[0].block) ||
            !ir_loop_is_invariant_val(loop, limit) || !stable_step(loop, head, side, test, step) ||
            !all_incoming(body, test->operands[0], done) || !all_incoming(body, counter, inc) ||
            !ir_loop_verify_lcssa(f, info->dom, loop)) continue;

        /* The current iteration already contributed once. Advancing by
         * one until equality takes exactly limit - iv more iterations,
         * even if the counter wraps. Both operations on the sum wrap too. */
        IrBlock *exit = test->at.succs[0].block;
        IrB builder = {.m = f->module, .f = f, .block = body, .loc = test->loc, .scope = test->scope};
        ir_remove(test);
        IrValue *left = irb_builtin(&builder, "sub_Int64", NULL, iv->ty, (IrValue *[]){limit, iv}, 2);
        IrValue *extra = irb_builtin(&builder, "mul_Int64", NULL, iv->ty, (IrValue *[]){left, step}, 2);
        IrValue *last = irb_builtin(&builder, "add_Int64", NULL, iv->ty, (IrValue *[]){sum, extra}, 2);
        IrValue *result = irb_struct(&builder, wrap->ty, &last, 1);
        irb_br(&builder, exit, &result, 1);
        ir_preds(f);
        return true;
    }
    return false;
}

static void set_argument(IrInst *i, uint32_t n, IrValue *value) {
    --i->operands[n]->uses;
    i->operands[n] = value;
    ++value->uses;
}

static IrValue *calculate(IrInst *at, const char *op, IrValue *x, IrValue *y) {
    return ir_insert_before(at, IR_BUILTIN_OP, (IrValue *[]){x, y}, 2,
                            &(IrAttrs){.text = sv_from_cstr(op)}, &x->ty, 1)->results[0];
}

/* For n successive values starting at x, sum = n*x + n*(n-1)/2.
 * Divide the even factor before multiplying, including when the signed
 * interval spans more than half the word. All products wrap. */
static IrValue *series(IrInst *back, IrValue *seed, IrValue *x, IrValue *n, IrValue *unit) {
    IrValue *half = calculate(back, "lshr_Int64", n, unit);
    IrValue *prior = calculate(back, "sub_Int64", n, unit);
    IrValue *odd = calculate(back, "or_Int64", prior, unit);
    IrValue *tri = calculate(back, "mul_Int64", half, odd);
    IrValue *base = calculate(back, "mul_Int64", x, n);
    IrValue *delta = calculate(back, "add_Int64", base, tri);
    return calculate(back, "add_Int64", seed, delta);
}

static bool interval_sum(IrInst *back, IrValue *iv, IrValue *acc, IrInst *read,
                         IrValue *limit, IrValue *unit) {
    IrValue *pack = incoming(back, 0, acc);
    if (!pack || !pack->def || pack->def->op != IR_STRUCT_OP || pack->def->operand_count != 1)
        return false;
    IrValue *sum = pack->def->operands[0], *x = read->results[0];
    if (!operation(sum, back->block, "add_Int64")) return false;
    IrInst *add = sum->def;
    if (add->operands[0] != x && add->operands[1] != x) return false;
    IrValue *seed = add->operands[add->operands[0] == x ? 1 : 0];
    if (!seed->def || seed->def->op != IR_STRUCT_EXTRACT_OP ||
        seed->def->at.decl != read->at.decl || seed->def->operands[0] != acc) return false;
    IrValue *n = calculate(back, "sub_Int64", limit, x);
    IrValue *total = series(back, seed, x, n, unit);
    IrValue *last = ir_insert_before(back, IR_STRUCT_OP, &limit, 1,
                                     &(IrAttrs){.ty = iv->ty}, NULL, 0)->results[0];
    IrValue *value = ir_insert_before(back, IR_STRUCT_OP, &total, 1,
                                      &(IrAttrs){.ty = acc->ty}, NULL, 0)->results[0];
    set_argument(back, back->at.succs[0].first + iv->index, last);
    set_argument(back, back->at.succs[0].first + acc->index, value);
    return true;
}

/* For a unit increment guarded by x < limit, x + 1 cannot wrap past
 * limit. A running minimum need only see the first new value. A maximum
 * need only see the last one. Keep the entry comparison for empty ranges,
 * then return to the header with the final counter on either backedge. */
static bool fold_interval(IrBlock *header) {
    IrInst *br = header->last;
    if (header->params.count != 2 || br->op != IR_COND_BR_OP || br->at.number != IR_OPEN ||
        br->at.succs[0].count || br->at.succs[1].block == header || !arithmetic_only(header))
        return false;
    IrBlock *body = br->at.succs[0].block;
    IrInst *back = body->last;
    if (body == header || body == header->func->blocks.items[0] || body->params.count ||
        body->preds.count != 1 || (back->op != IR_BR_OP && back->op != IR_COND_BR_OP) ||
        back->at.succs[0].block != header || !arithmetic_only(body)) return false;
    IrInst *test = br->operands[0]->def;
    if (!test || test->block != header || test->op != IR_BUILTIN_OP || test->operand_count != 2 ||
        (!sv_starts_with_cstr(test->at.text, "cmp_slt_Int") &&
         !sv_starts_with_cstr(test->at.text, "cmp_ult_Int"))) return false;
    IrInst *read = test->operands[0]->def;
    IrValue *limit = test->operands[1];
    if (!read || read->op != IR_STRUCT_EXTRACT_OP || read->block != header ||
        (limit->def ? limit->def->block == header && limit->def->op != IR_INTEGER_LITERAL_OP
                    : limit->block == header)) return false;
    IrValue *iv = read->operands[0];
    if (iv->def || iv->block != header || iv->index >= 2) return false;
    const Dcl *record = ty_decl(iv->ty);
    DclList fields;
    if (!record || record->kind != DCL_STRUCT ||
        !dcl_fields(header->func->module->cx, record, &fields) ||
        fields.count != 1 || fields.items[0] != read->at.decl) return false;
    IrValue *best = header->params.items[1 - iv->index];
    IrValue *step = incoming(back, 0, iv);
    if (iv->ty != best->ty || !step || step->ty != iv->ty ||
        !step->def || step->def->block != body || step->def->op != IR_STRUCT_OP ||
        step->def->operand_count != 1) return false;
    IrValue *sum = step->def->operands[0];
    IrInst *add = sum->def;
    uint64_t one;
    if (!add || add->block != body || add->op != IR_BUILTIN_OP || add->operand_count != 2 ||
        ir_find_builtin(add->at.text) != IR_BI_ADD || add->operands[0] != test->operands[0] ||
        !ir_opt_integer_literal(add->operands[1], &one, NULL) || one != 1 ||
        sum->ty != limit->ty || sum->ty != read->results[0]->ty) return false;
    if (back->op == IR_BR_OP)
        return interval_sum(back, iv, best, read, limit, add->operands[1]);
    if (back->at.number != IR_OPEN || back->at.succs[1].block != header ||
        step != incoming(back, 1, iv) || incoming(back, 1, best) != best) return false;
    IrInst *choose = back->operands[0]->def;
    if (!choose || choose->block != body || choose->op != IR_BUILTIN_OP ||
        !sv_eq(test->at.text, choose->at.text) || choose->operand_count != 2 ||
        choose->results[0]->uses != 1) return false;
    IrValue *item = incoming(back, 0, best);
    if (item != iv && item != step) return false;
    IrValue *candidate = item == iv ? test->operands[0] : sum;
    bool maximum = choose->operands[1] == candidate;
    const IrInst *old = choose->operands[maximum ? 0 : 1]->def;
    if (choose->operands[maximum ? 1 : 0] != candidate || !old || old->op != IR_STRUCT_EXTRACT_OP ||
        old->at.decl != read->at.decl || old->operands[0] != best) return false;
    if (maximum && item == iv && !sv_eq_cstr(add->at.text, "add_Int64")) return false;
    IrValue *last = ir_insert_before(choose, IR_STRUCT_OP, &limit, 1,
                                      &(IrAttrs){.ty = iv->ty}, NULL, 0)->results[0];
    for (uint32_t k = 0; k < 2; ++k)
        set_argument(back, back->at.succs[k].first + iv->index, last);
    if (maximum) {
        IrValue *top = limit;
        if (item == iv) {
            IrValue *unit = ir_insert_before(choose, IR_INTEGER_LITERAL_OP, NULL, 0,
                                              &(IrAttrs){.ty = limit->ty, .text = sv_from_cstr("1")},
                                              NULL, 0)->results[0];
            top = calculate(choose, "sub_Int64", limit, unit);
            last = ir_insert_before(choose, IR_STRUCT_OP, &top, 1,
                                    &(IrAttrs){.ty = iv->ty}, NULL, 0)->results[0];
        }
        set_argument(choose, 1, top);
        set_argument(back, back->at.succs[0].first + best->index, last);
    }
    return true;
}

typedef struct {
    IrBlock *join;
    IrInst *jump;
    IrValue *iv, *item, *value, *limit, *next, *unit;
    const Dcl *field;
} SeedStep;

/* A seed is yielded directly. Each subsequent term comes from a
 * successful signed unit-step test against a stable limit. */
static bool seed_step(IrBlock *header, IrBlock *select, bool have_preds, SeedStep *p) {
    IrInst *head = select->last;
    if (head->op != IR_COND_BR_OP || head->at.number != IR_OPEN ||
        head->operands[0] != header->last->operands[0] ||
        head->at.succs[0].count != 1 || head->at.succs[1].count) return false;
    IrBlock *join = head->at.succs[0].block, *guard = head->at.succs[1].block;
    IrInst *test = guard->last;
    if (join == header || guard == header || test->op != IR_COND_BR_OP ||
        test->at.number != IR_OPEN || test->at.succs[0].count ||
        !operation(test->operands[0], guard, "cmp_slt_Int64")) return false;
    IrBlock *advance = test->at.succs[0].block;
    IrInst *jump = advance->last;
    if (advance == header || jump->op != IR_BR_OP || jump->at.succs[0].block != join ||
        !arithmetic_only(guard) || !arithmetic_only(advance) || !arithmetic_only(join)) return false;
    if (!have_preds) ir_preds(header->func);
    if (join->preds.count != 2 || guard->preds.count != 1 || advance->preds.count != 1) return false;

    IrInst *cmp = test->operands[0]->def, *read = cmp->operands[0]->def;
    if (!read || read->op != IR_STRUCT_EXTRACT_OP) return false;
    IrValue *iv = read->operands[0], *limit = cmp->operands[1], *item = join->params.items[0];
    const IrBlock *bound = limit->def ? limit->def->block : limit->block;
    if (iv->def || iv->block != header || incoming(head, 0, item) != iv ||
        ((bound == header || bound == guard || bound == advance || bound == join) &&
         (!limit->def || limit->def->op != IR_INTEGER_LITERAL_OP))) return false;
    IrInst *pack = incoming(jump, 0, item)->def;
    if (!pack || pack->op != IR_STRUCT_OP || pack->operand_count != 1 ||
        !operation(pack->operands[0], advance, "add_Int64")) return false;
    IrInst *inc = pack->operands[0]->def;
    uint64_t unit;
    if (inc->operands[0] != cmp->operands[0] || !ir_opt_integer_literal(inc->operands[1], &unit, NULL) ||
        unit != 1) return false;
    *p = (SeedStep){join, jump, iv, item, cmp->operands[0], limit, pack->operands[0],
                    inc->operands[1], read->at.decl};
    return true;
}

static bool resumes(const IrInst *back, unsigned edge, const IrValue *first) {
    const IrValue *next = incoming(back, edge, first);
    const IrInst *again = next ? next->def : NULL;
    uint64_t bit;
    return again && again->op == IR_STRUCT_OP && again->operand_count == 1 &&
           ir_opt_integer_literal(again->operands[0], &bit, NULL) && !bit;
}

static bool uses_fields(const IrInst *op, const Dcl *field, const IrValue *a, const IrValue *b) {
    IrInst *x = op->operands[0]->def, *y = op->operands[1]->def;
    return x && y && x->op == IR_STRUCT_EXTRACT_OP && y->op == IR_STRUCT_EXTRACT_OP &&
           x->at.decl == field && y->at.decl == field &&
           ((x->operands[0] == a && y->operands[0] == b) ||
            (x->operands[0] == b && y->operands[0] == a));
}

/* Once two yielded terms compare equal, advancing both by one keeps
 * them equal all the way to the common limit. Keep the initial tests
 * and the mismatch path. A seed above the bound stays unchanged. */
static bool paired_steps(IrBlock *header, IrValue *first, const SeedStep *a) {
    SeedStep b;
    if (!seed_step(header, a->join, true, &b) || a->limit != b.limit || a->field != b.field ||
        b.iv == a->iv || b.iv == first || b.iv->ty != a->iv->ty) return false;
    IrInst *back = b.join->last;
    if (back->op != IR_COND_BR_OP || back->at.number != IR_OPEN) return false;
    IrValue *test = back->operands[0];
    unsigned edge = operation(test, b.join, "cmp_eq_Int64") ? 0 : 1;
    if ((edge && !operation(test, b.join, "cmp_ne_Int64")) || back->at.succs[edge].block != header ||
        !resumes(back, edge, first) || incoming(back, edge, a->iv) != a->item ||
        incoming(back, edge, b.iv) != b.item || !uses_fields(test->def, a->field, a->item, b.item))
        return false;

    IrB ib = {.m = header->func->module, .f = header->func, .loc = back->loc, .scope = back->scope};
    IrBlock *equal = irb_block(&ib);
    irb_at(&ib, equal);
    back->at.succs[edge].block = equal;
    IrValue *args[7];
    for (uint32_t k = 0; k < 3; ++k) {
        const Ty *ty = header->params.items[k]->ty;
        args[1 + k] = args[4 + k] = irb_param(&ib, equal, ty, false, IR_NONE);
    }
    IrValue *x = irb_field(&ib, args[4 + a->iv->index], a->field);
    args[0] = irb_builtin(&ib, "cmp_slt_Int64", NULL, test->ty, (IrValue *[]){x, a->limit}, 2);
    IrValue *end = irb_struct(&ib, a->iv->ty, &a->limit, 1);
    args[1 + a->iv->index] = args[1 + b.iv->index] = end;
    IrSucc edges[] = {{header, 1, 3}, {header, 4, 3}};
    irb_inst(&ib, IR_COND_BR_OP, args, 7, &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
    return true;
}

static bool seeded_loop(IrBlock *header, bool have_preds) {
    IrInst *head = header->last;
    if (header->params.count != 3 || head->op != IR_COND_BR_OP ||
        head->at.succs[0].count != 1 || head->at.succs[1].count) return false;
    IrInst *flag = head->operands[0]->def;
    if (!flag || flag->op != IR_STRUCT_EXTRACT_OP || !arithmetic_only(header)) return false;
    IrValue *first = flag->operands[0];
    SeedStep p;
    if (first->def || first->block != header || !seed_step(header, header, have_preds, &p) ||
        first == p.iv) return false;
    IrInst *back = p.join->last;
    if (back->op == IR_COND_BR_OP) return paired_steps(header, first, &p);
    if (back->op != IR_BR_OP || back->at.succs[0].block != header || !resumes(back, 0, first) ||
        incoming(back, 0, p.iv) != p.item) return false;
    IrValue *acc = header->params.items[3 - first->index - p.iv->index];
    IrInst *wrap = incoming(back, 0, acc)->def;
    if (acc->ty != p.iv->ty || !wrap || wrap->op != IR_STRUCT_OP || wrap->operand_count != 1 ||
        !operation(wrap->operands[0], p.join, "add_Int64") ||
        !uses_fields(wrap->operands[0]->def, p.field, acc, p.item)) return false;

    /* The seed path already contributed. Add exactly (current, limit]. */
    IrFunc *f = header->func;
    IrInst *jump = p.jump;
    IrB b = {.m = f->module, .f = f, .block = jump->block, .loc = jump->loc, .scope = jump->scope};
    IrValue *seed = ir_insert_before(jump, IR_STRUCT_EXTRACT_OP, &acc, 1,
                                     &(IrAttrs){.decl = p.field}, NULL, 0)->results[0];
    IrValue *n = calculate(jump, "sub_Int64", p.limit, p.value);
    IrValue *sum = series(jump, seed, p.next, n, p.unit);
    ir_remove(jump);
    IrValue *args[3];
    args[first->index] = first;
    args[p.iv->index] = irb_struct(&b, p.iv->ty, &p.limit, 1);
    args[acc->index] = irb_struct(&b, acc->ty, &sum, 1);
    irb_br(&b, header, args, 3);
    return true;
}

bool ir_join_fold_intervals(IrFunc *f) {
    if (f->generics || !f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE) return false;
    ir_preds(f);
    bool changed = false;
    for (uint32_t b = 1; b < f->blocks.count; ++b) {
        IrBlock *header = f->blocks.items[b];
        if (seeded_loop(header, true)) {
            ir_preds(f);
            changed = true;
        } else changed |= fold_interval(header);
    }
    return changed;
}
