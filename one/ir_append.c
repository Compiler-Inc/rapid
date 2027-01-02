/* Expose concrete inputs before collection calls are lowered to runtime
 * iteration. Only transform calls with the library's exact conventions. */
#include "ir_sequence.h"
#include "ir_opt.h"
#include "ir_opt_inlinable.h"
#include "sym.h"
#include "tl.h"

static const Dcl *callee(const IrInst *i) {
    if (!i || i->op != IR_APPLY_OP || !i->operand_count || i->at.flags || i->at.sig) return NULL;
    const IrInst *ref = i->operands[0]->def;
    if (!ref || ref->op != IR_FUNCTION_REF_OP || !ref->at.func) return NULL;
    const IrFunc *fn = ref->at.func;
    return fn->decl && fn->decl->image && !fn->spec_origin && !fn->is_dynamic_replaceable
         ? fn->decl : NULL;
}

static bool semantic(OneCx *cx, const Dcl *d, const char *name) {
    const StrView *tags;
    uint32_t n;
    if (!d || !dcl_semantics(cx, d, &tags, &n)) return false;
    for (uint32_t i = 0; i < n; ++i)
        if (sv_eq_cstr(tags[i], name)) return true;
    return false;
}

bool ir_array_method(IrModule *m, DclKnown op, const Ty *element, IrArrayMethod *out) {
    OneCx *cx = m->cx;
    const Dcl *decl = dcl_known(cx, op);
    const GenSig *gen;
    if (!decl || !decl->image || !dcl_sig(cx, decl, &gen) || !gen || gen->param_count != 1) return false;
    TlFuncRef ref = {.decl = decl};
    SymLink link;
    const IrSig *sig = tl_sig_of(cx, ref);
    if (!sig || sig->error || sig->async || sig->coro != IR_CORO_NONE || !sym_link(cx, ref, &link) ||
        link.defined_here || link.weak_import) return false;
    if (op == DCL_K_ARRAY_RESERVE_APPEND) {
        if (!semantic(cx, decl, "array.reserve_capacity_for_append") ||
            sig->param_count != 2 || sig->result_count || sig->params[0].conv != IR_IN_TRIVIAL ||
            !dcl_is_known(cx, ty_decl(sig->params[0].ty), DCL_K_INT) ||
            sig->params[1].conv != IR_INDIRECT_INOUT) return false;
    } else if (op != DCL_K_ALLOC_ARRAY || !semantic(cx, decl, "array.uninitialized_intrinsic") ||
               sig->param_count != 1 || sig->result_count != 2 || sig->params[0].conv != IR_IN_TRIVIAL ||
               sig->params[0].ty != ty_builtin(cx, "Word") || sig->results[0].conv != IR_OUT_OWNED ||
               sig->results[1].conv != IR_OUT_TRIVIAL || sig->results[1].ty != ty_builtin(cx, "RawPointer"))
        return false;
    const char *name = sym_func(cx, ref);
    const Substs *subs = ty_substs(cx, gen, &element, NULL);
    if (!name || !subs) return false;
    IrFunc *fn = ir_find_func(m, name);
    if (!fn) fn = ir_func(m, name, IR_EXTERNAL, sig, decl);
    if (!fn || fn->sig != sig || fn->decl != decl) return false;
    *out = (IrArrayMethod){fn, subs};
    return true;
}

static const Ty *element_type(OneCx *cx, const Ty *ty) {
    if (!ty_is(ty, TY_NOMINAL) || ty->as.nominal.arg_count != 1 ||
        !dcl_is_known(cx, ty_decl(ty), DCL_K_ARRAY)) return NULL;
    const Ty *element = ty->as.nominal.args[0];
    if (!ty_known(element) || ty_is_dependent(element)) return NULL;
    const TlInfo *t = tl_info(cx, element, NULL);
    return t && t->fixed && t->is.known && t->is.trivial && t->is.copyable &&
           !t->addressable && !t->is.address_only && t->stride && t->align <= 16 ? element : NULL;
}

static IrValue *binary(IrB *b, const char *name, const Ty *ty, IrValue *x, IrValue *y) {
    return irb_builtin(b, name, NULL, ty, (IrValue *[]){x, y}, 2);
}

