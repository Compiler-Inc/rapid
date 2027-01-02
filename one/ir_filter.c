/* Count a filtered sequence in one traversal if the materialized array
 * has no other consumer. The predicate can mutate captured state, so it
 * must still be called once per input, in iteration order. */
#include "ir_sequence.h"
#include "ir_opt_inlinable.h"
#include "tl.h"

typedef struct {
    IrInst *make, *get, *release;
    IrValue *source;
    const Ty *element, *index;
    const Dcl *base, *predicate, *integer, *bit, *lower, *upper;
    IrNativeArray layout;
} FilterCount;

static const IrFunc *direct(const IrInst *i) {
    if (!i || i->op != IR_APPLY_OP || i->operand_count < 2 || i->result_count != 1 ||
        i->at.flags || i->at.sig) return NULL;
    const IrInst *ref = i->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    return fn && fn->decl && fn->decl->image && !fn->is_dynamic_replaceable && !fn->spec_origin ? fn : NULL;
}

static const Dcl *scalar(OneCx *cx, const Ty *ty, DclKnown kind, const char *builtin) {
    DclList fields;
    const Dcl *d = ty_decl(ty);
    return dcl_is_known(cx, d, kind) && dcl_fields(cx, d, &fields) && fields.count == 1 &&
           tl_field_type(cx, ty, fields.items[0], NULL) == ty_builtin(cx, builtin)
         ? fields.items[0] : NULL;
}

static bool count_only(IrModule *m, IrInst *make, FilterCount *p) {
    OneCx *cx = m->cx;
    if (make->op != IR_APPLY_OP || make->operand_count != 3 || make->result_count != 1 ||
        !make->at.subs || !make->operands[1]->is_addr || make->results[0]->uses != 2) return false;
    const Ty *seq = make->operands[1]->ty;
    if (!ty_is(seq, TY_NOMINAL) || ty_is_dependent(seq) ||
        !dcl_is_known(cx, ty_decl(seq), DCL_K_LAZY_FILTER) ||
        !(ty_decl(seq)->flags & DCL_F_FROZEN)) return false;
    const IrFunc *fn = direct(make);
    if (!fn || !dcl_is_known(cx, fn->decl, DCL_K_ARRAY_FROM_SEQUENCE) ||
        fn->sig->param_count != 2 || fn->sig->params[0].conv != IR_INDIRECT_IN) return false;
    IrInst *get = make->next;
    if (get && get->op == IR_DEALLOC_STACK_OP && get->operands[0] == make->operands[1]) get = get->next;
    if (get && get->op == IR_FUNCTION_REF_OP) get = get->next;
    const IrFunc *accessor = direct(get);
    if (!accessor || get->operand_count != 2 || get->operands[1] != make->results[0] ||
        accessor->decl->kind != DCL_ACCESSOR || accessor->decl->acc != DCL_GET ||
        !dcl_is_known(cx, dcl_nominal(cx, accessor->decl), DCL_K_ARRAY) ||
        !accessor->decl->parent || !ir_array_count_semantics(cx, accessor->decl->parent) || !get->next ||
        get->next->op != IR_DESTROY_VALUE_OP || get->next->operands[0] != make->results[0])
        return false;
    const Ty *array = make->results[0]->ty;
    if (!ty_is(array, TY_NOMINAL) || array->as.nominal.arg_count != 1 ||
        !dcl_is_known(cx, ty_decl(array), DCL_K_ARRAY)) return false;
    p->make = make;
    p->get = get;
    p->release = get->next;
    p->source = make->operands[1];
    p->element = array->as.nominal.args[0];
    p->index = get->results[0]->ty;
    p->integer = scalar(cx, p->index, DCL_K_INT, "Int64");
    DclList fields;
    if (!p->integer || !dcl_fields(cx, ty_decl(seq), &fields) || fields.count != 2) return false;
    p->base = fields.items[0];
    p->predicate = fields.items[1];
    const Ty *base = tl_field_type(cx, seq, p->base, NULL);
    const Ty *callback = tl_field_type(cx, seq, p->predicate, NULL);
    if (!ty_is(callback, TY_LFUNC) || !ty_is(base, TY_NOMINAL) || base->as.nominal.arg_count != 1 ||
        base->as.nominal.args[0] != p->element) return false;
    const IrSig *sig = callback->as.lfunc;
    if (!sig || sig->rep != IR_REP_THICK || sig->async || sig->error || sig->generics ||
        sig->coro != IR_CORO_NONE || sig->param_count != 1 || sig->result_count != 1 ||
        sig->params[0].ty != p->element || sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        sig->results[0].conv != IR_OUT_TRIVIAL) return false;
    p->bit = scalar(cx, sig->results[0].ty, DCL_K_BOOL, "Int1");
    if (!p->bit) return false;
    if (dcl_is_known(cx, ty_decl(base), DCL_K_RANGE)) {
        if (p->element != p->index || !(ty_decl(base)->flags & DCL_F_FROZEN) ||
            !dcl_fields(cx, ty_decl(base), &fields) || fields.count != 2) return false;
        p->lower = fields.items[0];
        p->upper = fields.items[1];
        return tl_field_type(cx, base, p->lower, NULL) == p->index &&
               tl_field_type(cx, base, p->upper, NULL) == p->index;
    }
    if (!ir_native_array(cx, base, &p->layout)) return false;
    /* The original array keeps nested value buffers alive as well. Avoid
     * changing the lifetimes of arbitrary reference-bearing payloads. */
    const Ty *value = p->element;
    if (ty_is(value, TY_NOMINAL) && dcl_is_known(cx, ty_decl(value), DCL_K_ARRAY) &&
        value->as.nominal.arg_count == 1)
        value = value->as.nominal.args[0];
    const TlInfo *t = tl_info(cx, value, NULL);
    return t && t->is.known && t->is.trivial && t->is.copyable && !t->addressable &&
           !t->is.address_only && t->fixed && t->stride && t->align <= 16;
}

