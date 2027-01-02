/* Batch consecutive appends in a counted loop. Preserve the original
 * loop when capacity growth could be observed through a surviving array. */
#include "ir_sequence.h"
#include "tl.h"

typedef struct {
    IrBlock *pre, *header, *exit;
    IrValue *array, *range, *item;
    const Dcl *lo, *hi, *word;
    IrNativeArray layout;
    IrArrayMethod reserve;
    bool ascending, local;
} Run;

static bool unary(const IrInst *i, IrOp op, const IrValue *value) {
    return i && i->op == op && i->operand_count == 1 && i->operands[0] == value;
}

static bool wraps(const Ty *ty, const Ty *arg) {
    return ty_is(ty, TY_NOMINAL) && ty->as.nominal.arg_count == 1 &&
           ty->as.nominal.args[0] == arg;
}

/* No other observation of the destination or of the progress of the
 * iterator may intervene. Accept a constant, the index or an invariant. */
static bool append_only(IrModule *m, IrInst *call, Run *r) {
    IrBlock *body = call->block;
    IrValue *arg = call->operands[1], *dst = call->operands[2];
    if (body->params.count != 1 || body->preds.count != 1 || body->params.items[0]->is_addr ||
        body->params.items[0]->ty != arg->ty || !dcl_is_known(m->cx, ty_decl(arg->ty), DCL_K_INT) ||
        !dst->def || dst->def->op != IR_BEGIN_ACCESS_OP || dst->def->block != body ||
        dst->def->at.number != IR_ACCESS_MODIFY || dst->def->at.flags || dst->uses != 2 ||
        !wraps(dst->ty, arg->ty) || !ir_native_array(m->cx, dst->ty, &r->layout)) return false;
    r->array = dst->def->operands[0];
    if (!r->array->def || r->array->def->op != IR_ALLOC_STACK_OP) return false;
    const IrInst *store = ir_sequence_writer(call, arg);
    if (!store || store->op != IR_STORE_OP || store->at.flags != IR_F_TRIVIAL ||
        store->operands[1] != arg || arg->uses != 3 ||
        !unary(call->next, IR_DEALLOC_STACK_OP, arg) ||
        !unary(call->next->next, IR_END_ACCESS_OP, dst) ||
        call->next->next->next != body->last) return false;
    r->item = store->operands[0];
    r->ascending = r->item == body->params.items[0];
    if (r->item->block == r->header || r->item->is_addr || r->item->own != IR_NONE) return false;
    if (!r->ascending && r->item->block == body) {
        const IrInst *pack = r->item->def;
        if (!pack || pack->op != IR_STRUCT_OP || pack->operand_count != 1 ||
            !pack->operands[0]->def || pack->operands[0]->def->op != IR_INTEGER_LITERAL_OP) return false;
    }
    for (IrInst *i = body->first; i != call; i = i->next) {
        if (i == dst->def || i == arg->def || i == store || i->op == IR_INTEGER_LITERAL_OP ||
            i->op == IR_METATYPE_OP || i->op == IR_FUNCTION_REF_OP) continue;
        if (i != r->item->def) return false;
    }
    return true;
}

/* Require a fresh, unshared iterator and a complete walk of the range.
 * The exhausted edge has no payload. Its cleanup also ends the lifetime
 * of the unused trivial iterator on the batched path. */