void ir_array_reserve(IrB *b, const IrArrayMethod *method, IrValue *dst, IrValue *count) {
    IrValue *n = irb_struct(b, method->fn->sig->params[0].ty, &count, 1);
    irb_apply(b, irb_func_ref(b, method->fn), method->subs, (IrValue *[]){n, dst}, 2, 0);
}

const IrInst *ir_array_copy_access(const IrInst *access, unsigned uses) {
    if (!access || access->op != IR_BEGIN_ACCESS_OP || access->at.number != IR_ACCESS_READ ||
        access->at.flags || access->results[0]->uses != 2) return NULL;
    const IrInst *copy = access->next;
    if (!copy || copy->op != IR_LOAD_OP || copy->at.flags != IR_F_COPY ||
        copy->operands[0] != access->results[0] || copy->results[0]->uses != uses ||
        !copy->next || copy->next->op != IR_END_ACCESS_OP ||
        copy->next->operands[0] != access->results[0]) return NULL;
    return copy;
}

/* A read of just the count ends the extra buffer reference before any
 * other access. It observes neither capacity nor identity. */
bool ir_array_count_read(OneCx *cx, const IrInst *access) {
    const IrInst *copy = ir_array_copy_access(access, 2);
    if (!copy) return false;
    const IrInst *call = copy->next->next;
    if (call && call->op == IR_FUNCTION_REF_OP) call = call->next;
    const Dcl *d = callee(call);
    return d && d->kind == DCL_ACCESSOR && d->acc == DCL_GET && d->parent &&
           dcl_is_known(cx, dcl_nominal(cx, d), DCL_K_ARRAY) &&
           ir_array_count_semantics(cx, d->parent) && call->operand_count == 2 &&
           call->operands[1] == copy->results[0] && call->next &&
           call->next->op == IR_DESTROY_VALUE_OP && call->next->operands[0] == copy->results[0];
}

/* A local initialized from the shared empty buffer can only gain capacity
 * through this one access. Reject every use that could share the buffer.
 * A final take is safe for uniqueness but can expose capacity. Only
 * allow it when the caller preserves the original growth requests. */
bool ir_array_private_growth(IrFunc *f, IrInst *call, IrValue *dst, bool allow_take) {
    IrInst *access = dst->def;
    if (!access || access->op != IR_BEGIN_ACCESS_OP || dst->uses != 2) return false;
    IrValue *slot = access->operands[0];
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP) return false;
    IrInst *end = call->next;
    if (end && end->op == IR_DESTROY_ADDR_OP && call->operand_count == 4 &&
        end->operands[0] == call->operands[2]) end = end->next;
    while (end && end->op == IR_DEALLOC_STACK_OP) end = end->next;
    if (!end || end->op != IR_END_ACCESS_OP || end->operands[0] != dst) return false;
    bool initialized = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i == access) continue;
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                if (i->operands[k] != slot) continue;
                if (!allow_take && ir_array_count_read(f->module->cx, i)) continue;
                if (i->op == IR_DEALLOC_STACK_OP || i->op == IR_DESTROY_ADDR_OP ||
                    i->op == IR_DEBUG_VALUE_OP || (allow_take && i->op == IR_LOAD_OP && (i->at.flags & IR_F_TAKE)))
                    continue;
                if (initialized || i->op != IR_STORE_OP || k != 1 || !(i->at.flags & IR_F_INIT) ||
                    i->operands[0]->uses != 1) return false;
                const Dcl *init = callee(i->operands[0]->def);
                if (!semantic(f->module->cx, init, "array.init.empty") ||
                    dcl_nominal(f->module->cx, init) != ty_decl(dst->ty)) return false;
                initialized = true;
            }
        }
    }
    return initialized;
}

