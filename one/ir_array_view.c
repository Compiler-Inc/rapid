/*
 * Recover the element type at a lowered array storage guard. A buffer
 * containing values of struct or enum type is always native, non-null and
 * unflagged, including the shared empty buffer. A reference element can
 * have foreign storage or a deferred downcast. Leave those paths alone.
 */
#include "ir_sequence.h"
#include "ir_opt.h"
#include "ir_effects.h"
#include "ir_opt_inlinable.h"
#include "tl.h"

static bool builtin(const IrInst *i, IrBuiltin op, uint32_t count) {
    return i && i->op == IR_BUILTIN_OP && i->operand_count == count &&
           ir_find_builtin(i->at.text) == op;
}

static const Ty *array_element(OneCx *cx, const Ty *ty) {
    if (!ty_is(ty, TY_NOMINAL) || ty->as.nominal.arg_count != 1 ||
        !dcl_is_known(cx, ty_decl(ty), DCL_K_ARRAY)) return NULL;
    return ty->as.nominal.args[0];
}

static bool native_array(OneCx *cx, const Ty *ty) {
    const Ty *elem = array_element(cx, ty);
    const Dcl *d = ty_is(elem, TY_NOMINAL) ? ty_decl(elem) : NULL;
    return d && (d->kind == DCL_STRUCT || d->kind == DCL_ENUM);
}

static const IrValue *storage_array(const IrValue *v, IrOp step) {
    if (!ty_is(v->ty, TY_BUILTIN) || !sv_eq_cstr(v->ty->as.builtin, "BridgeObject")) return NULL;
    for (unsigned k = 0; k < 3; ++k) {
        if (!v->def || v->def->op != step || !v->def->at.decl || !v->def->at.decl->image) return NULL;
        v = v->def->operands[0];
    }
    return v;
}

static bool native_storage(OneCx *cx, const IrValue *bits) {
    const IrInst *i = bits->def;
    if (!i || !ty_is(bits->ty, TY_BUILTIN) ||
        !(sv_eq_cstr(bits->ty->as.builtin, "Int64") || sv_eq_cstr(bits->ty->as.builtin, "Word")))
        return false;
    const IrValue *v;
    IrOp step;
    if (builtin(i, IR_BI_BRIDGE_BITS, 1)) {
        v = i->operands[0];
        step = IR_STRUCT_EXTRACT_OP;
    } else if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TRIVIAL)) {
        /* The address form reads the same field through a word pointer. */
        const IrInst *addr = i->operands[0]->def;
        if (!addr || addr->op != IR_POINTER_TO_ADDRESS_OP) return false;
        const IrInst *ptr = addr->operands[0]->def;
        if (!ptr || ptr->op != IR_ADDRESS_TO_POINTER_OP) return false;
        v = ptr->operands[0];
        step = IR_STRUCT_ELEMENT_ADDR_OP;
    } else return false;
    const IrValue *array = storage_array(v, step);
    return array && native_array(cx, array->ty);
}

/* Only fold the complete slow-path test on the same storage word. In
 * particular this says nothing about uniqueness, capacity or bounds. */
bool ir_array_native_guard(OneCx *cx, const IrValue *cond) {
    const IrInst *join = cond->def;
    if (!builtin(join, IR_BI_OR, 2)) return false;
    const IrValue *raw = NULL, *tag = NULL;
    for (unsigned j = 0; j < 2; ++j) {
        const IrInst *c = join->operands[j]->def;
        uint64_t rhs;
        if (!builtin(c, IR_BI_CMP, 2) || !ir_opt_integer_literal(c->operands[1], &rhs, NULL) || rhs)
            return false;
        if (sv_starts_with_cstr(c->at.text, "cmp_eq_")) raw = c->operands[0];
        if (sv_starts_with_cstr(c->at.text, "cmp_ne_")) tag = c->operands[0];
    }
    uint64_t mask;
    return raw && tag && builtin(tag->def, IR_BI_AND, 2) && tag->def->operands[0] == raw &&
           ir_opt_integer_literal(tag->def->operands[1], &mask, NULL) &&
           (mask == UINT64_C(0xc000000000000001) || mask == UINT64_C(0xc000000000000000)) &&
           native_storage(cx, raw);
}

static bool uses_one(const IrInst *i, IrOp op, const IrValue *v) {
    return i && i->op == op && i->operand_count == 1 && i->operands[0] == v;
}

bool ir_native_array(OneCx *cx, const Ty *ty, IrNativeArray *layout) {
    return native_array(cx, ty) && ir_array_layout(cx, ty, layout);
}