static bool counted(IrModule *m, IrInst *call, Run *r) {
    IrBlock *body = call->block, *header = r->header;
    IrInst *sw = header->last;
    if (header->params.count || header->preds.count != 2 || body->preds.items[0] != header ||
        sw->op != IR_SWITCH_ENUM_OP || sw->at.succ_count != 2 || sw->at.case_count != 2 ||
        sw->operand_count != 1 || sw->at.cases[0].is_default || sw->at.cases[1].is_default)
        return false;
    unsigned some = sw->at.succs[0].block == body ? 0 : 1;
    r->exit = sw->at.succs[1 - some].block;
    if (sw->at.succs[some].block != body || r->exit->params.count || r->exit == header) return false;
    const DclParam *params;
    uint32_t count;
    if (!sw->at.cases[some].decl || !dcl_params(m->cx, sw->at.cases[some].decl, &params, &count) ||
        count != 1) return false;
    IrInst *load = sw->operands[0]->def;
    const Ty *element = r->item->ty;
    if (!wraps(sw->operands[0]->ty, element) ||
        !dcl_is_known(m->cx, ty_decl(sw->operands[0]->ty), DCL_K_OPTIONAL) || !load ||
        load->block != header || load->op != IR_LOAD_OP || load->at.flags != IR_F_TRIVIAL ||
        sw->operands[0]->uses != 1) return false;
    IrValue *out = load->operands[0];
    IrInst *next = load->prev;
    if (!out->def || out->def->op != IR_ALLOC_STACK_OP || out->def->block != header ||
        out->def->operand_count || out->uses != 3 || !unary(load->next, IR_DEALLOC_STACK_OP, out) ||
        load->next->next != sw || !next || next->op != IR_APPLY_OP || next->at.flags ||
        next->operand_count != 3 || next->result_count || next->operands[1] != out) return false;
    for (IrInst *i = header->first; i != next; i = i->next)
        if (i != out->def && (i->op != IR_FUNCTION_REF_OP || next->operands[0]->def != i ||
                              i->results[0]->uses != 1)) return false;
    IrValue *it = next->operands[2];
    IrBlock *pre = header->preds.items[header->preds.items[0] == body ? 1 : 0];
    r->pre = pre;
    if (pre == body || pre == header || pre->last->op != IR_BR_OP || r->array->def->block != pre ||
        !it->def || it->def->op != IR_ALLOC_STACK_OP || it->def->block != pre || it->uses != 3 ||
        !dcl_is_known(m->cx, ty_decl(it->ty), DCL_K_INDEXING_ITERATOR)) return false;
    IrBlock *cleanup = r->exit;
    if (cleanup->first->op == IR_BR_OP) cleanup = cleanup->first->at.succs[0].block;
    if (!unary(cleanup->first, IR_DEALLOC_STACK_OP, it)) return false;
    IrInst *pop = pre->last->prev, *make = pop ? pop->prev : NULL;
    if (!make || make->op != IR_APPLY_OP || make->operand_count != 3 || make->at.flags ||
        make->result_count || make->operands[1] != it) return false;
    IrValue *slot = make->operands[2];
    const Ty *range = slot->ty;
    if (!wraps(it->ty, range) || !wraps(range, element) ||
        !dcl_is_known(m->cx, ty_decl(range), DCL_K_RANGE) || !(ty_decl(range)->flags & DCL_F_FROZEN) ||
        !unary(pop, IR_DEALLOC_STACK_OP, slot) || slot->uses != 3 ||
        !ir_sequence_witness(m, make, DCL_K_SEQUENCE, IR_INDIRECT_IN) ||
        !ir_sequence_witness(m, next, DCL_K_ITERATOR, IR_INDIRECT_INOUT)) return false;
    const IrInst *store = ir_sequence_writer(make, slot);
    if (!store || store->op != IR_STORE_OP || store->at.flags != IR_F_TRIVIAL ||
        store->operands[1] != slot) return false;
    r->range = store->operands[0];
    DclList fields;
    if (!dcl_fields(m->cx, ty_decl(range), &fields) || fields.count != 2) return false;
    r->lo = fields.items[0];
    r->hi = fields.items[1];
    if (tl_field_type(m->cx, range, r->lo, NULL) != element ||
        tl_field_type(m->cx, range, r->hi, NULL) != element ||
        !dcl_fields(m->cx, ty_decl(element), &fields) || fields.count != 1) return false;
    r->word = fields.items[0];
    return tl_field_type(m->cx, element, r->word, NULL) == ty_builtin(m->cx, "Int64");
}

static IrValue *binary(IrB *b, const char *name, const Ty *type, IrValue *x, IrValue *y) {
    return irb_builtin(b, name, NULL, type, (IrValue *[]){x, y}, 2);
}

