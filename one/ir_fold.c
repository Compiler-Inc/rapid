/* Repeated folds on immutable values. Prove the generator, map and combine
 * callbacks separately while their bodies and the concrete inputs are
 * available. The loop transformation keeps the first evaluation in place. */
#include "ir_sequence.h"
#include "ir_loop.h"

static const IrFunc *direct(const IrValue *v) {
    const IrInst *ref = v->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    return fn && !fn->refused && !fn->is_dynamic_replaceable && fn->sig && !fn->sig->async &&
           !fn->sig->caller_iso && !fn->sig->erased_iso && fn->sig->coro == IR_CORO_NONE ? fn : NULL;
}

static const Dcl *library_call(const IrInst *i) {
    if (!i || i->op != IR_APPLY_OP || (i->at.flags & ~IR_F_NOTHROW) || i->at.sig) return NULL;
    const IrFunc *fn = direct(i->operands[0]);
    return fn && fn->decl && fn->decl->image ? fn->decl : NULL;
}

static bool local_slot(const IrValue *v) {
    const IrInst *def = v->def;
    if (def && def->op == IR_TUPLE_ELEMENT_ADDR_OP) def = def->operands[0]->def;
    return def && def->op == IR_ALLOC_STACK_OP;
}

/* No reference loads, captured storage, calls, or writes to inputs. Allow
 * the local overflow tuples and indirect result of scalar arithmetic. */
static bool scalar_function(const IrFunc *f) {
    if (!f || f->generics || !f->blocks.count || f->sig->result_count != 1 ||
        f->sig->results[0].conv != IR_INDIRECT_OUT) return false;
    const IrBlock *entry = f->blocks.items[0];
    unsigned budget = 128;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        for (const IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
            if (!budget--) return false;
            if (ir_sequence_scalar_step(i)) continue;
            switch (i->op) {
            case IR_METATYPE_OP: case IR_ENUM_OP:
            case IR_ALLOC_STACK_OP: case IR_DEALLOC_STACK_OP: case IR_TUPLE_ELEMENT_ADDR_OP:
                break;
            case IR_FUNCTION_REF_OP:
                if (i->results[0]->uses) return false;
                break;
            case IR_LOAD_OP: {
                const IrValue *addr = i->operands[0];
                if (!(i->at.flags & IR_F_TRIVIAL) || (!local_slot(addr) &&
                    (addr->def || addr->block != entry || addr->index < ir_sig_first_param(f->sig)))) return false;
                break;
            }
            case IR_STORE_OP:
                if (!(i->at.flags & IR_F_TRIVIAL) ||
                    (i->operands[1] != entry->params.items[0] && !local_slot(i->operands[1]))) return false;
                break;
            default: return false;
            }
        }
    }
    return true;
}

/* A curried operator may capture a metatype. Check both the exact thunk
 * and the resulting function, including any specialized implementation. */
static bool scalar_curry(const IrInst *i) {
    if (i->operand_count != 2 || i->result_count != 1 || i->at.flags || i->at.sig ||
        !ty_is(i->operands[1]->ty, TY_METATYPE)) return false;
    const IrFunc *f = direct(i->operands[0]);
    if (!f || f->generics || f->blocks.count != 1) return false;
    const IrBlock *bb = f->blocks.items[0];
    if (bb->params.count != 1 || bb->first->op != IR_FUNCTION_REF_OP || bb->last->op != IR_RETURN_OP ||
        bb->last->operand_count != 1) return false;
    const IrInst *bind = bb->first->next;
    return bind && bind->op == IR_PARTIAL_APPLY_OP && bind->next == bb->last && bind->operand_count == 2 &&
           bind->operands[1] == bb->params.items[0] && bind->operands[0]->def == bb->first &&
           bb->last->operands[0]->def == bind && scalar_function(direct(bind->operands[0]));
}