bool ir_array_layout(OneCx *cx, const Ty *ty, IrNativeArray *layout) {
    if (!array_element(cx, ty) || !ty_known(ty) || ty_is_dependent(ty)) return false;
    const TlInfo *word = tl_info(cx, ty_builtin(cx, "Word"), NULL);
    if (!word || !word->is.known || !word->fixed || word->size != 8) return false;
    for (unsigned k = 0; k < 3; ++k) {
        DclList fields;
        if (!ty_is(ty, TY_NOMINAL) || ty_decl(ty)->kind != DCL_STRUCT ||
            !dcl_fields(cx, ty_decl(ty), &fields) || fields.count != 1) return false;
        layout->path[k] = fields.items[0];
        ty = tl_field_type(cx, ty, fields.items[0], NULL);
    }
    return ty == ty_builtin(cx, "BridgeObject");
}

IrValue *ir_native_storage(IrB *b, IrValue *array, const IrNativeArray *layout) {
    return ir_checked_storage(b, array, layout, NULL);
}

IrValue *ir_checked_storage(IrB *b, IrValue *array, const IrNativeArray *layout, IrValue **slow) {
    IrValue *raw = array;
    for (unsigned k = 0; k < 3; ++k) raw = irb_field(b, raw, layout->path[k]);
    if (array->is_addr) raw = irb_load_borrow(b, raw);
    const Ty *word = ty_builtin(b->m->cx, "Word");
    IrValue *bits = irb_builtin(b, "castBitPatternFromBridgeObject", NULL, word, &raw, 1);
    if (array->is_addr) irb_end_borrow(b, raw);
    IrValue *mask = irb_int(b, word, 0x0FFFFFFFFFFFFFF8LL);
    IrValue *base = irb_builtin(b, "and_Word", NULL, word, (IrValue *[]){bits, mask}, 2);
    if (slow) {
        /* Only an unflagged, non-null native pointer can be used directly.
         * A flagged buffer may still require a checked element cast. */
        const Ty *bit = ty_builtin(b->m->cx, "Int1");
        IrValue *zero = irb_int(b, word, 0);
        IrValue *tag = irb_builtin(b, "cmp_ne_Word", NULL, bit, (IrValue *[]){bits, base}, 2);
        IrValue *nil = irb_builtin(b, "cmp_eq_Word", NULL, bit, (IrValue *[]){bits, zero}, 2);
        *slow = irb_builtin(b, "or_Int1", NULL, bit, (IrValue *[]){tag, nil}, 2);
    }
    return irb_builtin(b, "inttoptr_Word", NULL, ty_builtin(b->m->cx, "RawPointer"), &base, 1);
}

static IrValue *native_address(IrB *b, IrValue *base, uint32_t bytes, const Ty *ty) {
    IrValue *off = irb_int(b, ty_builtin(b->m->cx, "Word"), bytes);
    IrValue *ptr = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){base, off}, 2,
                            NULL, NULL, 0)->results[0];
    return irb_cast(b, IR_POINTER_TO_ADDRESS_OP, ptr, ty);
}

/* Two heap words followed by count and capacity. */
IrValue *ir_native_count(IrB *b, IrValue *storage) {
    return native_address(b, storage, 16, ty_builtin(b->m->cx, "Int64"));
}

IrValue *ir_native_capacity(IrB *b, IrValue *storage) {
    const Ty *i64 = ty_builtin(b->m->cx, "Int64");
    IrValue *bits = irb_load(b, native_address(b, storage, 24, i64), IR_F_TRIVIAL);
    IrValue *one = irb_int(b, i64, 1);
    return irb_builtin(b, "lshr_Int64", NULL, i64, (IrValue *[]){bits, one}, 2);
}

IrValue *ir_native_elements(IrB *b, IrValue *storage, const Ty *element) {
    return native_address(b, storage, 32, element);
}

/* A count can be reached through an index accessor, without ever making
 * a direct call to the count getter. Specialize the annotated forwarding
 * method while its concrete argument and buffer projection are explicit.
 * Keep the guaranteed array alive for the entire header read. */
