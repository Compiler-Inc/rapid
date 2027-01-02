/* An index that advances by exactly one and stops at equality only needs
 * its range checked on the first nonempty step. The tests often arrive as
 * a short-circuit pair after inlining a collection subscript. */
#include "ir_join.h"
#include "ir_loop.h"
#include "ir_sequence.h"
#include "ir_opt.h"

typedef struct {
    IrBlock *low, *high, *body;
    IrInst *read, *guard, *extra, *overflow;
    IrValue *initial, *lower, *end;
} Cursor;

static bool binary(const IrValue *v, const char *op, const IrValue *first) {
    const IrInst *i = v->def;
    return i && i->op == IR_BUILTIN_OP && i->operand_count == 2 &&
           (!first || i->operands[0] == first) && sv_eq_cstr(i->at.text, op);
}

static bool one(const IrValue *v) {
    uint64_t n;
    return ir_opt_integer_literal(v, &n, NULL) && n == 1;
}

static bool wrapped(const IrValue *v, const IrValue *value) {
    const IrInst *i = v->def;
    return i && i->op == IR_STRUCT_OP && i->operand_count == 1 && i->operands[0] == value;
}

static bool single(const IrInst *read, OneCx *cx) {
    if (!read || read->op != IR_STRUCT_EXTRACT_OP) return false;
    const Dcl *d = ty_decl(read->operands[0]->ty);
    DclList fields;
    return d && d->kind == DCL_STRUCT && dcl_fields(cx, d, &fields) &&
           fields.count == 1 && fields.items[0] == read->at.decl;
}

/* All incoming values of the short-circuit join carry the same test:
 * false on the failed lower check, otherwise the upper comparison. */
static bool checks(const IrLoop *loop, Cursor *c) {
    IrValue *idx = c->read->results[0];
    IrInst *lo = c->low->last, *hi = c->high->last;
    if (lo->at.succs[0].count || lo->at.succs[1].count != 1 ||
        hi->op != IR_BR_OP || hi->at.succs[0].block != c->body ||
        hi->at.succs[0].count != 1 || c->body->params.count != 1 ||
        !binary(lo->operands[0], "cmp_sge_Int64", idx) ||
        !wrapped(lo->operands[lo->at.succs[1].first], lo->operands[0])) return false;
    c->lower = lo->operands[0]->def->operands[1];
    IrValue *upper = hi->operands[hi->at.succs[0].first];
    if (!ir_loop_is_invariant_val(loop, c->lower) || !upper->def ||
        upper->def->op != IR_STRUCT_OP || upper->def->operand_count != 1 ||
        !binary(upper->def->operands[0], "cmp_slt_Int64", idx) ||
        upper->def->operands[0]->def->operands[1] != c->end) return false;
    for (IrInst *i = c->low->first; i != lo; i = i->next) {
        if (i == lo->operands[0]->def || i->op == IR_STRUCT_OP ||
            i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_LOAD_BORROW_OP) continue;
        if (i->op != IR_COND_FAIL_OP || c->extra ||
            !ir_loop_is_invariant_val(loop, i->operands[0])) return false;
        c->extra = i;
    }
    for (IrInst *i = c->high->first; i != hi; i = i->next)
        if (i != upper->def && i != upper->def->operands[0]->def) return false;
    IrInst *read = c->body->first;
    if (!single(read, c->body->func->module->cx) ||
        read->operands[0] != c->body->params.items[0]) return false;
    IrInst *neg = read->next;
    if (neg->op == IR_INTEGER_LITERAL_OP) neg = neg->next;
    if (neg->result_count != 1 || !binary(neg->results[0], "xor_Int1", read->results[0]) ||
        !one(neg->operands[1]) || !neg->next || neg->next->op != IR_COND_FAIL_OP ||
        neg->next->operands[0] != neg->results[0]) return false;
    c->guard = neg->next;
    return true;
}

static bool advancing(const IrLoop *loop, Cursor *c) {
    IrValue *iv = c->read->operands[0], *idx = c->read->results[0];
    IrInst *back = c->body->last;
    if (back->op != IR_BR_OP && (back->op != IR_COND_BR_OP || back->at.number != IR_OPEN)) return false;
    for (uint32_t k = 0; k < back->at.succ_count; ++k) {
        const IrSucc *edge = &back->at.succs[k];
        if (edge->block != loop->header || iv->index >= edge->count) return false;
        IrInst *pack = back->operands[edge->first + iv->index]->def;
        if (!pack || pack->op != IR_STRUCT_OP || pack->operand_count != 1 ||
            !binary(pack->operands[0], "add_Int64", idx) ||
            !one(pack->operands[0]->def->operands[1])) return false;
    }
    /* A checked increment cannot overflow while idx < end. Leave all
     * unrelated traps and all consumer effects exactly where they were. */
    for (IrInst *i = c->guard->next; i != back; i = i->next) {
        if (i->op != IR_COND_FAIL_OP) continue;
        const IrInst *bit = i->operands[0]->def;
        if (!bit || bit->op != IR_TUPLE_EXTRACT_OP || bit->at.index != 1) continue;
        const IrInst *add = bit->operands[0]->def;
        if (add && add->op == IR_BUILTIN_OP && add->operand_count == 3 &&
            sv_eq_cstr(add->at.text, "sadd_with_overflow_Int64") &&
            add->operands[0] == idx && one(add->operands[1])) {
            c->overflow = i;
            break;
        }
    }
    return true;
}

