/* Build a collection of known length directly in its final storage.
 * Keep the library path for invalid extents, flagged references and
 * transforms that can throw before the initialized prefix is complete. */
#include "ir_sequence.h"
#include "ir_opt_inlinable.h"
#include "tl.h"

typedef struct {
    IrArrayMethod allocate, reserve;
    IrValue *source, *transform;
    const Ty *input, *element;
    const Dcl *lo, *hi, *integer;
    IrNativeArray layout, result;
    uint32_t stride;
} Collect;

static bool bounds(OneCx *cx, const Ty *range, Collect *p) {
    DclList fields;
    if (!dcl_is_known(cx, ty_decl(p->input), DCL_K_INT) || !(ty_decl(range)->flags & DCL_F_FROZEN) ||
        !dcl_fields(cx, ty_decl(range), &fields) || fields.count != 2) return false;
    p->lo = fields.items[0];
    p->hi = fields.items[1];
    if (tl_field_type(cx, range, p->lo, NULL) != p->input ||
        tl_field_type(cx, range, p->hi, NULL) != p->input ||
        !dcl_fields(cx, ty_decl(p->input), &fields) || fields.count != 1) return false;
    p->integer = fields.items[0];
    return tl_field_type(cx, p->input, p->integer, NULL) == ty_builtin(cx, "Int64");
}

static bool mapping(OneCx *cx, IrInst *call, Collect *p) {
    const Ty *ty = call->operands[2]->ty;
    if (!ty_is(ty, TY_LFUNC) || !call->operands[1]->is_addr ||
        !dcl_is_known(cx, ty_decl(call->operands[1]->ty), DCL_K_NEVER)) return false;
    const IrSig *sig = ty->as.lfunc;
    p->transform = call->operands[2];
    return sig && sig->rep == IR_REP_THICK && !sig->async && !sig->generics && sig->coro == IR_CORO_NONE &&
           !sig->caller_iso && !sig->erased_iso && sig->error && sig->error->conv == IR_INDIRECT_OUT &&
           sig->error->ty == call->operands[1]->ty && sig->param_count == 1 && sig->result_count == 1 &&
           sig->params[0].ty == p->input && sig->params[0].conv == IR_INDIRECT_IN_GUARANTEED &&
           sig->results[0].ty == p->element && sig->results[0].conv == IR_INDIRECT_OUT;
}

static bool recognize(IrModule *m, IrInst *call, Collect *p) {
    if (call->op != IR_APPLY_OP || call->result_count != 1 || !call->at.subs || call->at.sig ||
        call->results[0]->own != IR_OWNED || (call->operand_count != 3 && call->operand_count != 4)) return false;
    OneCx *cx = m->cx;
    const IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || !fn->decl || !fn->decl->image || fn->is_dynamic_replaceable || !fn->sig ||
        fn->sig->param_count != 2 || fn->sig->async || fn->sig->coro != IR_CORO_NONE) return false;
    bool map = call->operand_count == 4;
    if (map) {
        if (!dcl_is_known(cx, fn->decl, DCL_K_COLLECTION_MAP) || call->at.flags != IR_F_NOTHROW ||
            fn->sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED ||
            fn->sig->params[0].conv != IR_IN_GUARANTEED) return false;
    } else if (!dcl_is_known(cx, fn->decl, DCL_K_ARRAY_FROM_SEQUENCE) || call->at.flags ||
               fn->sig->params[0].conv != IR_INDIRECT_IN) return false;
    p->source = call->operands[map ? 3 : 1];
    const Ty *source = p->source->ty, *array = call->results[0]->ty;
    if (!p->source->is_addr || !ty_is(source, TY_NOMINAL) || source->as.nominal.arg_count != 1 ||
        !ty_is(array, TY_NOMINAL) || array->as.nominal.arg_count != 1 ||
        !dcl_is_known(cx, ty_decl(array), DCL_K_ARRAY) || ty_is_dependent(array) || ty_is_dependent(source))
        return false;
    p->element = array->as.nominal.args[0];
    p->input = source->as.nominal.args[0];
    if (dcl_is_known(cx, ty_decl(source), DCL_K_RANGE)) {
        if (!bounds(cx, source, p)) return false;
    } else if (!map || !ty_is(p->input, TY_NOMINAL) || ty_decl(p->input)->kind != DCL_CLASS ||
               !ir_array_layout(cx, source, &p->layout)) return false;
    if (map ? !mapping(cx, call, p) : p->input != p->element) return false;
    const TlInfo *t = tl_info(cx, p->element, NULL);
    if (!t || !t->fixed || !t->is.known || !t->is.trivial ||
        !t->is.copyable || t->addressable || t->is.address_only || !t->stride || t->align > 16) return false;
    p->stride = t->stride;
    if (!ir_array_layout(cx, array, &p->result) ||
        !ir_array_method(m, DCL_K_ALLOC_ARRAY, p->element, &p->allocate) ||
        !ir_array_method(m, DCL_K_ARRAY_RESERVE_APPEND, p->element, &p->reserve)) return false;
    const IrSig *sig = ir_sig_subst(cx, p->allocate.fn->sig, p->allocate.subs, NULL);
    return sig && !sig->generics && sig->results[0].ty == array;
}

static IrValue *limit(IrB *b, const Collect *p, const Dcl *field) {
    IrValue *v = irb_field(b, p->source, field);
    return irb_load(b, irb_field(b, v, p->integer), IR_F_TRIVIAL);
}