static void emit(IrModule *m, IrInst *call, Run *r) {
    IrFunc *f = call->block->func;
    IrB b = {.m = m, .f = f, .loc = call->loc, .scope = call->scope, .block = r->pre};
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    IrBlock *check = irb_block(&b), *done = irb_block(&b);
    ir_remove(r->pre->last);
    IrValue *lo = irb_field(&b, irb_field(&b, r->range, r->lo), r->word);
    IrValue *hi = irb_field(&b, irb_field(&b, r->range, r->hi), r->word);
    IrValue *n = binary(&b, "sub_Int64", i64, hi, lo);
    IrValue *live = binary(&b, "cmp_slt_Int64", bit, lo, hi);
    IrValue *limit = irb_int(&b, i64, (INT64_MAX - 64) / 8);
    IrValue *fits = binary(&b, "cmp_ule_Int64", bit, n, limit);
    IrValue *ok = binary(&b, "and_Int1", bit, live, fits);
    irb_cond_br(&b, ok, check, r->header);

    irb_at(&b, check);
    IrValue *dst = irb_begin_access(&b, r->array, IR_ACCESS_MODIFY, false);
    IrValue *old;
    if (r->local) {
        /* This allocation starts empty in the preheader and is only
         * destroyed afterwards. Its growth policy cannot be observed. */
        ir_array_reserve(&b, &r->reserve, dst, n);
        old = irb_int(&b, i64, 0);
    } else {
        IrBlock *slow = irb_block(&b), *write = irb_block(&b);
        IrValue *ready = ir_array_available(&b, dst, &r->layout, n, false, &old);
        irb_cond_br(&b, ready, write, slow);
        irb_at(&b, slow);
        irb_end_access(&b, dst);
        irb_br(&b, r->header, NULL, 0);
        irb_at(&b, write);
    }

    IrValue *storage = ir_native_storage(&b, dst, &r->layout);
    IrValue *data = ir_native_elements(&b, storage, r->item->ty);
    IrValue *value = r->ascending ? lo : r->item;
    if (!r->ascending && value->block == call->block) {
        const IrInst *literal = value->def->operands[0]->def;
        IrValue *constant = irb_inst(&b, IR_INTEGER_LITERAL_OP, NULL, 0, &literal->at, NULL, 0)->results[0];
        value = irb_struct(&b, value->ty, &constant, 1);
    }
    ir_array_fill(&b, irb_index_addr(&b, data, old), value, r->ascending, n, done);
    irb_at(&b, done);
    IrValue *length = binary(&b, "add_Int64", i64, old, n);
    irb_store(&b, length, ir_native_count(&b, storage), IR_F_TRIVIAL);
    irb_end_access(&b, dst);
    irb_br(&b, r->exit, NULL, 0);
}

bool ir_array_append_run(IrModule *m, IrInst *call) {
    IrBlock *body = call->block;
    IrFunc *f = body->func;
    if (body->last->op != IR_BR_OP || !f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE ||
        body->last->at.succs[0].block->last->op != IR_SWITCH_ENUM_OP) return false;
    Run r = {.header = body->last->at.succs[0].block};
    ir_preds(f);
    if (!append_only(m, call, &r) || !counted(m, call, &r)) return false;
    r.local = ir_array_private_growth(f, call, call->operands[2], false);
    if (r.local && !ir_array_method(m, DCL_K_ARRAY_RESERVE_APPEND, r.item->ty, &r.reserve)) return false;
    emit(m, call, &r);
    return true;
}

/* Test both the signed range and the storage limit. A nonempty signed
 * interval may have a distance that does not fit in a signed word. */
IrValue *ir_array_run_extent(IrB *b, IrValue *lo, IrValue *hi, IrValue *count, IrValue **total) {
    const Ty *i64 = lo->ty, *bit = ty_builtin(b->m->cx, "Int1");
    IrValue *zero = irb_int(b, i64, 0);
    IrValue *n = binary(b, "sub_Int64", i64, hi, lo);
    IrValue *live = binary(b, "cmp_slt_Int64", bit, lo, hi);
    IrValue *valid = binary(b, "and_Int1", bit, live, binary(b, "cmp_sgt_Int64", bit, n, zero));
    const Ty *pair = ty_tuple(b->m->cx, (TyElem[]){{.type = i64}, {.type = bit}}, 2);
    IrValue *mul = irb_builtin(b, "smul_with_overflow_Int64", NULL, pair,
                               (IrValue *[]){n, count, irb_int(b, bit, 0)}, 3);
    *total = irb_elem(b, mul, 0);
    IrValue *exact = binary(b, "xor_Int1", bit, irb_elem(b, mul, 1), irb_int(b, bit, 1));
    IrValue *limit = irb_int(b, i64, (INT64_MAX - 64) / 8);
    IrValue *fits = binary(b, "cmp_ule_Int64", bit, *total, limit);
    valid = binary(b, "and_Int1", bit, valid, binary(b, "cmp_sgt_Int64", bit, count, zero));
    return binary(b, "and_Int1", bit, valid, binary(b, "and_Int1", bit, exact, fits));
}

