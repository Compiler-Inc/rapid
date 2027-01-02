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
    bool bytes, sliced;
    IrInst *take, *write;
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

/* Match a direct assignment back to the local from which the map
 * operand was copied. No call or user access can intervene while the
 * local is temporarily moved into the argument slot. */
static bool update(IrModule *m, IrInst *call, Collect *p) {
    IrValue *src = p->source, *result = call->results[0];
    const IrInst *store = ir_sequence_writer(call, src);
    if (result->uses != 1 || src->uses != 4 || !store || store->op != IR_STORE_OP ||
        store->operands[1] != src || store->at.flags != IR_F_INIT) return false;
    IrInst *take = store->operands[0]->def;
    if (!take || take->block != call->block || ir_array_copy_access(take->prev, 1) != take) return false;
    for (IrInst *i = take->next->next; i != call; i = i->next)
        if (!i || (i != store && i->op != IR_FUNCTION_REF_OP && i->op != IR_THIN_TO_THICK_OP &&
                   i->op != IR_ALLOC_STACK_OP)) return false;

    IrInst *drop = call->next;
    if (!drop || drop->op != IR_DESTROY_ADDR_OP || drop->operands[0] != src ||
        !drop->next || drop->next->op != IR_DEALLOC_STACK_OP || drop->next->operands[0] != src)
        return false;
    IrInst *pop = drop->next->next;
    if (!pop || pop->op != IR_DEALLOC_STACK_OP || pop->operands[0] != call->operands[1]) return false;
    IrInst *write = pop->next;
    if (!write || write->op != IR_BEGIN_ACCESS_OP || write->at.flags ||
        write->at.number != IR_ACCESS_MODIFY || write->operands[0] != take->prev->operands[0] ||
        write->results[0]->uses != 2 || !write->next || write->next->op != IR_STORE_OP ||
        write->next->operands[0] != result || write->next->operands[1] != write->results[0] ||
        write->next->at.flags != IR_F_ASSIGN || !write->next->next ||
        write->next->next->op != IR_END_ACCESS_OP || write->next->next->operands[0] != write->results[0])
        return false;
    if (!ir_array_private_update(m->cx, take->prev, write, p->transform, p->element)) return false;
    p->take = take;
    p->write = write;
    return true;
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
    if (!p->source->is_addr || !ty_is(source, TY_NOMINAL) ||
        !ty_is(array, TY_NOMINAL) || array->as.nominal.arg_count != 1 ||
        !dcl_is_known(cx, ty_decl(array), DCL_K_ARRAY) || ty_is_dependent(array) || ty_is_dependent(source))
        return false;
    p->element = array->as.nominal.args[0];
    if (map && ir_text_byte_view(cx, source, &p->sliced)) {
        const Dcl *byte = dcl_known(cx, DCL_K_UINT8);
        if (!byte) return false;
        p->input = ty_nominal(cx, byte, NULL, 0);
        p->bytes = true;
    } else {
        if (source->as.nominal.arg_count != 1) return false;
        p->input = source->as.nominal.args[0];
        if (dcl_is_known(cx, ty_decl(source), DCL_K_RANGE)) {
            if (!bounds(cx, source, p)) return false;
        } else if (map && source == array) {
            if (!ir_native_array(cx, source, &p->layout)) return false;
        } else if (!map || !ty_is(p->input, TY_NOMINAL) || ty_decl(p->input)->kind != DCL_CLASS ||
                   !ir_array_layout(cx, source, &p->layout)) return false;
    }
    if (map ? !mapping(cx, call, p) : p->input != p->element) return false;
    const TlInfo *t = tl_info(cx, p->element, NULL);
    if (!t || !t->fixed || !t->is.known || !t->is.trivial ||
        !t->is.copyable || t->addressable || t->is.address_only || !t->stride || t->align > 16) return false;
    if (map && source == array && update(m, call, p)) return true;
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

/* The temporary owns the old buffer on both paths. A shared buffer still
 * uses the original collection implementation. The separate output slot
 * keeps the callback's indirect result disjoint from its borrowed input. */
static void update_buffer(IrModule *m, IrFunc *f, IrInst *call, const Collect *p, Arena *arena) {
    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    IrBlock *slow = irb_block(&b), *fast = irb_block(&b), *join = irb_block(&b);
    IrBlock *test = irb_block(&b), *body = irb_block(&b), *done = irb_block(&b);
    p->take->prev->at.number = IR_ACCESS_DEINIT;
    p->take->at.flags = IR_F_TAKE;
    p->write->at.number = IR_ACCESS_INIT;
    p->write->next->at.flags = IR_F_INIT;
    ir_sequence_split(call->next->next, join);
    ir_sequence_split(call, slow);
    IrValue *array = irb_param(&b, join, p->source->ty, false, IR_OWNED);
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    by[call->results[0]->id] = array;
    ir_replace_uses(f, by);

    IrValue *raw = p->source;
    for (unsigned k = 0; k < 3; ++k) raw = irb_field(&b, raw, p->layout.path[k]);
    IrValue *unique = irb_inst(&b, IR_IS_UNIQUE_OP, &raw, 1, NULL, NULL, 0)->results[0];
    irb_cond_br(&b, unique, fast, slow);
    irb_at(&b, slow);
    irb_br(&b, join, call->results, 1);
    irb_at(&b, fast);
    IrValue *storage = ir_native_storage(&b, p->source, &p->layout);
    IrValue *size = irb_load(&b, ir_native_count(&b, storage), IR_F_TRIVIAL);
    IrValue *data = ir_native_elements(&b, storage, p->element);
    IrValue *out = irb_alloc_stack(&b, p->element, NULL);
    IrValue *zero = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1);
    irb_br(&b, test, &zero, 1);
    irb_at(&b, test);
    IrValue *i = irb_param(&b, test, i64, false, IR_NONE);
    IrValue *more = irb_builtin(&b, "cmp_ult_Int64", NULL, bit, (IrValue *[]){i, size}, 2);
    irb_cond_br(&b, more, body, done);
    irb_at(&b, body);
    IrValue *item = irb_index_addr(&b, data, i);
    irb_apply(&b, p->transform, NULL, (IrValue *[]){out, call->operands[1], item}, 3, IR_F_NOTHROW);
    irb_store(&b, irb_load(&b, out, IR_F_TRIVIAL), item, IR_F_TRIVIAL);
    IrValue *next = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){i, one}, 2);
    irb_br(&b, test, &next, 1);
    irb_at(&b, done);
    irb_dealloc_stack(&b, out);
    IrValue *result = irb_load(&b, p->source, IR_F_TAKE);
    irb_br(&b, join, &result, 1);
}