bool ir_array_specialize_count(IrModule *m, IrFunc *f) {
    OneCx *cx = m->cx;
    const IrSig *sig = f->sig;
    if (!f->spec_origin || !f->spec_origin->inlinable_ext || !f->decl || !f->decl->image ||
        f->linkage != IR_PRIVATE || f->file_bound || f->is_dynamic_replaceable || f->generics ||
        f->context || f->defers.count || f->blocks.count != 1 || !sig || sig->generics ||
        sig->async || sig->error || sig->coro != IR_CORO_NONE || sig->param_count != 1 ||
        sig->params[0].conv != IR_IN_GUARANTEED || sig->result_count != 1 ||
        sig->results[0].conv != IR_OUT_TRIVIAL || !ir_opt_module_mode(cx) ||
        cx->options->optimize != ONE_LEVEL_SPEED || cx->options->debug_variables) return false;

    const Ty *ty = sig->params[0].ty, *result = sig->results[0].ty;
    if (!native_array(cx, ty) || !ty_known(ty) || ty_is_dependent(ty) ||
        !ty_is(result, TY_NOMINAL) || !dcl_is_known(cx, ty_decl(result), DCL_K_INT) ||
        !ir_array_count_semantics(cx, f->decl) || dcl_nominal(cx, f->decl) != ty_decl(ty)) return false;
    IrBlock *bb = f->blocks.items[0];
    IrInst *field = bb->first;
    if (bb->params.count != 1 || !uses_one(field, IR_STRUCT_EXTRACT_OP, bb->params.items[0]))
        return false;
    IrInst *call = field->next;
    while (call && call->op == IR_FUNCTION_REF_OP) call = call->next;
    if (!call || call->op != IR_APPLY_OP || call->operand_count != 2 || call->result_count != 1 ||
        call->operands[1] != field->results[0] || !call->operands[0]->def ||
        call->operands[0]->def->op != IR_FUNCTION_REF_OP || call->next != bb->last ||
        !uses_one(bb->last, IR_RETURN_OP, call->results[0])) return false;

    IrNativeArray layout;
    DclList fields;
    if (!ir_native_array(cx, ty, &layout) || layout.path[0] != field->at.decl ||
        !dcl_fields(cx, ty_decl(result), &fields) || fields.count != 1 ||
        tl_field_type(cx, result, fields.items[0], NULL) != ty_builtin(cx, "Int64")) return false;

    while (bb->last) ir_remove(bb->last);
    IrB b = { .m = m, .f = f, .block = bb, .implicit = true };
    IrValue *storage = ir_native_storage(&b, bb->params.items[0], &layout);
    IrValue *count = irb_load(&b, ir_native_count(&b, storage), IR_F_TRIVIAL);
    irb_return(&b, irb_struct(&b, result, &count, 1));
    return true;
}

/* Some indirect receivers have an extra owned snapshot around the
 * getter. The guaranteed source stays live throughout this exact read
 * and there are no intervening mutations or arbitrary calls. */
static void drop_endpoint_snapshot(IrInst *call, IrValue *array, IrValue *out) {
    IrInst *slot = out->def;
    if (!slot || slot->op != IR_ALLOC_STACK_OP || slot != call->prev || out->uses != 3 ||
        !slot->prev || slot->prev != call->operands[0]->def) return;
    IrInst *copy = slot->prev->prev, *read = call->next;
    if (!copy || copy->op != IR_LOAD_OP || copy->at.flags != IR_F_COPY ||
        copy->operands[0] != array || copy->results[0]->uses != 1 ||
        !uses_one(read, IR_LOAD_OP, out) || read->at.flags != IR_F_TRIVIAL ||
        !uses_one(read->next, IR_DEALLOC_STACK_OP, out) ||
        !uses_one(read->next->next, IR_DESTROY_VALUE_OP, copy->results[0])) return;
    ir_remove(read->next->next);
    ir_remove(copy);
}

/* Project the first or last element of a native array into the result
 * slot. Both optional cases are part of the original getter's contract. */
static bool endpoint(IrModule *m, IrFunc *f, IrInst *call) {
    if (call->op != IR_APPLY_OP || call->operand_count != 3 || call->result_count ||
        !call->at.subs || call->at.flags || call->at.sig) return false;
    IrValue *out = call->operands[1], *array = call->operands[2];
    OneCx *cx = m->cx;
    if (!out->is_addr || !array->is_addr || !ty_is(out->ty, TY_NOMINAL) ||
        !dcl_is_known(cx, ty_decl(out->ty), DCL_K_OPTIONAL) || out->ty->as.nominal.arg_count != 1)
        return false;
    const IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || fn->spec_origin || fn->is_dynamic_replaceable || !fn->decl || !fn->decl->image ||
        fn->decl->kind != DCL_ACCESSOR || fn->decl->acc != DCL_GET ||
        fn->sig->param_count != 1 || fn->sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        fn->sig->result_count != 1 || fn->sig->results[0].conv != IR_INDIRECT_OUT) return false;
    const Dcl *property = fn->decl->parent;
    bool last = dcl_is_known(cx, property, DCL_K_COLLECTION_LAST);
    if (!last && !dcl_is_known(cx, property, DCL_K_COLLECTION_FIRST)) return false;
    IrNativeArray layout;
    if (!ir_native_array(cx, array->ty, &layout)) return false;
    const Ty *element = array_element(cx, array->ty);
    if (element != out->ty->as.nominal.args[0]) return false;
    const TlInfo *t = tl_info(cx, element, NULL);
    if (!t || !t->is.known || !t->is.trivial || !t->is.copyable || t->is.address_only ||
        !t->fixed || !t->stride || t->align > 16 || t->addressable) return false;
    DclList cases;
    if (!dcl_cases(cx, ty_decl(out->ty), &cases) || cases.count != 2) return false;
    const Dcl *some = NULL, *none = NULL;
    for (unsigned k = 0; k < 2; ++k) {
        const DclParam *params;
        uint32_t count;
        if (!dcl_params(cx, cases.items[k], &params, &count)) return false;
        if (count == 1) some = cases.items[k];
        if (!count) none = cases.items[k];
    }
    if (!some || !none) return false;

    drop_endpoint_snapshot(call, array, out);
    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    IrBlock *hit = irb_block(&b), *empty = irb_block(&b), *join = irb_block(&b);
    ir_sequence_split(call->next, join);
    ir_remove(call);
    const Ty *i64 = ty_builtin(cx, "Int64");
    IrValue *storage = ir_native_storage(&b, array, &layout);
    IrValue *n = irb_load(&b, ir_native_count(&b, storage), IR_F_TRIVIAL);
    IrValue *zero = irb_int(&b, i64, 0);
    IrValue *has = irb_builtin(&b, "cmp_ne_Int64", NULL, ty_builtin(cx, "Int1"),
                               (IrValue *[]){n, zero}, 2);
    irb_cond_br(&b, has, hit, empty);
    irb_at(&b, hit);
    IrValue *slot = ir_native_elements(&b, storage, element);
    if (last) {
        IrValue *one = irb_int(&b, i64, 1);
        IrValue *index = irb_builtin(&b, "sub_Int64", NULL, i64, (IrValue *[]){n, one}, 2);
        slot = irb_index_addr(&b, slot, index);
    }
    IrValue *value = irb_load(&b, slot, IR_F_TRIVIAL);
    irb_store(&b, irb_enum(&b, out->ty, some, value), out, IR_F_INIT);
    irb_br(&b, join, NULL, 0);
    irb_at(&b, empty);
    irb_store(&b, irb_enum(&b, out->ty, none, NULL), out, IR_F_INIT);
    irb_br(&b, join, NULL, 0);
    return true;
}