/* A repeated append of the same trivial collection can reserve its
 * total extent once. Require a destination with unobservable capacity.
 * Keep each original batch and skip the hint for inexact sizes. */
bool ir_array_reserve_run(IrModule *m, IrInst *call, IrValue *dst, IrValue *src,
                          const DclList *fields, const IrArrayMethod *reserve) {
    IrBlock *body = call->block;
    IrFunc *f = body->func;
    if (!f->sig || f->sig->async || f->sig->coro != IR_CORO_NONE || body->last->op != IR_BR_OP ||
        body->last->at.succs[0].block->last->op != IR_SWITCH_ENUM_OP ||
        body->params.count != 1 || body->params.items[0]->is_addr ||
        !dcl_is_known(m->cx, ty_decl(body->params.items[0]->ty), DCL_K_INT) ||
        !dst->def || dst->def->op != IR_BEGIN_ACCESS_OP || dst->def->block != body ||
        dst->def->at.number != IR_ACCESS_MODIFY || dst->def->at.flags ||
        !wraps(dst->ty, body->params.items[0]->ty) || (fields->count != 2 && fields->count != 3) ||
        !ir_array_private_growth(f, call, dst, false)) return false;
    Run r = {.header = body->last->at.succs[0].block, .array = dst->def->operands[0],
             .item = body->params.items[0]};
    const IrInst *store = ir_sequence_writer(call, src);
    if (!store || store->op != IR_STORE_OP || store->at.flags != IR_F_TRIVIAL ||
        store->operands[1] != src || src->uses != 3 || !unary(call->next, IR_DEALLOC_STACK_OP, src) ||
        !unary(call->next->next, IR_END_ACCESS_OP, dst) || call->next->next->next != body->last)
        return false;
    IrValue *source = store->operands[0];
    if (source->is_addr || source->own != IR_NONE || source->block == body ||
        source->block == r.header) return false;
    for (IrInst *i = body->first; i != call; i = i->next)
        if (i != dst->def && i != src->def && i != store && i->op != IR_METATYPE_OP &&
            i->op != IR_FUNCTION_REF_OP) return false;
    ir_preds(f);
    if (body->preds.count != 1 || !counted(m, call, &r)) return false;

    IrB b = {.m = m, .f = f, .loc = call->loc, .scope = call->scope, .block = r.pre};
    IrBlock *hint = irb_block(&b), *enter = irb_block(&b);
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    ir_remove(r.pre->last);
    IrValue *lo = irb_field(&b, irb_field(&b, r.range, r.lo), r.word);
    IrValue *hi = irb_field(&b, irb_field(&b, r.range, r.hi), r.word);
    IrValue *step_ok = NULL;
    IrValue *count = irb_field(&b, irb_field(&b, source, fields->items[0]), r.word);
    if (fields->count == 3) {
        IrValue *end = irb_field(&b, irb_field(&b, source, fields->items[1]), r.word);
        IrValue *step = irb_field(&b, irb_field(&b, source, fields->items[2]), r.word);
        IrValue *unit = binary(&b, "cmp_eq_Int64", bit, step, irb_int(&b, i64, 1));
        IrValue *up = binary(&b, "cmp_slt_Int64", bit, count, end);
        step_ok = binary(&b, "and_Int1", bit, unit, up);
        count = binary(&b, "sub_Int64", i64, end, count);
    }
    IrValue *total;
    IrValue *valid = ir_array_run_extent(&b, lo, hi, count, &total);
    if (step_ok) valid = binary(&b, "and_Int1", bit, valid, step_ok);
    irb_cond_br(&b, valid, hint, enter);
    irb_at(&b, hint);
    IrValue *access = irb_begin_access(&b, r.array, IR_ACCESS_MODIFY, false);
    ir_array_reserve(&b, reserve, access, total);
    irb_end_access(&b, access);
    irb_br(&b, enter, NULL, 0);
    irb_at(&b, enter);
    irb_br(&b, r.header, NULL, 0);
    return true;
}