static bool integer_array(OneCx *cx, const Ty *ty) {
    return ty_is(ty, TY_NOMINAL) && ty->as.nominal.arg_count == 1 &&
           dcl_is_known(cx, ty_decl(ty), DCL_K_ARRAY) && dcl_is_known(cx, ty_decl(ty->as.nominal.args[0]), DCL_K_INT);
}

/* Type erasure alone says nothing about effects. Require an array passed
 * directly to the library initializer. Likewise, a generated sequence is
 * repeatable only if its actual successor depends solely on its argument. */
static bool snapshot(OneCx *cx, const IrValue *v) {
    if (v->is_addr) return false;
    if (integer_array(cx, v->ty)) return true;
    const IrInst *def = v->def;
    if (dcl_is_known(cx, ty_decl(v->ty), DCL_K_ANY_COLLECTION)) {
        const Dcl *ctor = library_call(def);
        return ctor && ctor->kind == DCL_INIT && def->operand_count == 3 &&
               dcl_is_known(cx, dcl_nominal(cx, ctor), DCL_K_ANY_COLLECTION) &&
               dcl_module_of(ctor) == dcl_module_of(ty_decl(v->ty)) && integer_array(cx, def->operands[1]->ty);
    }
    if (!def || def->op != IR_LOAD_OP || !(def->at.flags & IR_F_TAKE)) return false;
    const IrInst *make = def->prev;
    if (!dcl_is_known(cx, library_call(make), DCL_K_SEQUENCE_FIRST_NEXT) || make->operand_count != 4 ||
        make->operands[1] != def->operands[0] || !dcl_is_known(cx, ty_decl(make->operands[2]->ty), DCL_K_INT))
        return false;
    const IrInst *next = make->operands[3]->def;
    return next && next->op == IR_THIN_TO_THICK_OP && scalar_function(direct(next->operands[0]));
}

static bool fold_setup(OneCx *cx, const IrInst *i) {
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP: case IR_METATYPE_OP: case IR_FUNCTION_REF_OP:
    case IR_CONVERT_FUNCTION_OP: case IR_CONVERT_ESCAPE_OP:
    case IR_COPY_VALUE_OP: case IR_DESTROY_VALUE_OP: case IR_DESTROY_ADDR_OP:
    case IR_DEALLOC_STACK_OP: case IR_END_BORROW_OP:
        return true;
    case IR_STRUCT_OP:
        return dcl_is_known(cx, ty_decl(i->results[0]->ty), DCL_K_INT);
    case IR_ALLOC_STACK_OP:
        return !i->operand_count;
    case IR_LOAD_OP:
        return (i->at.flags & (IR_F_TAKE | IR_F_TRIVIAL)) && local_slot(i->operands[0]);
    case IR_STORE_OP:
        return (i->at.flags & (IR_F_INIT | IR_F_TRIVIAL)) && local_slot(i->operands[1]);
    case IR_STORE_BORROW_OP:
        return i->operands[0]->own == IR_GUARANTEED && local_slot(i->operands[1]);
    case IR_THIN_TO_THICK_OP:
        return scalar_function(direct(i->operands[0]));
    case IR_APPLY_OP: {
        if (scalar_curry(i)) return true;
        const Dcl *d = library_call(i);
        if (!d) return false;
        if (d->kind == DCL_ACCESSOR)
            return d->acc == DCL_GET && dcl_is_known(cx, d->parent, DCL_K_SEQUENCE_LAZY);
        return dcl_is_known(cx, d, DCL_K_LAZY_SEQUENCE_MAP) ||
               dcl_is_known(cx, d, DCL_K_SEQUENCE_MAP) || dcl_is_known(cx, d, DCL_K_ANY_COLLECTION_MAP);
    }
    default: return false;
    }
}

/* A caller may read an accumulator between constructing a view and
 * consuming it. Only a static, independent stack read may span that gap.
 * Keep it on the common path on every iteration. */