bool ir_array_endpoints(IrModule *m, IrFunc *f) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->generics || f->inlinable_ext) return false;
    unsigned changed = 0, count = f->blocks.count;
    for (uint32_t b = 0; b < count && changed < 16; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i && changed < 16; i = next) {
            next = i->next;
            if (endpoint(m, f, i)) ++changed;
        }
    }
    if (changed) ir_preds(f);
    return changed != 0;
}

static void change_operand(IrInst *inst, uint32_t n, IrValue *v) {
    --inst->operands[n]->uses;
    inst->operands[n] = v;
    ++v->uses;
}

/* A guaranteed reference can be cast without building, taking and
 * destroying an owned one-field value around the cast. Only do this
 * for a closed, read-only projection down to a trivial load. */
static bool borrow_cast(OneCx *cx, IrInst *copy, const bool *pinned) {
    IrValue *raw = copy->operands[0];
    const IrValue *array = storage_array(raw, IR_STRUCT_EXTRACT_OP);
    if (raw->own != IR_GUARANTEED || !array || !array_element(cx, array->ty)) return false;
    IrInst *cast = copy->next;
    if (!uses_one(cast, IR_UNCHECKED_REF_CAST_OP, copy->results[0]) ||
        !cast->next || cast->next->op != IR_ALLOC_STACK_OP) return false;
    IrValue *obj = cast->results[0], *slot = cast->next->results[0];
    IrInst *field = cast->next->next;
    if (!uses_one(field, IR_STRUCT_ELEMENT_ADDR_OP, slot)) return false;
    const Dcl *d = ty_is(slot->ty, TY_NOMINAL) ? ty_decl(slot->ty) : NULL;
    DclList fields;
    if (!d || d->kind != DCL_STRUCT || (d->flags & (DCL_F_NONCOPYABLE | DCL_F_RAW_LAYOUT)) ||
        !dcl_fields(cx, d, &fields) || fields.count != 1 || fields.items[0] != field->at.decl ||
        !ty_is(obj->ty, TY_NOMINAL) || !ty_decl(obj->ty) || ty_decl(obj->ty)->kind != DCL_CLASS) return false;
    IrInst *store = field->next;
    if (!store || store->op != IR_STORE_OP || !(store->at.flags & IR_F_INIT) ||
        store->operands[0] != obj || store->operands[1] != field->results[0]) return false;
    IrInst *take = store->next;
    if (!uses_one(take, IR_LOAD_OP, slot) || !(take->at.flags & IR_F_TAKE) ||
        !uses_one(take->next, IR_DEALLOC_STACK_OP, slot)) return false;
    IrInst *record = take->next->next;
    if (!uses_one(record, IR_BEGIN_BORROW_OP, take->results[0]) ||
        !uses_one(record->next, IR_STRUCT_EXTRACT_OP, record->results[0]) ||
        record->next->at.decl != field->at.decl) return false;
    IrInst *owner = record->next->next;
    if (!uses_one(owner, IR_BEGIN_BORROW_OP, record->next->results[0]) ||
        owner->results[0]->ty != obj->ty ||
        !uses_one(owner->next, IR_REF_ELEMENT_ADDR_OP, owner->results[0])) return false;
    IrInst *proj = owner->next, *p = proj;
    while (uses_one(p->next, IR_STRUCT_ELEMENT_ADDR_OP, p->results[0])) p = p->next;
    IrInst *load = p->next;
    if (!uses_one(load, IR_LOAD_OP, p->results[0]) || !(load->at.flags & IR_F_TRIVIAL) ||
        !uses_one(load->next, IR_END_BORROW_OP, owner->results[0]) ||
        !uses_one(load->next->next, IR_END_BORROW_OP, record->results[0]) ||
        !uses_one(load->next->next->next, IR_DESTROY_VALUE_OP, take->results[0])) return false;
    /* Count every use, including the two nested borrow ends. */
    for (p = copy; p != load; p = p->next) {
        if (!p->result_count) continue;
        IrValue *v = p->results[0];
        uint32_t needed = p == slot->def ? 3 : (p == take || p == record || p == owner) ? 2 : 1;
        if (v->uses != needed || pinned[v->id]) return false;
    }
    change_operand(cast, 0, raw);
    obj->own = IR_GUARANTEED;
    change_operand(proj, 0, obj);
    ir_remove(load->next->next->next);
    ir_remove(load->next->next);
    ir_remove(load->next);
    while (proj->prev != cast) ir_remove(proj->prev);
    ir_remove(copy);
    return true;
}