/* The limit may be read through a borrowed snapshot on each trip. Only
 * lift it if the entire loop is read-only. In particular, an intervening
 * release, unknown call or write through an alias can change the limit. */
static bool read_only(const IrLoop *loop) {
    for (uint32_t n = 0; n < loop->blocks.count; ++n) {
        for (const IrInst *i = loop->blocks.items[n]->first; i; i = i->next) {
            if (ir_sequence_scalar_step(i)) continue;
            switch (i->op) {
            case IR_LOAD_BORROW_OP: case IR_BEGIN_BORROW_OP: case IR_END_BORROW_OP:
            case IR_STRUCT_ELEMENT_ADDR_OP: case IR_REF_ELEMENT_ADDR_OP: case IR_REF_TAIL_ADDR_OP:
            case IR_ADDRESS_TO_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP: case IR_INDEX_ADDR_OP:
                break;
            case IR_LOAD_OP:
                if (i->at.flags != IR_F_TRIVIAL) return false;
                break;
            case IR_BUILTIN_OP:
                if (ir_find_builtin(i->at.text) != IR_BI_TRUNC_OR) return false;
                break;
            default: return false;
            }
        }
    }
    return true;
}

static bool limit_prefix(const IrLoop *loop, const Cursor *c, const IrInst *test) {
    const IrBlock *header = loop->header;
    if (header->first == c->read && c->read->next == test)
        return ir_loop_is_invariant_val(loop, c->end);
    if (c->end == c->read->results[0] || !read_only(loop)) return false;
    unsigned open = 0;
    for (const IrInst *i = header->first; i != test; i = i->next) {
        if (i == c->read) continue;
        for (uint32_t k = 0; k < i->operand_count; ++k) {
            const IrValue *v = i->operands[k];
            if (!ir_loop_is_invariant_val(loop, v) &&
                (!v->def || v->def->block != header || v->def == c->read)) return false;
        }
        switch (i->op) {
        case IR_LOAD_BORROW_OP: case IR_BEGIN_BORROW_OP: ++open; break;
        case IR_END_BORROW_OP: {
            const IrInst *begin = i->operands[0]->def;
            if (!open || !begin || begin->block != header ||
                (begin->op != IR_LOAD_BORROW_OP && begin->op != IR_BEGIN_BORROW_OP)) return false;
            --open;
            break;
        }
        case IR_LOAD_OP: case IR_STRUCT_EXTRACT_OP:
        case IR_STRUCT_ELEMENT_ADDR_OP: case IR_REF_ELEMENT_ADDR_OP: break;
        default: return false;
        }
    }
    return !open && (ir_loop_is_invariant_val(loop, c->end) ||
                     (c->end->def && c->end->def->block == header));
}

/* Splice the complete borrow scopes before the preheader branch, keeping
 * the induction projection itself in the header. */
static void move_limit(const IrLoop *loop, const Cursor *c) {
    IrBlock *pre = loop->preheader, *header = loop->header;
    IrInst *before = pre->last, *test = header->last->prev;
    for (IrInst *i = header->first, *next; i != test; i = next) {
        next = i->next;
        if (i == c->read) continue;
        ir_opt_set_block(i, pre);
        i->prev = before->prev;
        if (i->prev) i->prev->next = i;
        else pre->first = i;
        i->next = before;
        before->prev = i;
    }
    header->first = c->read;
    c->read->prev = NULL;
    c->read->next = test;
    test->prev = c->read;
}