IrValue *ir_array_available(IrB *b, IrValue *dst, const IrNativeArray *layout,
                            IrValue *count, bool local, IrValue **previous) {
    const Ty *i64 = count->ty, *bit = ty_builtin(b->m->cx, "Int1");
    IrValue *storage = ir_native_storage(b, dst, layout);
    IrValue *old = irb_load(b, ir_native_count(b, storage), IR_F_TRIVIAL);
    IrValue *space = binary(b, "sub_Int64", i64, ir_native_capacity(b, storage), old);
    IrValue *ready = binary(b, "cmp_uge_Int64", bit, space, count);
    if (!local) {
        IrValue *raw = dst;
        for (unsigned k = 0; k < 3; ++k) raw = irb_field(b, raw, layout->path[k]);
        IrValue *unique = irb_inst(b, IR_IS_UNIQUE_OP, &raw, 1, NULL, NULL, 0)->results[0];
        ready = binary(b, "and_Int1", bit, ready, unique);
    }
    *previous = old;
    return ready;
}

/* On either path the previous count is unchanged, but growth can
 * replace the storage so the caller must reload the buffer. */
static IrValue *reserve_if_needed(IrB *b, IrValue *dst, const IrNativeArray *layout,
                                  const IrArrayMethod *grow, IrValue *count, bool local) {
    IrBlock *slow = irb_block(b), *write = irb_block(b);
    IrValue *old;
    IrValue *ready = ir_array_available(b, dst, layout, count, local, &old);
    irb_cond_br(b, ready, write, slow);
    irb_at(b, slow);
    ir_array_reserve(b, grow, dst, count);
    irb_br(b, write, NULL, 0);
    irb_at(b, write);
    return old;
}

/* Use the same growth request as an append of the entire collection.
 * A series of singleton growth requests can change observable capacity. */
static bool small(IrModule *m, IrInst *call, IrValue *dst, IrValue **values, uint32_t n) {
    IrFunc *f = call->block->func;
    const Ty *element = element_type(m->cx, dst->ty);
    IrNativeArray layout;
    IrArrayMethod grow;
    if (!element || !ir_native_array(m->cx, dst->ty, &layout)) return false;
    bool local = ir_array_private_growth(f, call, dst, true);
    if ((!values && !local) || !ir_array_method(m, DCL_K_ARRAY_RESERVE_APPEND, element, &grow)) return false;
    const Ty *i64 = ty_builtin(m->cx, "Int64");
    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    IrBlock *join = irb_block(&b);
    ir_sequence_split(call->next, join);
    IrValue *item = values ? NULL : irb_load(&b, call->operands[1], IR_F_TRIVIAL);
    ir_remove(call);
    IrValue *count = irb_int(&b, i64, n);
    IrValue *old = reserve_if_needed(&b, dst, &layout, &grow, count, local);
    IrValue *storage = ir_native_storage(&b, dst, &layout);
    IrValue *data = ir_native_elements(&b, storage, element);
    IrValue *first = irb_index_addr(&b, data, old);
    for (uint32_t j = 0; j < n; ++j) {
        IrValue *slot = j ? irb_index_addr(&b, first, irb_int(&b, i64, j)) : first;
        irb_store(&b, values ? values[j] : item, slot, IR_F_INIT);
    }
    IrValue *length = binary(&b, "add_Int64", i64, old, count);
    irb_store(&b, length, ir_native_count(&b, storage), IR_F_TRIVIAL);
    irb_br(&b, join, NULL, 0);
    return true;
}

/* Each literal address must have exactly one store and no escaping use.
 * Leave evaluation in place and pass the already evaluated values in order
 * at the original mutation, with one growth check for the whole literal. */