/* Stay on a straight read-only path. An unknown call, mutation, end of
 * another scope or escaping use of a temporary stops forwarding. */
static bool view_read(const IrInst *i) {
    switch (i->op) {
    case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP:
    case IR_INDEX_RAW_POINTER_OP: case IR_POINTER_TO_ADDRESS_OP:
    case IR_REF_ELEMENT_ADDR_OP: case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_INDEX_ADDR_OP: case IR_INTEGER_LITERAL_OP: case IR_COND_FAIL_OP:
        return true;
    case IR_UNCHECKED_REF_CAST_OP:
        return i->results[0]->own == IR_GUARANTEED;
    case IR_STRUCT_OP:
        return i->results[0]->own == IR_NONE;
    case IR_LOAD_OP:
        return i->at.flags & IR_F_TRIVIAL;
    case IR_BUILTIN_OP:
        return ir_effects_builtin(i) == IR_EFF_NONE;
    default:
        return false;
    }
}

static bool stack_view(const IrValue *v, const bool *pinned, const IrBlock *bb) {
    return v->def && v->def->op == IR_ALLOC_STACK_OP && v->def->block == bb &&
           !pinned[v->id] && (v->uses == 3 || v->uses == 4);
}

/* Check the provenance of the element address before extending the
 * containing array's borrow. Keep the original offset and bounds check. */
static bool indexed_by(const IrValue *addr, const IrValue *owner) {
    const IrInst *i = addr->def;
    if (!i || i->op != IR_INDEX_ADDR_OP) return false;
    i = i->operands[0]->def;
    if (!i || i->op != IR_POINTER_TO_ADDRESS_OP) return false;
    i = i->operands[0]->def;
    if (!i || i->op != IR_INDEX_RAW_POINTER_OP) return false;
    i = i->operands[0]->def;
    if (!builtin(i, IR_BI_INT_TO_PTR, 1)) return false;
    i = i->operands[0]->def;
    if (!builtin(i, IR_BI_AND, 2)) return false;
    i = i->operands[0]->def;
    return builtin(i, IR_BI_BRIDGE_BITS, 1) && storage_array(i->operands[0], IR_STRUCT_EXTRACT_OP) == owner;
}

/* An unwrap may separate either the read or its cleanup from the copy.
 * Follow only a single-entry continuation of a trivial switch whose other
 * edge traps. The caller must keep the original storage alive on both. */
static IrInst *past_guard(IrInst *i, IrInst **failure) {
    if (!i || i->op != IR_SWITCH_ENUM_OP || i->at.succ_count != 2 || i->operand_count != 1 ||
        i->operands[0]->own != IR_NONE || i->operands[0]->is_addr) return i;
    for (unsigned j = 0; j < 2; ++j) {
        IrBlock *bad = i->at.succs[j].block, *ok = i->at.succs[1 - j].block;
        if (bad->preds.count != 1 || ok->preds.count != 1 || bad->last->op != IR_UNREACHABLE_OP ||
            bad == ok || ok == i->block || bad == i->block) continue;
        if (failure) *failure = bad->first;
        return ok->first;
    }
    return i;
}

static bool caller_keeps_alive(IrFunc *f, const IrValue *v) {
    while (v->def && v->def->op == IR_STRUCT_ELEMENT_ADDR_OP) v = v->def->operands[0];
    return !v->def && v->is_addr && v->block == f->blocks.items[0] && f->sig &&
           v->index < f->sig->param_count && f->sig->params[v->index].conv == IR_INDIRECT_IN_GUARANTEED;
}