static IrValue *bound(IrB *b, const FilterCount *p, IrValue *base, const Dcl *field) {
    return irb_load(b, irb_field(b, irb_field(b, base, field), p->integer), IR_F_TRIVIAL);
}

static void lower(IrModule *m, IrFunc *f, FilterCount *p, Arena *arena) {
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    IrInst *make = p->make;
    IrB b = {.m = m, .f = f, .block = make->block, .loc = make->loc, .scope = make->scope};
    IrBlock *test = irb_block(&b), *body = irb_block(&b), *done = irb_block(&b), *join = irb_block(&b);
    ir_sequence_split(make->next, join);
    IrValue *zero = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1);
    IrValue *base = irb_field(&b, p->source, p->base);
    IrValue *fn = irb_load_borrow(&b, irb_field(&b, p->source, p->predicate));
    IrValue *lo, *end, *temp = NULL, *data = NULL;
    if (p->lower) {
        lo = bound(&b, p, base, p->lower);
        end = bound(&b, p, base, p->upper);
        temp = irb_alloc_stack(&b, p->element, NULL);
    } else {
        IrValue *storage = ir_native_storage(&b, base, &p->layout);
        lo = zero;
        end = irb_load(&b, ir_native_count(&b, storage), IR_F_TRIVIAL);
        data = ir_native_elements(&b, storage, p->element);
    }
    irb_br(&b, test, (IrValue *[]){lo, zero}, 2);
    IrValue *i = irb_param(&b, test, i64, false, IR_NONE);
    IrValue *count = irb_param(&b, test, i64, false, IR_NONE);
    irb_at(&b, test);
    IrValue *more = irb_builtin(&b, "cmp_slt_Int64", NULL, bit, (IrValue *[]){i, end}, 2);
    irb_cond_br(&b, more, body, done);
    irb_at(&b, body);
    IrValue *item = temp;
    if (temp) irb_store(&b, irb_struct(&b, p->element, &i, 1), temp, IR_F_TRIVIAL);
    else item = irb_index_addr(&b, data, i);
    IrValue *answer = irb_apply(&b, fn, NULL, &item, 1, 0);
    IrValue *flag = irb_field(&b, answer, p->bit);
    IrValue *inc = irb_builtin(&b, "zext_Int1_Int64", NULL, i64, &flag, 1);
    IrValue *sum = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){count, inc}, 2);
    if (temp) {
        IrValue *overflow = irb_builtin(&b, "cmp_slt_Int64", NULL, bit, (IrValue *[]){sum, zero}, 2);
        irb_cond_fail(&b, overflow, "arithmetic overflow");
    }
    IrValue *next = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){i, one}, 2);
    irb_br(&b, test, (IrValue *[]){next, sum}, 2);
    irb_at(&b, done);
    if (temp) irb_dealloc_stack(&b, temp);
    irb_end_borrow(&b, fn);
    irb_destroy_addr(&b, p->source);
    IrValue *result = irb_struct(&b, p->index, &count, 1);
    irb_br(&b, join, NULL, 0);
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    by[p->get->results[0]->id] = result;
    ir_replace_uses(f, by);
    ir_remove(p->release);
    ir_remove(p->get);
    ir_remove(make);
}

bool ir_sequence_filter_counts(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->generics || f->inlinable_ext) return false;
    unsigned changed = 0, count = f->blocks.count;
    for (uint32_t b = 0; b < count && changed < 8; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i && changed < 8; i = next) {
            next = i->next;
            FilterCount p = {0};
            if (!count_only(m, i, &p)) continue;
            next = p.release->next;
            lower(m, f, &p, arena);
            ++changed;
        }
    }
    if (changed) ir_preds(f);
    return changed != 0;
}