static bool literal(IrModule *m, IrInst *call, IrInst **next) {
    IrValue *dst = call->operands[1], *rhs = call->operands[2];
    if (!dst->is_addr || rhs->is_addr || dst->ty != rhs->ty || rhs->uses != 2) return false;
    IrInst *finish = rhs->def;
    if (!dcl_is_known(m->cx, callee(finish), DCL_K_FINALIZE_ARRAY) ||
        finish->operand_count != 2 || finish->block != call->block) return false;
    IrInst *destroy = call->next;
    if (destroy && destroy->op == IR_END_ACCESS_OP) destroy = destroy->next;
    if (!destroy || destroy->op != IR_DESTROY_VALUE_OP || destroy->operands[0] != rhs) return false;
    IrInst *alloc = finish->operands[1]->def;
    if (!dcl_is_known(m->cx, callee(alloc), DCL_K_ALLOC_ARRAY) || alloc->operand_count != 2 ||
        alloc->result_count != 2 || alloc->block != call->block ||
        alloc->results[0] != finish->operands[1] || alloc->results[0]->uses != 1 ||
        alloc->results[1]->uses != 1) return false;
    enum { LIMIT = 8 };
    uint64_t n;
    if (!ir_opt_integer_literal(alloc->operands[1], &n, NULL) || !n || n > LIMIT) return false;
    IrInst *base = alloc->next;
    const Ty *element = element_type(m->cx, dst->ty);
    if (!element || !base || base->op != IR_POINTER_TO_ADDRESS_OP ||
        base->operands[0] != alloc->results[1] || base->results[0]->ty != element ||
        base->results[0]->uses != n) return false;
    IrInst *store[LIMIT] = {0};
    for (IrInst *i = base->next; i && i != finish; i = i->next) {
        if (i->op != IR_STORE_OP || i->at.flags != IR_F_TRIVIAL) continue;
        IrValue *to = i->operands[1];
        uint64_t index = 0;
        if (to != base->results[0]) {
            IrInst *at = to->def;
            if (!at || at->op != IR_INDEX_ADDR_OP || at->operands[0] != base->results[0]) continue;
            if (to->uses != 1 || !ir_opt_integer_literal(at->operands[1], &index, NULL) ||
                !index || index >= n) return false;
        }
        if (store[index] || i->operands[0]->ty != element) return false;
        store[index] = i;
    }
    for (uint32_t i = 0; i < n; ++i) if (!store[i]) return false;
    IrValue *values[LIMIT];
    for (uint32_t i = 0; i < n; ++i) values[i] = store[i]->operands[0];
    if (!small(m, call, dst, values, (uint32_t)n)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        IrInst *addr = store[i]->operands[1]->def;
        ir_remove(store[i]);
        if (i) ir_remove(addr);
    }
    *next = destroy->next;
    ir_remove(destroy);
    ir_remove(finish);
    ir_remove(base);
    ir_remove(alloc);
    return true;
}

typedef enum { FILL, STEP, TRANSFORM, TEXT_BYTES } SourceKind;
typedef struct {
    SourceKind kind;
    IrValue *dst, *src;
    IrFunc *callback;
    bool consume, sliced, local;
    const Ty *element, *input;
    const Dcl *integer;
    DclList fields;
    IrNativeArray output, base;
    IrArrayMethod reserve;
} Batch;