/* Keep a bounded set of destruction sites. A read can be followed by an
 * early exit or a loop skipping empty buffers. Every normal path must
 * stay inside the checked region until it disposes of the local copy. */
typedef struct ViewRange {
    IrInst *dead[4], *failure;
    uint32_t count;
} ViewRange;

static const IrValue *field_base(const IrValue *v) {
    while (v->def && v->def->op == IR_STRUCT_ELEMENT_ADDR_OP) v = v->def->operands[0];
    return v;
}

/* The only nontrivial payload must be a native array. Copy and destruction
 * of this aggregate cannot invoke a user-defined operation on the fields. */
static bool array_record(OneCx *cx, const Ty *ty) {
    for (unsigned depth = 0; depth < 4; ++depth) {
        if (native_array(cx, ty)) return true;
        if (!ty_is(ty, TY_NOMINAL) || !ty_known(ty) || ty_is_dependent(ty)) return false;
        const Dcl *d = ty_decl(ty);
        DclList fields;
        if (!d || !d->image || d->kind != DCL_STRUCT || !(d->flags & DCL_F_FROZEN) ||
            !dcl_fields(cx, d, &fields) || !fields.count || fields.count > 8) return false;
        const TlInfo *t = tl_info(cx, ty, NULL);
        if (!t->is.known || !t->is.copyable || !t->fixed || !t->takable || t->addressable ||
            t->raw_layout) return false;
        const Ty *nested = NULL;
        for (uint32_t j = 0; j < fields.count; ++j) {
            const Ty *field = tl_field_type(cx, ty, fields.items[j], NULL);
            if (!ty_known(field)) return false;
            TlClass c = tl_class(cx, field, NULL);
            if (!c.known || (!c.trivial && nested)) return false;
            if (!c.trivial) nested = field;
        }
        if (!nested) return false;
        ty = nested;
    }
    return false;
}

/* Address-based header loads may use a bitwise word view of the bridge
 * field. No other use of the pointer, including observing its identity,
 * is allowed. */
static IrInst *word_read(IrInst *cast) {
    if (!cast || cast->op != IR_ADDRESS_TO_POINTER_OP || cast->results[0]->uses != 1 ||
        !uses_one(cast->next, IR_POINTER_TO_ADDRESS_OP, cast->results[0])) return NULL;
    IrValue *word = cast->next->results[0];
    IrInst *load = cast->next->next;
    if (word->uses != 1 || !ty_is(word->ty, TY_BUILTIN) || !sv_eq_cstr(word->ty->as.builtin, "Word") ||
        !uses_one(load, IR_LOAD_OP, word) || !(load->at.flags & IR_F_TRIVIAL)) return NULL;
    return load;
}

static bool read_range(IrInst *start, IrValue *slot, IrValue *source, IrValue *leaf, ViewRange *r) {
    const IrValue *base = field_base(source);
    if (!base->def) return false;
    const IrValue *storage = base->def->op == IR_STORE_BORROW_OP ? base->def->operands[1] : base;
    if (!storage->def || storage->def->op != IR_ALLOC_STACK_OP || storage == slot) return false;
    const IrValue *borrowed = base == storage ? source : storage;
    IrBlock *blocks[16] = { start->block };
    uint32_t count = 1, reads = 0, budget = 256;
    for (uint32_t b = 0; b < count; ++b) {
        for (IrInst *i = b ? blocks[b]->first : start; i; i = i->next) {
            if (!budget--) return false;
            if (uses_one(i, IR_DESTROY_ADDR_OP, slot)) {
                if (r->count == 4 || !uses_one(i->next, IR_DEALLOC_STACK_OP, slot)) return false;
                r->dead[r->count++] = i;
                break;
            }
            if (ir_may_call(i)) return false;
            if (leaf && (uses_one(i, IR_LOAD_BORROW_OP, leaf) || uses_one(i, IR_LOAD_OP, leaf)))
                ++reads;
            if (view_read(i)) continue;
            switch (i->op) {
            case IR_LOAD_BORROW_OP: case IR_ALLOC_STACK_OP:
                break;
            case IR_UNCHECKED_ENUM_DATA_OP: case IR_ENUM_OP:
                if (i->results[0]->own != IR_NONE) return false;
                break;
            case IR_ADDRESS_TO_POINTER_OP:
                if (!word_read(i)) return false;
                break;
            case IR_DEALLOC_STACK_OP: case IR_END_BORROW_OP:
                if (i->operands[0] == storage || i->operands[0] == base) return false;
                break;
            case IR_STORE_OP: {
                /* In particular an iterator may update a sibling field. */
                const IrValue *dst = field_base(i->operands[1]);
                if (!(i->at.flags & IR_F_TRIVIAL) || !dst->def || dst->def->op != IR_ALLOC_STACK_OP ||
                    ir_effects_may_alias(NULL, borrowed, i->operands[1])) return false;
                break;
            }
            case IR_SWITCH_ENUM_OP:
                if (r->failure || past_guard(i, &r->failure) == i) return false;
                /* fall through */
            case IR_BR_OP: case IR_COND_BR_OP:
                for (uint32_t j = 0; j < i->at.succ_count; ++j) {
                    IrBlock *next = i->at.succs[j].block;
                    if (r->failure && r->failure->block == next) continue;
                    if (next == blocks[0]) return false;
                    uint32_t k = 1;
                    while (k < count && blocks[k] != next) ++k;
                    if (k == count) {
                        if (count == 16) return false;
                        blocks[count++] = next;
                    }
                }
                break;
            default:
                return false;
            }
        }
    }
    /* The initialization and one projection account for all remaining uses. */
    return r->count && slot->uses == 2 + 2 * r->count && (!leaf || leaf->uses == reads);
}