/* Produce one element in a disjoint temporary, then combine it with
 * the carried scalar. Flagged buffers still perform the original two
 * calls, including any deferred element checks. */
static void map_fold(IrModule *m, IrFunc *f, IrInst *call, const Collect *p,
                     const IrMapReduction *fold, Arena *arena) {
    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    IrBlock *slow = irb_block(&b), *fast = irb_block(&b), *join = irb_block(&b);
    IrBlock *test = irb_block(&b), *body = irb_block(&b), *done = irb_block(&b);
    ir_sequence_split(fold->end, join);
    ir_sequence_split(call, slow);
    IrValue *result = irb_param(&b, join, p->element, false, IR_NONE);
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    by[fold->load->results[0]->id] = result;
    ir_replace_uses(f, by);

    IrValue *guard;
    IrValue *storage = ir_checked_storage(&b, p->source, &p->layout, &guard);
    irb_cond_br(&b, guard, slow, fast);
    irb_at(&b, slow);
    irb_br(&b, join, fold->load->results, 1);

    irb_at(&b, fast);
    IrValue *size = irb_load(&b, ir_native_count(&b, storage), IR_F_TRIVIAL);
    IrValue *data = ir_native_elements(&b, storage, p->input);
    IrValue *zero = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1);
    IrValue *value = irb_int(&b, i64, (int64_t)fold->initial);
    IrValue *initial = irb_struct(&b, p->element, &value, 1);
    IrValue *combine = irb_func_ref(&b, fold->combine);
    IrValue *meta = irb_metatype(&b, fold->combine->sig->params[2].ty);
    IrValue *out = irb_alloc_stack(&b, p->element, NULL);
    IrValue *seed = irb_alloc_stack(&b, p->element, NULL);
    IrValue *item = irb_alloc_stack(&b, p->element, NULL);
    irb_br(&b, test, (IrValue *[]){zero, initial}, 2);
    irb_at(&b, test);
    IrValue *i = irb_param(&b, test, i64, false, IR_NONE);
    IrValue *acc = irb_param(&b, test, p->element, false, IR_NONE);
    IrValue *more = irb_builtin(&b, "cmp_ult_Int64", NULL, bit, (IrValue *[]){i, size}, 2);
    irb_cond_br(&b, more, body, done);
    irb_at(&b, body);
    IrValue *input = irb_index_addr(&b, data, i);
    irb_apply(&b, p->transform, NULL, (IrValue *[]){item, call->operands[1], input}, 3, IR_F_NOTHROW);
    irb_store(&b, acc, seed, IR_F_TRIVIAL);
    irb_apply(&b, combine, NULL, (IrValue *[]){out, seed, item, meta}, 4, 0);
    IrValue *sum = irb_load(&b, out, IR_F_TRIVIAL);
    IrValue *next = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){i, one}, 2);
    irb_br(&b, test, (IrValue *[]){next, sum}, 2);
    irb_at(&b, done);
    irb_dealloc_stack(&b, item);
    irb_dealloc_stack(&b, seed);
    irb_dealloc_stack(&b, out);
    irb_inst(&b, IR_FIX_LIFETIME_OP, &p->source, 1, NULL, NULL, 0);
    if (call->next->op == IR_END_BORROW_OP) irb_end_borrow(&b, p->source);
    else irb_destroy_addr(&b, p->source);
    irb_dealloc_stack(&b, call->next->next->operands[0]);
    irb_dealloc_stack(&b, call->operands[1]);
    irb_br(&b, join, &acc, 1);
}