static bool source(IrModule *m, IrInst *call, const Dcl *d, Batch *p) {
    OneCx *cx = m->cx;
    if (call->operand_count == 4 && dcl_is_known(cx, d, DCL_K_COLLECTION_ADD_ASSIGN)) {
        p->dst = call->operands[1];
        p->src = call->operands[2];
    } else if (call->operand_count == 3 && call->operands[2]->is_addr &&
               dcl_is_known(cx, ty_decl(call->operands[2]->ty), DCL_K_ARRAY) &&
               semantic(cx, d, "array.append_contentsOf") &&
               dcl_is_known(cx, dcl_nominal(cx, d), DCL_K_ARRAY)) {
        p->dst = call->operands[2];
        p->src = call->operands[1];
        p->consume = true;
    } else return false;
    const Ty *seq = p->src->ty;
    if (!p->dst->is_addr || !p->src->is_addr || !ty_is(seq, TY_NOMINAL) ||
        ty_is_dependent(seq) || !(ty_decl(seq)->flags & DCL_F_FROZEN)) return false;
    p->element = element_type(cx, p->dst->ty);
    if (!p->element) return false;
    if (dcl_is_known(cx, ty_decl(seq), DCL_K_REPEATED)) p->kind = FILL;
    else if (dcl_is_known(cx, ty_decl(seq), DCL_K_STRIDE_TO)) p->kind = STEP;
    else if (dcl_is_known(cx, ty_decl(seq), DCL_K_LAZY_MAP)) p->kind = TRANSFORM;
    else if (dcl_is_known(cx, ty_decl(p->element), DCL_K_UINT8) &&
             !call->block->func->spec_origin && ir_text_byte_view(cx, seq, &p->sliced)) p->kind = TEXT_BYTES;
    else return false;
    if (!ir_native_array(cx, p->dst->ty, &p->output)) return false;
    if (p->kind == TEXT_BYTES) {
        p->local = ir_array_private_growth(call->block->func, call, p->dst, true);
        return ir_array_method(m, DCL_K_ARRAY_RESERVE_APPEND, p->element, &p->reserve);
    }
    if (!dcl_fields(cx, ty_decl(seq), &p->fields) ||
        p->fields.count != (p->kind == STEP ? 3u : 2u)) return false;
    const Ty *a = tl_field_type(cx, seq, p->fields.items[0], NULL);
    const Ty *b = tl_field_type(cx, seq, p->fields.items[1], NULL);
    const Dcl *integer = dcl_known(cx, DCL_K_INT);
    if (!integer) return false;
    const Ty *index = ty_nominal(cx, integer, NULL, 0);
    DclList fields;
    if (!dcl_fields(cx, integer, &fields) || fields.count != 1 ||
        tl_field_type(cx, index, fields.items[0], NULL) != ty_builtin(cx, "Int64")) return false;
    p->integer = fields.items[0];
    switch (p->kind) {
    case TEXT_BYTES: return false;
    case FILL:
        if (a != index || b != p->element) return false;
        break;
    case STEP:
        if (p->element != index || a != index || b != index ||
            tl_field_type(cx, seq, p->fields.items[2], NULL) != index) return false;
        break;
    case TRANSFORM: {
        if (!ir_native_array(cx, a, &p->base) || !(p->input = element_type(cx, a)) ||
            !ty_is(b, TY_LFUNC)) return false;
        const IrSig *sig = b->as.lfunc;
        if (!sig || sig->rep != IR_REP_THICK || sig->generics || sig->error || sig->async ||
            sig->coro != IR_CORO_NONE || sig->param_count != 1 || sig->result_count != 1 ||
            sig->params[0].ty != p->input || sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
            sig->results[0].ty != p->element || sig->results[0].conv != IR_INDIRECT_OUT) return false;
        p->callback = ir_lazy_callback(m, call, p->src, DCL_K_LAZY_SEQUENCE_MAP, b);
        break;
    }
    }
    return ir_array_method(m, DCL_K_ARRAY_RESERVE_APPEND, p->element, &p->reserve);
}

static IrValue *number(IrB *b, const Batch *p, uint32_t field) {
    IrValue *slot = irb_field(b, p->src, p->fields.items[field]);
    return irb_load(b, irb_field(b, slot, p->integer), IR_F_TRIVIAL);
}

/* Each nonempty interval divides exactly into groups of width elements.
 * Adjacent stores can share the first address and the induction update. */
static void fill_loop(IrB *b, IrValue *dst, IrValue *value, bool ascending, IrValue *begin,
                      IrValue *end, int width, IrBlock *done) {
    const Ty *i64 = end->ty, *bit = ty_builtin(b->m->cx, "Int1");
    IrBlock *body = irb_block(b);
    irb_br(b, body, &begin, 1);
    IrValue *i = irb_param(b, body, i64, false, IR_NONE);
    irb_at(b, body);
    IrValue *base = irb_index_addr(b, dst, i);
    IrValue *first = ascending ? binary(b, "add_Int64", i64, value, i) : NULL;
    for (int k = 0; k < width; ++k) {
        IrValue *j = k ? irb_int(b, i64, k) : NULL;
        IrValue *slot = k ? irb_index_addr(b, base, j) : base;
        IrValue *item = value;
        if (first) {
            IrValue *x = k ? binary(b, "add_Int64", i64, first, j) : first;
            item = irb_struct(b, dst->ty, &x, 1);
        }
        irb_store(b, item, slot, IR_F_INIT);
    }
    IrValue *next = binary(b, "add_Int64", i64, i, irb_int(b, i64, width));
    IrValue *more = binary(b, "cmp_ult_Int64", bit, next, end);
    IrSucc edges[] = {{body, 1, 1}, {done, 2, 0}};
    irb_inst(b, IR_COND_BR_OP, (IrValue *[]){more, next}, 2,
             &(IrAttrs){.succs = edges, .succ_count = 2}, NULL, 0);
}