/* Forward either a single projection of a value wrapper, or a borrowed
 * subscript result with several mutually exclusive destruction sites. */
static bool project_view(OneCx *cx, IrInst *cp, IrValue *slot, IrInst *start, IrInst *close,
                         const bool *pinned) {
    IrValue *addr = cp->operands[0], *source = addr, *leaf = NULL;
    if (!start || !slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot->def->block != cp->block ||
        slot->uses < 4 || slot->uses > 10 || pinned[slot->id] || slot->ty != addr->ty ||
        !ty_known(addr->ty) || ty_is_dependent(addr->ty)) return false;
    IrInst *read = start, *end = NULL, *failure = NULL;
    if (!close) {
        while (read && read->op == IR_STRUCT_ELEMENT_ADDR_OP && read->operands[0] != slot)
            read = read->next;
        if (!uses_one(read, IR_STRUCT_ELEMENT_ADDR_OP, slot) || !array_record(cx, addr->ty)) return false;
        leaf = read->results[0];
        IrInst *next = read->next;
        while (leaf->uses == 1) {
            while (next && next->op == IR_ALLOC_STACK_OP) next = next->next;
            if (!uses_one(next, IR_STRUCT_ELEMENT_ADDR_OP, leaf)) break;
            leaf = next->results[0];
            next = next->next;
        }
        if (!native_array(cx, leaf->ty) &&
            (!uses_one(next, IR_LOAD_OP, leaf) || !(next->at.flags & IR_F_TRIVIAL))) return false;
    } else {
        if (!native_array(cx, addr->ty)) return false;
        source = close->operands[0]->def->operands[0];
        read = past_guard(start, &failure);
        while (read && (view_read(read) || read->op == IR_UNCHECKED_ENUM_DATA_OP) &&
               !uses_one(read, IR_STRUCT_ELEMENT_ADDR_OP, slot)) read = read->next;
        if (uses_one(read, IR_LOAD_BORROW_OP, slot)) {
            end = read->next;
            while (end && view_read(end)) end = end->next;
            if (!uses_one(end, IR_END_BORROW_OP, read->results[0])) return false;
        } else {
            IrInst *p = read;
            IrValue *v = slot;
            for (unsigned j = 0; j < 3; ++j) {
                if (!uses_one(p, IR_STRUCT_ELEMENT_ADDR_OP, v) || p->results[0]->uses != 1) return false;
                v = p->results[0];
                p = p->next;
            }
            if (storage_array(v, IR_STRUCT_ELEMENT_ADDR_OP) != slot ||
                !(end = word_read(p)) || p->operands[0] != v) return false;
        }
    }

    ViewRange r = {0};
    if (!read_range(start, slot, source, leaf, &r) || (close && failure != r.failure)) return false;
    change_operand(read, 0, addr);
    /* A guard may lead to arbitrary code before trapping. Materialize
     * the original ownership there, before ending the enclosing borrow. */
    if (r.failure)
        ir_insert_before(r.failure, IR_COPY_ADDR_OP, (IrValue *[]){addr, slot}, 2,
                         &(IrAttrs){ .flags = IR_F_INIT }, NULL, 0);
    if (close) {
        ir_insert_before(end->next, IR_END_BORROW_OP, close->operands, 1, &close->at, NULL, 0);
        if (failure) ir_insert_before(failure, IR_END_BORROW_OP, close->operands, 1, &close->at, NULL, 0);
        ir_remove(close);
    }
    for (uint32_t j = 0; j < r.count; ++j) {
        if (!r.failure) ir_remove(r.dead[j]->next);
        ir_remove(r.dead[j]);
    }
    return true;
}

static void remove_view_copy(IrInst *cp, IrInst *take, IrValue *slot) {
    if (take) {
        IrInst *alloc = take->operands[0]->def;
        ir_remove(take->next);
        ir_remove(take);
        ir_remove(cp->next);
        ir_remove(alloc);
    }
    ir_remove(cp);
    if (!slot->uses) ir_remove(slot->def);
}