static void lower(IrModule *m, IrFunc *f, IrInst *call, const Collect *p, Arena *arena) {
    IrB b = {.m = m, .f = f, .loc = call->loc, .scope = call->scope};
    const Ty *i64 = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    const Ty *word = ty_builtin(m->cx, "Word"), *array = call->results[0]->ty;
    IrBlock *head = call->block, *fast = irb_block(&b), *slow = irb_block(&b);
    IrBlock *done = irb_block(&b), *join = irb_block(&b);
    if (p->bytes) ir_text_forward_owner(m->cx, call, p->source, p->sliced);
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
    } else if (p->bytes) {
        IrValue *ptr = ir_text_bytes(&b, p->source, p->sliced, slow, &count);
        data = irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, ptr, p->input);
        irb_br(&b, fast, NULL, 0);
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
    if (!p->transform) {
        ir_array_fill(&b, out, start, true, count, done);
        irb_at(&b, done);
    } else {
        IrBlock *test = irb_block(&b), *body = irb_block(&b);
        IrValue *temp = start ? irb_alloc_stack(&b, p->input, NULL) : NULL;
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
            irb_store(&b, irb_struct(&b, p->input, &v, 1), temp, IR_F_TRIVIAL);
        } else item = irb_index_addr(&b, data, i);
        irb_apply(&b, p->transform, NULL, (IrValue *[]){slot, call->operands[1], item}, 3, IR_F_NOTHROW);
        IrValue *next = irb_builtin(&b, "add_Int64", NULL, i64, (IrValue *[]){i, one}, 2);
        irb_br(&b, test, &next, 1);
        irb_at(&b, done);
        if (temp) irb_dealloc_stack(&b, temp);
    }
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
            IrMapReduction fold;
            if (plan.take) {
                next = i->next->next;
                update_buffer(m, f, i, &plan, arena);
            } else if (plan.transform && plan.layout.path[0] &&
                       ir_sequence_map_reduction(m->cx, i, plan.element, &fold)) {
                next = fold.end;
                map_fold(m, f, i, &plan, &fold, arena);
            } else lower(m, f, i, &plan, arena);
            ++changed;
        }
    }
    if (changed) ir_preds(f);
    return changed != 0;
}