void ir_array_fill(IrB *b, IrValue *dst, IrValue *value, bool ascending, IrValue *count, IrBlock *done) {
    const Ty *i64 = count->ty, *bit = ty_builtin(b->m->cx, "Int1");
    IrValue *begin = irb_int(b, i64, 0);
    const TlInfo *t = tl_info(b->m->cx, dst->ty, NULL);
    if (t && t->stride <= 8) {
        IrBlock *groups = irb_block(b), *tail = irb_block(b), *scalar = irb_block(b);
        IrValue *end = binary(b, "and_Int64", i64, count, irb_int(b, i64, -4));
        irb_cond_br(b, binary(b, "cmp_ne_Int64", bit, end, begin), groups, tail);
        irb_at(b, groups);
        fill_loop(b, dst, value, ascending, begin, end, 4, tail);
        irb_at(b, tail);
        irb_cond_br(b, binary(b, "cmp_ne_Int64", bit, end, count), scalar, done);
        irb_at(b, scalar);
        begin = end;
    }
    fill_loop(b, dst, value, ascending, begin, count, 1, done);
}

/* A successful reserve for append provides unique storage for the entire
 * range. Keep the source live across that call, including when it shares
 * the old buffer. Only publish initialized elements after the last write. */
static void emit_batch(IrModule *m, IrFunc *f, IrInst *call, const Batch *p) {
    OneCx *cx = m->cx;
    if (p->kind == TEXT_BYTES) ir_text_forward_owner(cx, call, p->src, p->sliced);
    const Ty *i64 = ty_builtin(cx, "Int64"), *bit = ty_builtin(cx, "Int1");
    IrB b = {.m = m, .f = f, .block = call->block, .loc = call->loc, .scope = call->scope};
    IrBlock *publish = irb_block(&b), *done = irb_block(&b);
    IrBlock *join = irb_block(&b);
    ir_sequence_split(call->next, join);
    IrBlock *slow = NULL;
    if (p->kind == STEP || p->kind == TEXT_BYTES) {
        IrBlock *head = b.block;
        slow = irb_block(&b);
        ir_sequence_split(call, slow);
        irb_at(&b, slow);
        irb_br(&b, join, NULL, 0);
        irb_at(&b, head);
    } else ir_remove(call);

    IrValue *zero = irb_int(&b, i64, 0), *one = irb_int(&b, i64, 1);
    IrValue *count, *value = NULL, *inputs = NULL, *transform = NULL;
    if (p->kind == STEP) {
        /* The default iterator computes the estimate by walking the entire
         * sequence. A unit step in increasing order has an exact distance
         * whenever the mathematical difference is representable. */
        value = number(&b, p, 0);
        IrValue *end = number(&b, p, 1), *step = number(&b, p, 2);
        count = binary(&b, "sub_Int64", i64, end, value);
        IrValue *unit = binary(&b, "cmp_eq_Int64", bit, step, one);
        IrValue *up = binary(&b, "cmp_slt_Int64", bit, value, end);
        IrValue *fits = binary(&b, "cmp_sgt_Int64", bit, count, zero);
        IrValue *valid = binary(&b, "and_Int1", bit, unit, up);
        IrBlock *fast = irb_block(&b);
        irb_cond_br(&b, binary(&b, "and_Int1", bit, valid, fits), fast, slow);
        irb_at(&b, fast);
    } else if (p->kind == TEXT_BYTES) {
        inputs = ir_text_bytes(&b, p->src, p->sliced, slow, &count);
    } else if (p->kind == FILL) {
        count = number(&b, p, 0);
        value = irb_load(&b, irb_field(&b, p->src, p->fields.items[1]), IR_F_TRIVIAL);
    } else {
        IrValue *array = irb_field(&b, p->src, p->fields.items[0]);
        IrValue *base = ir_native_storage(&b, array, &p->base);
        count = irb_load(&b, ir_native_count(&b, base), IR_F_TRIVIAL);
        inputs = ir_native_elements(&b, base, p->input);
        transform = p->callback ? irb_func_ref(&b, p->callback)
                                : irb_load_borrow(&b, irb_field(&b, p->src, p->fields.items[1]));
    }
    IrValue *old = NULL;
    if (p->local) old = reserve_if_needed(&b, p->dst, &p->output, &p->reserve, count, true);
    else ir_array_reserve(&b, &p->reserve, p->dst, count);
    IrValue *storage = ir_native_storage(&b, p->dst, &p->output);
    IrValue *length = ir_native_count(&b, storage);
    if (!old) old = irb_load(&b, length, IR_F_TRIVIAL);
    IrValue *data = ir_native_elements(&b, storage, p->element);
    IrValue *start = irb_index_addr(&b, data, old);
    IrBlock *enter = irb_block(&b);
    irb_cond_br(&b, binary(&b, "cmp_ne_Int64", bit, count, zero), enter, done);

    irb_at(&b, enter);
    if (p->kind == TEXT_BYTES) {
        IrValue *to = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &start, 1, NULL, NULL, 0)->results[0];
        irb_builtin(&b, "int_memcpy_RawPointer_RawPointer_Int64", NULL, NULL,
                    (IrValue *[]){to, inputs, count, irb_int(&b, bit, 0)}, 4);
        irb_br(&b, publish, NULL, 0);
    } else if (!transform) {
        ir_array_fill(&b, start, value, p->kind == STEP, count, publish);
    } else {
        IrBlock *loop = irb_block(&b), *more = irb_block(&b);
        irb_br(&b, loop, &zero, 1);
        IrValue *i = irb_param(&b, loop, i64, false, IR_NONE);
        irb_at(&b, loop);
        IrValue *slot = irb_index_addr(&b, start, i);
        IrValue *item = irb_index_addr(&b, inputs, i);
        irb_apply(&b, transform, NULL, (IrValue *[]){slot, item}, 2, 0);
        IrValue *next = binary(&b, "add_Int64", i64, i, one);
        irb_cond_br(&b, binary(&b, "cmp_ult_Int64", bit, next, count), more, publish);
        irb_at(&b, more);
        irb_br(&b, loop, &next, 1);
    }

    irb_at(&b, publish);
    irb_store(&b, binary(&b, "add_Int64", i64, old, count), length, IR_F_TRIVIAL);
    irb_br(&b, done, NULL, 0);
    irb_at(&b, done);
    if (transform && !p->callback) irb_end_borrow(&b, transform);
    if (p->consume) irb_destroy_addr(&b, p->src);
    irb_br(&b, join, NULL, 0);
}