static void lower(IrModule *m, IrFunc *f, IrInst *call, const Collect *p, Arena *arena) {
    IrB b = {.m = m, .f = f, .loc = call->loc, .scope = call->scope};
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    const Ty *word = ty_builtin(m->cx, "Word"), *array = call->results[0]->ty;
    IrBlock *head = call->block, *fast = irb_block(&b), *slow = irb_block(&b);
    IrBlock *test = irb_block(&b), *body = irb_block(&b), *done = irb_block(&b), *join = irb_block(&b);
    ir_sequence_split(call->next, join);
    ir_sequence_split(call, slow);
    IrValue *result = irb_param(&b, join, array, false, IR_OWNED);
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    by[call->results[0]->id] = result;
    ir_replace_uses(f, by);
    irb_at(&b, slow);
    irb_br(&b, join, call->results, 1);

    irb_at(&b, head);
    IrValue *zero = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1);
    IrValue *start = NULL, *data = NULL, *count;
    if (p->lo) {
        start = limit(&b, p, p->lo);
        IrValue *end = limit(&b, p, p->hi);
        IrValue *invalid = irb_builtin(&b, "cmp_slt_Int64", NULL, bit, (IrValue *[]){end, start}, 2);
        count = irb_builtin(&b, "sub_Int64", NULL, i64, (IrValue *[]){end, start}, 2);
        irb_cond_br(&b, invalid, slow, fast);
    } else {
        IrValue *guard;
        IrValue *storage = ir_checked_storage(&b, p->source, &p->layout, &guard);
        irb_cond_br(&b, guard, slow, fast);
        irb_at(&b, fast);
        count = irb_load(&b, ir_native_count(&b, storage), IR_F_TRIVIAL);
        data = ir_native_elements(&b, storage, p->input);
    }
    irb_at(&b, fast);
    IrBlock *fill = irb_block(&b);
    /* Unsigned comparison rejects overflowing distances and zero length.
     * Leave room for the header and never write to the empty singleton. */
    IrValue *max = irb_int(&b, i64, (INT64_MAX - 64) / p->stride);
    IrValue *last = irb_builtin(&b, "sub_Int64", NULL, i64, (IrValue *[]){count, one}, 2);
    IrValue *skip = irb_builtin(&b, "cmp_uge_Int64", NULL, bit, (IrValue *[]){last, max}, 2);
    irb_cond_br(&b, skip, slow, fill);
    irb_at(&b, fill);
    /* Reserve from empty so the library chooses the same rounded capacity
     * as the generic collection path. Publish the count only after filling. */
    IrValue *n = irb_int(&b, word, 0);
    IrValue *alloc = irb_func_ref(&b, p->allocate.fn);
    IrInst *made = irb_inst(&b, IR_APPLY_OP, (IrValue *[]){alloc, n}, 2,
                            &(IrAttrs){.subs = p->allocate.subs}, NULL, 0);
    IrValue *dst = irb_alloc_stack(&b, array, NULL);
    irb_store(&b, made->results[0], dst, IR_F_INIT);
    ir_array_reserve(&b, &p->reserve, dst, count);
    IrValue *storage = ir_native_storage(&b, dst, &p->result);
    IrValue *out = ir_native_elements(&b, storage, p->element);
    IrValue *temp = start && p->transform ? irb_alloc_stack(&b, p->input, NULL) : NULL;
    irb_br(&b, test, &zero, 1);
    IrValue *i = irb_param(&b, test, i64, false, IR_NONE);
    irb_at(&b, test);
    IrValue *more = irb_builtin(&b, "cmp_ult_Int64", NULL, bit, (IrValue *[]){i, count}, 2);
    irb_cond_br(&b, more, body, done);

    irb_at(&b, body);
    IrValue *slot = irb_index_addr(&b, out, i);
    IrValue *item = temp;
    if (start) {
        IrValue *v = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){start, i}, 2);
        irb_store(&b, irb_struct(&b, p->input, &v, 1), temp ? temp : slot, IR_F_TRIVIAL);
    } else item = irb_index_addr(&b, data, i);
    if (p->transform)
        irb_apply(&b, p->transform, NULL, (IrValue *[]){slot, call->operands[1], item}, 3, IR_F_NOTHROW);
    IrValue *next = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){i, one}, 2);
    irb_br(&b, test, &next, 1);
    irb_at(&b, done);
    if (temp) irb_dealloc_stack(&b, temp);
    if (data) irb_inst(&b, IR_FIX_LIFETIME_OP, &p->source, 1, NULL, NULL, 0);
    irb_store(&b, count, ir_native_count(&b, storage), IR_F_TRIVIAL);
    IrValue *finished = irb_load(&b, dst, IR_F_TAKE);
    irb_dealloc_stack(&b, dst);
    irb_br(&b, join, &finished, 1);
}

bool ir_array_collect(IrModule *m, IrFunc *f, Arena *arena) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->generics || f->inlinable_ext || !f->sig ||
        f->sig->async || f->sig->coro != IR_CORO_NONE) return false;
    unsigned changed = 0, count = f->blocks.count;
    for (uint32_t k = 0; k < count && changed < 8; ++k) {
        for (IrInst *i = f->blocks.items[k]->first, *next; i && changed < 8; i = next) {
            next = i->next;
            Collect plan = {0};
            if (!recognize(m, i, &plan)) continue;
            lower(m, f, i, &plan, arena);
            ++changed;
        }
    }
    if (changed) ir_preds(f);
    return changed != 0;
}