/* Read an array at its original address instead of owning a temporary.
 * A subscript can materialize the load in an intermediate slot before
 * moving it into a local. Keep the enclosing loan until the last read. */
static IrInst *borrow_view(IrFunc *f, IrInst *cp, const bool *pinned) {
    OneCx *cx = f->module->cx;
    IrValue *addr = cp->operands[0], *slot;
    bool array = array_element(cx, addr->ty) != NULL;
    if (!array && cp->op != IR_COPY_ADDR_OP) return NULL;
    IrInst *start = cp->next, *close = NULL, *take = NULL;
    bool allow_guard = false;
    if (cp->op == IR_LOAD_OP) {
        if (!(cp->at.flags & IR_F_COPY) || cp->results[0]->uses != 1 || pinned[cp->results[0]->id] ||
            !start || start->op != IR_STORE_OP || !(start->at.flags & IR_F_INIT) ||
            start->operands[0] != cp->results[0]) return NULL;
        IrValue *tmp = start->operands[1];
        if (!stack_view(tmp, pinned, cp->block) || tmp->uses != 3) return NULL;
        close = start->next;
        if (!close || close->op != IR_END_BORROW_OP) return NULL;
        IrValue *owner = close->operands[0];
        if (!owner->def || owner->def->op != IR_LOAD_BORROW_OP || owner->def->block != cp->block ||
            array_element(cx, owner->ty) != addr->ty || !indexed_by(addr, owner)) return NULL;
        allow_guard = caller_keeps_alive(f, owner->def->operands[0]);
        take = close->next;
        if (!take || take->op != IR_COPY_ADDR_OP || take->operands[0] != tmp ||
            !(take->at.flags & IR_F_TAKE) || !(take->at.flags & IR_F_INIT) ||
            !uses_one(take->next, IR_DEALLOC_STACK_OP, tmp)) return NULL;
        slot = take->operands[1];
        start = take->next->next;
    } else {
        if (!(cp->at.flags & IR_F_INIT) || (cp->at.flags & IR_F_TAKE)) return NULL;
        slot = cp->operands[1];
        if (slot->uses != 4) return NULL;
    }
    if (!array || (take && slot->uses > 4)) {
        if (f->generics || cx->options->debug_variables) return NULL;
        if (!project_view(cx, cp, slot, start, close, pinned)) return NULL;
        remove_view_copy(cp, take, slot);
        return start;
    }
    if (!stack_view(slot, pinned, cp->block) || slot == addr || addr->ty != slot->ty) return NULL;
    IrInst *read = NULL, *end = NULL, *failure = NULL;
    IrInst *i = allow_guard ? past_guard(start, &failure) : start;
    if (slot->uses == 4) {
        if (!uses_one(i, IR_LOAD_BORROW_OP, slot)) return NULL;
        read = i;
        for (i = read->next; i && view_read(i); i = i->next) {}
        if (!uses_one(i, IR_END_BORROW_OP, read->results[0])) return NULL;
        end = i;
        i = i->next;
    }
    if (allow_guard && !failure) i = past_guard(i, NULL);
    while (i && view_read(i)) i = i->next;
    if (!uses_one(i, IR_DESTROY_ADDR_OP, slot)) return NULL;
    IrInst *destroy = i;
    for (i = i->next; i && view_read(i); i = i->next) {}
    if (!uses_one(i, IR_DEALLOC_STACK_OP, slot)) return NULL;
    if (read) {
        change_operand(read, 0, addr);
        if (close) {
            ir_insert_before(end->next, IR_END_BORROW_OP, close->operands, 1, &close->at, NULL, 0);
            if (failure) ir_insert_before(failure, IR_END_BORROW_OP, close->operands, 1, &close->at, NULL, 0);
            ir_remove(close);
        }
    }
    ir_remove(i);
    ir_remove(destroy);
    remove_view_copy(cp, take, slot);
    return read ? start : close;
}

bool ir_array_borrow_views(IrFunc *f, const bool *pinned) {
    bool changed = false, copies = false, nested = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i; i = next) {
            next = i->next;
            if (i->op == IR_COPY_ADDR_OP) copies = true;
            if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY)) nested = true;
            if (i->op == IR_COPY_VALUE_OP && borrow_cast(f->module->cx, i, pinned)) changed = true;
        }
    }
    if (!copies) return changed;
    ir_preds(f);
    /* Resolve inner element copies before checking the enclosing wrapper. */
    for (unsigned pass = nested ? 0 : 1; pass < 2; ++pass) {
        IrOp op = pass ? IR_COPY_ADDR_OP : IR_LOAD_OP;
        for (uint32_t b = f->blocks.count; b; --b) {
            for (IrInst *i = f->blocks.items[b - 1]->first; i; ) {
                IrInst *after = i->op == op ? borrow_view(f, i, pinned) : NULL;
                if (after) changed = true;
                i = after ? after : i->next;
            }
        }
    }
    return changed;
}