bool ir_array_expand_appends(IrModule *m, IrFunc *f) {
    if (!ir_opt_module_mode(m->cx) || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->inlinable_ext || f->generics) return false;
    unsigned changed = 0, count = f->blocks.count;
    for (uint32_t b = 0; b < count && changed < 16; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i && changed < 16; i = next) {
            next = i->next;
            if (i->op != IR_APPLY_OP || i->result_count || !i->at.subs) continue;
            const Dcl *d = callee(i);
            if (!d) continue;
            if (i->operand_count == 4 && dcl_is_known(m->cx, d, DCL_K_ARRAY_ADD_ASSIGN)) {
                if (!literal(m, i, &next)) continue;
            } else if (i->operand_count == 3 && dcl_is_known(m->cx, d, DCL_K_ARRAY_APPEND)) {
                IrValue *dst = i->operands[2], *value = i->operands[1];
                if (!dst->is_addr || !value->is_addr || value->ty != element_type(m->cx, dst->ty) ||
                    (!ir_array_append_run(m, i) && !small(m, i, dst, NULL, 1))) continue;
            } else {
                Batch p = {0};
                if (!source(m, i, d, &p)) continue;
                if (p.kind == FILL || p.kind == STEP)
                    p.local = ir_array_reserve_run(m, i, p.dst, p.src, &p.fields, &p.reserve);
                emit_batch(m, f, i, &p);
            }
            ++changed;
        }
    }
    if (changed) ir_preds(f);
    return changed != 0;
}