static bool cursor(const IrLoop *loop, Cursor *c) {
    IrBlock *header = loop->header;
    IrInst *head = header->last;
    if (!loop->is_single_entry || loop->blocks.count != 4 || !loop->preheader ||
        loop->preheader->last->op != IR_BR_OP || head->op != IR_COND_BR_OP ||
        head->at.number != IR_OPEN || ir_loop_contains(loop, head->at.succs[0].block) || head->at.succs[1].count ||
        !binary(head->operands[0], "cmp_eq_Int64", NULL)) return false;
    c->low = head->at.succs[1].block;
    IrInst *br = c->low->last;
    if (br->op != IR_COND_BR_OP || br->at.number != IR_OPEN || c->low->preds.count != 1) return false;
    c->high = br->at.succs[0].block;
    c->body = br->at.succs[1].block;
    if (c->high->preds.count != 1 || c->body->preds.count != 2 ||
        !ir_loop_contains(loop, c->high) || ir_loop_single_latch(loop) != c->body) return false;
    IrInst *test = head->operands[0]->def;
    c->read = test->operands[0]->def;
    c->end = test->operands[1];
    if (test->block != header || test->next != head || !single(c->read, header->func->module->cx) ||
        c->read->block != header || !limit_prefix(loop, c, test)) return false;
    const IrValue *iv = c->read->operands[0];
    const IrInst *pre = loop->preheader->last;
    if (iv->def || iv->block != header || iv->index >= pre->at.succs[0].count) return false;
    c->initial = pre->operands[pre->at.succs[0].first + iv->index];
    return checks(loop, c) && advancing(loop, c);
}

static IrValue *bit(IrB *b, const char *op, IrValue *x, IrValue *y) {
    return irb_builtin(b, op, NULL, ty_builtin(b->m->cx, "Int1"), (IrValue *[]){x, y}, 2);
}

static void move_guard(IrB *b, IrInst *check, IrValue *nonempty, IrValue *failed) {
    b->loc = check->loc;
    b->scope = check->scope;
    IrValue *trap = bit(b, "and_Int1", nonempty, failed);
    irb_inst(b, IR_COND_FAIL_OP, &trap, 1, &check->at, NULL, 0);
    ir_remove(check);
}

static void hoist(IrFunc *f, const IrLoop *loop, Cursor *c) {
    IrInst *br = loop->preheader->last;
    IrB b = {.m = f->module, .f = f, .block = loop->preheader, .loc = br->loc, .scope = br->scope};
    move_limit(loop, c);
    ir_remove(br);
    IrValue *start = irb_field(&b, c->initial, c->read->at.decl);
    IrValue *live = bit(&b, "cmp_ne_Int64", start, c->end);
    if (c->extra) move_guard(&b, c->extra, live, c->extra->operands[0]);
    IrValue *below = bit(&b, "cmp_slt_Int64", start, c->lower);
    IrValue *above = bit(&b, "cmp_sgt_Int64", start, c->end);
    move_guard(&b, c->guard, live, bit(&b, "or_Int1", below, above));
    irb_br(&b, loop->header, br->operands, br->operand_count);
    if (c->overflow) ir_remove(c->overflow);
    ir_remove(c->low->last);
    irb_at(&b, c->low);
    irb_br(&b, c->high, NULL, 0);

    /* The new entry checks establish start <= end. Expose the exclusive
     * bound directly so a scalar recurrence can use the same proof. */
    IrInst *head = loop->header->last;
    IrSucc edges[] = {{c->low, 1, 0}, head->at.succs[0]};
    ir_remove(head);
    irb_at(&b, loop->header);
    b.loc = head->loc;
    b.scope = head->scope;
    head->operands[0] = bit(&b, "cmp_slt_Int64", c->read->results[0], c->end);
    irb_inst(&b, IR_COND_BR_OP, head->operands, head->operand_count,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
}

bool ir_join_cursor_guards(IrFunc *f, Arena *arena) {
    if (!f->sig || f->generics || f->sig->async || f->sig->coro != IR_CORO_NONE ||
        f->blocks.count < 6 || f->blocks.count > 2048) return false;
    IrLoopInfo *info = NULL;
    bool changed = false;
    for (uint32_t k = 1; k < f->blocks.count; ++k) {
        IrInst *br = f->blocks.items[k]->last;
        if (br->op != IR_COND_BR_OP || !binary(br->operands[0], "cmp_eq_Int64", NULL)) continue;
        IrInst *lower = br->at.succs[1].block->last;
        if (lower->op != IR_COND_BR_OP ||
            !binary(lower->operands[0], "cmp_sge_Int64", br->operands[0]->def->operands[0])) continue;
        if (!info) {
            ir_preds(f);
            info = ir_loop_build(f, NULL, arena);
            if (info->has_irreducible_cycles) return false;
        }
        const IrLoop *loop = ir_loop_of(info, br->block);
        Cursor c = {0};
        if (!loop || loop->header != br->block || !cursor(loop, &c)) continue;
        hoist(f, loop, &c);
        changed = true;
    }
    if (changed) ir_preds(f);
    return changed;
}