static IrInst *stack_read(IrInst *end) {
    IrInst *load = end->prev, *read = load ? load->prev : NULL;
    if (!read || read->op != IR_BEGIN_ACCESS_OP || read->at.number != IR_ACCESS_READ ||
        read->at.flags & IR_F_DYNAMIC || !local_slot(read->operands[0]) ||
        read->results[0]->uses != 2 || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_TRIVIAL) ||
        load->operands[0]->def != read || end->operands[0]->def != read) return NULL;
    return read;
}

static void sink_read(IrInst *read, IrInst *end) {
    IrInst *last = read->next->next;
    read->prev->next = last->next;
    last->next->prev = read->prev;
    read->prev = end->prev;
    end->prev->next = read;
    last->next = end;
    end->prev = last;
}

static IrInst *last_release(IrInst *end, const IrValue *v) {
    if (v->own != IR_OWNED) return NULL;
    unsigned budget = 48;
    for (IrInst *i = end; i && budget--; i = i->next)
        if (i->op == IR_DESTROY_VALUE_OP && i->operands[0] == v) return i;
    return NULL;
}

bool ir_sequence_reduce_region(OneCx *cx, const IrLoop *loop, IrInst *call, IrInst **start, IrInst **after) {
    IrInst *result = call->next;
    if (!library_call(call) || !result || result->op != IR_LOAD_OP || !(result->at.flags & IR_F_TRIVIAL) ||
        result->operands[0] != call->operands[1] || !result->results[0]->uses ||
        !dcl_is_known(cx, ty_decl(result->results[0]->ty), DCL_K_INT)) return false;
    IrInst *first = call, *end = result->next, *read = NULL, *release = NULL;
    unsigned budget = 96;
    while (end && (end->op == IR_DESTROY_ADDR_OP || end->op == IR_DEALLOC_STACK_OP ||
                   end->op == IR_DESTROY_VALUE_OP)) {
        if (!budget--) return false;
        end = end->next;
    }
    if (!end) return false;
    while (first->prev) {
        if (!budget--) return false;
        if (!read && first->prev->op == IR_END_ACCESS_OP && (read = stack_read(first->prev))) {
            first = read;
        } else if (fold_setup(cx, first->prev)) first = first->prev;
        else break;
    }
    if (read && first == read) {
        first = read->next->next->next;
        read = NULL;
    }
    /* The only external inputs are copies of immutable snapshots. Reject
     * escaping temporaries, writes through external addresses and any
     * dependencies on the interleaved read in the reusable region. */
    for (IrInst *i = first; i != end; i = i->next) {
        if (i == read) {
            i = read->next->next;
            continue;
        }
        for (uint32_t j = 0; j < i->operand_count; ++j) {
            const IrValue *v = i->operands[j];
            if ((((i->op == IR_COPY_VALUE_OP || i->op == IR_STORE_BORROW_OP) && !j) ||
                 (i->op == IR_APPLY_OP && j == 3 && dcl_is_known(cx, library_call(i), DCL_K_ANY_COLLECTION_MAP))) &&
                ir_loop_is_invariant_val(loop, v) && snapshot(cx, v)) continue;
            IrInst *p = first;
            while (p != i && p != v->def) p = p->next;
            if (p == i || p == result || (read && p == read->next)) return false;
        }
        if (i == result) continue;
        for (uint32_t j = 0; j < i->result_count; ++j) {
            IrValue *v = i->results[j];
            uint32_t uses = 0;
            for (IrInst *p = i->next; p != end; p = p->next) {
                if (p == read && read->operands[0] == v) return false;
                for (uint32_t n = 0; n < p->operand_count; ++n) uses += p->operands[n] == v;
            }
            if (uses == v->uses) continue;
            if (release || uses + 1 != v->uses || !(release = last_release(end, v))) return false;
        }
    }
    if (release) {
        ir_insert_before(end, IR_DESTROY_VALUE_OP, release->operands, 1, NULL, NULL, 0);
        ir_remove(release);
    }
    if (read) {
        sink_read(read, end);
        end = read;
    }
    *start = first;
    *after = end;
    return true;
}
